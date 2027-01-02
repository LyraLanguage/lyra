// Static block scope for `define` (#121): see body.h for the rules.

#include "eval/body.h"
#include "eval/eval.h"
#include "eval/call.h"
#include "eval/closure.h"
#include "eval/match_check.h"
#include "eval/names.h"
#include "eval/rebuild.h"
#include "builtins/intrinsics.h"
#include "builtins/intrinsics_type.h"
#include "builtins/module.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "types/symbol.h"
#include "reader/parser.h"
#include "doc/doc.h"
#include <stdio.h>
#include <string.h>

static bool key_eq(UT_string *a, UT_string *b) {
    return a == b || (utstring_len(a) == utstring_len(b) &&
                      memcmp(utstring_body(a), utstring_body(b), utstring_len(a)) == 0);
}

static bool is_special_form(Value *value, Intrinsic intrinsic) {
    return value->type == TYPE_MACRO && value->data.as_macro->type == INTRINSIC_MACRO &&
           value->data.as_macro->data.as_intrinsic == intrinsic;
}

// One body's scope, for the names that shadow a macro: a body-level form
// whose head is a parameter or a name the body defines earlier is a call of
// that, never a macro call, so it mustn't be expanded. The expander (below)
// chains them through `outer`, one per enclosing `lambda`, `let` or `match` clause, since
// it walks code before any of its frames exist; scan_body, at run time, has
// the real frames in its closure instead.
typedef struct Scan {
    struct Scan *outer;  // the enclosing scope (the expander's), or NULL
    bool expand;      // expand body-level macro calls (the expander), or only read expanded code (scan_body)
    Value *params;    // the processed parameter list (or a flat list of the names bound), or nil
    Closure *frame;   // or a frame whose own bindings are the body's parameters (a `match` clause's), or NULL
    Value *bindings;  // or the bindings of the `let` whose body it is, as written, or nil
    const char *bound_as;  // what those are, for messages
    Value *locals;    // the names defined so far, latest first
    size_t count;
    Value *expanded;  // the macro names body-level calls were expanded through
    bool is_file;     // the outermost scope of a top-level form (file_scan)...
    Value *mentions;  // ...with the prelude's names its file has used, or NULL: not looked up, or not a file
    Value *noted;     // ...and the ones the file knows of already
    ExpansionDepth depth;  // how many expansions the code now being expanded in this scope came out of
    size_t forms;     // how many body-level forms scan_form, then walk_body_forms, has been through
    UT_string *deep;  // the BodyForms, for the ones that are expansions, or NULL
    size_t deep_read; // how many bytes of `deep` walk_body_forms has read
} Scan;

// A body-level form that came out of more expansions than the body around it:
// scan_form expands them all at the head before walk_body_forms expands the
// rest of each, which counts on from there.
typedef struct BodyForm {
    size_t index;  // its place among the body's forms, those in a `begin` counted one by one
    ExpansionDepth depth;
} BodyForm;

// A scope inside `outer` (or on its own, if NULL) that binds nothing yet,
// `bound_as` being what its parameters are called. Every Scan starts here, so
// a new field needs setting only where it isn't zero.
static Scan new_scan(Scan *outer, bool expand, const char *bound_as) {
    Scan scan = {.outer = outer, .expand = expand, .bound_as = bound_as,
                 .params = NIL, .bindings = NIL, .locals = NIL, .expanded = NIL};
    if (outer != NULL) scan.depth = outer->depth;
    return scan;
}

// The outermost scope of a top-level form. It binds nothing, but collects the
// prelude's names the form uses, which a macro call further down the file
// then can't define (#400). The user roots `mentions` and `expanded`, and
// calls keep_mentions when the form has been expanded.
static Scan file_scan(void) {
    Scan scan = new_scan(NULL, true, "");
    scan.is_file = true;
    return scan;
}

static void keep_mentions(GC *gc, Closure *closure, Scan *file) {
    if (file->mentions != file->noted) module_set_mentions(gc, closure, file->mentions);
}

// The binding of `key` among `params` (a processed parameter list,
// destructuring included), as the parameter value, or NULL.
static Value *find_param(Value *params, UT_string *key) {
    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        Value *param = list_head(p);
        if (param->type == TYPE_CONS) {
            Value *found = find_param(param, key);
            if (found != NULL) return found;
        } else if (!is_throwaway_param(param) && key_eq(param->data.as_symbol, key)) {
            return param;
        }
    }
    return NULL;
}

// The name in `locals` (a list of name symbols) with key `key`, or NULL.
static Value *find_local(Value *locals, UT_string *key) {
    for (; !is_nil(locals); locals = list_tail(locals)) {
        if (key_eq(list_head(locals)->data.as_symbol, key)) return list_head(locals);
    }
    return NULL;
}

// Whether `key` is one of the body's parameters.
static bool is_bound_param(const Scan *scan, UT_string *key) {
    for (Value *b = scan->bindings; !is_nil(b); b = list_tail(b)) {
        // As written, a rest name is the list `(%spread name)`, which
        // find_param reads as a nested pattern: it finds `name` all the same
        Value *name = list_head(list_head(b));
        if (name->type == TYPE_CONS ? find_param(name, key) != NULL
                                    : !is_throwaway_param(name) && key_eq(name->data.as_symbol, key)) {
            return true;
        }
    }
    return find_param(scan->params, key) != NULL ||
           (scan->frame != NULL && get_own_var(scan->frame, key) != NULL);
}

// Whether `key` is bound in `scan` or a scope around it, so a call headed
// by it is no macro call or special form.
static bool shadowed(const Scan *scan, UT_string *key) {
    for (; scan != NULL; scan = scan->outer) {
        if (is_bound_param(scan, key) || find_local(scan->locals, key) != NULL) return true;
    }
    return false;
}

// Collect `symbol`, a plain name used in the file that `scope` is in, if it
// means one of the prelude's.
static void collect_mention(GC *gc, Closure *closure, Scan *scope, Value *symbol) {
    while (scope != NULL && !scope->is_file) scope = scope->outer;
    if (scope == NULL) return;
    UT_string *key = symbol->data.as_symbol;
    if (scope->mentions == NULL) {
        size_t roots = gc_root_depth(gc);
        GC_ROOT(gc, symbol);
        scope->mentions = scope->noted = module_mentions(gc, closure);
        gc_root_restore(gc, roots);
        if (scope->mentions == NULL) {  // the REPL, a context or the prelude
            scope->is_file = false;
            return;
        }
    }
    if (find_local(scope->mentions, key) != NULL) return;
    Closure *binding = find_binding_closure(closure, key);
    if (binding == NULL || binding->parent != NULL) return;
    scope->mentions = gc_alloc_cons_value(gc, symbol, scope->mentions);
}

// What a name used in `scope` turns out to mean, if it is a macro's template
// that wrote it (eval/names.h) and nothing around it binds it.
typedef struct TemplateName {
    Closure *home;     // the module it is looked up in, or NULL: it is any other name
    UT_string key;     // its key there
    Closure *binding;  // the frame that binds it, or NULL
} TemplateName;

