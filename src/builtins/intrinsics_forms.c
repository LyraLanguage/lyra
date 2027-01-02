// The special forms: `lambda`, `let`, quoting, `if`, `define`, `and`, `or`,
// `begin`, `match` and `dict` (`import` and `export` are in
// intrinsics_module.c), and the checks on what a binding form may bind.

#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "builtins/intrinsics_field.h"
#include "builtins/module.h"
#include "eval/eval.h"
#include "eval/closure.h"
#include "eval/call.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "types/repr.h"
#include "types/value_hash.h"
#include "types/champ.h"
#include "types/list.h"
#include "types/record.h"
#include "types/boolean.h"
#include "types/int.h"
#include "types/float.h"
#include "types/function.h"
#include "types/macro.h"
#include "types/symbol.h"
#include "types/string.h"
#include "types/srcpos.h"
#include <stdio.h>
#include <string.h>
#include "panic/panic.h"

// Enable debug output with -DDEBUG_LAMBDA
#ifdef DEBUG_LAMBDA
#define DEBUG_LAMBDA_PRINT(...) fprintf(stderr, __VA_ARGS__)
#else
#define DEBUG_LAMBDA_PRINT(...) ((void)0)
#endif

// Forward declarations for pattern matching helpers
static bool pattern_matches_impl(GC *gc, Closure *closure, Value *pattern, Value *value);
static void pattern_bind_vars(GC *gc, Closure *closure, Value *pattern, Value *value);

// Binding a literal (#93). `true`, `false`, `nil`, `inf` and `-inf` read as
// values, not symbols, so a binding form meets the value itself (the rest
// name of `*true` too, which reads as `(%spread true)`). A symbol spelled like
// a reserved word (`@"true"`) is refused too: the bare word could never refer
// to it.
static void reject_reserved_key(const char *key, size_t len, void *ctx) {
    (void)ctx;
    if (!reader_is_reserved_word(key, len)) return;
    if (len == 3 && memcmp(key, "nan", 3) == 0) {
        lyra_panic("`nan` is reserved and can't be bound: Lyra has no NaN");
    }
    lyra_panic("`%.*s` is a literal and can't be bound", (int)len, key);
}

void reject_literal_binding(Value *target) {
    const char *literal = value_literal_name(target);
    if (literal != NULL) {
        lyra_panic("`%s` is a literal and can't be bound", literal);
    }
    if (target->type == TYPE_SYMBOL && symbol_is_interned(target)) {
        UT_string *name = target->data.as_symbol;
        reject_reserved_key(utstring_body(name), utstring_len(name), NULL);
    }
}

// The name a rest parameter or rest pattern `*x` (a spread form, #295)
// binds: `x`, which must be a symbol and not a literal. `what` is
// "parameter" or "pattern", for the messages.
static Value *spread_binding_name(GC *gc, Value *spread, const char *what) {
    Value *name = spread_operand(spread);
    reject_literal_binding(name);
    if (name->type != TYPE_SYMBOL) {
        lyra_panic("a rest %s must be a name, but got `*%s`", what, repr_of(gc, name));
    }
    return name;
}

// Panic if the name `name` given to the binding form `form` is a spread
// (`(define *x 1)`): only a parameter list or a pattern collects (#295).
static void reject_spread_name(GC *gc, const char *form, Value *name) {
    if (reader_is_spread(name)) {
        lyra_panic("%s can't bind `*%s`: a spread can only be a function call's argument, or a "
                   "rest parameter or pattern", form, repr_of(gc, spread_operand(name)));
    }
}

Value *process_params(GC *gc, Value *params) {
    // Process parameter list to convert *name, read as (%spread name), to
    // TYPE_VARIADIC_MARKER
    Value *processed_params = NIL;
    bool seen_variadic = false;

    // Handle nil params
    if (is_nil(params)) {
        return NIL;
    }

    // `params` keeps `p` and `param` alive
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, params);
    GC_ROOT(gc, processed_params);

    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        // Defensive check: p must be a cons to call list_head
        if (p->type != TYPE_CONS) {
            lyra_panic("lambda expects a parameter list, but got %s", repr_of(gc, params));
        }

        Value *param = list_head(p);

        // Check for null/invalid param
        if (param == NULL) {
            lyra_panic("internal error: null parameter in parameter list");
        }

        if (reader_is_spread(param)) {
            // A rest parameter, `*name` (#295): it must be the last one
            Value *name = spread_binding_name(gc, param, "parameter");
            if (!is_nil(list_tail(p))) {
                lyra_panic("the rest parameter `*%s` must come last",
                           repr_of(gc, name));
            }
            // The marker shares the symbol's key, an uninterned one's serial included
            Value *variadic_marker = make_variadic_marker(gc, name->data.as_symbol);
            list_push(gc, variadic_marker, &processed_params);
            seen_variadic = true;
        } else if (param->type == TYPE_CONS && !is_nil(param)) {
            // Destructuring pattern - process and add to params
            if (seen_variadic) {
                lyra_panic("a rest parameter must come last");
            }
            // Recursively process the destructuring pattern
            Value *processed_pattern = process_params(gc, param);
            // Note: processed_pattern could be NIL (empty list) which is valid
            list_push(gc, processed_pattern, &processed_params);
        } else if (param->type == TYPE_SYMBOL) {
            // A plain name, even one spelled with a leading `*` (`@"*x"`, or
            // `*` itself): only the reader's spread form is a rest parameter
            if (seen_variadic) {
                lyra_panic("a rest parameter must come last");
            }
            list_push(gc, param, &processed_params);
        } else {
            reject_literal_binding(param);
            lyra_panic("a parameter must be a name or a pattern, but got %s", repr_of(gc, param));
        }
    }

    gc_root_restore(gc, roots);
    return list_reverse(gc, processed_params);
}

