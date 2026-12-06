#include "eval.h"
#include "call.h"
#include "closure.h"
#include "types/list.h"
#include "types/symbol.h"
#include <stdio.h>
#include <string.h>
#include "parser.h"
#include "panic.h"
#include "repr.h"
#include "stack_guard.h"

// Enable debug output with -DDEBUG_QUASIQUOTE
#ifdef DEBUG_QUASIQUOTE
#define DEBUG_QQ_PRINT(...) fprintf(stderr, __VA_ARGS__)
#else
#define DEBUG_QQ_PRINT(...) ((void)0)
#endif

// Forward declaration
Value *eval_quasiquote(GC *gc, Closure *closure, Value *expr);

Value *eval_args(GC *gc, Closure *closure, Value *args) {
    // If the args are nil, nothing to do
    if (is_nil(args)) {
        return args;
    }

    Value *result = NULL;
    Value *end = NULL;
    // `result` keeps `end` alive; `args` is the rest still to evaluate
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, args);
    GC_ROOT(gc, result);

    // Walk the list
    for (; !is_nil(args); args = list_tail(args)) {
        // Evaluate the item first, then append a cell holding it (which
        // keeps the value alive across its own allocation)
        Value *value = eval_s_expr(gc, closure, list_head(args));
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
    return result;
}

// Evaluate a quasiquote template
// Recursively processes the template, evaluating unquote and unquote-splicing forms
Value *eval_quasiquote(GC *gc, Closure *closure, Value *expr) {
    stack_guard_check();
    DEBUG_QQ_PRINT("DEBUG QQ: eval_quasiquote called\n");
    // Base case: atoms are returned as-is
    if (expr->type != TYPE_CONS) {
        DEBUG_QQ_PRINT("DEBUG QQ: Returning atom\n");
        return expr;
    }

    // Empty list
    if (is_nil(expr)) {
        return NIL;
    }

    Value *head = list_head(expr);

    // Check if this is an unquote form: (unquote x)
    if (symbol_is(head, "unquote")) {
        DEBUG_QQ_PRINT("DEBUG QQ: Found unquote\n");
        // Evaluate the unquoted expression
        if (list_length(expr) != 2) {
            lyra_panic("unquote expects exactly 1 argument, but got %d", list_length(expr) - 1);
        }
        Value *unquoted_expr = list_index(expr, 1);
        Value *result = eval_s_expr(gc, closure, unquoted_expr);
        DEBUG_QQ_PRINT("DEBUG QQ: Unquote evaluated to %p\n", (void*)result);
        return result;
    }

    // Check if this is an unquote-splicing form: (unquote-splicing xs)
    // This is handled by the parent, so we shouldn't see it here at the top level
    if (symbol_is(head, "unquote-splicing")) {
        lyra_panic("unquote-splicing used outside a list");
    }

    // Otherwise, we need to process this list recursively
    // Walk through the list and build a new list
    Value *result = NIL;
    Value *spliced_list = NIL;
    // `expr` keeps `curr` alive
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, expr);
    GC_ROOT(gc, result);
    GC_ROOT(gc, spliced_list);
    DEBUG_QQ_PRINT("DEBUG QQ: Processing list recursively\n");

    for (Value *curr = expr; !is_nil(curr); curr = list_tail(curr)) {
        Value *elem = list_head(curr);
        DEBUG_QQ_PRINT("DEBUG QQ: Processing element\n");

        // Check if this element is (unquote-splicing xs)
        if (elem->type == TYPE_CONS && !is_nil(elem)) {
            Value *elem_head = list_head(elem);
            if (symbol_is(elem_head, "unquote-splicing")) {
                // Evaluate the expression and splice it in
                if (list_length(elem) != 2) {
                    lyra_panic("unquote-splicing expects exactly 1 argument, but got %d",
                               list_length(elem) - 1);
                }
                Value *spliced_expr = list_index(elem, 1);
                spliced_list = eval_s_expr(gc, closure, spliced_expr);
                if (spliced_list->type != TYPE_CONS) {
                    lyra_panic("unquote-splicing expects a list, but got %s",
                               utstring_body(repr(gc, spliced_list)));
                }
                // Append all elements from spliced_list to result
                for (Value *splice_curr = spliced_list; !is_nil(splice_curr); splice_curr = list_tail(splice_curr)) {
                    list_push(gc, list_head(splice_curr), &result);
                }
                continue;
            }
        }

        // Not unquote-splicing, recursively process this element
        Value *processed = eval_quasiquote(gc, closure, elem);
        list_push(gc, processed, &result);
    }

    gc_root_restore(gc, roots);
    return list_reverse(gc, result);
}

