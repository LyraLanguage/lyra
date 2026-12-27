// Static block scope for `define` (#121): see body.h for the rules.

#include "eval/body.h"
#include "eval/eval.h"
#include "eval/call.h"
#include "eval/closure.h"
#include "builtins/intrinsics.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "types/list.h"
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
// that, never a macro call, so it mustn't be expanded (the expansion would
// be memoized on code the call frame runs). The expander (below) chains
// them through `outer`, one per enclosing `lambda` or `match` clause, since
// it walks code before any of its frames exist; scan_body, at run time, has
// the real frames in its closure instead.
typedef struct Scan {
    struct Scan *outer;  // the enclosing scope (the expander's), or NULL
    bool expand;      // expand body-level macro calls (the expander), or only follow memos (scan_body)
    Value *params;    // the processed parameter list (or a flat list of the names bound), or nil
    Closure *frame;   // or a frame whose own bindings are the body's parameters (a `match` clause's), or NULL
    const char *bound_as;  // what those are, for messages
    Value *locals;    // the names defined so far, latest first
    size_t count;
    Value *expanded;  // the macro names body-level calls were expanded through
} Scan;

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

// Whether `symbol` is the name `macro` was defined under (eval.c has the
// same test: a macro reached through an alias is a run-time value, #120).
static bool is_macro_own_name(Callable *macro, Value *symbol) {
    UT_string *name = macro->name;
    return name != NULL && key_eq(name, symbol->data.as_symbol);
}

// Store `expansion` as the memo of the call `form` to `macro`. Memos never
// form a cycle, so following them always ends (here, in `walk` and in
// `run`): a transformer can return a list that is already code, such as
// its own quoted constant, and that list can have been expanded, through
// other macros, into `form` itself, e.g. two macros that each return a
// quoted call of the other (#342). Any cycle would run through the new
// memo, so it is enough to follow the chain from `expansion` and look for
// `form`. That chain is almost always empty (a fresh expansion has no memo).
// A cycle is reported at `call_site`, the call the expansion started from:
// `form` is usually some macro's quoted constant.
static void store_expansion(Value *form, Value *expansion, Callable *macro, SrcLoc call_site) {
    for (Value *f = expansion; f->type == TYPE_CONS && !is_nil(f); f = f->data.as_cons->expansion) {
        if (f == form) {
            srcpos_current = call_site;
            lyra_panic("`%s` expands to a form it was itself expanded from, so its expansion would never end",
                       macro->name != NULL ? utstring_body(macro->name) : "?");
        }
        if (f->data.as_cons->expansion == NULL) break;
    }
    form->data.as_cons->expansion = expansion;
}

static FormKind resolve(GC *gc, Closure *closure, Value *form, bool expand, Scan *scan, Value **resolved) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    FormKind kind = FORM_EXPRESSION;
    SrcLoc call_site = form->pos != 0 ? srcpos_of(form) : srcpos_current;
    for (;;) {
        while (form->type == TYPE_CONS && !is_nil(form) && form->data.as_cons->expansion != NULL) {
            // An expansion memoized by an earlier scan of this body (the same
            // `lambda` evaluated again) counts as expanded through its head
            if (scan != NULL && list_head(form)->type == TYPE_SYMBOL) {
                scan->expanded = gc_alloc_cons_value(gc, list_head(form), scan->expanded);
            }
            form = form->data.as_cons->expansion;
        }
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
        if (!expand || value->type != TYPE_MACRO || value->data.as_macro->type != DERIVED_MACRO || is_local ||
            !is_macro_own_name(value->data.as_macro, head)) {
            break;
        }
        // Expand and memoize, as `run` would on reaching the call, with a
        // panic in the transformer reported at the call.
        SrcLoc saved = srcpos_current;
        if (form->pos != 0) srcpos_current = srcpos_of(form);
        Value *expansion = expand_derived_macro(gc, value->data.as_macro, form);
        if (expansion != NULL) store_expansion(form, expansion, value->data.as_macro, call_site);
        srcpos_current = saved;
        if (expansion == NULL) break;
        form = expansion;
        if (scan != NULL) {
            scan->expanded = gc_alloc_cons_value(gc, head, scan->expanded);
        }
    }
    gc_root_restore(gc, roots);
    *resolved = form;
    return kind;
}

