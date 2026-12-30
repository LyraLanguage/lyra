#include <math.h>
#include "builtins/intrinsics.h"
#include "builtins/intrinsics_record.h"
#include "eval/eval.h"
#include "eval/closure.h"
#include "eval/call.h"
#include "eval/body.h"
#include "builtins/module.h"
#include "reader/parser.h"
#include "types/repr.h"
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
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "platform/platform_dir.h"
#include "platform/platform_file.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "cli/program_args.h"

// Enable debug output with -DDEBUG_LAMBDA
#ifdef DEBUG_LAMBDA
#define DEBUG_LAMBDA_PRINT(...) fprintf(stderr, __VA_ARGS__)
#else
#define DEBUG_LAMBDA_PRINT(...) ((void)0)
#endif

// Forward declarations for pattern matching helpers
static bool pattern_matches_impl(GC *gc, Closure *closure, Value *pattern, Value *value);
static void pattern_bind_vars(GC *gc, Closure *closure, Value *pattern, Value *value);

// Argument validation helpers (defined below, before the arithmetic intrinsics)
static void expect_arity(const char *name, Value *args, int n);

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
        lyra_panic("invalid rest %s *%s: a rest %s is a name", what,
                   utstring_body(repr(gc, name)), what);
    }
    return name;
}

// Panic if the name `name` given to the binding form `form` is a spread
// (`(define *x 1)`): only a parameter list or a pattern collects (#295).
static void reject_spread_name(GC *gc, const char *form, Value *name) {
    if (reader_is_spread(name)) {
        lyra_panic("%s can't bind *%s: a spread can only be a function call's argument, or a "
                   "rest parameter or pattern", form, utstring_body(repr(gc, spread_operand(name))));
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
            lyra_panic("improper parameter list: %s", utstring_body(repr(gc, params)));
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
                lyra_panic("variadic parameter *%s must be the last parameter",
                           utstring_body(repr(gc, name)));
            }
            // The marker shares the symbol's key, an uninterned one's serial included
            Value *variadic_marker = make_variadic_marker(gc, name->data.as_symbol);
            list_push(gc, variadic_marker, &processed_params);
            seen_variadic = true;
        } else if (param->type == TYPE_CONS && !is_nil(param)) {
            // Destructuring pattern - process and add to params
            if (seen_variadic) {
                lyra_panic("no parameters allowed after variadic parameter");
            }
            // Recursively process the destructuring pattern
            Value *processed_pattern = process_params(gc, param);
            // Note: processed_pattern could be NIL (empty list) which is valid
            list_push(gc, processed_pattern, &processed_params);
        } else if (param->type == TYPE_SYMBOL) {
            // A plain name, even one spelled with a leading `*` (`@"*x"`, or
            // `*` itself): only the reader's spread form is a rest parameter
            if (seen_variadic) {
                lyra_panic("no parameters allowed after variadic parameter");
            }
            list_push(gc, param, &processed_params);
        } else {
            reject_literal_binding(param);
            lyra_panic("invalid parameter: %s", utstring_body(repr(gc, param)));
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
        lyra_panic("lambda expects a parameter list");
    }

    if (reader_is_spread(list_head(args))) {
        // `(lambda *xs ...)` would otherwise be the two parameters `%spread` and `xs`
        const char *name = utstring_body(repr(gc, spread_operand(list_head(args))));
        lyra_panic("lambda expects a parameter list, but got *%s: write (*%s) to collect every argument",
                   name, name);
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
    lyra_panic("let expects %s, but got %s%s", what, spread ? "*" : "",
               utstring_body(repr(gc, spread ? spread_operand(form) : form)));
}