// Repeated-name checks. A parameter list or a `match` pattern binds each name
// at most once; `_` (and `*_`) bind nothing and may repeat. The walkers
// enumerate the names a processed parameter list / a pattern binds, as
// (bytes, length) identity keys, and a check panics on the first name that
// occurs twice (O(n^2): these lists are tiny, and it needs no allocation).

typedef void (*NameVisitor)(const char *key, size_t len, void *ctx);
typedef void (*NameWalker)(Value *tree, NameVisitor visit, void *ctx);

static void walk_param_names(Value *params, NameVisitor visit, void *ctx) {
    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        Value *param = list_head(p);
        if (param->type == TYPE_CONS) {
            walk_param_names(param, visit, ctx);
        } else if (!is_throwaway_param(param)) {
            UT_string *key = param->data.as_symbol;  // a *rest marker's is already stripped
            visit(utstring_body(key), utstring_len(key), ctx);
        }
    }
}

typedef struct {
    const char *key;
    size_t len;
    int seen;
} NameCount;

static void count_name(const char *key, size_t len, void *ctx) {
    NameCount *c = ctx;
    if (len == c->len && memcmp(key, c->key, len) == 0) {
        c->seen++;
    }
}

typedef struct {
    NameWalker walk;
    Value *root;
    const char *what;
} UniqueCheck;

static void check_name_once(const char *key, size_t len, void *ctx) {
    UniqueCheck *check = ctx;
    NameCount count = {key, len, 0};
    check->walk(check->root, count_name, &count);
    if (count.seen > 1) {
        lyra_panic("%s binds `%s` more than once", check->what, key);
    }
}

// Panic if a processed parameter list binds any name twice (destructuring
// included, a `*rest` counting as `rest`).
static void check_params_unique(Value *params) {
    UniqueCheck check = {walk_param_names, params, "parameter list"};
    walk_param_names(params, check_name_once, &check);
}


Value *intrinsic_lambda(GC *gc, Closure *closure, Value *args) {
    // args->car = parameter list (should be a TYPE_CONS-typed Value)
    // args->cdr = body expressions (implicit progn)

    DEBUG_LAMBDA_PRINT("DEBUG LAMBDA: Called with args\n");
    DEBUG_LAMBDA_PRINT("DEBUG LAMBDA: Args length: %d\n", list_length(args));
#ifdef DEBUG_LAMBDA
    if (list_length(args) > 0) {
        Value *first_arg = list_head(args);
        DEBUG_LAMBDA_PRINT("DEBUG LAMBDA: First arg type: %d\n", first_arg ? first_arg->type : -1);
    }
#endif

    if (is_nil(args)) {
        lyra_panic("lambda expects a parameter list, but got 0 arguments");
    }

    if (reader_is_spread(list_head(args))) {
        // `(lambda *xs ...)` would otherwise be the two parameters `%spread` and `xs`
        const char *name = repr_of(gc, spread_operand(list_head(args)));
        char hint[REPR_SHORT_MAX + 64];
        snprintf(hint, sizeof hint, "write `(*%s)` to collect every argument", name);
        lyra_panic_with_hint(hint, "lambda expects a parameter list, but got `*%s`", name);
    }
    Value *processed_params = process_params(gc, list_head(args));
    check_params_unique(processed_params);
    walk_param_names(processed_params, reject_reserved_key, NULL);

    // The body's definitions (#121), found now so a repeated one is an error
    // at definition time
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, processed_params);
    size_t local_count = 0;
    Value *locals = scan_body(gc, closure, processed_params, list_tail(args), &local_count);
    GC_ROOT(gc, locals);

    Value *result = make_derived_function(
        gc,
        (Derived){
            .closure = closure,          // Capture current environment
            .params = processed_params,
            .definition = list_tail(args),
            .locals = locals,
            .local_count = local_count
        }
    );
    gc_root_restore(gc, roots);

    return result;
}