FormKind resolve_form(GC *gc, Closure *closure, Value *form, bool expand, Value **resolved) {
    return resolve(gc, closure, form, expand, NULL, resolved);
}

// ---- Finding a body's definitions -------------------------------------------

// " (first at WHERE)" for `first`'s position, or "" if it has none.
static void format_first(char *buf, size_t cap, Value *first) {
    buf[0] = '\0';
    SrcLoc loc = srcpos_of(first);
    if (loc.pos == 0) return;
    char where[256];
    srcpos_format_where(where, sizeof where, loc);
    snprintf(buf, cap, " (first at %s)", where);
}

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

static void scan_form(GC *gc, Closure *closure, Scan *scan, Value *form) {
    stack_guard_check();  // recursion follows `begin` nesting
    Value *resolved = NULL;
    FormKind kind = resolve(gc, closure, form, scan->expand, scan, &resolved);
    if (kind == FORM_BEGIN) {
        size_t roots = gc_root_depth(gc);
        GC_ROOT(gc, resolved);
        for (Value *rest = list_tail(resolved); rest->type == TYPE_CONS && !is_nil(rest); rest = list_tail(rest)) {
            scan_form(gc, closure, scan, list_head(rest));
        }
        gc_root_restore(gc, roots);
        return;
    }
    if (kind == FORM_EXPRESSION) return;
    if (kind == FORM_DEFINE_MACRO) panic_define_macro_not_top_level(resolved);

    // A malformed definition panics here, with its own message, at
    // definition time rather than when the body runs
    Value *name = kind == FORM_DEFINE ? check_define_args(gc, list_tail(resolved))
                                      : check_define_macro_args(gc, list_tail(resolved));
    UT_string *key = name->data.as_symbol;
    if (is_bound_param(scan, key)) {
        note_name_position(name);
        lyra_panic("`%s` is defined in a body where it is already %s: give the definition another name",
                   utstring_body(key), scan->bound_as);
    }
    if (find_local(scan->expanded, key) != NULL) {
        // The local would cover the whole body, but an earlier call of the
        // name was already expanded as the macro
        note_name_position(name);
        lyra_panic("`%s` is defined in a body that calls it earlier as a macro: give the definition another name",
                   utstring_body(key));
    }
    Value *first = find_local(scan->locals, key);
    if (first != NULL) {
        char where[300];
        format_first(where, sizeof where, first);
        note_name_position(name);
        lyra_panic("`%s` is defined twice in one body%s: a body can define a name only once", utstring_body(key),
                   where);
    }
    scan->locals = gc_alloc_cons_value(gc, name, scan->locals);
    scan->count++;
}

static Value *scan(GC *gc, Closure *closure, Scan scan, Value *body, size_t *count) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, body);
    GC_ROOT(gc, scan.params);
    GC_ROOT(gc, scan.locals);
    GC_ROOT(gc, scan.expanded);
    SrcLoc saved = srcpos_current;
    for (Value *rest = body; rest->type == TYPE_CONS && !is_nil(rest); rest = list_tail(rest)) {
        scan_form(gc, closure, &scan, list_head(rest));
    }
    srcpos_current = saved;
    Value *locals = scan.count == 0 ? NIL : list_reverse(gc, scan.locals);
    gc_root_restore(gc, roots);
    *count = scan.count;
    return locals;
}

Value *scan_body(GC *gc, Closure *closure, Value *params, Value *body, size_t *count) {
    Scan state = {NULL, false, params, NULL, "a parameter", NIL, 0, NIL};
    return scan(gc, closure, state, body, count);
}