void check_let_args(GC *gc, Value *args) {
    if (is_nil(args)) {
        lyra_panic("let expects a list of bindings");
    }
    Value *bindings = list_head(args);
    if (bindings->type != TYPE_CONS || reader_is_spread(bindings)) {
        panic_let_expects(gc, "a list of bindings", bindings);
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, args);
    for (Value *b = bindings; !is_nil(b); b = list_tail(b)) {
        Value *binding = list_head(b);
        if (binding->type != TYPE_CONS || reader_is_spread(binding) || list_length(binding) != 2) {
            panic_let_expects(gc, "each binding to be (name value)", binding);
        }
        SrcLoc saved = srcpos_current;
        note_position(binding);
        Value *name = list_head(binding);
        reject_literal_binding(name);
        reject_spread_name(gc, "let", name);
        if (name->type == TYPE_CONS) {
            // A destructuring pattern, as in a parameter list
            walk_param_names(process_params(gc, name), reject_reserved_key, NULL);
        } else if (name->type != TYPE_SYMBOL) {
            panic_let_expects(gc, "each binding to be (name value)", binding);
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
        assign_args(gc, frame, params, list_append(gc, value, NIL));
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
    lyra_panic("unquote (,) used outside a quasiquote template");
}

Value *intrinsic_unquote_splicing(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    (void)args;
    lyra_panic("unquote-splicing (,@) used outside a quasiquote template");
}

Value *intrinsic_if(GC *gc, Closure *closure, Value *args) {
    // (if condition then-expr else-expr)
    // args->car = condition
    // args->cdr->car = then-expr
    // args->cdr->cdr->car = else-expr (optional)

    int arg_count = list_length(args);
    if (arg_count != 2 && arg_count != 3) {
        lyra_panic("if expects a condition, a then-branch and an optional else-branch, but got %d arguments",
                   arg_count);
    }

    Value *condition = eval_s_expr(gc, closure, list_head(args));

    // Both branches are in tail position.
    if (is_truthy(condition)) {
        // Evaluate then branch
        return eval_tail(closure, list_index(args, 1));
    } else if (list_index(args, 2)) {
        // Evaluate else branch if it exists
        return eval_tail(closure, list_index(args, 2));
    } else {
        // No else branch, return nil
        return NIL;
    }
}

// `_` is a throwaway: it can't be read, so naming a definition `_` is an
// error too (checked before the value is evaluated).
static void reject_throwaway_name(const char *form, const char *verb, Value *name) {
    if (is_throwaway_param(name)) {
        lyra_panic("%s cannot %s `_`: it is a throwaway and cannot be read", form, verb);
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
    reject_literal_binding(list_head(args));
    reject_special_form_binding(list_head(args));
    reject_spread_name(gc, "define", list_head(args));
    if (list_head(args)->type != TYPE_SYMBOL) {
        Value *name = list_head(args);
        // (define (f x) ...) is Scheme's function shorthand; point at `fn`.
        if (name->type == TYPE_CONS && list_head(name)->type == TYPE_SYMBOL) {
            lyra_panic("define expects a symbol as its name, but got %s; to define a function, write (fn %s (...) ...)",
                       utstring_body(repr(gc, name)), utstring_body(list_head(name)->data.as_symbol));
        }
        lyra_panic("define expects a symbol as its name, but got %s", utstring_body(repr(gc, name)));
    }
    reject_throwaway_name("define", "define", list_head(args));
    return list_head(args);
}

Value *check_define_macro_args(GC *gc, Value *args) {
    expect_arity("define-macro", args, 2);
    reject_literal_binding(list_head(args));
    reject_special_form_binding(list_head(args));
    reject_spread_name(gc, "define-macro", list_head(args));
    if (list_head(args)->type != TYPE_SYMBOL) {
        lyra_panic("define-macro expects a symbol as its name, but got %s",
                   utstring_body(repr(gc, list_head(args))));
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
    Value *value = eval_s_expr(gc, closure, list_index(args, 1));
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
                   utstring_body(repr(gc, function ? function : NIL)));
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
    lyra_panic("define is " DEFINITION_PLACE "; to bind a name inside one, use `let`");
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
    return eval_tail(closure, list_head(args));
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
    return eval_tail(closure, list_head(args));
}

// An ordinary function: the argument is already evaluated.
Value *intrinsic_not(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    int length = list_length(args);
    if (length != 1) {
        lyra_panic("not expects exactly 1 argument, but got %d", length);
    }
    return boolean_not(truthiness(list_head(args)));
}

// ---- Argument validation helpers --------------------------------------
// Wrong arity and wrong types are programmer errors, so they panic.

static const char *plural_args(int n) {
    return n == 1 ? "argument" : "arguments";
}

// Panic unless `args` has exactly `n` elements.
static void expect_arity(const char *name, Value *args, int n) {
    int got = list_length(args);
    if (got != n) {
        lyra_panic("%s expects exactly %d %s, but got %d", name, n, plural_args(n), got);
    }
}

// The C string the OS needs for a path argument (already checked to be a
// string). A NUL byte can't be represented in a path, and truncating at it
// could name a different file, so it panics: it's always a programmer error.
static const char *path_arg(const char *name, Value *path) {
    UT_string *s = path->data.as_string;
    if (memchr(utstring_body(s), 0, utstring_len(s))) {
        lyra_panic("%s: a path cannot contain a NUL byte", name);
    }
    return utstring_body(s);
}

// Panic unless `v` is an int or a float.
static void expect_number(GC *gc, const char *name, Value *v) {
    if (v->type != TYPE_INT && v->type != TYPE_FLOAT) {
        lyra_panic("%s expects numbers, but got %s", name, utstring_body(repr(gc, v)));
    }
}

// Panic unless `v` is a list (a cons cell or nil).
static void expect_list(GC *gc, const char *name, Value *v) {
    if (v->type != TYPE_CONS) {
        lyra_panic("%s expects a list, but got %s", name, utstring_body(repr(gc, v)));
    }
}

// Panic with "<name> expects <what>, but got <repr of v>". `what` includes
// its article, e.g. "a string path".
LYRA_NORETURN static void panic_expected(GC *gc, const char *name, const char *what, Value *v) {
    lyra_panic("%s expects %s, but got %s", name, what, utstring_body(repr(gc, v)));
}

// Panic with `fmt`, which takes three strings: `name`, then the reprs of `a`
// and `b`. Each repr allocates, so the first stays rooted while the second
// is built (the panic itself drops the root).
LYRA_NORETURN static void panic_with_reprs(GC *gc, const char *fmt, const char *name, Value *a, Value *b) {
    GC_ROOT(gc, b);
    UT_string *a_repr = repr(gc, a);
    GC_ROOT(gc, a_repr);
    UT_string *b_repr = repr(gc, b);
    lyra_panic(fmt, name, utstring_body(a_repr), utstring_body(b_repr));
}

// Lyra floats are never NaN (#17, #218): a float operation whose result would
// be NaN panics instead, naming its operands. `lhs` is the running result
// before the step and `rhs` the operand it met.
static void check_float_result(GC *gc, const char *name, double result, double lhs, Value *rhs) {
    if (!isnan(result)) return;
    Value *lhs_value = make_float(gc, lhs);
    GC_ROOT(gc, lhs_value);
    panic_with_reprs(gc, "%s cannot combine %s and %s: the result is not a number (NaN)", name, lhs_value, rhs);
}

// Two's-complement negation computed in unsigned arithmetic (no signed-overflow
// UB). Converting unsigned back to signed is implementation-defined before C23,
// but wraps (as we need) on gcc, clang and MSVC.
static int64_t wrapping_negate(int64_t n) {
    return (int64_t)(0 - (uint64_t)n);
}

// Shared by + - * : folds `args` left to right. All operands must be the same
// numeric type (all ints or all floats); mixing them panics, since Lyra has no
// implicit conversions (use `int` / `float` to convert explicitly).
// For + and - the first argument is the starting value: 0.0 + -0.0 is 0.0, so
// summing from zero would lose the sign of a negative zero (#368).
// The empty fold is the int identity (0 for +, 1 for *); (-) panics.
// A float step whose result would be NaN (inf - inf, 0.0 * inf) panics.
// With a single argument, - negates it.
// Int arithmetic wraps around in two's complement. It is computed in unsigned
// arithmetic (well-defined modulo 2^64) so signed-overflow UB never happens.
typedef enum { ARITH_ADD, ARITH_SUB, ARITH_MUL } ArithOp;

static Value *arith_fold(GC *gc, const char *name, ArithOp op, Value *args) {
    uint64_t int_result = (op == ARITH_MUL) ? 1 : 0;
    double float_result = 1.0;  // used by * only: + and - start from the first operand
    Value *first_arg = NULL;  // determines the type of the whole fold
    Value *all_args = args;

    for (; !is_nil(args); args = list_tail(args)) {
        Value *arg = list_head(args);
        expect_number(gc, name, arg);

        if (!first_arg) {
            first_arg = arg;
            if (op != ARITH_MUL) {
                if (arg->type == TYPE_FLOAT) float_result = arg->data.as_float;
                else int_result = (uint64_t)arg->data.as_int;
                continue;
            }
        } else if (arg->type != first_arg->type) {
            panic_with_reprs(gc, "%s cannot combine %s and %s: mixed int and float", name, first_arg, arg);
        }

        if (arg->type == TYPE_FLOAT) {
            double operand = arg->data.as_float;
            double before = float_result;
            switch (op) {
                case ARITH_ADD: float_result += operand; break;
                case ARITH_SUB: float_result -= operand; break;
                case ARITH_MUL: float_result *= operand; break;
            }
            check_float_result(gc, name, float_result, before, arg);
        } else {
            uint64_t operand = (uint64_t)arg->data.as_int;
            switch (op) {
                case ARITH_ADD: int_result += operand; break;
                case ARITH_SUB: int_result -= operand; break;
                case ARITH_MUL: int_result *= operand; break;
            }
        }
    }

    if (op == ARITH_SUB && !first_arg) {
        lyra_panic("- expects at least 1 argument, but got 0");
    }
    if (op == ARITH_SUB && is_nil(list_tail(all_args))) {
        // (- x) negates
        if (first_arg->type == TYPE_FLOAT) return make_float(gc, -float_result);
        return make_int(gc, wrapping_negate((int64_t)int_result));
    }

    if (first_arg && first_arg->type == TYPE_FLOAT) return make_float(gc, float_result);
    return make_int(gc, (int64_t)int_result);
}

Value *intrinsic_add(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (+ arg1 arg2 ...)
    return arith_fold(gc, "+", ARITH_ADD, args);
}

Value *intrinsic_sub(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (- arg1 arg2 ...)
    return arith_fold(gc, "-", ARITH_SUB, args);
}

Value *intrinsic_mul(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (* arg1 arg2 ...)
    return arith_fold(gc, "*", ARITH_MUL, args);
}

Value *intrinsic_div(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (/ x) is 1/x; (/ arg1 arg2 ...) -- true division, always produces a float. int/int
    // converts each to float first, rounding one past 2^53 to the nearest; mixed
    // int/float panics.
    if (is_nil(args)) {
        lyra_panic("/ expects at least 1 argument, but got 0");
    }

    Value *first = list_head(args);
    expect_number(gc, "/", first);
    double float_result = (first->type == TYPE_FLOAT) ? first->data.as_float : (double)first->data.as_int;

    // (/ x) is the reciprocal 1/x
    if (is_nil(list_tail(args))) {
        if (float_result == 0.0) {
            lyra_panic("division by zero");
        }
        return make_float(gc, 1.0 / float_result);
    }

    for (args = list_tail(args); !is_nil(args); args = list_tail(args)) {
        Value *arg = list_head(args);
        expect_number(gc, "/", arg);
        if (arg->type != first->type) {
            panic_with_reprs(gc, "%s cannot combine %s and %s: mixed int and float", "/", first, arg);
        }
        double divisor = (arg->type == TYPE_FLOAT) ? arg->data.as_float : (double)arg->data.as_int;
        if (divisor == 0.0) {
            lyra_panic("division by zero");
        }
        double before = float_result;
        float_result /= divisor;
        check_float_result(gc, "/", float_result, before, arg);
    }

    return make_float(gc, float_result);
}

// Shared by divmod, div and mod, so they always agree: check that `args` is
// two ints with a nonzero divisor, and divide, rounding toward negative
// infinity (Python style), so the remainder takes the divisor's sign.
typedef struct { int64_t quot, rem; } FloorDivision;

static FloorDivision floor_divide(GC *gc, const char *name, Value *args) {
    expect_arity(name, args, 2);
    Value *dividend = list_index(args, 0);
    Value *divisor = list_index(args, 1);
    if (dividend->type != TYPE_INT || divisor->type != TYPE_INT) {
        panic_with_reprs(gc, "%s expects integers, but got %s and %s", name, dividend, divisor);
    }
    int64_t a = dividend->data.as_int, b = divisor->data.as_int;
    if (b == 0) {
        lyra_panic("division by zero");
    }
    if (b == -1) {
        // INT64_MIN / -1 and INT64_MIN % -1 are UB in C (and trap on x86). Like
        // + - *, the quotient wraps (to INT64_MIN); the remainder is 0.
        return (FloorDivision){wrapping_negate(a), 0};
    }
    // C truncates toward zero; adjust to floor. This cannot overflow: b != -1,
    // so quot is far from INT64_MIN, and rem and b have opposite signs here.
    FloorDivision d = {a / b, a % b};
    if (d.rem != 0 && ((d.rem < 0) != (b < 0))) {
        d.quot -= 1;
        d.rem += b;
    }
    return d;
}

// `div` and `mod`; `intrinsic_div` is `/`, which gives a float.
Value *intrinsic_floor_div(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (div dividend divisor) => quotient
    return make_int(gc, floor_divide(gc, "div", args).quot);
}

Value *intrinsic_floor_mod(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (mod dividend divisor) => remainder
    return make_int(gc, floor_divide(gc, "mod", args).rem);
}

Value *intrinsic_divmod(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (divmod dividend divisor) => (quotient remainder)
    FloorDivision d = floor_divide(gc, "divmod", args);

    Value *result = list_append(gc, make_int(gc, d.rem), NIL);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    Value *quot_val = make_int(gc, d.quot);
    result = list_append(gc, quot_val, result);
    gc_root_restore(gc, roots);

    return result;
}

Value *intrinsic_eq(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    // (= arg1 arg2)
    expect_arity("=", args, 2);

    Value *first = list_index(args, 0);
    Value *second = list_index(args, 1);

    return values_equal(first, second) ? TRUE : FALSE;
}

typedef enum { CMP_LT, CMP_LE, CMP_GT, CMP_GE } CmpOp;

// Shared by < <= > >=. Exactly two numbers of the same type, two strings
// (compared bytewise) or two values of a type that derives Order.
static Value *compare_numbers(GC *gc, const char *name, CmpOp op, Value *args) {
    expect_arity(name, args, 2);

    Value *a = list_index(args, 0);
    Value *b = list_index(args, 1);
    if (a->type == TYPE_STRING && b->type == TYPE_STRING) {
        int c = string_compare(a, b);
        return (op == CMP_LT ? c < 0 : op == CMP_LE ? c <= 0 : op == CMP_GT ? c > 0 : c >= 0) ? TRUE : FALSE;
    }
    if ((a->type != TYPE_INT && a->type != TYPE_FLOAT) || (b->type != TYPE_INT && b->type != TYPE_FLOAT)) {
        if (a->type == TYPE_RECORD && b->type == TYPE_RECORD) {
            int c = record_order(gc, name, a, b);
            return (op == CMP_LT ? c < 0 : op == CMP_LE ? c <= 0 : op == CMP_GT ? c > 0 : c >= 0) ? TRUE : FALSE;
        }
        panic_with_reprs(gc, "%s expects two numbers or two strings, but got %s and %s", name, a, b);
    }
    if (a->type != b->type) {
        panic_with_reprs(gc, "%s cannot compare %s and %s: mixed int and float", name, a, b);
    }

    bool result;
    if (a->type == TYPE_INT) {
        int64_t x = a->data.as_int, y = b->data.as_int;
        result = op == CMP_LT ? x < y : op == CMP_LE ? x <= y : op == CMP_GT ? x > y : x >= y;
    } else {
        double x = a->data.as_float, y = b->data.as_float;
        result = op == CMP_LT ? x < y : op == CMP_LE ? x <= y : op == CMP_GT ? x > y : x >= y;
    }
    return result ? TRUE : FALSE;
}

Value *intrinsic_lt(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, "<", CMP_LT, args);
}

Value *intrinsic_lt_eq(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, "<=", CMP_LE, args);
}

Value *intrinsic_gt(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, ">", CMP_GT, args);
}