static TemplateName template_name(Closure *closure, const Scan *scope, Value *symbol) {
    TemplateName name = {NULL, *symbol->data.as_symbol, NULL};
    if (name_tag(&name.key) != NAME_MARKED || shadowed(scope, symbol->data.as_symbol)) return name;
    Closure *home = closure;
    name.key = name_locate(&home, symbol->data.as_symbol);
    // Not untagged: a definition of the same use of the macro
    if (utstring_len(&name.key) == utstring_len(symbol->data.as_symbol)) return name;
    name.home = home;
    name.binding = find_binding_closure(home, &name.key);
    return name;
}

// The code being expanded in `scope` uses the variable or macro `symbol`:
// collect it if it is one of the prelude's, not a local or the file's own.
static void note_use(GC *gc, Closure *closure, Scan *scope, Value *symbol, const TemplateName *name) {
    if (name->home == NULL) {
        if (name_tag(symbol->data.as_symbol) == NAME_PLAIN && !shadowed(scope, symbol->data.as_symbol)) {
            collect_mention(gc, closure, scope, symbol);
        }
    } else if (name->home == closure && name_tag(&name->key) == NAME_PLAIN) {
        // In a template of this file. Another module's is the module's affair
        Value *plain = name_datum(gc, symbol);
        collect_mention(gc, closure, scope, plain);
    }
}

static void note_mention(GC *gc, Closure *closure, Scan *scope, Value *symbol) {
    TemplateName name = template_name(closure, scope, symbol);
    note_use(gc, closure, scope, symbol, &name);
}

// What `form` is (resolve_form). With `expand`, `scan` isn't NULL, and its
// depth is left at that of the last expansion: the caller restores it.
static FormKind resolve(GC *gc, Closure *closure, Value *form, bool expand, Scan *scan, Value **resolved) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    FormKind kind = FORM_EXPRESSION;
    for (;;) {
        if (form->type != TYPE_CONS || is_nil(form) || list_head(form)->type != TYPE_SYMBOL) break;
        Value *head = list_head(form);
        if (shadowed(scan, head->data.as_symbol)) break;
        bool is_local = false;
        Value *value = get_var_binding(closure, head->data.as_symbol, &is_local);
        if (value == NULL || value == UNINITIALIZED) break;
        if (is_special_form(value, &intrinsic_define)) {
            kind = FORM_DEFINE;
            break;
        }
        if (is_special_form(value, &intrinsic_define_macro)) {
            kind = FORM_DEFINE_MACRO;
            break;
        }
        if (is_special_form(value, &intrinsic_begin)) {
            kind = FORM_BEGIN;
            break;
        }
        if (is_special_form(value, &intrinsic_type)) {
            kind = FORM_TYPE;
            break;
        }
        if (!expand || value->type != TYPE_MACRO || value->data.as_macro->type != DERIVED_MACRO || is_local ||
            !is_macro_own_name(value->data.as_macro, head)) {
            break;
        }
        // Any other head is noted when the form is walked, once all of the
        // body's definitions are known
        note_mention(gc, closure, scan, head);
        scan->expanded = gc_alloc_cons_value(gc, head, scan->expanded);
        // A panic in the transformer is reported at the call
        SrcLoc saved = srcpos_current;
        if (form->pos != 0) srcpos_current = srcpos_of(form);
        form = expand_one_level(gc, closure, value->data.as_macro, form, &scan->depth);
        srcpos_current = saved;
    }
    gc_root_restore(gc, roots);
    *resolved = form;
    return kind;
}

FormKind resolve_form(GC *gc, Closure *closure, Value *form, bool expand, ExpansionDepth *depth, Value **resolved) {
    Scan file = file_scan();
    file.depth = *depth;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, file.expanded);
    GC_ROOT(gc, file.mentions);
    FormKind kind = resolve(gc, closure, form, expand, &file, resolved);
    GC_ROOT(gc, *resolved);
    *depth = file.depth;
    keep_mentions(gc, closure, &file);
    gc_root_restore(gc, roots);
    return kind;
}

// ---- Finding a body's definitions -------------------------------------------

// Report a panic about `name` at the name itself, if it has a position.
static void note_name_position(Value *name) {
    if (name->pos != 0) srcpos_current = srcpos_of(name);
}

// A `define-macro` written anywhere but a top level (#167, Q2): a macro is
// expanded before the code around it runs, so one defined while a function
// runs would need expanding at run time. Reported at the form.
LYRA_NORETURN static void panic_define_macro_not_top_level(Value *form) {
    if (form->pos != 0) srcpos_current = srcpos_of(form);
    lyra_panic("define-macro is " DEFINE_MACRO_PLACE);
}

// Remember the depth of the body-level form scan_form has just expanded at
// the head, unless it is the body's own, for walk_body_forms.
static void note_body_form(GC *gc, Scan *scan) {
    size_t index = scan->forms++;
    if (scan->depth.levels == scan->outer->depth.levels) return;
    BodyForm entry = {index, scan->depth};
    if (scan->deep == NULL) scan->deep = gc_alloc_string(gc);
    utstring_bincpy(scan->deep, &entry, sizeof entry);
}

// Set the depth of `scope` to that of the next body-level form, in the order
// scan_form went through them.
static void next_body_form(Scan *scope) {
    size_t index = scope->forms++;
    if (scope->deep == NULL || scope->deep_read == utstring_len(scope->deep)) return;
    BodyForm entry;
    memcpy(&entry, utstring_body(scope->deep) + scope->deep_read, sizeof entry);
    if (entry.index != index) return;
    scope->depth = entry.depth;
    scope->deep_read += sizeof entry;
}

static Value *scan_form(GC *gc, Closure *closure, Scan *scan, Value *form);