// ---- let ----

// Report what follows at `form`, if it has a position.
static void note_position(Value *form) {
    if (form->pos != 0) srcpos_current = srcpos_of(form);
}

// Panic with "let expects <what>, but got <form>", at `form`.
LYRA_NORETURN static void panic_let_expects(GC *gc, const char *what, Value *form) {
    note_position(form);
    bool spread = reader_is_spread(form) && list_length(form) == 2;
    if (spread) lyra_panic("let expects %s, but got `*%s`", what, repr_of(gc, spread_operand(form)));
    lyra_panic("let expects %s, but got %s", what, repr_of(gc, form));
}

void check_let_args(GC *gc, Value *args) {
    if (is_nil(args)) {
        lyra_panic("let expects a list of bindings, but got 0 arguments");
    }
    Value *bindings = list_head(args);
    if (bindings->type != TYPE_CONS || reader_is_spread(bindings) || reader_is_field_read(bindings)) {
        panic_let_expects(gc, "a list of bindings", bindings);
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, args);
    for (Value *b = bindings; !is_nil(b); b = list_tail(b)) {
        Value *binding = list_head(b);
        if (binding->type != TYPE_CONS || reader_is_spread(binding) || reader_is_field_read(binding) ||
            list_length(binding) != 2) {
            panic_let_expects(gc, "each binding to be `(name value)`", binding);
        }
        SrcLoc saved = srcpos_current;
        note_position(binding);
        Value *name = list_head(binding);
        reject_literal_binding(name);
        reject_field_binding(name);
        reject_spread_name(gc, "let", name);
        if (name->type == TYPE_CONS) {
            // A destructuring pattern, as in a parameter list
            walk_param_names(process_params(gc, name), reject_reserved_key, NULL);
        } else if (name->type != TYPE_SYMBOL) {
            panic_let_expects(gc, "each binding to be `(name value)`", binding);
        }
        srcpos_current = saved;
    }
    gc_root_restore(gc, roots);
}

static size_t pattern_symbol_count(Value *pattern);

// (let ((name value) ...) body...): the expander has checked the form
// (walk_let in eval/body.c) and nested a `let` with several bindings, so there
// is at most one here. Its value is evaluated in the scope around the `let`,
// then the body in a frame with the names, its last form in tail position.
Value *intrinsic_let(GC *gc, Closure *closure, Value *args) {
    Value *bindings = list_head(args);
    Value *body = list_tail(args);
    size_t local_count = 0;
    Value *locals = scan_let_body(gc, closure, bindings, body, &local_count);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, locals);
    Value *binding = list_head(bindings);  // nil if there is none
    Value *name = list_head(binding);
    Closure *frame = make_frame(gc, closure, local_count + pattern_symbol_count(name));
    GC_ROOT(gc, frame);
    Value *value = is_nil(binding) ? NIL : eval_s_expr(gc, closure, list_index(binding, 1));
    if (name->type == TYPE_SYMBOL) {
        if (!is_throwaway_param(name)) set_local(gc, frame, name->data.as_symbol, value);
    } else if (!is_nil(binding)) {
        // Destructuring: bound as a function's one parameter would be
        GC_ROOT(gc, value);
        Value *params = list_append(gc, name, NIL);
        GC_ROOT(gc, params);
        params = process_params(gc, params);
        assign_args(gc, frame, params, list_append(gc, value, NIL), NULL);
    }
    gc_root_restore(gc, roots);
    return eval_scoped_body(gc, frame, body, locals, true);
}

// ---- Quoting ----

Value *intrinsic_quote(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("quote", args, 1);
    return list_head(args);
}

Value *intrinsic_quasiquote(GC *gc, Closure *closure, Value *args) {
    expect_arity("quasiquote", args, 1);
    return eval_quasiquote(gc, closure, list_head(args));
}

Value *intrinsic_unquote(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    (void)args;
    lyra_panic("unquote (`,`) is only allowed inside a quasiquote template");
}

Value *intrinsic_unquote_splicing(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    (void)args;
    lyra_panic("unquote-splicing (`,@`) is only allowed inside a quasiquote template");
}

Value *intrinsic_if(GC *gc, Closure *closure, Value *args) {
    // (if condition then-expr else-expr)
    // args->car = condition
    // args->cdr->car = then-expr
    // args->cdr->cdr->car = else-expr (optional)

    int arg_count = list_length(args);
    if (arg_count != 2 && arg_count != 3) {
        lyra_panic("if expects a condition, a then-branch and an optional else-branch, but got %d %s",
                   arg_count, plural_args(arg_count));
    }

    Value *condition = eval_s_expr(gc, closure, list_head(args));

    // Both branches are in tail position.
    if (is_truthy(condition)) {
        // Evaluate then branch
        return eval_tail(gc, closure, list_index(args, 1));
    } else if (list_index(args, 2)) {
        // Evaluate else branch if it exists
        return eval_tail(gc, closure, list_index(args, 2));
    } else {
        // No else branch, return nil
        return NIL;
    }
}