Value *intrinsic_gt_eq(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, ">=", CMP_GE, args);
}

Value *intrinsic_car(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (car list) -- (car nil) is nil
    expect_arity("car", args, 1);
    Value *list = list_index(args, 0);
    expect_list(gc, "car", list);
    return list_head(list);
}

Value *intrinsic_cdr(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (cdr list) -- (cdr nil) is nil
    expect_arity("cdr", args, 1);
    Value *list = list_index(args, 0);
    expect_list(gc, "cdr", list);
    return list_tail(list);
}

Value *intrinsic_cons(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (cons elem list)
    expect_arity("cons", args, 2);
    Value *elem = list_index(args, 0);
    Value *list = list_index(args, 1);
    expect_list(gc, "cons", list);
    return list_append(gc, elem, list);
}

Value *intrinsic_list(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (list *items): always a fresh copy, since `(apply list xs)` passes xs itself as args
    return list_copy(gc, args);
}

Value *intrinsic_apply(GC *gc, Closure *closure, Value *args) {
    // (apply fn arg-list)
    expect_arity("apply", args, 2);
    Value *fn = list_index(args, 0);
    Value *arg_list = list_index(args, 1);
    expect_list(gc, "apply", arg_list);

    // Call the function with the arg list, in apply's own tail position
    if (fn->type == TYPE_FUNCTION) {
        return apply_tail(closure, fn->data.as_function, arg_list);
    } else if (fn->type == TYPE_MACRO) {
        // Macros are compile-time only (#120): there's nothing to apply at
        // run time.
        panic_macro_as_value("apply: ", fn->data.as_macro);
    }

    lyra_panic("apply: not callable: %s", utstring_body(repr(gc, fn)));
}