// `list` with its forms, from its cell `from` on, scanned as body-level ones
// (scan_form).
static Value *scan_forms(GC *gc, Closure *closure, Scan *scan, Value *list, Value *from) {
    Rebuild rb = rebuild_start(list);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (; from->type == TYPE_CONS && !is_nil(from); from = list_tail(from)) {
        rebuild_set(gc, &rb, from, scan_form(gc, closure, scan, list_head(from)));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// Note the definition the body-level form `form` is, or those in it if it is
// a `begin`, in `scan`. Returns the form with its body-level macro calls
// expanded at the head, if `scan` expands.
static Value *scan_form(GC *gc, Closure *closure, Scan *scan, Value *form) {
    stack_guard_check();  // recursion follows `begin` nesting
    Value *resolved = NULL;
    ExpansionDepth depth = scan->depth;
    FormKind kind = resolve(gc, closure, form, scan->expand, scan, &resolved);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, resolved);
    if (kind == FORM_BEGIN) {
        resolved = scan_forms(gc, closure, scan, resolved, list_tail(resolved));
    } else if (scan->expand) {
        note_body_form(gc, scan);
    }
    scan->depth = depth;
    if (kind == FORM_BEGIN || kind == FORM_EXPRESSION) {
        gc_root_restore(gc, roots);
        return resolved;
    }
    if (kind == FORM_DEFINE_MACRO) panic_define_macro_not_top_level(resolved);
    if (kind == FORM_TYPE) panic_type_not_top_level(resolved);

    // A malformed definition panics here, with its own message, at
    // definition time rather than when the body runs
    Value *name = kind == FORM_DEFINE ? check_define_args(gc, list_tail(resolved))
                                      : check_define_macro_args(gc, list_tail(resolved));
    UT_string *key = name->data.as_symbol;
    if (is_bound_param(scan, key)) {
        note_name_position(name);
        lyra_panic_with_hint("give the definition another name", "`%s` is defined in a body where it is already %s",
                             utstring_body(key), scan->bound_as);
    }
    if (find_local(scan->expanded, key) != NULL) {
        // The local would cover the whole body, but an earlier call of the
        // name was already expanded as the macro
        note_name_position(name);
        lyra_panic_with_hint("give the definition another name",
                             "`%s` is defined in a body that calls it earlier as a macro", utstring_body(key));
    }
    Value *first = find_local(scan->locals, key);
    if (first != NULL) {
        char where[300];
        srcpos_format_first(where, sizeof where, first);
        note_name_position(name);
        lyra_panic("`%s` is defined twice in one body%s: a body can define a name only once", utstring_body(key),
                   where);
    }
    scan->locals = gc_alloc_cons_value(gc, name, scan->locals);
    scan->count++;
    gc_root_restore(gc, roots);
    return resolved;
}

// What a `let`'s names are to its body, for messages (Scan.bound_as).
#define LET_BOUND_AS "a variable of the `let`"

static Value *scan(GC *gc, Closure *closure, Scan scan, Value *body, size_t *count) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, body);
    GC_ROOT(gc, scan.params);
    GC_ROOT(gc, scan.bindings);
    GC_ROOT(gc, scan.locals);
    GC_ROOT(gc, scan.expanded);
    SrcLoc saved = srcpos_current;
    scan_forms(gc, closure, &scan, body, body);  // expanded already, so returned as it is
    srcpos_current = saved;
    Value *locals = scan.count == 0 ? NIL : list_reverse(gc, scan.locals);
    gc_root_restore(gc, roots);
    *count = scan.count;
    return locals;
}

Value *scan_body(GC *gc, Closure *closure, Value *params, Value *body, size_t *count) {
    Scan state = new_scan(NULL, false, "a parameter");
    state.params = params;
    return scan(gc, closure, state, body, count);
}

Value *scan_let_body(GC *gc, Closure *closure, Value *bindings, Value *body, size_t *count) {
    Scan state = new_scan(NULL, false, LET_BOUND_AS);
    state.bindings = bindings;
    return scan(gc, closure, state, body, count);
}

Value *scan_clause_body(GC *gc, Closure *frame, Value *body, size_t *count) {
    Scan state = new_scan(NULL, false, "a variable of the clause's pattern");
    state.frame = frame;
    return scan(gc, frame, state, body, count);
}

// ---- Expanding a top-level form before it runs (#167) ------------------------
//
// Every macro call in a top-level form is expanded before any of the form
// runs, as a compiler does: the walker below visits every expression,
// knowing each special form's syntax, and returns the code with each call
// replaced by its expansion, sharing whatever has no macro call in it. It
// tracks lexical scope as it goes (a chain of Scans): a name bound by an
// enclosing `lambda`'s parameters, a `let`, a `match` pattern or a body's
// `define` (letrec*, #121) shadows a macro of that name. Nothing shadows a
// special form: the walker refuses every binding of one's name (#399), before
// it reads any code in that binding's scope. `quote` and `quasiquote` are
// recognized by name, without a lookup, as `run` does.

static Value *walk(GC *gc, Closure *closure, Scan *scope, Value *form);

// The name `symbol`, used as an expression in `scope`: what to put in its place.
// One that a template wrote and nothing around it binds is pinned to its
// module, so that no lookup has to find that out when the code runs.
static Value *walk_name(GC *gc, Closure *closure, Scan *scope, Value *symbol) {
    TemplateName name = template_name(closure, scope, symbol);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, symbol);
    note_use(gc, closure, scope, symbol, &name);
    if (name.home != NULL) {
        if (name.binding == NULL) {
            note_name_position(symbol);
            const char *text = utstring_body(symbol->data.as_symbol);
            const char *note = module_type_note(gc, closure, symbol);
            if (note[0] != '\0') lyra_panic("undefined variable: `%s`%s", text, note);
            lyra_panic_with_hint(name_hint(gc, symbol->data.as_symbol, "for the one where the macro is used"),
                                 "undefined variable: `%s`: a name in a macro's template means what it means in the "
                                 "template's file", text);
        }
        symbol = name_pin(gc, &name.key, name.home, name.binding, symbol);
    }
    gc_root_restore(gc, roots);
    return symbol;
}

