#include "eval/eval.h"
#include "eval/call.h"
#include "eval/closure.h"
#include "eval/names.h"
#include "eval/body.h"
#include "builtins/intrinsics.h"
#include "builtins/module.h"
#include "types/list.h"
#include "types/record.h"
#include "types/symbol.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "reader/parser.h"
#include "panic/panic.h"
#include "types/repr.h"
#include "panic/stack_guard.h"
#include "types/srcpos.h"

// Enable debug output with -DDEBUG_QUASIQUOTE
#ifdef DEBUG_QUASIQUOTE
#define DEBUG_QQ_PRINT(...) fprintf(stderr, __VA_ARGS__)
#else
#define DEBUG_QQ_PRINT(...) ((void)0)
#endif

// Whether the argument expression `arg` is a spread, `*xs` (#295). The type
// test comes first and inline: it is made for every argument of every call.
static inline bool is_spread_arg(Value *arg) {
    return arg->type == TYPE_CONS && reader_is_spread(arg);
}

// Evaluate the operand of the spread argument `form` (`*xs`, read as
// `(%spread xs)`) in `closure`, and return the list it gives, panicking if it
// gives anything else.
static Value *eval_spread(GC *gc, Closure *closure, Value *form) {
    Value *operand = spread_operand(form);
    Value *list = eval_s_expr(gc, closure, operand);
    if (list->type != TYPE_CONS) {
        // The panic drops these roots (gc/README.md)
        GC_ROOT(gc, list);
        UT_string *written = repr_short(gc, name_plain_code(gc, closure, operand));
        GC_ROOT(gc, written);
        lyra_panic("the spread `*%s` expects a list, but got %s",
                   utstring_body(written), repr_of(gc, list));
    }
    return list;
}

// Evaluate a call's argument expressions, left to right, into a fresh list. A
// spread argument `*xs` contributes the elements of the list `xs` (#295).
// Every spread but a final one copies its list's cells; a final one becomes
// the tail of the result itself, as `append` shares its last argument. Lists
// are immutable, so the sharing can't be observed, and `apply` already
// passes its list on as the arguments.
Value *eval_args(GC *gc, Closure *closure, Value *args) {
    // If the args are nil, nothing to do
    if (is_nil(args)) {
        return args;
    }

    Value *result = NULL;
    Value *end = NULL;
    Value *spread = NIL;
    // `result` keeps `end` alive; `args` is the rest still to evaluate
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, args);
    GC_ROOT(gc, result);
    GC_ROOT(gc, spread);

    // Walk the list
    for (; !is_nil(args); args = list_tail(args)) {
        Value *arg = list_head(args);
        if (is_spread_arg(arg)) {
            spread = eval_spread(gc, closure, arg);
            if (is_nil(list_tail(args))) {
                // The final argument: share the list as the tail
                if (result == NULL) {
                    result = spread;
                } else {
                    end->data.as_cons->cdr = spread;
                }
                break;
            }
            for (Value *item = spread; !is_nil(item); item = list_tail(item)) {
                Value *next = gc_alloc_cons_value(gc, list_head(item), NIL);
                if (result == NULL) {
                    result = end = next;
                } else {
                    end->data.as_cons->cdr = next;
                    end = next;
                }
            }
            continue;
        }

        // Evaluate the item first, then append a cell holding it (which
        // keeps the value alive across its own allocation)
        Value *value = eval_s_expr(gc, closure, arg);
        Value *next = gc_alloc_cons_value(gc, value, NIL);

        // Add cons to end of result list
        if (result == NULL) {
            result = end = next;
        } else {
            end->data.as_cons->cdr = next;
            end = next;
        }
    }

    gc_root_restore(gc, roots);
    return result != NULL ? result : NIL;
}