Value *scan_clause_body(GC *gc, Closure *frame, Value *body, size_t *count) {
    Scan state = {NULL, false, NIL, frame, "a variable of the clause's pattern", NIL, 0, NIL};
    return scan(gc, frame, state, body, count);
}

// ---- Expanding a top-level form before it runs (#167) ------------------------
//
// Every macro call in a top-level form is expanded before any of the form
// runs, as a compiler does: the walker below visits every expression,
// knowing each special form's syntax, and memoizes each call's expansion
// on the call (Cons.expansion), where `run` finds it. It tracks lexical
// scope as it goes (a chain of Scans): a name bound by an enclosing
// `lambda`'s parameters, a `match` pattern or a body's `define` (letrec*,
// #121) shadows a macro or special form of that name. `quote` and
// `quasiquote` are recognized by name, before scope, as `run` does.

static void walk(GC *gc, Closure *closure, Scan *scope, Value *form);

// Walk each element of the list `forms` as an expression.
static void walk_each(GC *gc, Closure *closure, Scan *scope, Value *forms) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, forms);
    for (; forms->type == TYPE_CONS && !is_nil(forms); forms = list_tail(forms)) {
        walk(gc, closure, scope, list_head(forms));
    }
    gc_root_restore(gc, roots);
}

// True iff `v` is a non-empty list headed by the interned symbol `name`
// with exactly `argc` arguments.
static bool form_is(Value *v, const char *name, int argc) {
    return v->type == TYPE_CONS && !is_nil(v) && symbol_is(list_head(v), name) && list_length(v) == argc + 1;
}

// A quasiquote template at `depth`, as the evaluator reads it (eval.c,
// #183): only an `unquote` or `unquote-splicing` at depth 0 holds an
// expression. A malformed one is left for the evaluator to report.
static void walk_template(GC *gc, Closure *closure, Scan *scope, Value *tmpl, int depth) {
    stack_guard_check();
    if (tmpl->type != TYPE_CONS || is_nil(tmpl)) return;
    Value *head = list_head(tmpl);
    if (symbol_is(head, "quasiquote") || symbol_is(head, "unquote") || symbol_is(head, "unquote-splicing")) {
        if (list_length(tmpl) != 2) return;
        Value *arg = list_index(tmpl, 1);
        if (symbol_is(head, "quasiquote")) {
            walk_template(gc, closure, scope, arg, depth + 1);
        } else if (depth == 0) {
            walk(gc, closure, scope, arg);
        } else {
            walk_template(gc, closure, scope, arg, depth - 1);
        }
        return;
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, tmpl);
    for (; tmpl->type == TYPE_CONS && !is_nil(tmpl); tmpl = list_tail(tmpl)) {
        walk_template(gc, closure, scope, list_head(tmpl), depth);
    }
    gc_root_restore(gc, roots);
}

// Push the name `name` binds onto `*names`, if it is a symbol. A rest
// parameter or pattern `*x` reads as the spread form `(%spread x)` (#295)
// and binds `x`; a symbol spelled `@"*x"` is an ordinary name.
static void add_binder(GC *gc, Value *name, Value **names) {
    if (reader_is_spread(name)) {
        if (list_length(name) != 2) return;  // malformed: reported when it is evaluated
        name = list_index(name, 1);
    }
    if (name->type == TYPE_SYMBOL) *names = gc_alloc_cons_value(gc, name, *names);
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
// intrinsics.c's walk_pattern_names reads it: value patterns (`,expr`) and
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

// The value patterns (`,expr`) in `pattern`, which `match` evaluates in its
// enclosing scope.
static void walk_pattern(GC *gc, Closure *closure, Scan *scope, Value *pattern) {
    stack_guard_check();
    if (pattern->type != TYPE_CONS || is_nil(pattern)) return;
    Value *head = list_head(pattern);
    if (symbol_is(head, "unquote")) {
        if (list_length(pattern) == 2) walk(gc, closure, scope, list_index(pattern, 1));
        return;
    }
    if (symbol_is(head, "unquote-splicing") || form_is(pattern, "quote", 1) || reader_is_spread(pattern)) return;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, pattern);
    for (; pattern->type == TYPE_CONS && !is_nil(pattern); pattern = list_tail(pattern)) {
        Value *element = list_head(pattern);
        if (element->type == TYPE_CONS && !is_nil(element) && symbol_is(list_head(element), "quote")) continue;
        walk_pattern(gc, closure, scope, element);
    }
    gc_root_restore(gc, roots);
}