// `list` with each element from its cell `from` on walked as an expression.
static Value *walk_from(GC *gc, Closure *closure, Scan *scope, Value *list, Value *from) {
    Rebuild rb = rebuild_start(list);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (; from->type == TYPE_CONS && !is_nil(from); from = list_tail(from)) {
        rebuild_set(gc, &rb, from, walk(gc, closure, scope, list_head(from)));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// True iff `v` is a non-empty list headed by the interned symbol `name`
// with exactly `argc` arguments.
static bool form_is(Value *v, const char *name, int argc) {
    return v->type == TYPE_CONS && !is_nil(v) && symbol_is(list_head(v), name) && list_length(v) == argc + 1;
}

// A quasiquote template at `depth`, as the evaluator reads it (eval.c,
// #183): only an `unquote` or `unquote-splicing` at depth 0 holds an
// expression. A malformed one is left for the evaluator to report.
static Value *walk_template(GC *gc, Closure *closure, Scan *scope, Value *tmpl, int depth) {
    stack_guard_check();
    if (tmpl->type != TYPE_CONS || is_nil(tmpl)) return tmpl;
    Value *head = list_head(tmpl);
    Rebuild rb = rebuild_start(tmpl);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    if (symbol_is(head, "quasiquote") || symbol_is(head, "unquote") || symbol_is(head, "unquote-splicing")) {
        if (list_length(tmpl) == 2) {
            Value *cell = list_tail(tmpl);
            Value *arg = list_head(cell);
            if (symbol_is(head, "quasiquote")) {
                arg = walk_template(gc, closure, scope, arg, depth + 1);
            } else if (depth == 0) {
                arg = walk(gc, closure, scope, arg);
            } else {
                arg = walk_template(gc, closure, scope, arg, depth - 1);
            }
            rebuild_set(gc, &rb, cell, arg);
        }
    } else {
        for (Value *c = tmpl; c->type == TYPE_CONS && !is_nil(c); c = list_tail(c)) {
            rebuild_set(gc, &rb, c, walk_template(gc, closure, scope, list_head(c), depth));
        }
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// Push the name `name` binds onto `*names`, if it is a symbol. A rest
// parameter or pattern `*x` reads as the spread form `(%spread x)` (#295)
// and binds `x`; a symbol spelled `@"*x"` is an ordinary name. Panics if it is
// a special form's name.
static void add_binder(GC *gc, Value *name, Value **names) {
    if (reader_is_spread(name)) {
        if (list_length(name) != 2) return;  // malformed: reported when it is evaluated
        name = list_index(name, 1);
    }
    if (name->type != TYPE_SYMBOL) return;
    reject_special_form_binding(name);
    *names = gc_alloc_cons_value(gc, name, *names);
}

// Push onto `*names` (rooted by the caller) the names the parameter list
// `params` binds, destructuring included. Lenient: a malformed list is the
// `lambda`'s to report when it is evaluated.
static void add_param_names(GC *gc, Value *params, Value **names) {
    stack_guard_check();
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, params);
    for (; params->type == TYPE_CONS && !is_nil(params); params = list_tail(params)) {
        Value *param = list_head(params);
        if (param->type == TYPE_CONS && !is_nil(param) && !reader_is_spread(param)) {
            add_param_names(gc, param, names);  // destructuring
        } else {
            add_binder(gc, param, names);
        }
    }
    gc_root_restore(gc, roots);
}

// Push onto `*names` the names the `match` pattern `pattern` binds, as
// intrinsics_forms.c's walk_pattern_names reads it: value patterns (`,expr`) and
// quoted literals bind nothing.
static void add_pattern_names(GC *gc, Value *pattern, Value **names) {
    stack_guard_check();
    if (pattern->type == TYPE_SYMBOL || reader_is_spread(pattern)) {
        add_binder(gc, pattern, names);
        return;
    }
    if (pattern->type != TYPE_CONS || is_nil(pattern)) return;
    Value *head = list_head(pattern);
    if (symbol_is(head, "unquote") || symbol_is(head, "unquote-splicing")) return;
    if (form_is(pattern, "quote", 1)) return;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, pattern);
    for (; pattern->type == TYPE_CONS && !is_nil(pattern); pattern = list_tail(pattern)) {
        Value *element = list_head(pattern);
        if (element->type == TYPE_CONS && !is_nil(element) && symbol_is(list_head(element), "quote")) continue;
        add_pattern_names(gc, element, names);
    }
    gc_root_restore(gc, roots);
}

Value *constructor_named(GC *gc, Closure *closure, Value *name) {
    UT_string *key = name->data.as_symbol;
    bool is_local = false;
    Value *value = get_var_binding(closure, key, &is_local);
    if (value == NULL || is_local) return NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, name);
    if (value == UNINITIALIZED) {
        Closure *home = closure;
        UT_string view = name_locate(&home, key);
        value = module_declared_constructor(gc, find_binding_closure(home, &view), &view);
    }
    gc_root_restore(gc, roots);
    Variant *variant = value != NULL ? constructor_variant(value) : NULL;
    if (variant == NULL) return NULL;
    // By spelling: a template's import has the template's own name for it
    UT_string own = name_spelling(variant->name->data.as_symbol), used = name_spelling(key);
    return utstring_len(&own) == utstring_len(&used) && memcmp(own.d, used.d, own.i) == 0 ? value : NULL;
}

// The constructor that `name`, a symbol in a pattern, names in `scope`, or NULL.
LYRA_NOINLINE static Value *constructor_in_scope(GC *gc, Closure *closure, Scan *scope, Value *name) {
    UT_string *key = name->data.as_symbol;
    if (is_throwaway_param(name) || shadowed(scope, key)) return NULL;
    Value *constructor = constructor_named(gc, closure, name);
    if (constructor != NULL) return constructor;
    while (scope != NULL && !scope->is_file) scope = scope->outer;
    if (scope == NULL) return NULL;
    module_note_pattern_name(gc, closure, name);
    if (name_tag(key) != NAME_PLAIN) {
        // A template's name may become a constructor of its use of the macro, or
        // of the file the template is in, if that is this one
        Closure *home = closure;
        UT_string view = name_locate(&home, key);
        if (home == closure && name_tag(&view) == NAME_PLAIN) {
            Value *datum = name_datum(gc, name);
            size_t roots = gc_root_depth(gc);
            GC_ROOT(gc, datum);
            module_note_pattern_name(gc, closure, datum);
            gc_root_restore(gc, roots);
        }
    }
    return NULL;
}

// Panic if `name`, which a pattern would bind, is a constructor.
LYRA_NOINLINE static void reject_constructor_binding(GC *gc, Closure *closure, Scan *scope, Value *name) {
    Value *constructor = constructor_in_scope(gc, closure, scope, name);
    if (constructor == NULL) return;
    note_name_position(name);
    UT_string *text = repr_short(gc, name_datum(gc, name));
    GC_ROOT(gc, text);  // the panic drops it
    UT_string *hint = gc_alloc_string(gc);
    utstring_printf(hint, "write `(%s", utstring_body(text));
    for (size_t i = constructor_variant(constructor)->field_count; i > 0; i--) utstring_printf(hint, " _");
    utstring_printf(hint, ")` to match its values");
    lyra_panic_with_hint(utstring_body(hint), "`%s` is a constructor, so a pattern can't bind it as a variable",
                         utstring_body(text));
}

// Panic unless `pattern`, whose head is a constructor's name or the constructor
// itself, has a pattern for each of its fields.
LYRA_NOINLINE static void check_constructor_pattern(GC *gc, Value *pattern, const Variant *variant) {
    if (pattern->pos != 0) srcpos_current = srcpos_of(pattern);
    const char *name = utstring_body(variant->name->data.as_symbol);
    for (Value *p = list_tail(pattern); !is_nil(p); p = list_tail(p)) {
        if (reader_is_spread(list_head(p))) {
            lyra_panic("the pattern for the constructor `%s` can't have a rest pattern: it needs one pattern for each "
                       "field", name);
        }
    }
    size_t given = (size_t)list_length(pattern) - 1;
    if (given == variant->field_count) return;
    // The panic drops this root
    Value *usage = gc_alloc_cons_value(gc, name_datum(gc, variant->name), variant->field_names);
    GC_ROOT(gc, usage);
    char hint[REPR_SHORT_MAX + 32];
    if (variant->field_count == 0) {
        snprintf(hint, sizeof hint, "write `%s`", repr_of(gc, usage));
        lyra_panic_with_hint(hint, "the constructor `%s` has no fields, so its pattern expects none, but got %zu", name, given);
    }
    snprintf(hint, sizeof hint, "for example, `%s`", repr_of(gc, usage));
    lyra_panic_with_hint(hint, "the pattern for the constructor `%s` expects exactly %zu pattern%s, one for each field, but got %zu",
                         name, variant->field_count, variant->field_count == 1 ? "" : "s", given);
}

// `pattern` with the constructors its constructor patterns name in place of
// their names, so that `match` needs no lookup and they mean the same wherever
// the code runs, and with its value patterns (`,expr`), which `match` evaluates
// in its enclosing scope, walked. Sets `*named` to the name of one, if it names any: a
// template's rather than the caller's, since a template can name both.
static Value *walk_pattern(GC *gc, Closure *closure, Scan *scope, Value *pattern, Value **named) {
    stack_guard_check();
    if (pattern->type == TYPE_SYMBOL) reject_constructor_binding(gc, closure, scope, pattern);
    if (pattern->type != TYPE_CONS || is_nil(pattern)) return pattern;
    Value *head = list_head(pattern);
    if (symbol_is(head, "unquote")) {
        return list_length(pattern) == 2 ? walk_from(gc, closure, scope, pattern, list_tail(pattern)) : pattern;
    }
    if (reader_is_spread(pattern)) {
        Value *name = list_index(pattern, 1);
        if (list_length(pattern) == 2 && name->type == TYPE_SYMBOL) reject_constructor_binding(gc, closure, scope, name);
        return pattern;
    }
    if (form_is(pattern, "quote", 1)) return name_datum_all(gc, pattern);
    if (symbol_is(head, "unquote-splicing")) return pattern;
    Value *constructor = head->type == TYPE_SYMBOL            ? constructor_in_scope(gc, closure, scope, head)
                         : constructor_variant(head) != NULL ? head  // walked before
                                                             : NULL;
    if (constructor != NULL) {
        check_constructor_pattern(gc, pattern, constructor_variant(constructor));
        if (*named == NULL || name_tag((*named)->data.as_symbol) == NAME_PLAIN) {
            *named = head->type == TYPE_SYMBOL ? head : constructor_variant(constructor)->name;
        }
    }
    Rebuild rb = rebuild_start(pattern);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    if (constructor != NULL) rebuild_set(gc, &rb, pattern, constructor);
    for (Value *c = constructor != NULL ? list_tail(pattern) : pattern; c->type == TYPE_CONS && !is_nil(c); c = list_tail(c)) {
        Value *element = list_head(c);
        bool quoted = element->type == TYPE_CONS && !is_nil(element) && symbol_is(list_head(element), "quote");
        rebuild_set(gc, &rb, c, quoted ? name_datum_all(gc, element) : walk_pattern(gc, closure, scope, element, named));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// `list` with the forms of a body, from its cell `from` on, walked: a
// definition's value, the forms of a `begin`, and every other form as an
// expression. `scope` holds all of the body's definitions.
static Value *walk_body_forms(GC *gc, Closure *closure, Scan *scope, Value *list, Value *from) {
    stack_guard_check();  // recursion follows `begin` nesting
    Rebuild rb = rebuild_start(list);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (; from->type == TYPE_CONS && !is_nil(from); from = list_tail(from)) {
        Value *form = list_head(from);  // scan_form has expanded its head
        FormKind kind = resolve(gc, closure, form, false, scope, &form);
        ExpansionDepth depth = scope->depth;
        if (kind != FORM_BEGIN) next_body_form(scope);
        if (kind == FORM_DEFINE) {
            if (list_length(form) == 3) form = walk_from(gc, closure, scope, form, list_tail(list_tail(form)));
        } else if (kind == FORM_BEGIN) {
            form = walk_body_forms(gc, closure, scope, form, list_tail(form));
        } else {
            form = walk(gc, closure, scope, form);
        }
        scope->depth = depth;
        rebuild_set(gc, &rb, from, form);
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// Walk the body `body` of a `lambda`, `let` or `match` clause inside `outer`,
// with `names` (a flat list) bound by its parameters, bindings or pattern. First its
// body-level forms are expanded at the head and its definitions collected
// and checked, in order (scan_form, as scan_body does); then each form is
// walked with all of them in scope.
static Value *walk_body(GC *gc, Closure *closure, Scan *outer, Value *names, const char *bound_as, Value *body) {
    Scan scope = new_scan(outer, true, bound_as);
    scope.params = names;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, scope.params);
    GC_ROOT(gc, scope.locals);
    GC_ROOT(gc, scope.expanded);
    GC_ROOT(gc, scope.deep);
    body = scan_forms(gc, closure, &scope, body, body);
    scope.forms = 0;
    body = walk_body_forms(gc, closure, &scope, body, body);
    gc_root_restore(gc, roots);
    return body;
}

// The special forms, with how the walker reads each. Their names are reserved:
// nothing can bind one (reject_special_form_binding).
#define SPECIAL_FORM(name, intrinsic, kind) {name, sizeof name - 1, &intrinsic, kind}

static const struct {
    const char *name;
    size_t len;
    Intrinsic intrinsic;
    SyntaxKind kind;
} known_syntax[] = {
    SPECIAL_FORM("lambda", intrinsic_lambda, SYNTAX_LAMBDA),
    SPECIAL_FORM("let", intrinsic_let, SYNTAX_LET),
    SPECIAL_FORM("match", intrinsic_match, SYNTAX_MATCH),
    SPECIAL_FORM("dict", intrinsic_dict, SYNTAX_DICT),
    SPECIAL_FORM("define", intrinsic_define, SYNTAX_DEFINE),
    SPECIAL_FORM("define-macro", intrinsic_define_macro, SYNTAX_DEFINE_MACRO),
    SPECIAL_FORM("type", intrinsic_type, SYNTAX_TYPE),
    SPECIAL_FORM("if", intrinsic_if, SYNTAX_EXPRESSIONS),
    SPECIAL_FORM("and", intrinsic_and, SYNTAX_EXPRESSIONS),
    SPECIAL_FORM("or", intrinsic_or, SYNTAX_EXPRESSIONS),
    SPECIAL_FORM("begin", intrinsic_begin, SYNTAX_EXPRESSIONS),
    SPECIAL_FORM("doc", intrinsic_doc, SYNTAX_INERT),
    SPECIAL_FORM("import", intrinsic_import, SYNTAX_INERT),
    SPECIAL_FORM("export", intrinsic_export, SYNTAX_INERT),
    // expand_head recognizes these two itself...
    SPECIAL_FORM("quote", intrinsic_quote, SYNTAX_INERT),
    SPECIAL_FORM("quasiquote", intrinsic_quasiquote, SYNTAX_INERT),
    // ...and these belong in a template (walk_template) or, `unquote`, in a
    // `match` pattern (walk_pattern): a call of one anywhere else panics
    SPECIAL_FORM("unquote", intrinsic_unquote, SYNTAX_INERT),
    SPECIAL_FORM("unquote-splicing", intrinsic_unquote_splicing, SYNTAX_INERT),
};

static bool syntax_kind(Intrinsic intrinsic, SyntaxKind *kind) {
    for (size_t i = 0; i < sizeof known_syntax / sizeof known_syntax[0]; i++) {
        if (known_syntax[i].intrinsic == intrinsic) {
            *kind = known_syntax[i].kind;
            return true;
        }
    }
    return false;
}

bool expand_knows_special_form(Value *value) {
    SyntaxKind kind;
    if (value->type != TYPE_MACRO || value->data.as_macro->type != INTRINSIC_MACRO) return false;
    return syntax_kind(value->data.as_macro->data.as_intrinsic, &kind);
}

bool special_form_syntax(Value *symbol, SyntaxKind *kind) {
    // Compared by key, length included, so an uninterned symbol that prints
    // as `if` is an ordinary name
    UT_string *key = symbol->data.as_symbol;
    if (utstring_len(key) < 2) return false;  // none is that short: this runs for every name bound
    char first = utstring_body(key)[0];
    for (size_t i = 0; i < sizeof known_syntax / sizeof known_syntax[0]; i++) {
        if (known_syntax[i].name[0] == first && known_syntax[i].len == utstring_len(key) &&
            memcmp(known_syntax[i].name, utstring_body(key), known_syntax[i].len) == 0) {
            *kind = known_syntax[i].kind;
            return true;
        }
    }
    return false;
}

bool is_special_form_name(Value *symbol) {
    SyntaxKind kind;
    return special_form_syntax(symbol, &kind);
}

void reject_special_form_binding(Value *name) {
    if (name->type != TYPE_SYMBOL || !is_special_form_name(name)) return;
    note_name_position(name);
    lyra_panic("`%s` is a special form and can't be bound", utstring_body(name->data.as_symbol));
}

// `(lambda params body...)`, the arguments from the cell `args` on.
static Value *walk_lambda(GC *gc, Closure *closure, Scan *scope, Value *form, Value *args) {
    Value *params = list_head(args);
    Value *names = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, names);
    // `(lambda *xs ...)` panics when it is evaluated; bind nothing
    if (!reader_is_spread(params)) add_param_names(gc, params, &names);
    Value *body = walk_body(gc, closure, scope, names, "a parameter", list_tail(args));
    gc_root_restore(gc, roots);
    return with_tail(gc, form, args, body);
}

// Push onto `*names` the names a `let` binding's name or pattern binds.
static void add_let_names(GC *gc, Value *binding, Value **names) {
    Value *name = list_head(binding);
    if (name->type == TYPE_CONS) {
        add_param_names(gc, name, names);  // destructuring
    } else {
        add_binder(gc, name, names);
    }
}

// The expanded `let` `form` with a `let` of its own for each binding, so that
// each value is evaluated in the scope of the names before it and no others:
//
//   (let ((a 1) (b a)) body...) => (let ((a 1)) (let ((b a)) body...))
//
// (One frame for all of them would be cheaper, but a closure one value makes
// would then see the names bound after it.) The inner `let`s have no
// position, so what they report themselves is reported at the outer one.
static Value *nest_let(GC *gc, Value *form) {
    Value *cell = list_tail(form);
    Value *bindings = list_head(cell);
    if (is_nil(list_tail(bindings))) return form;
    Value *body = list_tail(cell);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, body);
    Value *rest = list_reverse(gc, bindings);  // the last binding is innermost
    GC_ROOT(gc, rest);
    Value *one = NIL;  // the list of one binding
    GC_ROOT(gc, one);
    for (;; rest = list_tail(rest)) {
        one = gc_alloc_cons_value(gc, list_head(rest), NIL);
        if (is_nil(list_tail(rest))) {
            form = with_item(gc, form, cell, one);
            form = with_tail(gc, form, list_tail(form), body);
            break;
        }
        body = gc_alloc_cons_value(gc, one, body);
        body = gc_alloc_cons_value(gc, list_head(form), body);
        body = gc_alloc_cons_value(gc, body, NIL);
    }
    gc_root_restore(gc, roots);
    return form;
}

// `(let ((name value) ...) body...)`, each value seeing the names before it
// (Scheme's `let*`, #383 item 25). Everything that can be wrong with the form
// itself is an error here, when it is expanded, even in a function that never
// runs; intrinsic_let relies on that and checks nothing.
LYRA_NOINLINE static Value *walk_let(GC *gc, Closure *closure, Scan *scope, Value *form) {
    check_let_args(gc, list_tail(form));
    Value *cell = list_tail(form);  // whose head is the list of bindings
    Value *names = NIL;
    Rebuild rb = rebuild_start(list_head(cell));
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, names);
    rebuild_root(gc, &rb);
    for (Value *b = rb.list; !is_nil(b); b = list_tail(b)) {
        add_let_names(gc, list_head(b), &names);
    }
    for (Value *n = names; !is_nil(n); n = list_tail(n)) {
        // Latest first, so this is reported at the second of the two
        Value *name = list_head(n);
        if (!is_throwaway_param(name) && find_local(list_tail(n), name->data.as_symbol) != NULL) {
            note_name_position(name);
            lyra_panic("let binds `%s` more than once", utstring_body(name->data.as_symbol));
        }
    }
    Scan before = new_scan(scope, true, LET_BOUND_AS);  // the names bound so far
    GC_ROOT(gc, before.params);
    for (Value *b = rb.list; !is_nil(b); b = list_tail(b)) {
        Value *binding = list_head(b);
        Value *value = walk(gc, closure, &before, list_index(binding, 1));
        rebuild_set(gc, &rb, b, with_item(gc, binding, list_tail(binding), value));
        add_let_names(gc, binding, &before.params);
    }
    form = with_item(gc, form, cell, rebuild_done(&rb));
    cell = list_tail(form);
    Value *body = walk_body(gc, closure, scope, names, LET_BOUND_AS, list_tail(cell));
    form = with_tail(gc, form, cell, body);
    gc_root_restore(gc, roots);
    return nest_let(gc, form);
}

// One `(pattern body...)` clause of a `match`. Sets `*named` to the name of a
// constructor in its pattern, if there is one.
LYRA_NOINLINE static Value *walk_clause(GC *gc, Closure *closure, Scan *scope, Value *clause, Value **named) {
    if (clause->type != TYPE_CONS || is_nil(clause)) return clause;
    Value *names = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, clause);
    GC_ROOT(gc, names);
    SrcLoc saved = srcpos_current;
    // First, since a constructor's name is none the pattern binds
    clause = with_item(gc, clause, clause, walk_pattern(gc, closure, scope, list_head(clause), named));
    srcpos_current = saved;
    add_pattern_names(gc, list_head(clause), &names);
    Value *body = walk_body(gc, closure, scope, names, "a variable of the clause's pattern", list_tail(clause));
    gc_root_restore(gc, roots);
    return with_tail(gc, clause, clause, body);
}