// ---- Quasiquote --------------------------------------------------------------
//
// Templates nest, as in Common Lisp, R7RS (4.2.8) and Clojure. `depth` counts
// the quasiquotes enclosing a subtemplate beyond the outermost one: each inner
// `quasiquote` raises it by one, and each `unquote` or `unquote-splicing`
// lowers it by one for its argument. Only an unquote reached at depth 0 is
// evaluated; deeper quasiquote and unquote forms are rebuilt in the output, so
// they are left for the inner template to fill when it is itself evaluated:
//
//   `(a `(b ,(c ,x)))  with x = 5  =>  (a (quasiquote (b (unquote (c 5)))))

// Names (eval/names.h): while a transformer runs, each symbol a template writes
// is marked with the module the template is in and the use of the macro. Not
// marked: special forms' names and `_`, which mean the same everywhere, and
// what is inside a `quote` in the template, which is data.
//
// One template being evaluated.
typedef struct Template {
    uint32_t home;  // the module it is in, 0 to write plain symbols
    int quoted;     // the depth of the outermost `quote` around what is being processed, or NOT_QUOTED
} Template;

#define NOT_QUOTED INT_MAX

static bool is_marked_in_template(const Template *t, Value *sym, int depth) {
    return t->home != 0 && depth < t->quoted && !gc_is_static_value(sym) && !is_throwaway_param(sym) &&
           !is_special_form_name(sym) && !symbol_is(sym, READER_SPREAD_HEAD);
}

static Value *qq_template(GC *gc, Closure *closure, Template *t, Value *expr, int depth);

// Panic unless the quasiquote-family form `form` has exactly one argument.
// Checked at every depth, so a malformed form is reported where it is written
// rather than only when an inner template finally reaches it.
static void qq_check_arity(Value *form, const char *name) {
    int argc = list_length(form) - 1;
    if (argc != 1) {
        lyra_panic("%s expects exactly 1 argument, but got %d", name, argc);
    }
}

// Evaluate the argument of the depth-0 form `(unquote-splicing expr)` and
// return the list it gives, panicking if it is not a list.
static Value *qq_eval_splice(GC *gc, Closure *closure, Value *splice_form) {
    qq_check_arity(splice_form, "unquote-splicing");
    Value *spliced_list = eval_s_expr(gc, closure, list_index(splice_form, 1));
    if (spliced_list->type != TYPE_CONS) {
        lyra_panic("unquote-splicing expects a list, but got %s",
                   repr_of(gc, spliced_list));
    }
    return spliced_list;
}

// Source positions (#66): template output carries the template's position,
// and, inside a macro's transformer, the expansion being built
// (srcpos_expanding), so an error in the expanded code points into the
// macro's template and lists the expansions it came from.

// The position template output made from `template` gets.
static SrcLoc qq_output_loc(Value *template) {
    SrcLoc loc = srcpos_of(template);
    if (loc.pos != 0) loc.expansion = srcpos_expanding;
    return loc;
}

// Give every cell of the freshly built list `result` the position of the
// template list it was made from (nothing if the template has none).
static void qq_stamp_cells(Value *result, Value *template) {
    SrcLoc loc = qq_output_loc(template);
    if (loc.pos == 0) return;
    for (Value *cell = result; !is_nil(cell); cell = list_tail(cell)) {
        srcpos_set(cell, loc);
    }
}

// True iff `v` is a non-empty list whose head is the interned symbol `name`.
static bool qq_form_is(Value *v, const char *name) {
    return v->type == TYPE_CONS && !is_nil(v) && symbol_is(list_head(v), name);
}