// `_` is a throwaway: it can't be read, so naming a definition `_` is an
// error too (checked before the value is evaluated).
static void reject_throwaway_name(const char *form, const char *verb, Value *name) {
    if (is_throwaway_param(name)) {
        lyra_panic("%s can't %s `_`: it is a throwaway and can't be read", form, verb);
    }
}

// `define` and `define-macro` (#121). A definition is allowed only at the top
// level of a body or a file (eval/body.h), and there the evaluator performs
// it itself with perform_define/perform_define_macro. The special forms are
// reached only from anywhere else (an `if` branch, an argument), so they
// check the form, to report a malformed one as such, then panic.

Value *check_define_args(GC *gc, Value *args) {
    // (define name value)
    expect_arity("define", args, 2);
    reject_field_binding(list_head(args));
    reject_literal_binding(list_head(args));
    reject_special_form_binding(list_head(args));
    reject_spread_name(gc, "define", list_head(args));
    if (list_head(args)->type != TYPE_SYMBOL) {
        Value *name = list_head(args);
        // (define (f x) ...) is Scheme's function shorthand; point at `fn`.
        if (name->type == TYPE_CONS && list_head(name)->type == TYPE_SYMBOL) {
            char hint[REPR_SHORT_MAX + 64];
            snprintf(hint, sizeof hint, "to define a function, write `(fn %s (...) ...)`",
                     repr_of(gc, list_head(name)));
            lyra_panic_with_hint(hint, "define expects a symbol as its name, but got %s", repr_of(gc, name));
        }
        lyra_panic("define expects a symbol as its name, but got %s", repr_of(gc, name));
    }
    reject_throwaway_name("define", "define", list_head(args));
    return list_head(args);
}

Value *check_define_macro_args(GC *gc, Value *args) {
    expect_arity("define-macro", args, 2);
    reject_field_binding(list_head(args));
    reject_literal_binding(list_head(args));
    reject_special_form_binding(list_head(args));
    reject_spread_name(gc, "define-macro", list_head(args));
    if (list_head(args)->type != TYPE_SYMBOL) {
        lyra_panic("define-macro expects a symbol as its name, but got %s",
                   repr_of(gc, list_head(args)));
    }
    reject_throwaway_name("define-macro", "define", list_head(args));
    return list_head(args);
}

Value *perform_define(GC *gc, Closure *closure, Value *args, bool top_level) {
    Value *name = check_define_args(gc, args);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, args);
    if (top_level) {
        module_note_definition(gc, closure, name);
    }
    Value *definition = list_index(args, 1);
    Value *value = eval_s_expr(gc, closure, definition);
    // The function's name, for messages (value.h), if this `define` made it. Any
    // other expression may give a function made elsewhere, and this may be only
    // one of its names. A gensym isn't a name the user knows.
    if (definition->type == TYPE_CONS && !is_nil(definition) && symbol_is(list_head(definition), "lambda") &&
        value->type == TYPE_FUNCTION && symbol_is_interned(name)) {
        value->data.as_function->name = name->data.as_symbol;
    }
    if (top_level) {
        set_var(gc, closure, name->data.as_symbol, value);
    } else {
        set_local(gc, closure, name->data.as_symbol, value);  // a body's local (#341)
    }
    gc_root_restore(gc, roots);
    // Return the defined value
    return value;
}

Value *perform_define_macro(GC *gc, Closure *closure, Value *args, bool top_level) {
    Value *name_symbol = check_define_macro_args(gc, args);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, args);
    if (top_level) {
        module_note_definition(gc, closure, name_symbol);
    }
    UT_string *name = name_symbol->data.as_symbol;
    Value *function = eval_s_expr(gc, closure, list_index(args, 1));

    // Convert function to macro
    Value *macro_value = NULL;
    if (function && function->type == TYPE_FUNCTION) {
        Callable *func_callable = function->data.as_function;
        if (func_callable->type == DERIVED_FUNCTION) {
            // Create a derived macro from the derived function
            GC_ROOT(gc, function);
            macro_value = make_derived_macro(gc, func_callable->data.as_derived);
        }
    }

    if (!macro_value) {
        GC_ROOT(gc, function);
        lyra_panic("define-macro expects a function, but got %s",
                   repr_of(gc, function ? function : NIL));
    }
    macro_value->data.as_macro->name = name;  // for messages (value.h)

    set_var(gc, closure, name, macro_value);
    gc_root_restore(gc, roots);

    // Return the defined macro
    return macro_value;
}