typedef struct NameContext {
    Closure *closure;
    Scan *scope;
    Value *named;  // the name of a constructor in one of the patterns, as written
    char problem[REPR_SHORT_MAX + 64];
    char fix[REPR_SHORT_MAX + 64];
} NameContext;

// check_match_covers's question whether a pattern in the `match` could name
// `constructor`.
static const char *constructor_name_problem(GC *gc, Value *constructor, void *ctx, const char **fix) {
    NameContext *context = ctx;
    Value *own = constructor_variant(constructor)->name;
    size_t roots = gc_root_depth(gc);
    // As the author of the other patterns would write it: if that is a template,
    // the name means what it means there
    Value *name = name_like(gc, own, context->named);
    GC_ROOT(gc, name);
    if (constructor_in_scope(gc, context->closure, context->scope, name) == constructor) {
        gc_root_restore(gc, roots);
        return NULL;
    }
    *fix = NULL;
    const char *text = repr_of(gc, name_datum(gc, own));
    gc_root_restore(gc, roots);  // nothing below allocates
    if (name_tag(own->data.as_symbol) != NAME_PLAIN) {
        snprintf(context->problem, sizeof context->problem, "`%s` is private to a macro's template", text);
        return context->problem;
    }
    UT_string *key = name->data.as_symbol;
    Closure *binding = find_binding_closure(context->closure, key);
    // An import can take the name of a built-in, but not of anything else
    if (shadowed(context->scope, key) || (binding != NULL && binding->parent != NULL)) {
        snprintf(context->problem, sizeof context->problem, "`%s` means something else here", text);
        snprintf(context->fix, sizeof context->fix, "rename that");
    } else {
        snprintf(context->problem, sizeof context->problem, "`%s` isn't in scope here", text);
        snprintf(context->fix, sizeof context->fix, "import `%s`", text);
    }
    *fix = context->fix;
    return context->problem;
}