// Process the elements of `list` as subtemplates at `depth` and return the
// rebuilt list. An element `(unquote-splicing xs)` at depth 0 is evaluated and
// its elements are spliced in; at any other depth it is an ordinary element.
//
// At depth 1, an element `(unquote (unquote-splicing xs))` (`,,@xs`) or
// `(unquote-splicing (unquote-splicing xs))` (`,@,@xs`) has a depth-0 `,@` as
// its whole argument. As in Common Lisp (CLtL2 22.1.3), it becomes one
// `(unquote v)` (or `(unquote-splicing v)`) per element `v` of `xs`, spliced
// into this list, so `unquote` keeps exactly one argument and an empty `xs`
// contributes nothing: `(a `(b ,,@xs)) with xs = (p q) gives
// (a (quasiquote (b (unquote p) (unquote q)))).
static Value *qq_list(GC *gc, Closure *closure, Template *t, Value *list, int depth) {
    Value *result = NIL;
    Value *spliced_list = NIL;
    // `list` keeps `curr` alive
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, list);
    GC_ROOT(gc, result);
    GC_ROOT(gc, spliced_list);

    for (Value *curr = list; !is_nil(curr); curr = list_tail(curr)) {
        Value *elem = list_head(curr);

        if (depth == 0 && qq_form_is(elem, "unquote-splicing")) {
            spliced_list = qq_eval_splice(gc, closure, elem);
            for (Value *splice_curr = spliced_list; !is_nil(splice_curr); splice_curr = list_tail(splice_curr)) {
                list_push(gc, list_head(splice_curr), &result);
            }
            continue;
        }

        if (depth == 1 && (qq_form_is(elem, "unquote") || qq_form_is(elem, "unquote-splicing"))) {
            Value *head = list_head(elem);
            qq_check_arity(elem, symbol_is(head, "unquote") ? "unquote" : "unquote-splicing");
            Value *arg = list_index(elem, 1);
            if (qq_form_is(arg, "unquote-splicing")) {
                spliced_list = qq_eval_splice(gc, closure, arg);
                // `head` is reachable from `list`, and each element from `spliced_list`
                for (Value *splice_curr = spliced_list; !is_nil(splice_curr); splice_curr = list_tail(splice_curr)) {
                    size_t form_roots = gc_root_depth(gc);
                    Value *form = NIL;
                    GC_ROOT(gc, form);
                    list_push(gc, list_head(splice_curr), &form);
                    list_push(gc, head, &form);
                    list_push(gc, form, &result);
                    gc_root_restore(gc, form_roots);
                }
                continue;
            }
        }

        Value *processed = qq_template(gc, closure, t, elem, depth);
        list_push(gc, processed, &result);
    }

    gc_root_restore(gc, roots);
    result = list_reverse(gc, result);
    qq_stamp_cells(result, list);
    return result;
}