Value *intrinsic_gensym(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    expect_arity("gensym", args, 0);
    // Fresh uninterned symbol. Its identity, not its name, makes it unique;
    // the numbered print name (G__0, G__1, ...) only keeps expansions readable.
    char name[32];
    snprintf(name, sizeof name, "G__%zu", gc->gensym_counter++);
    return make_uninterned_symbol(gc, name);
}

// (unique), (unique 'name) or (unique "name"): a fresh uninterned symbol,
// equal only to itself. The optional name is only for printing; without one
// the print name is "unique".
Value *intrinsic_unique(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    int argc = list_length(args);
    if (argc > 1) {
        lyra_panic("unique expects at most 1 argument, but got %d", argc);
    }
    if (argc == 0) {
        return make_uninterned_symbol(gc, "unique");
    }
    Value *name = list_head(args);
    if (name->type != TYPE_SYMBOL && name->type != TYPE_STRING) {
        lyra_panic("unique expects a symbol or string name, but got %s", utstring_body(repr(gc, name)));
    }
    // Symbol names never contain NUL (symbol.h), so a string name with one is
    // rejected, as `symbol` does, rather than silently truncated.
    if (name->type == TYPE_STRING &&
        memchr(utstring_body(name->data.as_string), 0, utstring_len(name->data.as_string))) {
        lyra_panic("unique: a symbol name cannot contain a NUL byte");
    }
    // Same field either way; for a symbol, utstring_body stops at an
    // uninterned key's NUL, giving its print name
    return make_uninterned_symbol(gc, utstring_body(name->data.as_string));
}