LYRA_NOINLINE static Value *walk_match(GC *gc, Closure *closure, Scan *scope, Value *form, Value *args) {
    Value *named = NULL;  // in `form`
    Rebuild rb = rebuild_start(form);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    rebuild_set(gc, &rb, args, walk(gc, closure, scope, list_head(args)));
    for (Value *c = list_tail(args); c->type == TYPE_CONS && !is_nil(c); c = list_tail(c)) {
        rebuild_set(gc, &rb, c, walk_clause(gc, closure, scope, list_head(c), &named));
    }
    form = rebuild_done(&rb);
    GC_ROOT(gc, form);
    if (named != NULL) {
        GC_ROOT(gc, named);
        NameContext context = {closure, scope, named, "", ""};
        check_match_covers(gc, list_tail(list_tail(form)), &constructor_name_problem, &context);
    }
    gc_root_restore(gc, roots);
    return form;
}

LYRA_NOINLINE static Value *walk_dict(GC *gc, Closure *closure, Scan *scope, Value *form, Value *args) {
    Rebuild rb = rebuild_start(form);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (Value *c = args; c->type == TYPE_CONS && !is_nil(c); c = list_tail(c)) {
        Value *pair = list_head(c);
        rebuild_set(gc, &rb, c, walk_from(gc, closure, scope, pair, pair));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

static Value *walk_special_form(GC *gc, Closure *closure, Scan *scope, Callable *special, Value *form) {
    SyntaxKind kind;
    if (!syntax_kind(special->data.as_intrinsic, &kind)) {
        // A special form added without teaching the walker its syntax:
        // the macro calls inside it would never be expanded
        lyra_panic("internal error: the macro expander doesn't know the special form `%s`",
                   special->name != NULL ? utstring_body(special->name) : "?");
    }
    Value *args = list_tail(form);
    if (args->type != TYPE_CONS || is_nil(args)) args = NULL;
    switch (kind) {
        case SYNTAX_LAMBDA:
            return args != NULL ? walk_lambda(gc, closure, scope, form, args) : form;
        case SYNTAX_LET:
            return walk_let(gc, closure, scope, form);
        case SYNTAX_MATCH:
            return args != NULL ? walk_match(gc, closure, scope, form, args) : form;
        case SYNTAX_DICT:
            return args != NULL ? walk_dict(gc, closure, scope, form, args) : form;
        case SYNTAX_EXPRESSIONS:
            return args != NULL ? walk_from(gc, closure, scope, form, args) : form;
        case SYNTAX_DEFINE_MACRO:
            panic_define_macro_not_top_level(form);
        case SYNTAX_TYPE:
            panic_type_not_top_level(form);
        case SYNTAX_INERT:
            // `(doc name)` or `(doc 'name)` uses the name; `export` doesn't
            if (args != NULL && special->data.as_intrinsic == &intrinsic_doc) {
                Value *name = list_head(args);
                if (name->type == TYPE_SYMBOL) return with_item(gc, form, args, walk_name(gc, closure, scope, name));
                if (!form_is(name, "quote", 1)) break;
                form = with_item(gc, form, args, name_datum_all(gc, name));
                name = list_index(list_index(form, 1), 1);
                if (name->type != TYPE_SYMBOL) break;
                size_t roots = gc_root_depth(gc);
                GC_ROOT(gc, form);
                note_mention(gc, closure, scope, name);
                gc_root_restore(gc, roots);
            }
            break;
        case SYNTAX_DEFINE:
            break;
    }
    return form;
}

// What a form is, once its head is no macro call: which of its parts are
// expressions.
typedef enum HeadKind {
    HEAD_INERT,       // none: an atom, quoted data, or a form that panics when it runs
    HEAD_QUASIQUOTE,  // those in its template
    HEAD_SPECIAL,     // what the special form's syntax says
    HEAD_CALL         // the head, a name or a list, and the arguments
} HeadKind;

// Expand the expression `*form` (rooted by the caller) at its head until
// that is no macro call, and say what the form left in `*form` is, with the
// special form in `*special` if it is one. Leaves srcpos_current at the last
// positioned form on the way, and the depth of `scope` at that of `*form`.
LYRA_NOINLINE static HeadKind expand_head(GC *gc, Closure *closure, Scan *scope, Value **form, Callable **special) {
    HeadKind kind = HEAD_INERT;
    while ((*form)->type == TYPE_CONS && !is_nil(*form)) {
        if ((*form)->pos != 0) srcpos_current = srcpos_of(*form);
        Value *head = list_head(*form);
        if (head->type != TYPE_SYMBOL) {
            // Any other head is an error when it runs (a call expects a function)
            if (head->type == TYPE_CONS) kind = HEAD_CALL;
            break;
        }
        if (symbol_is(head, "quote")) break;
        if (symbol_is(head, "quasiquote")) {
            kind = HEAD_QUASIQUOTE;
            break;
        }
        bool is_local = false;
        Value *value = shadowed(scope, head->data.as_symbol)
                               ? NULL
                               : get_var_binding(closure, head->data.as_symbol, &is_local);
        if (value == NULL || value == UNINITIALIZED || value->type != TYPE_MACRO) {
            kind = HEAD_CALL;
            break;
        }
        Callable *macro = value->data.as_macro;
        // A macro reached through a parameter or an alias panics when it
        // runs (panic_macro_as_value): its arguments aren't expressions
        if (is_local || !is_macro_own_name(macro, head)) break;
        if (macro->type != DERIVED_MACRO) {
            kind = HEAD_SPECIAL;
            *special = macro;
            break;
        }
        note_mention(gc, closure, scope, head);
        // The expansion takes the call's place; a panic in the transformer
        // is reported at the call
        *form = expand_one_level(gc, closure, macro, *form, &scope->depth);
    }
    return kind;
}

// `form`, an expression, with every macro call in it expanded. Like `run`,
// the walker keeps srcpos_current at the innermost positioned form it is in,
// so a panic while expanding (in a transformer, from the stack guard, or a
// misplaced `define-macro`) is reported there, with the expansions it came
// from.
static Value *walk(GC *gc, Closure *closure, Scan *scope, Value *form) {
    if (form->type == TYPE_SYMBOL) return walk_name(gc, closure, scope, form);
    if (form->type != TYPE_CONS || is_nil(form)) return form;
    stack_guard_check();  // recursion follows the code's nesting
    SrcLoc saved = srcpos_current;
    ExpansionDepth depth = scope->depth;
    Callable *special = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    switch (expand_head(gc, closure, scope, &form, &special)) {
        case HEAD_INERT:
            if (form->type == TYPE_SYMBOL) {
                form = walk_name(gc, closure, scope, form);  // what a macro call expanded to
            } else if (form_is(form, "quote", 1)) {
                form = name_datum_all(gc, form);
            }
            break;
        case HEAD_QUASIQUOTE:
            if (list_length(form) == 2) {
                Value *cell = list_tail(form);
                Value *tmpl = walk_template(gc, closure, scope, list_head(cell), 0);
                form = with_item(gc, form, cell, tmpl);
            }
            break;
        case HEAD_SPECIAL:
            form = walk_special_form(gc, closure, scope, special, form);
            break;
        case HEAD_CALL:
            form = walk_from(gc, closure, scope, form, form);
            break;
    }
    gc_root_restore(gc, roots);
    srcpos_current = saved;
    scope->depth = depth;
    return form;
}

Value *expand_expression(GC *gc, Closure *closure, Value *form) {
    Scan scope = file_scan();
    scope.is_file = false;  // the names it uses aren't collected
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    form = walk(gc, closure, &scope, form);
    gc_root_restore(gc, roots);
    return form;
}

// expand_expression for the code of a top-level form that came out of `depth`
// expansions, whose mentions of the prelude's names are noted for its file.
static Value *expand_top_level(GC *gc, Closure *closure, Value *form, const ExpansionDepth *depth) {
    Scan file = file_scan();
    file.depth = *depth;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, file.mentions);
    form = walk(gc, closure, &file, form);
    GC_ROOT(gc, form);
    keep_mentions(gc, closure, &file);
    gc_root_restore(gc, roots);
    return form;
}

// ---- Running a body or a top-level form --------------------------------------

static const ExpansionDepth no_expansions = {0};

// Perform the definition `resolved` (of kind `kind`) in `closure`, reported
// at its position if it has one.
static Value *eval_definition(GC *gc, Closure *closure, Value *resolved, FormKind kind, bool top_level) {
    SrcLoc saved = srcpos_current;
    if (resolved->pos != 0) srcpos_current = srcpos_of(resolved);
    Value *value = kind == FORM_DEFINE ? perform_define(gc, closure, list_tail(resolved), top_level)
                                       : perform_define_macro(gc, closure, list_tail(resolved), top_level);
    srcpos_current = saved;
    return value;
}

// Run `forms` in `closure` as forms at body or top level, returning the last
// one's value (nil if none); with `tail`, the last is requested with
// eval_tail instead, if it is an expression. `top_level`: the forms are a
// top level's, so macro calls are expanded as they are reached (a body's
// were expanded with the top-level form it is in) and definitions are checked against the
// file's earlier ones. `outer`: how many expansions `forms` came out of.
static Value *run_forms(GC *gc, Closure *closure, Value *forms, bool tail, bool top_level,
                        const ExpansionDepth *outer) {
    stack_guard_check();  // recursion follows `begin` nesting
    Value *result = NIL;
    Value *resolved = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, forms);
    GC_ROOT(gc, result);
    GC_ROOT(gc, resolved);
    for (; forms->type == TYPE_CONS && !is_nil(forms); forms = list_tail(forms)) {
        bool last = is_nil(list_tail(forms));
        ExpansionDepth depth = *outer;  // each form's own: they don't add up
        FormKind kind = top_level ? resolve_form(gc, closure, list_head(forms), true, &depth, &resolved)
                                  : resolve(gc, closure, list_head(forms), false, NULL, &resolved);
        // A macro call's definitions are only known now (#400)
        if (top_level) module_declare_form(gc, closure, resolved);
        if (kind == FORM_DEFINE || kind == FORM_DEFINE_MACRO) {
            // At a top level, the value is expanded before it runs; a
            // body's forms were expanded with the top-level form it is in
            if (top_level && list_length(resolved) == 3) {
                Value *cell = list_tail(list_tail(resolved));
                resolved = with_item(gc, resolved, cell, expand_top_level(gc, closure, list_head(cell), &depth));
            }
            result = eval_definition(gc, closure, resolved, kind, top_level);
        } else if (kind == FORM_TYPE) {
            result = perform_type(gc, closure, resolved);  // only at a top level: the expander has checked
        } else if (kind == FORM_BEGIN) {
            // A top-level `begin` is split: each form is expanded and run
            // before the next is expanded (#167, Q1)
            result = run_forms(gc, closure, list_tail(resolved), tail && last, top_level, &depth);
        } else {
            if (top_level) resolved = expand_top_level(gc, closure, resolved, &depth);
            if (tail && last) {
                result = eval_tail(gc, closure, resolved);  // nothing may run after this
            } else {
                result = eval_s_expr(gc, closure, resolved);
            }
        }
    }
    gc_root_restore(gc, roots);
    return result;
}

