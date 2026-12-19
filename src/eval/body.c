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

// What scan_body has seen so far, for the names that shadow a macro: a
// body-level form whose head is a parameter or a name the body defines
// earlier is a call of that, never a macro call, so it mustn't be expanded
// (the expansion would be memoized on code the call frame runs).
typedef struct Scan {
    Value *params;    // the processed parameter list, or nil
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

static bool shadowed(const Scan *scan, UT_string *key) {
    return scan != NULL && (is_bound_param(scan, key) || find_local(scan->locals, key) != NULL);
}

// Whether `symbol` is the name `macro` was defined under (eval.c has the
// same test: a macro reached through an alias is a run-time value, #120).
static bool is_macro_own_name(Callable *macro, Value *symbol) {
    UT_string *name = macro->name;
    return name != NULL && key_eq(name, symbol->data.as_symbol);
}

static FormKind resolve(GC *gc, Closure *closure, Value *form, bool expand, Scan *scan, Value **resolved) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    FormKind kind = FORM_EXPRESSION;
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
        bool is_param = false;
        Value *value = get_var_binding(closure, head->data.as_symbol, &is_param);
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
        if (!expand || value->type != TYPE_MACRO || value->data.as_macro->type != DERIVED_MACRO || is_param ||
            !is_macro_own_name(value->data.as_macro, head)) {
            break;
        }
        // Expand and memoize, as `run` would on reaching the call, with a
        // panic in the transformer reported at the call.
        SrcLoc saved = srcpos_current;
        if (form->pos != 0) srcpos_current = srcpos_of(form);
        Value *expansion = expand_derived_macro(gc, value->data.as_macro, form);
        srcpos_current = saved;
        if (expansion == NULL) break;
        form->data.as_cons->expansion = expansion;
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

static void scan_form(GC *gc, Closure *closure, Scan *scan, Value *form) {
    stack_guard_check();  // recursion follows `begin` nesting
    Value *resolved = NULL;
    FormKind kind = resolve(gc, closure, form, true, scan, &resolved);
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
    Scan state = {params, NULL, "a parameter", NIL, 0, NIL};
    return scan(gc, closure, state, body, count);
}

Value *scan_clause_body(GC *gc, Closure *frame, Value *body, size_t *count) {
    Scan state = {NIL, frame, "a variable of the clause's pattern", NIL, 0, NIL};
    return scan(gc, frame, state, body, count);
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
            result = eval_definition(gc, closure, resolved, kind, top_level);
        } else if (kind == FORM_BEGIN) {
            result = run_forms(gc, closure, list_tail(resolved), tail && last, top_level);
        } else if (tail && last) {
            result = eval_tail(closure, form);  // nothing may run after this
        } else {
            result = eval_s_expr(gc, closure, form);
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