// (expand-macro-once form) / (expand-macro form): expand without evaluating.
// The macro head is resolved in the caller's closure. Non-macro forms,
// including special forms, come back unchanged.
Value *intrinsic_expand_macro_once(GC *gc, Closure *closure, Value *args) {
    expect_arity("expand-macro-once", args, 1);
    return macroexpand_1(gc, closure, list_head(args), NULL);
}

Value *intrinsic_expand_macro(GC *gc, Closure *closure, Value *args) {
    expect_arity("expand-macro", args, 1);
    return macroexpand(gc, closure, list_head(args), NULL);
}

// Type predicates
Value *intrinsic_is_list(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-list", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_CONS ? TRUE : FALSE;
}

Value *intrinsic_is_int(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-int", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_INT ? TRUE : FALSE;
}

Value *intrinsic_is_float(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-float", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_FLOAT ? TRUE : FALSE;
}

Value *intrinsic_is_boolean(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-boolean", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_BOOLEAN ? TRUE : FALSE;
}

Value *intrinsic_is_string(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-string", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_STRING ? TRUE : FALSE;
}

Value *intrinsic_is_symbol(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-symbol", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_SYMBOL ? TRUE : FALSE;
}

Value *intrinsic_is_function(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-function", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_FUNCTION ? TRUE : FALSE;
}

Value *intrinsic_is_macro(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-macro", args, 1);
    Value *val = list_head(args);
    // Special forms are intrinsic macros underneath; is-macro leaves them to is-special-form (#151).
    return val->type == TYPE_MACRO && val->data.as_macro->type != INTRINSIC_MACRO ? TRUE : FALSE;
}

Value *intrinsic_is_special_form(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-special-form", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_MACRO && val->data.as_macro->type == INTRINSIC_MACRO ? TRUE : FALSE;
}

Value *intrinsic_is_nil(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-nil", args, 1);
    Value *val = list_head(args);
    return is_nil(val) ? TRUE : FALSE;
}

Value *intrinsic_load_file(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (load-file "path.lisp")
    expect_arity("load-file", args, 1);

    Value *filename_val = list_index(args, 0);
    if (filename_val->type != TYPE_STRING) {
        panic_expected(gc, "load-file", "a string filename", filename_val);
    }

    const char *filename = path_arg("load-file", filename_val);

    // Open the file
    FILE *file = platform_fopen_utf8(filename, "rb");
    if (!file) {
        // TODO: result
        printf("load-file: could not open file '%s'\n", filename);
        return NIL;
    }

    // Get file size
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    // Read file contents
    char *buffer = malloc(file_size + 1);
    if (!buffer) {
        fclose(file);
        // TODO: result (or panic? out-of-memory is arguably unrecoverable)
        printf("load-file: memory allocation failed\n");
        return NIL;
    }

    size_t read_size = fread(buffer, 1, file_size, file);
    fclose(file);

    // Create a GC-managed string with every byte read: a NUL in the file is
    // kept (%eval-string then reports it as a syntax error), not a truncation.
    UT_string *contents = gc_alloc_string(gc);
    // load-file loads source, so one leading UTF-8 BOM is skipped (read-file
    // returns the raw bytes).
    size_t bom = source_bom_length(buffer, read_size);
    utstring_bincpy(contents, buffer + bom, read_size - bom);
    free(buffer);

    return make_string(gc, contents);
}