#define DEFINITION_PLACE "only allowed at the top level of a body or a file, not inside an expression"

Value *intrinsic_define(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    check_define_args(gc, args);
    lyra_panic_with_hint("to bind a name inside an expression, use `let`", "define is " DEFINITION_PLACE);
}

Value *intrinsic_define_macro(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    check_define_macro_args(gc, args);
    lyra_panic("define-macro is " DEFINE_MACRO_PLACE);  // the expander reports it first
}

Value *intrinsic_and(GC *gc, Closure *closure, Value *args) {
    if (is_nil(args)) {
        return TRUE;
    }

    // Every operand but the last: the first falsy one is the result, as is
    // (`false` or `nil`, as in Python and JS -- decided on #48).
    while (!is_nil(list_tail(args))) {
        Value *value = eval_s_expr(gc, closure, list_head(args));
        if (!is_truthy(value)) {
            return value;
        }
        args = list_tail(args);
    }

    // The last operand's value is the result whatever it is, so it's in
    // tail position.
    return eval_tail(gc, closure, list_head(args));
}

Value *intrinsic_or(GC *gc, Closure *closure, Value *args) {
    if (is_nil(args)) {
        return FALSE;
    }

    // Every operand but the last: the first truthy one is the result.
    while (!is_nil(list_tail(args))) {
        Value *value = eval_s_expr(gc, closure, list_head(args));
        if (is_truthy(value)) {
            return value;
        }
        args = list_tail(args);
    }

    // The last operand's value is the result whatever it is, so it's in
    // tail position.
    return eval_tail(gc, closure, list_head(args));
}

Value *intrinsic_begin(GC *gc, Closure *closure, Value *args) {
    // (begin expr1 expr2 expr3 ...) - evaluate expressions in sequence, return last
    // Does NOT create a new scope. The last expression is in tail position.
    return eval_body_tail(gc, closure, args);
}

// Pattern matching macro: (match expr (pattern1 body1) (pattern2 body2) ...)
// Evaluates expr once, then tries each pattern in order
// Returns the body of the first matching pattern with variables bound
// Pattern matching rules:
// - Literal quoted values ('foo, 42, etc.) match equal values
// - Value patterns ,expr evaluate expr in match's enclosing scope and match
//   values equal to the result (same equality as literals); they bind nothing
// - Symbol '_' matches anything (wildcard, not bound)
// - A rest pattern *name, read as (%spread name), matches the remaining list
//   elements (variadic); alone, it matches any list
// - Other symbols match anything (variable binding)
// - Lists match lists of same structure recursively
// An upper bound on the names `pattern` binds (every symbol in it, even `_`
// and quoted ones): the inline slots its clause's frame gets. Undercounting
// would only spill bindings into the frame's hash table.
static size_t pattern_symbol_count(Value *pattern) {
    if (pattern->type == TYPE_SYMBOL) {
        return 1;
    }
    size_t count = 0;
    if (pattern->type == TYPE_CONS) {
        for (Value *p = pattern; !is_nil(p); p = list_tail(p)) {
            count += pattern_symbol_count(list_head(p));
        }
    }
    return count;
}

static void check_pattern_unique(Value *pattern);
static void walk_pattern_names(Value *pattern, NameVisitor visit, void *ctx);
static void check_pattern_spreads(GC *gc, Value *pattern);

Value *intrinsic_match(GC *gc, Closure *closure, Value *args) {
    int argc = list_length(args);
    if (argc < 2) {
        lyra_panic("match expects an expression and at least one clause, but got %d %s", argc, plural_args(argc));
    }

    // Reject a pattern that repeats a name before anything is evaluated or
    // tried, whether or not that clause would be reached.
    for (Value *c = list_tail(args); !is_nil(c); c = list_tail(c)) {
        Value *clause = list_head(c);
        if (clause->type == TYPE_CONS && !is_nil(clause)) {
            check_pattern_spreads(gc, list_head(clause));
            check_pattern_unique(list_head(clause));
            walk_pattern_names(list_head(clause), reject_reserved_key, NULL);
        }
    }

    // First argument is the expression to match (unevaluated)
    Value *expr = list_head(args);

    // Evaluate the expression once in the current closure
    Value *value = eval_s_expr(gc, closure, expr);
    if (value == NULL) {
        lyra_panic("internal error: the expression of a match evaluated to no value");
    }
    // Value patterns evaluate code, and binding allocates
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, value);

    // Rest of arguments are match clauses: ((pattern) body)
    Value *clauses = list_tail(args);

    // Try each clause in order
    for (Value *clause_list = clauses; !is_nil(clause_list); clause_list = list_tail(clause_list)) {
        Value *clause = list_head(clause_list);

        // Each clause should be a list: (pattern body...)
        if (clause->type != TYPE_CONS || is_nil(clause)) {
            lyra_panic("match expects each clause to be `(pattern body ...)`, but got %s", repr_of(gc, clause));
        }

        // Extract pattern - it's the first element of the clause
        Value *pattern = list_head(clause);

        // Check if pattern matches
        if (pattern_matches_impl(gc, closure, pattern, value)) {
            // Pattern matches! Bind variables and evaluate body
            // Create a new closure for the bindings
            Closure *match_closure = make_frame(gc, closure, pattern_symbol_count(pattern));
            GC_ROOT(gc, match_closure);

            // Bind pattern variables
            pattern_bind_vars(gc, match_closure, pattern, value);

            // Evaluate body (rest of clause after pattern), a body like a
            // `let`'s that may define names (#121); its last form is in
            // tail position.
            size_t local_count = 0;
            Value *locals = scan_clause_body(gc, match_closure, list_tail(clause), &local_count);
            gc_root_restore(gc, roots);
            return eval_scoped_body(gc, match_closure, list_tail(clause), locals, true);
        }
    }

    // No pattern matched
    lyra_panic("match: no pattern matched %s", repr_of(gc, value));
}