// ---- Proper tail calls ------------------------------------------------------
//
// Lyra guarantees proper tail calls (ARCHITECTURE.md "Tail Calls"): a call in
// tail position must not grow the C stack. `run` is the evaluator proper, a
// trampoline over one of two states:
//
//   - evaluate `expr` in `closure`             (callable == NULL)
//   - apply `callable` to `args` in `closure`  (callable != NULL)
//
// Every tail position replaces the state and loops instead of recursing.
// Applying a derived function evaluates all but the last body form and
// continues with the last one in the new closure. A derived macro's expansion
// is continued with in the caller's closure. Intrinsic special forms (`if`,
// `begin`, `and`, `or`, `match`, `apply`) hand their tail position back by returning
// `eval_tail(...)` / `apply_tail(...)`, which park the next state in
// `pending` and return the TAIL_CALL marker. Only `run` ever sees the marker:
// every intrinsic is invoked from `run`, which consumes `pending` as soon as
// the intrinsic returns.
//
// GC: any allocation may collect, so `run` roots its state (closure, expr,
// callable, args) and the callable being applied for its whole activation.
// That also covers every intrinsic: its `closure` and `args` are run's, so
// they and everything reachable from them stay alive while it runs. `pending`
// is rooted by every active `run` too. Today it is written by an intrinsic's
// last action and read back before anything can allocate, so that is only a
// safety net, but it keeps the slot visible to a moving collector (#62). `run`
// clears it after reading, so it never keeps a finished call's state alive.

static Value tail_call_marker;
#define TAIL_CALL (&tail_call_marker)

static struct {
    Closure *closure;
    Value *expr;
    Callable *callable;
    Value *args;
} pending;

Value *eval_tail(Closure *closure, Value *expr) {
    pending.closure = closure;
    pending.expr = expr;
    pending.callable = NULL;
    pending.args = NULL;
    return TAIL_CALL;
}

Value *apply_tail(Closure *closure, Callable *callable, Value *args) {
    pending.closure = closure;
    pending.expr = NULL;
    pending.callable = callable;
    pending.args = args;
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
    return eval_tail(closure, list_head(body));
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
    Closure *frame = make_frame(gc, derived->closure, slots);
    GC_ROOT(gc, frame);
    Value *p = derived->params;
    for (size_t i = 0; i < fixed; i++, p = list_tail(p), arg_exprs = list_tail(arg_exprs)) {
        // A `_` argument is still evaluated (for its effects), then dropped.
        Value *arg = eval_s_expr(gc, caller, list_head(arg_exprs));
        if (!is_throwaway_param(list_head(p))) {
            set_var(gc, frame, list_head(p)->data.as_symbol, arg);
        }
    }
    if (variadic) {
        Value *rest = eval_args(gc, caller, arg_exprs);
        if (!is_throwaway_param(list_head(p))) {
            set_var(gc, frame, list_head(p)->data.as_symbol, rest);
        }
    }
    gc_root_restore(gc, roots);
    return frame;
}

// Leave `run`, dropping its roots. `value` is computed before the roots go.
#define RUN_RETURN(value)                       \
    do {                                        \
        Value *run_result_ = (value);           \
        gc_root_restore(gc, run_roots);         \
        return run_result_;                     \
    } while (0)

// `_` is a throwaway: it binds nothing, so evaluating it (as a value or as a
// call head) is always a mistake, even if a global `_` happens to exist. A
// runtime check because a definition-time scan can't tell a read from `_`
// used as macro syntax, quoted data or a `match` pattern.
static void reject_throwaway_read(Value *symbol) {
    if (is_throwaway_param(symbol)) {
        lyra_panic("`_` is a throwaway and cannot be read");
    }
}