// Whole-file I/O. Provisional: contents and paths are assumed to be UTF-8 with
// no validation, files are opened in binary mode so bytes round-trip exactly,
// and any failure returns nil (unambiguous, since contents are always a
// string). Expected to be replaced by a streaming API.
Value *intrinsic_read_file(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (read-file "path") => contents as a string, or nil on failure
    expect_arity("read-file", args, 1);
    Value *path_val = list_head(args);
    if (path_val->type != TYPE_STRING) {
        panic_expected(gc, "read-file", "a string path", path_val);
    }

    FILE *file = platform_fopen_utf8(path_arg("read-file", path_val), "rb");
    if (!file) {
        return NIL;
    }

    // Read until EOF rather than trusting ftell, which is meaningless on
    // non-regular files (pipes, devices).
    size_t capacity = 4096;
    size_t length = 0;
    char *buffer = malloc(capacity);
    bool ok = buffer != NULL;
    while (ok) {
        if (length == capacity) {
            char *grown = realloc(buffer, capacity * 2);
            if (!grown) {
                ok = false;
                break;
            }
            buffer = grown;
            capacity *= 2;
        }
        size_t n = fread(buffer + length, 1, capacity - length, file);
        length += n;
        if (n == 0) {
            break;
        }
    }
    if (ferror(file)) {
        ok = false;
    }
    fclose(file);
    if (!ok) {
        free(buffer);
        return NIL;
    }

    // bincpy keeps the length, so embedded NUL bytes survive in the string.
    UT_string *contents = gc_alloc_string(gc);
    utstring_bincpy(contents, buffer, length);
    free(buffer);
    return make_string(gc, contents);
}

Value *intrinsic_write_file(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    // (write-file "path" "contents") => true on success, nil on failure
    expect_arity("write-file", args, 2);
    Value *path_val = list_index(args, 0);
    Value *contents_val = list_index(args, 1);
    if (path_val->type != TYPE_STRING) {
        panic_expected(gc, "write-file", "a string path", path_val);
    }
    if (contents_val->type != TYPE_STRING) {
        panic_expected(gc, "write-file", "a string to write", contents_val);
    }

    FILE *file = platform_fopen_utf8(path_arg("write-file", path_val), "wb");
    if (!file) {
        return NIL;
    }
    UT_string *contents = contents_val->data.as_string;
    size_t len = utstring_len(contents);
    bool ok = fwrite(utstring_body(contents), 1, len, file) == len;
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok ? TRUE : NIL;
}

Value *intrinsic_eval_string(GC *gc, Closure *closure, Value *args) {
    // (%eval-string "code" ["name"]): internal (DESIGN.md "Naming"); nothing
    // in the interpreter uses it now, only tests. `name`, a file path, names the source in panic locations
    // (types/srcpos.h, #66); without it the code's positions are unnamed.
    if (list_length(args) < 1) {
        lyra_panic("%%eval-string expects at least 1 argument, but got 0");
    }

    Value *code_val = list_index(args, 0);
    if (code_val->type != TYPE_STRING) {
        panic_expected(gc, "%eval-string", "a string argument", code_val);
    }
    uint16_t source_id = 0;
    if (list_length(args) >= 2) {
        Value *name_val = list_index(args, 1);
        if (name_val->type != TYPE_STRING) {
            lyra_panic("%%eval-string expects a string source name, but got %s",
                       utstring_body(repr(gc, name_val)));
        }
        // utstring_body stops at a NUL; a path can't contain one anyway
        source_id = srcpos_source_id(utstring_body(name_val->data.as_string));
    }

    // The source points into the string's buffer, which `args` (rooted by the
    // evaluator) keeps alive. All of its bytes are read, NULs included (a NUL
    // outside a string literal is a syntax error, not the end).
    UT_string *code = code_val->data.as_string;
    ParseSource src;
    parse_source_init(&src, utstring_body(code), utstring_len(code));
    src.source_id = source_id;

    // Evaluate all expressions in the string
    bool top_level = module_is_top_level(gc, closure);
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);  // held across the next form's parse
    for (;;) {
        ParseStatus status;
        Value *ast = parse_next(gc, &src, &status, false);
        if (status == PARSE_EOF) break;
        // parse_next has returned (and freed its tokens) by now, so
        // panicking here can't leak parser memory. Running out of stack is
        // a parse error only if the text itself nests deeply; otherwise the
        // caller was already deep and it is a stack overflow (#316).
        if (status == PARSE_TOO_DEEP) {
            if (!parse_text_too_deep(&src)) stack_guard_overflow();
            lyra_panic("%%eval-string: parse error: nesting too deep (depth %zu at line %zu)",
                       src.too_deep_depth, src.too_deep_line);
        }
        if (status != PARSE_OK) {
            lyra_panic("%%eval-string: parse error");
        }
        // At a top level its forms are top-level forms, so they may define
        // names; inside a body they are expressions (#121)
        if (top_level) {
            result = eval_top_level(gc, closure, ast);
        } else {
            ast = expand_expression(gc, closure, ast);
            result = eval_s_expr(gc, closure, ast);
        }
        if (result == NULL) {
            gc_root_restore(gc, roots);
            return NIL;
        }
    }

    gc_root_restore(gc, roots);
    return result;
}