// Process one subtemplate at `depth` (see the comment above).
static Value *qq_template(GC *gc, Closure *closure, Template *t, Value *expr, int depth) {
    stack_guard_check();
    DEBUG_QQ_PRINT("DEBUG QQ: template at depth %d\n", depth);
    // Atoms, nil included, are literal. Inside a transformer, a positioned
    // symbol is copied so the copy can carry the expansion: an undefined
    // variable written in a macro's template is then reported with the
    // expansion chain, not just the template position. (Other atoms are
    // shared; an error about one is reported at its enclosing list.)
    if (expr->type != TYPE_CONS || is_nil(expr)) {
        if (expr->type == TYPE_SYMBOL) {
            if (is_marked_in_template(t, expr, depth)) {
                SrcLoc loc = qq_output_loc(expr);
                expr = name_mark(gc, expr, t->home, macro_use_current);
                srcpos_set(expr, loc);
                return expr;
            }
            // In a function that a macro defined, the template's own names
            // are tagged already
            expr = name_datum(gc, expr);
        }
        if (srcpos_expanding != 0 && expr->type == TYPE_SYMBOL && expr->pos != 0) {
            SrcLoc loc = qq_output_loc(expr);
            Value *copy = gc_alloc_value(gc, TYPE_SYMBOL, expr->data);
            srcpos_set(copy, loc);
            return copy;
        }
        return expr;
    }

    Value *head = list_head(expr);
    int arg_depth = depth;
    if (symbol_is(head, "quasiquote")) {
        qq_check_arity(expr, "quasiquote");
        arg_depth = depth + 1;
    } else if (symbol_is(head, "unquote")) {
        qq_check_arity(expr, "unquote");
        if (depth == 0) {
            DEBUG_QQ_PRINT("DEBUG QQ: evaluating unquote\n");
            return eval_s_expr(gc, closure, list_index(expr, 1));
        }
        arg_depth = depth - 1;
    } else if (symbol_is(head, "unquote-splicing")) {
        qq_check_arity(expr, "unquote-splicing");
        // At depth 0 the enclosing list splices it (qq_list); reaching it
        // here means it is not in a list, e.g. `,@xs
        if (depth == 0) {
            lyra_panic("unquote-splicing (`,@`) is only allowed inside a list");
        }
        arg_depth = depth - 1;
    } else if (depth < t->quoted && symbol_is(head, "quote") && list_length(expr) == 2) {
        t->quoted = depth;
        Value *data = qq_list(gc, closure, t, expr, depth);
        t->quoted = NOT_QUOTED;
        return data;
    } else {
        return qq_list(gc, closure, t, expr, depth);
    }

    // A nested quasiquote-family form: keep its head and process its
    // argument one level in or out. A depth-0 `,@` as that argument is
    // spliced per form by the enclosing qq_list (`,,@xs`, see there); one
    // reaching this point is not in a list, e.g. `(a `,,@xs), and panics
    // in the recursive call.
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, head);
    // An unquote that leads out of the template a `quote` is in leads to code
    int quoted = t->quoted;
    if (arg_depth < quoted) t->quoted = NOT_QUOTED;
    Value *rest = qq_template(gc, closure, t, list_index(expr, 1), arg_depth);
    t->quoted = quoted;
    GC_ROOT(gc, rest);
    Value *form = NIL;
    GC_ROOT(gc, form);
    list_push(gc, rest, &form);
    list_push(gc, head, &form);
    gc_root_restore(gc, roots);
    qq_stamp_cells(form, expr);
    return form;
}

// Evaluate the template of a `(quasiquote template)` form
Value *eval_quasiquote(GC *gc, Closure *closure, Value *expr) {
    Template t = {macro_use_current.file != 0 ? name_module_of(closure) : 0, NOT_QUOTED};
    return qq_template(gc, closure, &t, expr, 0);
}

// ---- Proper tail calls ------------------------------------------------------
//
// Lyra guarantees proper tail calls (eval/README.md): a call in
// tail position must not grow the C stack. `run` is the evaluator proper, a
// trampoline over one of two states:
//
//   - evaluate `expr` in `closure`             (callable == NULL)
//   - apply `callable` to `args` in `closure`  (callable != NULL)
//
// Every tail position replaces the state and loops instead of recursing.
// Applying a derived function evaluates all but the last body form and
// continues with the last one in the new closure. A derived macro's expansion
// is continued with in the caller's closure. Intrinsic special forms (`let`, `if`,
// `begin`, `and`, `or`, `match`, `apply`) hand their tail position back by returning
// `eval_tail(...)` / `apply_tail(...)`, which park the next state in
// `gc->pending` and return the TAIL_CALL marker. Only `run` ever sees the
// marker: every intrinsic is invoked from `run`, which consumes the pending
// call as soon as the intrinsic returns.
//
// GC: any allocation may collect, so `run` roots its state (closure, expr,
// callable, args) and the callable being applied for its whole activation.
// That also covers every intrinsic: its `closure` and `args` are run's, so
// they and everything reachable from them stay alive while it runs. The
// collector marks `gc->pending` itself, so `run` doesn't root it on every
// nested call (#415). Today it is written by an intrinsic's last action and
// read back before anything can allocate, so that is only a safety net, but it
// keeps the slot visible to a moving collector (#62). `run` clears it after
// reading, so it never keeps a finished call's state alive.

static Value tail_call_marker;
#define TAIL_CALL (&tail_call_marker)