// Walk the forms of a body whose scope `scope` holds all its definitions:
// a definition's value, the forms of a `begin`, and every other form as an
// expression.
static void walk_body_forms(GC *gc, Closure *closure, Scan *scope, Value *forms) {
    stack_guard_check();  // recursion follows `begin` nesting
    Value *resolved = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, forms);
    GC_ROOT(gc, resolved);
    for (; forms->type == TYPE_CONS && !is_nil(forms); forms = list_tail(forms)) {
        FormKind kind = resolve(gc, closure, list_head(forms), false, scope, &resolved);
        if (kind == FORM_DEFINE) {
            if (list_length(resolved) == 3) walk(gc, closure, scope, list_index(resolved, 2));
        } else if (kind == FORM_BEGIN) {
            walk_body_forms(gc, closure, scope, list_tail(resolved));
        } else {
            walk(gc, closure, scope, resolved);
        }
    }
    gc_root_restore(gc, roots);
}

// Walk the body `body` of a `lambda` or `match` clause inside `outer`,
// with `names` (a flat list) bound by its parameters or pattern. First its
// body-level forms are expanded at the head and its definitions collected
// and checked, in order (scan_form, as scan_body does); then each form is
// walked with all of them in scope.
static void walk_body(GC *gc, Closure *closure, Scan *outer, Value *names, const char *bound_as, Value *body) {
    Scan scope = {outer, true, names, NULL, bound_as, NIL, 0, NIL};
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, body);
    GC_ROOT(gc, scope.params);
    GC_ROOT(gc, scope.locals);
    GC_ROOT(gc, scope.expanded);
    for (Value *rest = body; rest->type == TYPE_CONS && !is_nil(rest); rest = list_tail(rest)) {
        scan_form(gc, closure, &scope, list_head(rest));
    }
    walk_body_forms(gc, closure, &scope, body);
    gc_root_restore(gc, roots);
}

// The special forms the walker knows, with how each is walked.
typedef enum SyntaxKind {
    SYNTAX_LAMBDA,       // (lambda params body...): a body, in a scope with the parameters
    SYNTAX_MATCH,        // (match expr (pattern body...) ...): value patterns, then each clause's body
    SYNTAX_DICT,         // (dict (key value) ...): both halves of each pair
    SYNTAX_DEFINE,       // not at a body's or file's top level: left alone, it panics when it runs
    SYNTAX_DEFINE_MACRO, // not at a top level: an error now (Q2)
    SYNTAX_EXPRESSIONS,  // (if ...), (and ...), (or ...), (begin ...): every argument
    SYNTAX_NAMES         // (doc name), (import ...), (export ...): no expressions
} SyntaxKind;