// Appends the string form of one `string` argument to `out` (#173): a string
// as is, a symbol's name, an int in decimal, and everything else (floats, booleans,
// nil, lists, dicts, sets, functions, ...) with the same text `repr` gives it.
// Nothing here allocates on the GC heap, so `out` needs no root, and no value
// is refused: `string` and `print` accept every type.
static void append_string_form(UT_string *out, Value *arg) {
    switch (arg->type) {
        case TYPE_STRING:
            utstring_concat(out, arg->data.as_string);
            break;
        case TYPE_SYMBOL:
            utstring_printf(out, "%s", utstring_body(arg->data.as_symbol));
            break;
        case TYPE_INT:
            utstring_printf(out, "%" PRId64, arg->data.as_int);
            break;
        default:
            repr_append(arg, out);
            break;
    }
}

Value *intrinsic_string(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Each argument is converted by the same rules and the results are
    // concatenated:
    // (string) => ""
    // (string 'foo) => "foo"   - symbol to string
    // (string 42) => "42"       - int to string
    // (string "n=" 42 " sym=" 'x) => "n=42 sym=x"
    // (string 1.5 true '(1 "a")) => "1.5true(1 \"a\")"
    UT_string *result = gc_alloc_string(gc);
    for (; !is_nil(args); args = list_tail(args)) {
        append_string_form(result, list_head(args));
    }
    return make_string(gc, result);
}

static FILE *print_stream = NULL;

void intrinsic_set_print_stream(FILE *stream) {
    print_stream = stream;
}

FILE *intrinsic_print_stream(void) {
    return print_stream ? print_stream : stdout;
}

// Shared by print/write: concatenates the args (no separator) to the output
// stream, optionally followed by a newline. A non-string arg is converted with
// `string`'s rules (#173), so everything is built before anything is written.
// A future file-handle variant of write can peel a handle off the front of args here.
static Value *write_strings(GC *gc, Value *args, bool newline) {
    UT_string *text = gc_alloc_string(gc);
    for (Value *p = args; !is_nil(p); p = list_tail(p)) {
        append_string_form(text, list_head(p));
    }
    if (newline) utstring_bincpy(text, "\n", 1);

    FILE *out = print_stream ? print_stream : stdout;
    fwrite(utstring_body(text), 1, utstring_len(text), out);
    fflush(out);
    return NIL;
}

// (print x ...) - like write, plus a trailing newline
Value *intrinsic_print(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return write_strings(gc, args, true);
}

// (write x ...) - no trailing newline
Value *intrinsic_write(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return write_strings(gc, args, false);
}

// (panic "a" "b" ...) - abort evaluation with the concatenated message.
// Like print/write, each argument is converted with `string`'s rules (#193),
// so no argument is refused. The message is the only GC allocation made
// before the panic, and nothing else allocates while it is built, so it
// needs no root.
static UT_string *panic_message_from_args(GC *gc, Value *args) {
    UT_string *message = gc_alloc_string(gc);
    for (Value *p = args; !is_nil(p); p = list_tail(p)) {
        append_string_form(message, list_head(p));
    }
    return message;
}

Value *intrinsic_panic(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    UT_string *message = panic_message_from_args(gc, args);
    lyra_panic_bytes(PANIC_DEFAULT_STATUS, utstring_body(message), utstring_len(message));
}

// (panic-with-status status "a" "b" ...) - like panic, but when the panic
// ends the process (file / -c mode) it exits with `status`, an int in
// 1..255. In the REPL it behaves exactly like panic: the status is ignored.
Value *intrinsic_panic_with_status(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    if (is_nil(args)) {
        lyra_panic("panic-with-status expects at least 1 argument, but got 0");
    }
    Value *status = list_head(args);
    if (status->type != TYPE_INT) {
        panic_expected(gc, "panic-with-status", "an int exit status", status);
    }
    if (status->data.as_int < 1 || status->data.as_int > 255) {
        lyra_panic("panic-with-status exit status must be between 1 and 255, got %" PRId64,
                   status->data.as_int);
    }
    UT_string *message = panic_message_from_args(gc, list_tail(args));
    lyra_panic_bytes((int)status->data.as_int, utstring_body(message), utstring_len(message));
}

// (command-line-args) - a fresh list of strings: the script path ("-c" for
// -c code, "" in the REPL), then the program's arguments.
Value *intrinsic_command_line_args(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    expect_arity("command-line-args", args, 0);
    Value *list = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, list);  // held across each argument's allocations
    for (int i = program_args_count() - 1; i >= 0; i--) {
        const char *arg = program_args_get(i);
        UT_string *s = gc_alloc_string(gc);
        utstring_bincpy(s, arg, strlen(arg));
        list = list_append(gc, make_string(gc, s), list);
    }
    gc_root_restore(gc, roots);
    return list;
}

// (exit) / (exit code) - flush stdout and stderr and end the process with
// `code`, an int defaulting to 0. In the REPL this ends the session.
Value *intrinsic_exit(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    int n = list_length(args);
    if (n > 1) {
        lyra_panic("exit expects at most 1 argument, but got %d", n);
    }
    int status = 0;
    if (n == 1) {
        Value *code = list_head(args);
        if (code->type != TYPE_INT) {
            lyra_panic("exit expects an int exit code, but got %s", utstring_body(repr(gc, code)));
        }
        // The C exit status is an int: cutting a wider one down to it could
        // turn a failure into a 0. #396 may narrow this to 0-255.
        if (code->data.as_int < INT_MIN || code->data.as_int > INT_MAX) {
            lyra_panic("exit status must be between %d and %d, got %" PRId64,
                       INT_MIN, INT_MAX, code->data.as_int);
        }
        status = (int)code->data.as_int;
    }
    lyra_exit(status);
}