// If `pattern` is a (unquote expr) or (unquote-splicing expr) form, returns
// the form's head symbol name; otherwise NULL.
static const char *pattern_unquote_kind(Value *pattern) {
    if (pattern->type != TYPE_CONS || is_nil(pattern)) return NULL;
    Value *head = list_head(pattern);
    if (symbol_is(head, "unquote")) return "unquote";
    if (symbol_is(head, "unquote-splicing")) return "unquote-splicing";
    return NULL;
}

// The names `pattern` binds, mirroring pattern_bind_vars: `_` and `*_` bind
// nothing, `*rest` binds `rest`, value patterns (,expr) and quoted literals
// bind nothing. Rest patterns have been checked (check_pattern_spreads).
static void walk_pattern_names(Value *pattern, NameVisitor visit, void *ctx) {
    if (pattern_unquote_kind(pattern) != NULL) {
        return;
    }
    if (reader_is_spread(pattern)) {
        pattern = list_index(pattern, 1);  // the rest name
    }
    if (pattern->type == TYPE_SYMBOL) {
        if (symbol_is(pattern, "_")) {
            return;
        }
        UT_string *key = pattern->data.as_symbol;
        visit(utstring_body(key), utstring_len(key), ctx);
        return;
    }
    if (pattern->type != TYPE_CONS || is_nil(pattern)) {
        return;
    }
    if (symbol_is(list_head(pattern), "quote") && list_length(pattern) == 2) {
        return;  // standalone quoted literal
    }
    for (Value *p = pattern; !is_nil(p); p = list_tail(p)) {
        Value *element = list_head(p);
        if (element->type == TYPE_CONS && !is_nil(element) && symbol_is(list_head(element), "quote")) {
            continue;  // quoted literal element
        }
        walk_pattern_names(element, visit, ctx);
    }
}

// Panic unless every rest pattern `*x` in `pattern` names a symbol (#295):
// `*true` is a literal, as in a parameter list (spread_binding_name). The
// same walk as walk_pattern_names.
static void check_pattern_spreads(GC *gc, Value *pattern) {
    if (pattern_unquote_kind(pattern) != NULL) {
        return;
    }
    if (reader_is_spread(pattern)) {
        spread_binding_name(gc, pattern, "pattern");
        return;
    }
    if (pattern->type != TYPE_CONS || is_nil(pattern)) {
        return;
    }
    if (symbol_is(list_head(pattern), "quote") && list_length(pattern) == 2) {
        return;  // standalone quoted literal
    }
    for (Value *p = pattern; !is_nil(p); p = list_tail(p)) {
        Value *element = list_head(p);
        if (element->type == TYPE_CONS && !is_nil(element) && symbol_is(list_head(element), "quote")) {
            continue;  // quoted literal element
        }
        check_pattern_spreads(gc, element);
    }
}

// Panic if `pattern` binds any name twice (`_` may repeat; `,x` value
// patterns are the way to ask for equality).
static void check_pattern_unique(Value *pattern) {
    UniqueCheck check = {walk_pattern_names, pattern, "match pattern"};
    walk_pattern_names(pattern, check_name_once, &check);
}

// The constructor `pattern` is for, if it is a constructor pattern: the
// expander has put the constructor in place of its name (eval/body.c), and
// checked that there is a pattern for each field.
static const Variant *pattern_variant(Value *pattern) {
    return pattern->type == TYPE_CONS && !is_nil(pattern) ? constructor_variant(list_head(pattern)) : NULL;
}

static bool plain_pattern_matches(GC *gc, Closure *closure, Value *pattern, Value *value);