static const struct {
    Intrinsic intrinsic;
    SyntaxKind kind;
} known_syntax[] = {
    {&intrinsic_lambda, SYNTAX_LAMBDA},
    {&intrinsic_match, SYNTAX_MATCH},
    {&intrinsic_dict, SYNTAX_DICT},
    {&intrinsic_define, SYNTAX_DEFINE},
    {&intrinsic_define_macro, SYNTAX_DEFINE_MACRO},
    {&intrinsic_if, SYNTAX_EXPRESSIONS},
    {&intrinsic_and, SYNTAX_EXPRESSIONS},
    {&intrinsic_or, SYNTAX_EXPRESSIONS},
    {&intrinsic_begin, SYNTAX_EXPRESSIONS},
    {&intrinsic_doc, SYNTAX_NAMES},
    {&intrinsic_import, SYNTAX_NAMES},
    {&intrinsic_export, SYNTAX_NAMES},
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

bool expand_knows_syntax_name(const char *name) {
    // `unquote` and `unquote-splicing` are read inside quasiquote templates
    // (walk_template) and `match` patterns (walk_pattern); anywhere else
    // they are calls of an unbound name, which `run` reports
    return strcmp(name, "quote") == 0 || strcmp(name, "quasiquote") == 0 || strcmp(name, "unquote") == 0 ||
           strcmp(name, "unquote-splicing") == 0;
}

static void walk_special_form(GC *gc, Closure *closure, Scan *scope, Callable *form_macro, Value *form) {
    SyntaxKind kind;
    if (!syntax_kind(form_macro->data.as_intrinsic, &kind)) {
        // A special form added without teaching the walker its syntax:
        // the macro calls inside it would never be expanded
        lyra_panic("internal error: the macro expander doesn't know the special form `%s`",
                   form_macro->name != NULL ? utstring_body(form_macro->name) : "?");
    }
    Value *args = list_tail(form);
    Value *names = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, args);
    GC_ROOT(gc, names);
    switch (kind) {
        case SYNTAX_LAMBDA:
            if (args->type == TYPE_CONS && !is_nil(args)) {
                Value *params = list_head(args);
                // `(lambda *xs ...)` panics when it is evaluated; bind nothing
                if (!reader_is_spread(params)) add_param_names(gc, params, &names);
                walk_body(gc, closure, scope, names, "a parameter", list_tail(args));
            }
            break;
        case SYNTAX_MATCH:
            if (args->type != TYPE_CONS || is_nil(args)) break;
            walk(gc, closure, scope, list_head(args));
            for (Value *c = list_tail(args); c->type == TYPE_CONS && !is_nil(c); c = list_tail(c)) {
                Value *clause = list_head(c);
                if (clause->type != TYPE_CONS || is_nil(clause)) continue;
                walk_pattern(gc, closure, scope, list_head(clause));
                names = NIL;
                add_pattern_names(gc, list_head(clause), &names);
                walk_body(gc, closure, scope, names, "a variable of the clause's pattern", list_tail(clause));
            }
            break;
        case SYNTAX_DICT:
            for (Value *p = args; p->type == TYPE_CONS && !is_nil(p); p = list_tail(p)) {
                walk_each(gc, closure, scope, list_head(p));
            }
            break;
        case SYNTAX_DEFINE_MACRO:
            panic_define_macro_not_top_level(form);
        case SYNTAX_EXPRESSIONS:
            walk_each(gc, closure, scope, args);
            break;
        case SYNTAX_DEFINE:
        case SYNTAX_NAMES:
            break;
    }
    gc_root_restore(gc, roots);
}