Value *intrinsic_begin(GC *gc, Closure *closure, Value *args) {
    // (begin expr1 expr2 expr3 ...) - evaluate expressions in sequence, return last
    // Does NOT create a new scope. The last expression is in tail position.
    return eval_body_tail(gc, closure, args);
}

typedef enum { ROUND_TRUNC, ROUND_FLOOR, ROUND_CEIL, ROUND_AWAY } RoundMode;

// Shared by int/floor/ceiling/round: float -> int with the given rounding.
// Ints pass through. NaN, infinity and out-of-range results panic.
static Value *float_to_int(GC *gc, const char *name, RoundMode mode, Value *args) {
    expect_arity(name, args, 1);
    Value *v = list_head(args);
    if (v->type == TYPE_INT) return v;
    if (v->type != TYPE_FLOAT) {
        lyra_panic("%s expects a number, but got %s", name, utstring_body(repr(gc, v)));
    }
    double f = v->data.as_float;
    switch (mode) {
        case ROUND_TRUNC: f = trunc(f); break;
        case ROUND_FLOOR: f = floor(f); break;
        case ROUND_CEIL:  f = ceil(f); break;
        case ROUND_AWAY:  f = round(f); break;  // ties away from zero
    }
    // The bounds of [-2^63, 2^63) are exactly representable in double (INT64_MAX
    // is not: it would round up to 2^63); the negated comparison also rejects NaN.
    if (!(f >= -9223372036854775808.0 && f < 9223372036854775808.0)) {
        lyra_panic("%s cannot convert %s: out of range", name, utstring_body(repr(gc, v)));
    }
    return make_int(gc, (int64_t)f);
}

Value *intrinsic_int(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (int x): truncate toward zero
    return float_to_int(gc, "int", ROUND_TRUNC, args);
}

Value *intrinsic_truncate(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Alias of int's float -> int behavior
    return float_to_int(gc, "truncate", ROUND_TRUNC, args);
}

Value *intrinsic_floor(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return float_to_int(gc, "floor", ROUND_FLOOR, args);
}

Value *intrinsic_ceiling(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return float_to_int(gc, "ceiling", ROUND_CEIL, args);
}

Value *intrinsic_round(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Ties round away from zero: (round 2.5) => 3, (round -2.5) => -3
    return float_to_int(gc, "round", ROUND_AWAY, args);
}

Value *intrinsic_float(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (float x) => float. Floats pass through; ints convert to the
    // nearest double (ties to even), which is exact up to 2^53.
    expect_arity("float", args, 1);
    Value *v = list_head(args);
    if (v->type == TYPE_FLOAT) return v;
    if (v->type != TYPE_INT) {
        lyra_panic("float expects a number, but got %s", utstring_body(repr(gc, v)));
    }
    return make_float(gc, (double)v->data.as_int);
}

Value *intrinsic_symbol(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Polymorphic symbol constructor:
    // (symbol "foo") => 'foo  - string to symbol

    expect_arity("symbol", args, 1);

    Value *arg = list_index(args, 0);
    UT_string *sym = gc_alloc_string(gc);

    switch (arg->type) {
        case TYPE_STRING:
            if (memchr(utstring_body(arg->data.as_string), 0, utstring_len(arg->data.as_string))) {
                lyra_panic("symbol: a symbol name cannot contain a NUL byte");
            }
            utstring_concat(sym, arg->data.as_string);
            break;
        case TYPE_SYMBOL:
            // Symbol to symbol is identity
            return arg;
        default:
            lyra_panic("symbol: cannot convert %s to a symbol", utstring_body(repr(gc, arg)));
    }

    return make_symbol(gc, sym);
}

Value *intrinsic_list_directory(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (list-directory "path") => list of filenames in directory

    expect_arity("list-directory", args, 1);

    Value *path_val = list_index(args, 0);
    if (path_val->type != TYPE_STRING) {
        panic_expected(gc, "list-directory", "a string path", path_val);
    }

    const char *path = path_arg("list-directory", path_val);

    char **entries = platform_list_directory(path);
    if (!entries) {
        // TODO: result
        printf("list-directory: could not open directory '%s'\n", path);
        return NIL;
    }

    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    for (char **entry = entries; *entry != NULL; entry++) {
        UT_string *filename = gc_alloc_string(gc);
        utstring_printf(filename, "%s", *entry);
        Value *filename_val = make_string(gc, filename);

        list_push(gc, filename_val, &result);
    }
    platform_free_directory_listing(entries);

    gc_root_restore(gc, roots);
    return list_reverse(gc, result);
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
    if (list_length(args) < 2) {
        lyra_panic("match requires at least an expression and one clause");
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
        lyra_panic("match: failed to evaluate expression");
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
            lyra_panic("match: invalid clause %s (expected a list)", utstring_body(repr(gc, clause)));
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
    lyra_panic("match: no pattern matched %s", utstring_body(repr(gc, value)));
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
            lyra_panic("match: ,@ is not allowed in a pattern, but got %s",
                       utstring_body(repr(gc, pattern)));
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
                lyra_panic("match: variadic pattern must be last");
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