Value *eval_tail(GC *gc, Closure *closure, Value *expr) {
    gc->pending.closure = closure;
    gc->pending.expr = expr;
    gc->pending.callable = NULL;
    gc->pending.args = NULL;
    return TAIL_CALL;
}

Value *apply_tail(GC *gc, Closure *closure, Callable *callable, Value *args) {
    gc->pending.closure = closure;
    gc->pending.expr = NULL;
    gc->pending.callable = callable;
    gc->pending.args = args;
    return TAIL_CALL;
}

Value *eval_body_tail(GC *gc, Closure *closure, Value *body) {
    if (is_nil(body)) {
        return NIL;
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, body);
    while (!is_nil(list_tail(body))) {
        eval_s_expr(gc, closure, list_head(body));
        body = list_tail(body);
    }
    gc_root_restore(gc, roots);
    return eval_tail(gc, closure, list_head(body));
}

// The call frame for applying `derived` to the arguments `arg_exprs`,
// evaluated in `caller`, bound straight into the frame's slots without
// building an argument list first. Only for plain parameter lists (symbols,
// optionally a final variadic) whose arity the arguments match; returns NULL
// for anything else, before evaluating anything, and the caller takes the
// general path (eval_args, then bind_args), which also reports the arity
// panic exactly as before. Arguments are evaluated left to right either way.
static Closure *bind_arg_exprs(GC *gc, Closure *caller, Derived *derived, Value *arg_exprs) {
    size_t fixed = 0;
    size_t slots = 0;  // the parameters that bind a name (not `_` / `*_`)
    bool variadic = false;
    for (Value *p = derived->params; !is_nil(p); p = list_tail(p)) {
        Value *param = list_head(p);
        if (param->type == TYPE_VARIADIC_MARKER) {
            variadic = true;  // always the last parameter (process_params)
        } else if (param->type == TYPE_SYMBOL) {
            fixed++;
        } else {
            return NULL;  // destructuring
        }
        if (!is_throwaway_param(param)) {
            slots++;
        }
    }
    size_t given = 0;
    for (Value *a = arg_exprs; !is_nil(a); a = list_tail(a)) {
        if (is_spread_arg(list_head(a))) {
            return NULL;  // the argument count is only known once it is evaluated
        }
        given++;
    }
    if (variadic ? given < fixed : given != fixed) {
        return NULL;
    }

    // `frame` is reachable only from this C local while the arguments are
    // evaluated (like eval_args' partial list), so it's rooted. `derived`
    // points into the callable `run` is applying, which run roots.
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, caller);
    GC_ROOT(gc, arg_exprs);
    Closure *frame = make_frame(gc, derived->closure, slots + derived->local_count);
    GC_ROOT(gc, frame);
    Value *p = derived->params;
    for (size_t i = 0; i < fixed; i++, p = list_tail(p), arg_exprs = list_tail(arg_exprs)) {
        // A `_` argument is still evaluated (for its effects), then dropped.
        Value *arg = eval_s_expr(gc, caller, list_head(arg_exprs));
        if (!is_throwaway_param(list_head(p))) {
            set_local(gc, frame, list_head(p)->data.as_symbol, arg);
        }
    }
    if (variadic) {
        Value *rest = eval_args(gc, caller, arg_exprs);
        if (!is_throwaway_param(list_head(p))) {
            set_local(gc, frame, list_head(p)->data.as_symbol, rest);
        }
    }
    gc_root_restore(gc, roots);
    return frame;
}

// Leave `run`, dropping its roots and restoring the caller's position (see
// "Source positions" below). `value` is computed before the roots go.
#define RUN_RETURN(value)                       \
    do {                                        \
        Value *run_result_ = (value);           \
        gc_root_restore(gc, run_roots);         \
        srcpos_current = run_saved_loc;         \
        return run_result_;                     \
    } while (0)