// Helper function to recursively check pattern matching.
// `closure` is match's enclosing scope, where ,expr value patterns evaluate.
static bool pattern_matches_impl(GC *gc, Closure *closure, Value *pattern, Value *value) {
    for (;;) {  // continues with the last field, as in a list, so a long chain takes no stack
        const Variant *variant = pattern_variant(pattern);
        if (variant == NULL) return plain_pattern_matches(gc, closure, pattern, value);
        if (value->type != TYPE_RECORD) return false;
        const Record *record = value->data.as_record;
        if (record->variant->index != variant->index || !record_types_same(record->variant->type, variant->type)) return false;
        if (variant->field_count == 0) return true;
        pattern = list_tail(pattern);
        for (size_t i = 0; i + 1 < variant->field_count; i++, pattern = list_tail(pattern)) {
            if (!pattern_matches_impl(gc, closure, list_head(pattern), record->fields[i])) return false;
        }
        pattern = list_head(pattern);
        value = record->fields[variant->field_count - 1];
    }
}

// pattern_matches_impl for every other pattern, and for the rest of a list
// pattern, whose first element is never taken for a constructor pattern's.
static bool plain_pattern_matches(GC *gc, Closure *closure, Value *pattern, Value *value) {
    // Value pattern: ,expr matches anything equal to expr's value
    const char *unquote_kind = pattern_unquote_kind(pattern);
    if (unquote_kind != NULL) {
        if (strcmp(unquote_kind, "unquote-splicing") == 0) {
            // As `,@x` was written; a hand-written `(unquote-splicing)` as it is
            bool is_shorthand = list_length(pattern) == 2;
            lyra_panic("match: `%s%s` isn't allowed in a pattern", is_shorthand ? ",@" : "",
                       repr_of(gc, is_shorthand ? list_index(pattern, 1) : pattern));
        }
        if (list_length(pattern) != 2) {
            lyra_panic("unquote expects exactly 1 argument, but got %d", list_length(pattern) - 1);
        }
        Value *expected = eval_s_expr(gc, closure, list_index(pattern, 1));
        return values_equal(expected, value);
    }

    // Check if entire pattern is a STANDALONE quoted literal: (quote value)
    // This is different from a list pattern like ((quote foo) bar baz)
    if (pattern->type == TYPE_CONS && !is_nil(pattern) && list_length(pattern) == 2) {
        Value *pattern_head = list_head(pattern);
        if (symbol_is(pattern_head, "quote")) {
            // This is a standalone (quote something) - match the literal value
            Value *literal = list_index(pattern, 1);
            return values_equal(literal, value);
        }
    }

    // A rest pattern on its own, `*xs`: the value must be a list (or nil)
    if (reader_is_spread(pattern)) {
        return value->type == TYPE_CONS;
    }

    // A symbol (or the wildcard `_`) matches anything
    if (pattern->type == TYPE_SYMBOL) {
        return true;
    }

    // Nil matches nil
    if (is_nil(pattern)) {
        return is_nil(value);
    }

    // List patterns
    if (pattern->type == TYPE_CONS) {
        // Value must also be a list
        if (value->type != TYPE_CONS && !is_nil(value)) {
            return false;
        }

        // Check if first element of pattern is a quoted symbol (literal match)
        Value *pattern_head = list_head(pattern);
        if (pattern_head->type == TYPE_CONS && !is_nil(pattern_head)) {
            Value *pattern_head_first = list_head(pattern_head);
            if (symbol_is(pattern_head_first, "quote")) {
                // This is a quoted value - an element must be there (a
                // missing one isn't `'()`, #366) and match exactly
                if (is_nil(value) || !values_equal(list_index(pattern_head, 1), list_head(value))) {
                    return false;
                }

                // Continue matching the rest
                return plain_pattern_matches(gc, closure, list_tail(pattern), list_tail(value));
            }
        }

        // A rest pattern, `*rest`, matches the rest of the list, and must be last
        if (reader_is_spread(pattern_head)) {
            if (!is_nil(list_tail(pattern))) {
                lyra_panic("match: the rest pattern `*%s` must come last",
                           repr_of(gc, spread_operand(pattern_head)));
            }
            // Value must be a list (already checked above)
            return true;
        }

        // Regular list matching - both must have same structure
        if (is_nil(value)) {
            return false;  // Pattern has elements but value is empty
        }

        // Recursively match head and tail
        if (!pattern_matches_impl(gc, closure, pattern_head, list_head(value))) {
            return false;
        }

        return plain_pattern_matches(gc, closure, list_tail(pattern), list_tail(value));
    }

    // Literal values (int, float, string, boolean) must match exactly
    return values_equal(pattern, value);
}

static void bind_plain_pattern(GC *gc, Closure *closure, Value *pattern, Value *value);