// Whether `symbol` is the name `macro` was defined under (Callable.name).
// Compared by key, so an uninterned name matches only itself (symbol.h).
static bool is_macro_own_name(Callable *macro, Value *symbol) {
    UT_string *name = macro->name;
    UT_string *key = symbol->data.as_symbol;
    return name != NULL && utstring_len(name) == utstring_len(key) &&
           memcmp(utstring_body(name), utstring_body(key), utstring_len(key)) == 0;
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
    GC_ROOT(gc, closure);
    GC_ROOT(gc, expr);
    GC_ROOT(gc, callable);
    GC_ROOT(gc, args);
    GC_ROOT(gc, target);
    GC_ROOT(gc, frame);
    GC_ROOT(gc, pending.closure);
    GC_ROOT(gc, pending.expr);
    GC_ROOT(gc, pending.callable);
    GC_ROOT(gc, pending.args);

    for (;;) {
        if (callable == NULL) {
            // ---- Evaluate `expr` in `closure` ----
            if (expr->type == TYPE_SYMBOL) {
                reject_throwaway_read(expr);
                Value *value = get_var(closure, expr->data.as_symbol);
                if (value == NULL) {
                    lyra_panic("undefined variable: `%s`", utstring_body(expr->data.as_symbol));
                }
                RUN_RETURN(value);
            }
            // Everything but a non-empty list evaluates to itself; () is nil.
            if (expr->type != TYPE_CONS || is_nil(expr)) {
                RUN_RETURN(expr);
            }

            // A derived-macro call evaluated before: carry on with its
            // memoized expansion, in its place (#120). Checked before the head
            // is looked up, so a call site stays expanded even if its head is
            // later rebound, to a new macro or to anything else.
            Value *memo = expr->data.as_cons->expansion;
            if (memo != NULL) {
                expr = memo;
                continue;
            }

            Value *head = list_head(expr);
            Value *value;
            Closure *binding_frame = NULL;  // where a symbol head's binding was found
            if (head->type == TYPE_SYMBOL) {
                // Special form: quote
                if (symbol_is(head, "quote")) {
                    if (list_length(expr) != 2) {
                        lyra_panic("quote expects exactly 1 argument, but got %d", list_length(expr) - 1);
                    }
                    // Just return the first argument unevaluated
                    RUN_RETURN(list_index(expr, 1));
                }

                // Special form: quasiquote
                if (symbol_is(head, "quasiquote")) {
                    if (list_length(expr) != 2) {
                        lyra_panic("quasiquote expects exactly 1 argument, but got %d",
                                   list_length(expr) - 1);
                    }
                    Value *template = list_index(expr, 1);
                    RUN_RETURN(eval_quasiquote(gc, closure, template));
                }

                // Normal function/macro lookup
                reject_throwaway_read(head);
                value = get_var_frame(closure, head->data.as_symbol, &binding_frame);
                if (value == NULL) {
                    lyra_panic("undefined variable used as function/macro: `%s`",
                               utstring_body(head->data.as_symbol));
                }
            } else if (head->type == TYPE_CONS) {
                value = eval_s_expr(gc, closure, head);
                if (value == NULL) {
                    lyra_panic("call head evaluated to no value: %s", utstring_body(repr(gc, head)));
                }
            } else {
                lyra_panic("not callable: %s", utstring_body(repr(gc, head)));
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
                // (#120). One reached by evaluating a head expression, or
                // through any other name (a parameter, an alias, `f` inside
                // `map`), is a run-time value: panic before expanding, so no
                // memo lands on code that other calls share. (A variable
                // that happens to share the macro's name passes this check;
                // full detection waits for static scope, #121.)
                if (head->type != TYPE_SYMBOL || !is_macro_own_name(macro, head)) {
                    panic_macro_as_value("", macro);
                }
                if (macro->type == DERIVED_MACRO) {
                    // Expand the call, then evaluate the expansion in the
                    // CALLER's closure, in the macro call's own (tail)
                    // position. Memoize it on the call site (Cons.expansion,
                    // value.h) only if the head resolved to the binding
                    // define-macro made, in the macro's home frame: a
                    // same-named variable (e.g. `map`'s parameter `f` holding
                    // a macro named `f`) expands afresh each time instead, so
                    // shared code never keeps one caller's expansion. The
                    // comparison happens before expanding allocates.
                    bool memoize = binding_frame != NULL && binding_frame == macro->home;
                    Value *expansion = expand_derived_macro(gc, macro->data.as_derived, list_tail(expr));
                    if (expansion == NULL) {
                        RUN_RETURN(NULL);
                    }
                    if (memoize) {
                        expr->data.as_cons->expansion = expansion;
                    }
                    expr = expansion;
                    continue;
                }
                callable = macro;  // a special form: applied to its unevaluated arguments
                args = list_tail(expr);
            } else {
                lyra_panic("not callable: %s", utstring_body(repr(gc, value)));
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
                        : bind_args(gc, derived->closure, derived->params, args);
                frame = NULL;
                result = eval_body_tail(gc, closure, derived->definition);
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
            default:
                lyra_panic("internal error: unknown callable type %d", target->type);
        }

        if (result != TAIL_CALL) {
            RUN_RETURN(result);
        }
        closure = pending.closure;
        expr = pending.expr;
        callable = pending.callable;
        args = pending.args;
        pending.closure = NULL;
        pending.expr = NULL;
        pending.callable = NULL;
        pending.args = NULL;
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
    Value *s_expr = parse(gc, lyra);
    gc_root_restore(gc, roots);
    Value *value = eval_s_expr(gc, closure, s_expr);
    return value;
}