// ---- Source positions (#66) --------------------------------------------------
//
// `srcpos_current` (types/srcpos.h) is the position of the innermost
// positioned form being evaluated, which is where a panic says it happened.
// `run` sets it when it starts evaluating a positioned list, keeps it while
// evaluating unpositioned code (so an error in a prelude function, which has
// no positions, is reported at the user's call), and restores its caller's
// value when it returns. A panic restores it through its handler instead.

// Report a panic about `symbol` at the symbol itself, if it has a position.
static void note_symbol_position(Value *symbol) {
    if (symbol->pos != 0) srcpos_current = srcpos_of(symbol);
}

// Whether the head `name` of the call being evaluated was written in that call,
// or in the use of a macro that built it. The rest are quoted symbols a macro put
// there, and reporting one at its place in the macro would hide the use.
static bool is_written_in_call(Value *name) {
    SrcLoc at = srcpos_of(name);
    SrcLoc form = srcpos_current;
    if (at.expansion == form.expansion && at.source == form.source) return true;
    SrcExpansion expansion;
    while (srcpos_expansion(form.expansion, &expansion)) {
        form = expansion.call_site;
        if (is_inside_form(at, form)) return true;
    }
    return false;
}

// `_` is a throwaway: it binds nothing, so evaluating it (as a value or as a
// call head) is always a mistake, even if a global `_` happens to exist. A
// runtime check because a definition-time scan can't tell a read from `_`
// used as macro syntax, quoted data or a `match` pattern.
static void reject_throwaway_read(Value *symbol) {
    if (is_throwaway_param(symbol)) {
        note_symbol_position(symbol);
        lyra_panic("`_` is a throwaway and can't be read");
    }
}

// Panic for `symbol`, which is bound nowhere in `closure`. It may be a type's
// name, or a macro's template may have defined it for itself only.
LYRA_NORETURN static void panic_undefined(GC *gc, Closure *closure, Value *symbol) {
    UT_string *key = symbol->data.as_symbol;
    const char *name = utstring_body(key);
    const char *note = module_type_note(gc, closure, symbol);
    if (note[0] == '\0' && name_has_private(closure, key)) {
        lyra_panic_with_hint(name_hint(gc, key, "to define it for the code around"),
                             "undefined variable: `%s`: what a macro's template defines is private to that use of the "
                             "macro", name);
    }
    lyra_panic("undefined variable: `%s`%s", name, note);
}

// A definition covers its whole body (#121) or file (#400), so a use before
// its `define` has run doesn't fall back to an outer binding, which the
// message mentions if there is one (the likely surprise). A file's outer
// bindings are always the prelude's.
void panic_used_before_definition(Closure *closure, Value *symbol) {
    UT_string *key = symbol->data.as_symbol;
    Closure *frame = find_binding_closure(closure, key);
    Closure *from = closure;
    UT_string view = name_locate(&from, key);
    bool outer = frame != NULL && frame->parent != NULL && get_var(frame->parent, &view) != NULL;
    note_symbol_position(symbol);
    bool is_local;  // a body's; a file's names are never locals
    get_var_binding(closure, key, &is_local);
    const char *why = "";
    if (outer && is_local) {
        why = ": a `define` in a body covers the whole body, so the outer binding isn't visible here";
    } else if (outer) {
        why = ": a definition in a file covers the whole file, so the built-in one isn't visible here";
    }
    lyra_panic("`%s` is used before its definition%s", utstring_body(key), why);
}

// What to call `function`, applied by the call `form` (NULL if by `apply` or an
// intrinsic), in a message: the name it was defined under, else the one it is
// called by here if that was written in the program's text. A call without a
// position is the prelude's, whose names mean nothing to the user, and so does
// the name of a gensym.
static const char *function_name(Callable *function, Value *form) {
    if (function->name != NULL) return utstring_body(function->name);
    if (form != NULL && form->type == TYPE_CONS && !is_nil(form)) {
        Value *head = list_head(form);
        if (head->type == TYPE_SYMBOL && head->pos != 0 && symbol_is_interned(head)) {
            return utstring_body(head->data.as_symbol);
        }
    }
    return "a function";
}