// Like `run`, the walker keeps srcpos_current at the innermost positioned
// form it is in, so a panic while expanding (in a transformer, from the
// stack guard, or a misplaced `define-macro`) is reported there, with the
// expansions it came from.
static void walk(GC *gc, Closure *closure, Scan *scope, Value *form) {
    stack_guard_check();  // recursion follows the code's nesting
    SrcLoc saved = srcpos_current;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    SrcLoc call_site = form->pos != 0 ? srcpos_of(form) : srcpos_current;
    for (;;) {
        if (form->type != TYPE_CONS || is_nil(form)) break;
        if (form->pos != 0) srcpos_current = srcpos_of(form);
        if (form->data.as_cons->expansion != NULL) {  // expanded by an earlier walk
            form = form->data.as_cons->expansion;
            continue;
        }
        Value *head = list_head(form);
        if (head->type != TYPE_SYMBOL) {
            // A head expression is evaluated, then the arguments; any
            // other head is "not callable" when it runs
            if (head->type == TYPE_CONS) walk_each(gc, closure, scope, form);
            break;
        }
        if (symbol_is(head, "quote")) break;
        if (symbol_is(head, "quasiquote")) {
            if (list_length(form) == 2) walk_template(gc, closure, scope, list_index(form, 1), 0);
            break;
        }
        if (shadowed(scope, head->data.as_symbol)) {
            walk_each(gc, closure, scope, list_tail(form));
            break;
        }
        bool is_local = false;
        Value *value = get_var_binding(closure, head->data.as_symbol, &is_local);
        if (value == NULL || value == UNINITIALIZED || value->type != TYPE_MACRO) {
            walk_each(gc, closure, scope, list_tail(form));
            break;
        }
        Callable *macro = value->data.as_macro;
        // A macro reached through a parameter or an alias panics when it
        // runs (panic_macro_as_value): its arguments aren't expressions
        if (is_local || !is_macro_own_name(macro, head)) break;
        if (macro->type != DERIVED_MACRO) {
            walk_special_form(gc, closure, scope, macro, form);
            break;
        }
        // Expand and memoize (a panic in the transformer is reported at
        // the call), then walk the expansion in the call's place
        Value *expansion = expand_derived_macro(gc, macro, form);
        if (expansion == NULL) break;
        store_expansion(form, expansion, macro, call_site);
        form = expansion;
    }
    srcpos_current = saved;
    gc_root_restore(gc, roots);
}

void expand_expression(GC *gc, Closure *closure, Value *form) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    SrcLoc saved = srcpos_current;
    walk(gc, closure, NULL, form);
    srcpos_current = saved;
    gc_root_restore(gc, roots);
}

// ---- Running a body or a top-level form --------------------------------------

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
// were expanded by scan_body) and definitions are checked against the
// file's earlier ones.
static Value *run_forms(GC *gc, Closure *closure, Value *forms, bool tail, bool top_level) {
    stack_guard_check();  // recursion follows `begin` nesting
    Value *result = NIL;
    Value *resolved = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, forms);
    GC_ROOT(gc, result);
    GC_ROOT(gc, resolved);
    for (; forms->type == TYPE_CONS && !is_nil(forms); forms = list_tail(forms)) {
        Value *form = list_head(forms);
        bool last = is_nil(list_tail(forms));
        FormKind kind = resolve(gc, closure, form, top_level, NULL, &resolved);
        if (kind == FORM_DEFINE || kind == FORM_DEFINE_MACRO) {
            // At a top level, the value is expanded before it runs; a
            // body's forms were expanded with the top-level form it is in
            if (top_level && list_length(resolved) == 3) expand_expression(gc, closure, list_index(resolved, 2));
            result = eval_definition(gc, closure, resolved, kind, top_level);
        } else if (kind == FORM_BEGIN) {
            // A top-level `begin` is split: each form is expanded and run
            // before the next is expanded (#167, Q1)
            result = run_forms(gc, closure, list_tail(resolved), tail && last, top_level);
        } else {
            if (top_level) expand_expression(gc, closure, form);
            if (tail && last) {
                result = eval_tail(closure, form);  // nothing may run after this
            } else {
                result = eval_s_expr(gc, closure, form);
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
    return run_forms(gc, frame, body, tail, false);
}

Value *eval_lambda_body(GC *gc, Closure *frame, Derived *derived, bool tail) {
    return eval_scoped_body(gc, frame, derived->definition, derived->locals, tail);
}

static Value *top_level(GC *gc, Closure *closure, Value *form, bool tail) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    Value *forms = gc_alloc_cons_value(gc, form, NIL);
    GC_ROOT(gc, forms);
    Value *result = run_forms(gc, closure, forms, tail, true);
    gc_root_restore(gc, roots);
    return result;
}

Value *eval_top_level(GC *gc, Closure *closure, Value *form) {
    return top_level(gc, closure, form, false);
}

Value *eval_top_level_tail(GC *gc, Closure *closure, Value *form) {
    return top_level(gc, closure, form, true);
}