// Helper to bind variables from pattern to values
// This is called after pattern_matches_impl returns true
static void pattern_bind_vars(GC *gc, Closure *closure, Value *pattern, Value *value) {
    for (const Variant *variant; (variant = pattern_variant(pattern)) != NULL;) {
        if (variant->field_count == 0) return;
        const Record *record = value->data.as_record;
        pattern = list_tail(pattern);
        for (size_t i = 0; i + 1 < variant->field_count; i++, pattern = list_tail(pattern)) {
            pattern_bind_vars(gc, closure, list_head(pattern), record->fields[i]);
        }
        pattern = list_head(pattern);
        value = record->fields[variant->field_count - 1];
    }
    bind_plain_pattern(gc, closure, pattern, value);
}

static void bind_plain_pattern(GC *gc, Closure *closure, Value *pattern, Value *value) {
    // Value patterns (,expr) don't bind
    if (pattern_unquote_kind(pattern) != NULL) {
        return;
    }

    // Check if entire pattern is a STANDALONE quoted literal - don't bind anything
    if (pattern->type == TYPE_CONS && !is_nil(pattern) && list_length(pattern) == 2) {
        Value *pattern_head = list_head(pattern);
        if (symbol_is(pattern_head, "quote")) {
            // Standalone quoted literal - no binding
            return;
        }
    }

    // A rest pattern on its own, `*xs`, binds `xs` to the whole (list) value
    if (reader_is_spread(pattern)) {
        pattern = list_index(pattern, 1);
    }

    // Wildcard and literal patterns don't bind
    if (pattern->type == TYPE_SYMBOL) {
        if (symbol_is(pattern, "_")) {
            return;  // Wildcard - don't bind
        }
        // Regular symbol - bind variable
        set_local(gc, closure, pattern->data.as_symbol, value);
        return;
    }

    // Nil and literals don't bind
    if (is_nil(pattern) || pattern->type == TYPE_INT || pattern->type == TYPE_FLOAT ||
        pattern->type == TYPE_STRING || pattern->type == TYPE_BOOLEAN) {
        return;
    }

    // List patterns - recursively bind
    if (pattern->type == TYPE_CONS) {
        Value *pattern_head = list_head(pattern);

        // Handle quoted literals - don't bind
        if (pattern_head->type == TYPE_CONS && !is_nil(pattern_head)) {
            Value *pattern_head_first = list_head(pattern_head);
            if (symbol_is(pattern_head_first, "quote")) {
                // Skip the literal, continue with rest
                bind_plain_pattern(gc, closure, list_tail(pattern), list_tail(value));
                return;
            }
        }

        // A rest pattern, `*rest`, binds the rest of the list (`*_` nothing)
        if (reader_is_spread(pattern_head)) {
            Value *name = list_index(pattern_head, 1);
            if (!symbol_is(name, "_")) {
                set_local(gc, closure, name->data.as_symbol, value);
            }
            return;  // Variadic is last, no more to bind
        }

        // Regular list - bind head and continue with tail
        if (!is_nil(value)) {
            pattern_bind_vars(gc, closure, pattern_head, list_head(value));
            bind_plain_pattern(gc, closure, list_tail(pattern), list_tail(value));
        }
    }
}

// ---- dict ----

static Value *eval_checked(GC *gc, Closure *closure, const char *name, Value *expr) {
    Value *v = eval_s_expr(gc, closure, expr);
    if (v == NULL) lyra_panic("internal error: %s evaluated %s to no value", name, repr_of(gc, expr));
    return v;
}

Value *intrinsic_dict(GC *gc, Closure *closure, Value *args) {
    // (dict (key-expr value-expr) ...): a special form, since its arguments
    // are pairs to evaluate, not calls. A repeated key keeps its last value.
    ChampNode *root = champ_empty(CHAMP_DICT_STRIDE);
    Value *key = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, root);
    GC_ROOT(gc, key);
    for (; !is_nil(args); args = list_tail(args)) {
        Value *pair = list_head(args);
        if (reader_is_spread(pair)) {
            // Not a function call, so `*pairs` doesn't spread (#295)
            lyra_panic("dict expects `(key value)` pairs, but got `*%s`",
                       repr_of(gc, spread_operand(pair)));
        }
        if (pair->type != TYPE_CONS || reader_is_field_read(pair) || list_length(pair) != 2) {
            lyra_panic("dict expects `(key value)` pairs, but got %s", repr_of(gc, pair));
        }
        key = eval_checked(gc, closure, "dict", list_index(pair, 0));
        Value *value = eval_checked(gc, closure, "dict", list_index(pair, 1));
        root = champ_insert(gc, root, key, value, checked_hash(gc, "dict", "dict key", key));
    }
    gc_root_restore(gc, roots);
    return make_dict(gc, root);
}