static Value *run(GC *gc, Closure *closure, Value *expr, Callable *callable, Value *args) {
    // Once per C frame, before this frame roots anything: tail calls loop
    // below in the same frame, so only nested (non-tail) evaluation reaches
    // it again.
    stack_guard_check();
    // A derived function's call frame when the evaluate step already bound
    // its arguments (bind_arg_exprs); NULL means bind `args` when applying.
    Closure *frame = NULL;
    Callable *target = NULL;  // the callable being applied
    size_t run_roots = gc_root_depth(gc);
    SrcLoc run_saved_loc = srcpos_current;  // restored by RUN_RETURN
    GC_ROOT(gc, closure);
    GC_ROOT(gc, expr);
    GC_ROOT(gc, callable);
    GC_ROOT(gc, args);
    GC_ROOT(gc, target);
    GC_ROOT(gc, frame);

    for (;;) {
        if (callable == NULL) {
            // ---- Evaluate `expr` in `closure` ----
            if (expr->type == TYPE_SYMBOL) {
                reject_throwaway_read(expr);
                bool is_local;
                Value *value = get_var_binding(closure, expr->data.as_symbol, &is_local);
                if (value == NULL) {
                    note_symbol_position(expr);
                    panic_undefined(gc, closure, expr);
                }
                if (value == UNINITIALIZED) {
                    panic_used_before_definition(closure, expr);
                }
                RUN_RETURN(value);
            }
            // Everything but a non-empty list evaluates to itself; () is nil.
            if (expr->type != TYPE_CONS || is_nil(expr)) {
                RUN_RETURN(expr);
            }
            if (expr->pos != 0) {
                srcpos_current = srcpos_of(expr);
            }

            Value *head = list_head(expr);
            Value *value;
            bool head_is_local = false;  // a symbol head bound by a local (set_local)
            if (head->type == TYPE_SYMBOL) {
                // `quote` and `quasiquote` skip the lookup: nothing can
                // rebind them (#399)
                if (symbol_is(head, "quote")) {
                    RUN_RETURN(intrinsic_quote(gc, closure, list_tail(expr)));
                }
                if (symbol_is(head, "quasiquote")) {
                    RUN_RETURN(intrinsic_quasiquote(gc, closure, list_tail(expr)));
                }

                // Normal function/macro lookup
                reject_throwaway_read(head);
                value = get_var_binding(closure, head->data.as_symbol, &head_is_local);
                if (value == UNINITIALIZED) {
                    panic_used_before_definition(closure, head);
                }
                if (value == NULL) {
                    if (reader_is_spread(expr)) {
                        // A spread evaluated as an expression: it is not a
                        // function call's argument (#295), e.g. `(define x *xs)`
                        // or an operand of a special form such as `if`.
                        Value *operand = spread_operand(expr);
                        lyra_panic("`*%s` can't be used here: a spread can only be a function call's "
                                   "argument, or a rest parameter or pattern",
                                   code_of(gc, closure, operand));
                    }
                    if (is_written_in_call(head)) note_symbol_position(head);
                    panic_undefined(gc, closure, head);
                }
            } else if (head->type == TYPE_CONS) {
                value = eval_s_expr(gc, closure, head);
                if (value == NULL) {
                    lyra_panic("internal error: a call head evaluated to no value: %s", code_of(gc, closure, head));
                }
            } else {
                lyra_panic("a call expects a function, but got %s", code_of(gc, closure, head));
            }

            // Call `value` with the rest of `expr`: evaluated arguments for a
            // function, unevaluated ones for a macro.
            if (value->type == TYPE_FUNCTION) {
                callable = value->data.as_function;
                if (callable->type == DERIVED_FUNCTION) {
                    frame = bind_arg_exprs(gc, closure, &callable->data.as_derived, list_tail(expr));
                }
                args = frame != NULL ? NULL : eval_args(gc, closure, list_tail(expr));
            } else if (value->type == TYPE_MACRO) {
                Callable *macro = value->data.as_macro;
                // A macro is compile-time syntax, used by its own name
                // (#120). One reached by evaluating a head expression,
                // through a local (a lambda or `let` parameter, a `match`
                // variable: `f` inside `map`, whatever it's called; a name a
                // body defines, #341), or through a `define` under another
                // name (an alias) is a run-time value. The message for a
                // local says so, since under the macro's own name the call
                // looks like one by name.
                if (head_is_local) panic_macro_in_local(macro);
                if (head->type != TYPE_SYMBOL || !is_macro_own_name(macro, head)) {
                    panic_macro_as_value("", macro);
                }
                if (macro->type == DERIVED_MACRO) {
                    // Every macro call was expanded before its top-level
                    // form ran (#167), so this one wasn't a macro call
                    // then: the macro was defined later (Q3). Never expand
                    // here, so an entry point that skips the expander
                    // fails loudly instead of silently expanding lazily.
                    lyra_panic_with_hint("define a macro before the code that uses it",
                                         "`%s` is a macro defined after this code was expanded",
                                         utstring_body(head->data.as_symbol));
                }
                callable = macro;  // a special form: applied to its unevaluated arguments
                args = list_tail(expr);
            } else {
                lyra_panic("a call expects a function, but got %s", repr_of(gc, value));
            }
            continue;
        }

        // ---- Apply `callable` to `args` in `closure` ----
        target = callable;
        callable = NULL;
        Value *result;
        switch (target->type) {
            case DERIVED_FUNCTION: {
                // The body runs in a fresh child of the closure captured at
                // definition; its last form is in tail position. The caller's
                // closure isn't needed any more, so the new frame takes its
                // (rooted) place.
                Derived *derived = &target->data.as_derived;
                closure = frame != NULL
                        ? frame
                        : bind_args(gc, derived->closure, derived->params, args, derived->local_count,
                                    function_name(target, expr));
                frame = NULL;
                result = eval_lambda_body(gc, closure, derived, true);
                break;
            }
            case DERIVED_MACRO:
                // Derived macros are expanded in the evaluate step above, and
                // `apply` and `call` refuse macros, so this is never reached.
                lyra_panic("internal error: a derived macro reached the apply step");
            case INTRINSIC_FUNCTION:
            case INTRINSIC_MACRO:
                result = target->data.as_intrinsic(gc, closure, args);
                break;
            case CONSTRUCTOR:
                result = make_record(gc, target->data.as_constructor, args);
                break;
            default:
                lyra_panic("internal error: unknown callable type %d", target->type);
        }

        if (result != TAIL_CALL) {
            RUN_RETURN(result);
        }
        closure = gc->pending.closure;
        expr = gc->pending.expr;
        callable = gc->pending.callable;
        args = gc->pending.args;
        gc->pending.closure = NULL;
        gc->pending.expr = NULL;
        gc->pending.callable = NULL;
        gc->pending.args = NULL;
    }
}

Value *eval_s_expr(GC *gc, Closure *closure, Value *expr) {
    return run(gc, closure, expr, NULL, NULL);
}

Value *call(GC *gc, Closure *closure, Callable *callable, Value *args) {
    if (callable->type == DERIVED_MACRO || callable->type == INTRINSIC_MACRO) {
        panic_macro_as_value("", callable);  // compile-time only (#120)
    }
    return run(gc, closure, NULL, callable, args);
}

Value *eval(GC *gc, Closure *closure, char *lyra) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    ParseSource src;
    parse_source_init(&src, lyra, strlen(lyra));
    ParseStatus status;
    Value *s_expr = parse_next(gc, &src, &status, panic_diagnostic());
    if (status != PARSE_OK) lyra_panic_unreadable(NULL);
    gc_root_restore(gc, roots);
    Value *value = eval_top_level(gc, closure, s_expr);
    return value;
}