Value *eval_scoped_body(GC *gc, Closure *frame, Value *body, Value *locals, bool tail) {
    if (is_nil(locals)) {
        if (tail) return eval_body_tail(gc, frame, body);
        Value *result = NIL;
        size_t roots = gc_root_depth(gc);
        GC_ROOT(gc, frame);
        GC_ROOT(gc, body);
        for (; !is_nil(body); body = list_tail(body)) {
            result = eval_s_expr(gc, frame, list_head(body));
        }
        gc_root_restore(gc, roots);
        return result;
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, frame);
    GC_ROOT(gc, body);
    GC_ROOT(gc, locals);
    for (Value *local = locals; !is_nil(local); local = list_tail(local)) {
        declare_local(gc, frame, list_head(local)->data.as_symbol);
    }
    gc_root_restore(gc, roots);
    return run_forms(gc, frame, body, tail, false, &no_expansions);
}

Value *eval_lambda_body(GC *gc, Closure *frame, Derived *derived, bool tail) {
    return eval_scoped_body(gc, frame, derived->definition, derived->locals, tail);
}

static Value *top_level(GC *gc, Closure *closure, Value *form, bool tail, const ExpansionDepth *depth) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    Value *forms = gc_alloc_cons_value(gc, form, NIL);
    GC_ROOT(gc, forms);
    Value *result = run_forms(gc, closure, forms, tail, true, depth);
    gc_root_restore(gc, roots);
    return result;
}

Value *eval_top_level(GC *gc, Closure *closure, Value *form) {
    return top_level(gc, closure, form, false, &no_expansions);
}

Value *eval_top_level_expansion(GC *gc, Closure *closure, Value *form, const ExpansionDepth *depth) {
    return top_level(gc, closure, form, false, depth);
}

Value *eval_top_level_tail(GC *gc, Closure *closure, Value *form) {
    return top_level(gc, closure, form, true, &no_expansions);
}
