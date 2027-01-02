// Evaluation of Lyra source (src/eval/, the intrinsics and the prelude):
// special forms, macros, quasiquote, recursion, tail calls, frames, `match`,
// spreads, print, file I/O, panics, the stack guard, and the GC under deep and
// long data.
#include <check.h>
#include <stdlib.h>
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "eval/closure.h"
#include "types/value.h"
#include "types/list.h"
#include "types/int.h"
#include "types/boolean.h"
#include "gc/gc.h"
#include "builtins/intrinsics.h"
#include <stdio.h>
#include "eval/call.h"
#include "types/repr.h"
#include "panic/panic.h"
#include "platform/platform_file.h"
#include "panic/stack_guard.h"
#include "panic/exec_context.h"
#include "test_support.h"
#include "types/value_hash.h"
#include "types/value.h"
#include <stdbool.h>
#include <string.h>
#include <wchar.h>
#include <math.h>
#include <float.h>
#include <stdint.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

// Helper to parse and evaluate
static Value* eval_string(GC *gc, Closure *closure, const char *input) {
    Value *parsed = parse(gc, input);
    if (!parsed) return NULL;
    return eval_top_level(gc, closure, parsed);
}

// Evaluate `input` and return what it wrote with `write`/`print` (in a
// static buffer). Counting writes is how a test sees how often something is
// evaluated, now that `define` can't be used as a counter (#121).
static const char *eval_output(GC *gc, Closure *closure, const char *input) {
    static char buf[1024];
    FILE *tmp = tmpfile();
    ck_assert_ptr_nonnull(tmp);
    intrinsic_set_print_stream(tmp);
    eval_string(gc, closure, input);
    intrinsic_set_print_stream(NULL);
    rewind(tmp);
    size_t n = fread(buf, 1, sizeof(buf) - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);
    return buf;
}

// Parse and evaluate `input`, catching a panic instead of letting it reach
// the default handler (which would exit the test process). Returns true if
// evaluation panicked; the message is then available from panic_message().
// On success, *result (may be NULL) receives the value.
//
// Keep ck_assert calls out of the protected region: in Check's no-fork mode
// (Windows) a failed assertion longjmps too, and would skip panic_pop.
static bool eval_panics(GC *gc, Closure *closure, const char *input, Value **result) {
    Value *parsed = parse(gc, input);
    ck_assert_msg(parsed != NULL, "parse failed: %s", input);

    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) == 0) {
        Value *value = eval_top_level(gc, closure, parsed);
        panic_pop(&handler);
        if (result) *result = value;
        return false;
    }
    return true;
}

// Assert that evaluating `input` panics with exactly `expected` as its message.
#define ck_assert_panics(gc, closure, input, expected)                         \
    do {                                                                       \
        bool panicked_ = eval_panics((gc), (closure), (input), NULL);          \
        ck_assert_msg(panicked_, "expected a panic from: %s", (input));        \
        ck_assert_str_eq(panic_message(), (expected));                         \
    } while (0)

START_TEST(test_prelude)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_integer)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "42");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_float)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "3.14");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_FLOAT);
    ck_assert_float_eq(result->data.as_float, 3.14);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_string)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "\"hello\"");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_STRING);
    ck_assert_str_eq(utstring_body(result->data.as_string), "hello");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_add)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(+ 1 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_add_multiple)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(+ 1 2 3 4)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 10);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_sub)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(- 10 3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 7);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_mul)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(* 3 4)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 12);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_div)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(/ 20 4)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_FLOAT);
    ck_assert_float_eq(result->data.as_float, 5.0);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_nested_arithmetic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(+ (* 2 3) (* 4 5))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 26);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quote)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(quote (1 2 3))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quote_symbol)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Quote should return the symbol itself, not evaluate it
    Value *result = eval_string(&gc, closure, "(quote x)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "x");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quote_number)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Quote of a number should return the number
    Value *result = eval_string(&gc, closure, "(quote 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quote_nested)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Quote should preserve nested structure without evaluation
    Value *result = eval_string(&gc, closure, "(quote (+ 1 2))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);

    // First element should be the + symbol, not evaluated
    Value *first = list_index(result, 0);
    ck_assert_int_eq(first->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(first->data.as_symbol), "+");

    // Numbers should be preserved
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 2);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quote_empty_list)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Quote of empty list should return nil
    Value *result = eval_string(&gc, closure, "(quote ())");
    ck_assert_ptr_nonnull(result);
    ck_assert(is_nil(result));

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_define)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define x 42)");
    Value *result = eval_string(&gc, closure, "x");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_if_true)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(if true 10 20)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 10);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_if_false)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(if false 10 20)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 20);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(lambda (x) x)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_FUNCTION);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda_call)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define identity (lambda (x) x))");
    Value *result = eval_string(&gc, closure, "(identity 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda_with_arithmetic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define double (lambda (x) (* x 2)))");
    Value *result = eval_string(&gc, closure, "(double 21)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_closure)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define x 10)");
    eval_string(&gc, closure, "(define add-x (lambda (y) (+ x y)))");
    Value *result = eval_string(&gc, closure, "(add-x 5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 15);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_z_combinator_factorial)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Define Z combinator (call-by-value Y combinator)
    // The extra lambda delays evaluation
    eval_string(&gc, closure,
        "(define Z (lambda (f) "
        "  ((lambda (x) (f (lambda (v) ((x x) v)))) "
        "   (lambda (x) (f (lambda (v) ((x x) v)))))))");

    // Define factorial using Z
    eval_string(&gc, closure,
        "(define factorial "
        "  (Z (lambda (self) "
        "       (lambda (n) "
        "         (if (= n 0) "
        "             1 "
        "             (* n (self (- n 1))))))))");

    // Test factorial(5) = 120
    Value *result = eval_string(&gc, closure, "(factorial 5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 120);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quasiquote_simple)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Quasiquote without unquote is like quote
    Value *result = eval_string(&gc, closure, "`(1 2 3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quasiquote_with_unquote)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define x 42)");

    // Unquote evaluates the expression
    Value *result = eval_string(&gc, closure, "`(1 ,x 3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 42);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_quasiquote_nested)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define x 10)");

    // Nested lists with unquote
    Value *result = eval_string(&gc, closure, "`(+ ,x (+ 1 2))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);

    // First element is symbol +
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    // Second element is 10 (unquoted x)
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 10);
    // Third element is unevaluated list (+ 1 2)
    Value *third = list_index(result, 2);
    ck_assert_int_eq(third->type, TYPE_CONS);
    ck_assert_int_eq(list_length(third), 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_unquote_splicing)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define xs (quote (2 3 4)))");

    // Unquote-splicing splices a list into the template
    Value *result = eval_string(&gc, closure, "`(1 ,@xs 5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 5);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);
    ck_assert_int_eq(list_index(result, 3)->data.as_int, 4);
    ck_assert_int_eq(list_index(result, 4)->data.as_int, 5);

    gc_free_all(&gc);
}
END_TEST

// Assert that evaluating `input` gives a value that `repr` prints as `expected`.
static void assert_eval_repr(GC *gc, Closure *closure, const char *input, const char *expected) {
    Value *result = eval_string(gc, closure, input);
    ck_assert_msg(result != NULL, "evaluation failed: %s", input);
    const char *got = utstring_body(repr(gc, result));
    ck_assert_msg(strcmp(got, expected) == 0, "%s gave %s, expected %s", input, got, expected);
}

// Assert that evaluating `input` gives code which, evaluated in turn in the
// same scope, gives a value that `repr` prints as `expected`.
static void assert_eval_result_repr(GC *gc, Closure *closure, const char *input, const char *expected) {
    size_t roots = gc_root_depth(gc);
    Value *code = eval_string(gc, closure, input);
    ck_assert_msg(code != NULL, "evaluation failed: %s", input);
    GC_ROOT(gc, code);
    Value *result = eval_top_level(gc, closure, code);
    const char *got = utstring_body(repr(gc, result));
    ck_assert_msg(strcmp(got, expected) == 0, "%s then its result gave %s, expected %s", input, got, expected);
    gc_root_restore(gc, roots);
}

// Nested quasiquote tracks depth (#183): only unquotes at the outermost
// template's level are evaluated; inner templates keep theirs.
START_TEST(test_eval_quasiquote_nested_depth)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define x 5)");
    // The inner ,x is at depth 0 (one unquote per quasiquote), the ,(c ...) is not
    assert_eval_repr(&gc, closure, "`(a `(b ,(c ,x)))", "(a (quasiquote (b (unquote (c 5)))))");
    // An inner template with no depth-0 unquote is returned as written
    assert_eval_repr(&gc, closure, "`(a `(b ,x))", "(a (quasiquote (b (unquote x))))");
    // Three levels: only the innermost-written ,x reaches depth 0
    assert_eval_repr(&gc, closure, "`(1 `(2 `(3 ,(4 ,(5 ,x)))))",
                     "(1 (quasiquote (2 (quasiquote (3 (unquote (4 (unquote (5 5)))))))))");
    // `quote` does not change the depth
    assert_eval_repr(&gc, closure, "`(a '(b ,x) `(c ',x))",
                     "(a (quote (b 5)) (quasiquote (c (quote (unquote x)))))");
    // Long-form spellings behave the same as the shorthand
    assert_eval_repr(&gc, closure, "(quasiquote (a (quasiquote (b (unquote (c (unquote x)))))))",
                     "(a (quasiquote (b (unquote (c 5)))))");

    gc_free_all(&gc);
}
END_TEST

// A stray unquote has its own message (#197). It is only an error where
// it isn't in a template (nor a `match` pattern).
START_TEST(test_eval_stray_unquote)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    const char *uq = "unquote (`,`) is only allowed inside a quasiquote template";
    const char *uqs = "unquote-splicing (`,@`) is only allowed inside a quasiquote template";
    eval_string(&gc, closure, "(define x 1)");
    eval_string(&gc, closure, "(define xs '(1 2))");
    ck_assert_panics(&gc, closure, ",x", uq);
    ck_assert_panics(&gc, closure, ",@xs", uqs);
    ck_assert_panics(&gc, closure, "(unquote x)", uq);
    ck_assert_panics(&gc, closure, "(unquote-splicing xs)", uqs);
    // Inside a function body
    ck_assert_panics(&gc, closure, "((lambda (y) ,y) 1)", uq);
    ck_assert_panics(&gc, closure, "((lambda (y) (list 1 ,@y)) xs)", uqs);
    // A quoted list is not evaluated, so its unquote is just data
    assert_eval_repr(&gc, closure, "'(,x)", "((unquote x))");
    // Left over from a too-deep unquote, it is data until evaluated by itself
    assert_eval_repr(&gc, closure, "`(a `(b ,x))", "(a (quasiquote (b (unquote x))))");
    // An unquote inside an unquote's argument is not in a template
    ck_assert_panics(&gc, closure, "`(a ,(list ,x))", uq);
    // Special forms' names are reserved (#399)
    ck_assert_panics(&gc, closure, "(define unquote (lambda (v) (+ v 100)))",
                     "`unquote` is a special form and can't be bound");

    gc_free_all(&gc);
}
END_TEST

// R7RS 4.2.8's quasiquote examples, in Lyra syntax. Lyra prints the forms
// long-hand, so `(b ,x) is (quasiquote (b (unquote x))).
START_TEST(test_eval_quasiquote_r7rs_examples)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // `(a `(b ,(+ 1 2) ,(foo ,(+ 1 3) d) e) f) => (a `(b ,(+ 1 2) ,(foo 4 d) e) f)
    assert_eval_repr(&gc, closure, "`(a `(b ,(+ 1 2) ,(foo ,(+ 1 3) d) e) f)",
                     "(a (quasiquote (b (unquote (+ 1 2)) (unquote (foo 4 d)) e)) f)");
    // (let ((name1 'x) (name2 'y)) `(a `(b ,,name1 ,',name2 d) e)) => (a `(b ,x ,'y d) e)
    assert_eval_repr(&gc, closure, "(let ((name1 'x) (name2 'y)) `(a `(b ,,name1 ,',name2 d) e))",
                     "(a (quasiquote (b (unquote x) (unquote (quote y)) d)) e)");
    // `(1 `,(+ 1 ,(+ 2 3)) 4) => (1 `,(+ 1 5) 4)
    assert_eval_repr(&gc, closure, "`(1 `,(+ 1 ,(+ 2 3)) 4)",
                     "(1 (quasiquote (unquote (+ 1 5))) 4)");
    // The single-level examples are unchanged
    assert_eval_repr(&gc, closure, "`(list ,(+ 1 2) 4)", "(list 3 4)");
    assert_eval_repr(&gc, closure, "(let ((name 'a)) `(list ,name ',name))", "(list a (quote a))");
    assert_eval_repr(&gc, closure, "`(a ,(+ 1 2) ,@(map '(4 -5 6) (lambda (n) (if (< n 0) (- 0 n) n))) b)", "(a 3 4 5 6 b)");
    assert_eval_repr(&gc, closure, "`(10 5 ,(+ 1 1) ,@(map '(4 3) (lambda (i) (+ 5 i))) 8)",
                     "(10 5 2 9 8 8)");

    gc_free_all(&gc);
}
END_TEST

// ,@ splices only at depth 0; deeper it is kept in the output as written.
START_TEST(test_eval_quasiquote_nested_splicing)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = module_new_program(&gc);  // contexts share its prelude root
    GC_ROOT(&gc, closure);

    eval_string(&gc, closure, "(define xs '(1 2))");
    // Depth 0: spliced
    assert_eval_repr(&gc, closure, "`(a ,@xs b)", "(a 1 2 b)");
    // Depth 1: kept, its argument untouched
    assert_eval_repr(&gc, closure, "`(a `(b ,@xs))", "(a (quasiquote (b (unquote-splicing xs))))");
    // A , inside a depth-1 ,@ reaches depth 0 and is evaluated...
    assert_eval_repr(&gc, closure, "`(a `(b ,@,xs))", "(a (quasiquote (b (unquote-splicing (1 2)))))");
    // ...and so is a ,@ inside a list inside a depth-1 ,@
    assert_eval_repr(&gc, closure, "`(a `(b ,@(c ,@xs)))",
                     "(a (quasiquote (b (unquote-splicing (c 1 2)))))");
    // A depth-0 ,@ as the whole argument of a depth-1 , or ,@ (`,,@` and
    // `,@,@`) gives one such form per element, as in Common Lisp: zero, one
    // or two elements give zero, one or two forms
    eval_string(&gc, closure, "(define none '())");
    eval_string(&gc, closure, "(define one '(p))");
    eval_string(&gc, closure, "(define two '(p q))");
    assert_eval_repr(&gc, closure, "`(a `(b ,,@none c))", "(a (quasiquote (b c)))");
    assert_eval_repr(&gc, closure, "`(a `(b ,,@one c))", "(a (quasiquote (b (unquote p) c)))");
    assert_eval_repr(&gc, closure, "`(a `(b ,,@two c))",
                     "(a (quasiquote (b (unquote p) (unquote q) c)))");
    assert_eval_repr(&gc, closure, "`(a `(b ,@,@none c))", "(a (quasiquote (b c)))");
    assert_eval_repr(&gc, closure, "`(a `(b ,@,@one c))", "(a (quasiquote (b (unquote-splicing p) c)))");
    assert_eval_repr(&gc, closure, "`(a `(b ,@,@two c))",
                     "(a (quasiquote (b (unquote-splicing p) (unquote-splicing q) c)))");
    // Evaluating those inner templates gives CL's results: ,,@ inserts the
    // value of each form, ,@,@ splices the list each form evaluates to
    eval_string(&gc, closure, "(define p 1)");
    eval_string(&gc, closure, "(define q 2)");
    assert_eval_result_repr(&gc, closure, "(car (cdr `(a `(b ,,@two c))))", "(b 1 2 c)");
    assert_eval_result_repr(&gc, closure, "(car (cdr `(a `(b ,,@none c))))", "(b c)");
    eval_string(&gc, closure, "(define two '(ps qs))");
    eval_string(&gc, closure, "(define ps '(10 11))");
    eval_string(&gc, closure, "(define qs '(12))");
    assert_eval_result_repr(&gc, closure, "(car (cdr `(a `(b ,@,@two c))))", "(b 10 11 12 c)");
    // Not in a list, there is nothing to splice the forms into
    ck_assert_panics(&gc, closure, "`(a `,,@two)", "unquote-splicing (`,@`) is only allowed inside a list");
    ck_assert_panics(&gc, closure, "`(a `(b ,,@5))", "unquote-splicing expects a list, but got 5");
    ck_assert_panics(&gc, closure, "`(a `(b (unquote ,@two extra)))",
                     "unquote expects exactly 1 argument, but got 2");
    // Evaluating the inner template later splices at its own depth 0
    eval_string(&gc, closure, "(define env (%make-eval-env))");
    eval_string(&gc, closure, "(%eval '(define ys '(3 4)) env)");
    assert_eval_repr(&gc, closure, "(%eval (car (cdr `(a `(b ,@ys ,,(car xs))))) env)", "(b 3 4 1)");
    // A depth-1 ,@ is not spliced, so it may stand outside a list
    assert_eval_repr(&gc, closure, "`(a `,@xs)", "(a (quasiquote (unquote-splicing xs)))");
    ck_assert_panics(&gc, closure, "`,@xs", "unquote-splicing (`,@`) is only allowed inside a list");

    gc_free_all(&gc);
}
END_TEST

// Arity is checked for quasiquote-family forms at every depth.
START_TEST(test_eval_quasiquote_nested_arity)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "`(a (quasiquote 1 2))", "quasiquote expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "`(a `(b (unquote)))", "unquote expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "`(a `(b (unquote-splicing x y)))",
                     "unquote-splicing expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "`(a `(b ,(unquote)))", "unquote expects exactly 1 argument, but got 0");

    gc_free_all(&gc);
}
END_TEST

// A macro that defines a macro, with the inner template nested in the outer
// one (#183; before it, the inner ,x was evaluated by the outer template).
START_TEST(test_eval_macro_defining_macro)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure,
        "(define-macro def-squarer (lambda (name) "
        "  `(define-macro ,name (lambda (x) `(* ,x ,x)))))");
    eval_string(&gc, closure, "(def-squarer sq)");
    Value *result = eval_string(&gc, closure, "(sq 7)");
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 49);
    assert_eval_repr(&gc, closure, "(expand-macro '(sq (+ 1 2)))", "(* (+ 1 2) (+ 1 2))");

    // The outer macro's argument reaches the inner template through ,',
    // the usual idiom: here the inner macro adds a fixed offset.
    eval_string(&gc, closure,
        "(define-macro def-adder (lambda (name n) "
        "  `(define-macro ,name (lambda (x) `(+ ,x ,',n)))))");
    eval_string(&gc, closure, "(def-adder add10 10)");
    result = eval_string(&gc, closure, "(add10 5)");
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 15);
    assert_eval_repr(&gc, closure, "(expand-macro '(add10 y))", "(+ y 10)");

    // The outer macro's gensym, shared by every expansion of the inner one:
    // ,',g puts the same uninterned symbol in each inner expansion.
    eval_string(&gc, closure,
        "(define-macro def-counter (lambda (name) "
        "  (let ((g (gensym))) "
        "    `(begin (define ,g 0) "
        "            (define-macro ,name (lambda () `(begin (define ,',g (+ ,',g 1)) ,',g)))))))");
    eval_string(&gc, closure, "(def-counter tick)");
    eval_string(&gc, closure, "(tick)");
    result = eval_string(&gc, closure, "(tick)");
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 2);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_fn_macro_simple)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Define identity function using fn macro
    eval_string(&gc, closure, "(fn id (x) x)");

    // Test it
    Value *result = eval_string(&gc, closure, "(id 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_fn_macro_factorial)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Define factorial using fn macro (more convenient than Z combinator)
    eval_string(&gc, closure,
        "(fn factorial (n) "
        "  (if (= n 0) "
        "      1 "
        "      (* n (factorial (- n 1)))))");

    // Test factorial(5) = 120
    Value *result = eval_string(&gc, closure, "(factorial 5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 120);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_variadic_args)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Define function that collects all args into a list
    eval_string(&gc, closure, "(define collect (lambda (*args) args))");

    // Test it
    Value *result = eval_string(&gc, closure, "(collect 1 2 3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda_destructure_simple)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Destructure a pair: (lambda ((a b)) ...)
    eval_string(&gc, closure,
        "(define get-first (lambda ((a b)) a))");
    Value *result = eval_string(&gc, closure, "(get-first '(10 20))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 10);

    eval_string(&gc, closure,
        "(define get-second (lambda ((a b)) b))");
    result = eval_string(&gc, closure, "(get-second '(10 20))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 20);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda_destructure_nested)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Nested destructuring: (lambda ((a (b c))) ...)
    eval_string(&gc, closure,
        "(define extract (lambda ((a (b c))) (cons a (cons b (cons c '())))))");
    Value *result = eval_string(&gc, closure, "(extract '(1 (2 3)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda_destructure_mixed)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Mix destructured and regular params: (lambda (x (a b) y) ...)
    eval_string(&gc, closure,
        "(define mixed (lambda (x (a b) y) (cons x (cons a (cons b (cons y '()))))))");
    Value *result = eval_string(&gc, closure, "(mixed 1 '(2 3) 4)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 4);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);
    ck_assert_int_eq(list_index(result, 3)->data.as_int, 4);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_lambda_destructure_variadic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Destructure with variadic: (lambda ((a *rest)) ...)
    eval_string(&gc, closure,
        "(define get-tail (lambda ((a *rest)) rest))");
    Value *result = eval_string(&gc, closure, "(get-tail '(1 2 3 4 5))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 4);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 3);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 4);
    ck_assert_int_eq(list_index(result, 3)->data.as_int, 5);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eval_apply)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Test apply with list of arguments
    Value *result = eval_string(&gc, closure, "(apply + (quote (1 2 3)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 6);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_foldl)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Test foldl with sum: (foldl lst f acc)
    Value *result = eval_string(&gc, closure, "(foldl (quote (1 2 3 4 5)) + 0)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 15);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_foldr)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Test foldr preserves list order when building with cons
    // (foldr '(1 2 3) cons '()) → (cons 1 (cons 2 (cons 3 '()))) → (1 2 3)
    Value *result = eval_string(&gc, closure,
        "(foldr (quote (1 2 3)) cons (quote ()))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_list_function)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(list 1 (+ 1 1) 3)");
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    result = eval_string(&gc, closure, "(list)");
    ck_assert(is_nil(result));

    // (apply list xs) must not hand back xs itself
    eval_string(&gc, closure, "(define xs (quote (1 2 3)))");
    Value *xs = eval_string(&gc, closure, "xs");
    result = eval_string(&gc, closure, "(apply list xs)");
    ck_assert_ptr_ne(result, xs);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_foldr_argument_order)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // (foldr lst f acc), like foldl; f takes (elem acc). Subtraction is
    // order-sensitive: 1 - (2 - (3 - 0)) = 2.
    ck_assert_int_eq(eval_string(&gc, closure, "(foldr '(1 2 3) - 0)")->data.as_int, 2);
    // The accumulator is the last argument, and is returned for an empty list.
    ck_assert_int_eq(eval_string(&gc, closure, "(foldr '() - 7)")->data.as_int, 7);
    // foldl takes (acc elem): ((0 - 1) - 2) - 3 = -6.
    ck_assert_int_eq(eval_string(&gc, closure, "(foldl '(1 2 3) - 0)")->data.as_int, -6);

    gc_free_all(&gc);
}
END_TEST

// The list comes first (#478). A call in the old order has the function where
// the list goes, and panics by its own name whatever else it holds, so that
// it can't answer silently, least of all when the list is empty.
START_TEST(test_list_first_old_order_panics)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

#define NOT_A_LIST(name, got) name " expects a list as its first argument, but got " got
    const char *lists[] = {"'(1)", "nil", "'()"};
    for (int i = 0; i < 3; i++) {
        char src[128];
        snprintf(src, sizeof src, "(map car %s)", lists[i]);
        ck_assert_panics(&gc, closure, src, NOT_A_LIST("map", "<intrinsic>"));
        snprintf(src, sizeof src, "(filter (lambda (x) x) %s)", lists[i]);
        ck_assert_panics(&gc, closure, src, NOT_A_LIST("filter", "<function>"));
        const char *starts[] = {"0", "nil", "'(2)"};
        for (int j = 0; j < 3; j++) {
            snprintf(src, sizeof src, "(foldl + %s %s)", starts[j], lists[i]);
            ck_assert_panics(&gc, closure, src, NOT_A_LIST("foldl", "<intrinsic>"));
            snprintf(src, sizeof src, "(foldr cons %s %s)", starts[j], lists[i]);
            ck_assert_panics(&gc, closure, src, NOT_A_LIST("foldr", "<intrinsic>"));
        }
    }

    // Not a list, and not a call in the old order either
    ck_assert_panics(&gc, closure, "(map 5 car)", NOT_A_LIST("map", "5"));
    ck_assert_panics(&gc, closure, "(filter \"ab\" car)", NOT_A_LIST("filter", "\"ab\""));
    ck_assert_panics(&gc, closure, "(foldl (dict) car 0)", NOT_A_LIST("foldl", "(dict)"));
    ck_assert_panics(&gc, closure, "(foldr 5 cons nil)", NOT_A_LIST("foldr", "5"));
    ck_assert_panics(&gc, closure, "(reverse 5)", "reverse expects a list, but got 5");
    // A long value is cut, as in the C functions' messages
    ck_assert_panics(&gc, closure, "(map \"0123456789012345678901234567890123456789012345678901234567890123456789"
                     "012345678901234567890123456789\" car)",
                     NOT_A_LIST("map", "\"0123456789012345678901234567890123456789012345678901234567890123456789"
                                "012345..."));
#undef NOT_A_LIST

    // The helpers behind these functions aren't names a program has
    ck_assert_panics(&gc, closure, "walk", "undefined variable: `walk`");
    ck_assert_panics(&gc, closure, "push", "undefined variable: `push`");
    ck_assert_panics(&gc, closure, "refuse", "undefined variable: `refuse`");

    // An empty list is a list: nothing is called, whatever stands for `f`
    assert_eval_repr(&gc, closure, "(list (map nil car) (filter nil car) (reverse nil))", "(() () ())");
    assert_eval_repr(&gc, closure, "(list (foldl nil car 7) (foldr nil car 7))", "(7 7)");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_is_list)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-list '(1 2 3))"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-list nil)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-list '())"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-list 1)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-list \"a\")"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-list 'a)"), FALSE);
    // is-cons is gone, with no alias.
    ck_assert_panics(&gc, closure, "(is-cons '(1))", "undefined variable: `is-cons`");
    ck_assert_panics(&gc, closure, "(is-list)", "is-list expects exactly 1 argument, but got 0");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_is_macro_and_is_special_form)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define-macro twice (lambda (x) `(+ ,x ,x)))");

    // Special forms: special, not macros.
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form if)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form define)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-macro if)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-macro define)"), FALSE);
    // A user macro and a prelude macro: macros, not special forms.
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-macro twice)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form twice)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-macro fn)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form fn)"), FALSE);
    // `let` and the quoting forms too (#399, #182)
    const char *special[] = {"let", "quote", "quasiquote", "unquote", "unquote-splicing"};
    for (size_t i = 0; i < sizeof special / sizeof special[0]; i++) {
        char src[64];
        snprintf(src, sizeof src, "(is-special-form %s)", special[i]);
        ck_assert_ptr_eq(eval_string(&gc, closure, src), TRUE);
        snprintf(src, sizeof src, "(is-macro %s)", special[i]);
        ck_assert_ptr_eq(eval_string(&gc, closure, src), FALSE);
    }
    // Functions and plain values are neither.
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-macro car)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form car)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form 1)"), FALSE);
    ck_assert_panics(&gc, closure, "(is-special-form)", "is-special-form expects exactly 1 argument, but got 0");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_foldl_vs_foldr)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Compare foldl and foldr with cons
    // foldl needs flipped arguments: (lambda (acc x) (cons x acc))
    // This builds list in reverse order
    Value *foldl_result = eval_string(&gc, closure,
        "(foldl (quote (1 2 3)) (lambda (acc x) (cons x acc)) (quote ()))");
    ck_assert_ptr_nonnull(foldl_result);
    ck_assert_int_eq(list_length(foldl_result), 3);
    ck_assert_int_eq(list_index(foldl_result, 0)->data.as_int, 3);
    ck_assert_int_eq(list_index(foldl_result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(foldl_result, 2)->data.as_int, 1);

    // foldr with cons preserves order
    Value *foldr_result = eval_string(&gc, closure,
        "(foldr (quote (1 2 3)) cons (quote ()))");
    ck_assert_ptr_nonnull(foldr_result);
    ck_assert_int_eq(list_length(foldr_result), 3);
    ck_assert_int_eq(list_index(foldr_result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(foldr_result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(foldr_result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_reverse)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *result = eval_string(&gc, closure, "(reverse (quote (1 2 3 4 5)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 5);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 5);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 4);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);
    ck_assert_int_eq(list_index(result, 3)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 4)->data.as_int, 1);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_map)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Map doubling function over list
    Value *result = eval_string(&gc, closure,
        "(map (quote (1 2 3 4 5)) (lambda (x) (* x 2)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 5);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 4);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 6);
    ck_assert_int_eq(list_index(result, 3)->data.as_int, 8);
    ck_assert_int_eq(list_index(result, 4)->data.as_int, 10);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_filter)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Filter even numbers
    eval_string(&gc, closure,
        "(define even? (lambda (n) (= (car (cdr (divmod n 2))) 0)))");
    Value *result = eval_string(&gc, closure,
        "(filter (quote (1 2 3 4 5 6 7 8 9 10)) even?)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 5);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 4);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 6);
    ck_assert_int_eq(list_index(result, 3)->data.as_int, 8);
    ck_assert_int_eq(list_index(result, 4)->data.as_int, 10);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_let_macro)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Test let with multiple bindings
    Value *result = eval_string(&gc, closure,
        "(let ((x 10) (y 20)) (+ x y))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 30);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_gensym)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Test gensym generates unique symbols
    eval_string(&gc, closure, "(define s1 (gensym))");
    eval_string(&gc, closure, "(define s2 (gensym))");
    eval_string(&gc, closure, "(define s3 (gensym))");

    // Verify they're different by checking if they're not equal
    Value *result = eval_string(&gc, closure, "(= s1 s2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert(result->data.as_boolean == false);

    result = eval_string(&gc, closure, "(= s2 s3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert(result->data.as_boolean == false);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_gensym_in_macro)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Define a hygienic macro using gensym
    eval_string(&gc, closure,
        "(define-macro safe-double (lambda (x) "
        "  (define tmp-sym (gensym)) "
        "  `(let ((,tmp-sym ,x)) "
        "     (+ ,tmp-sym ,tmp-sym))))");

    // Test the macro
    Value *result = eval_string(&gc, closure, "(safe-double 21)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

// --- Macro expansion (internal helpers in src/eval/call.c) ---

static const char *expand_repr(GC *gc, Closure *closure, const char *src, bool all_steps, bool *expanded) {
    Value *form = parse(gc, src);
    Value *out = all_steps ? macroexpand(gc, closure, form, expanded)
                           : macroexpand_1(gc, closure, form, expanded);
    ck_assert_ptr_nonnull(out);
    return utstring_body(repr(gc, out));
}

START_TEST(test_macroexpand_1_user_macro)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define-macro twice (lambda (x) `(+ ,x ,x)))");

    bool expanded = false;
    ck_assert_str_eq(expand_repr(&gc, closure, "(twice 5)", false, &expanded), "(+ 5 5)");
    ck_assert(expanded);

    // Arguments are passed unevaluated, exactly as at a real call site
    ck_assert_str_eq(expand_repr(&gc, closure, "(twice (* 2 3))", false, &expanded), "(+ (* 2 3) (* 2 3))");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_macroexpand_leaves_let_alone)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    bool expanded = false;
    ck_assert_str_eq(expand_repr(&gc, closure, "(let ((x 1) (y 2)) (+ x y))", false, &expanded),
                     "(let ((x 1) (y 2)) (+ x y))");
    ck_assert(!expanded);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_macroexpand_does_not_evaluate)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    bool expanded = false;
    ck_assert_str_eq(expand_repr(&gc, closure, "(fn sq (n) (* n n))", false, &expanded),
                     "(define sq ((lambda () (define sq (lambda (n) (* n n))) sq)))");
    ck_assert(expanded);

    // The expansion is a `define`, but it was never evaluated
    ck_assert_panics(&gc, closure, "sq", "undefined variable: `sq`");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_macroexpand_1_leaves_non_macro_forms)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define-macro twice (lambda (x) `(+ ,x ,x)))");

    const char *unchanged[] = {
        "(if true 1 2)",          // special form (intrinsic macro)
        "(lambda (x) x)",         // special form
        "(+ 1 2)",                // function call
        "(undefined-thing 1)",    // unbound head
        "((lambda (x) x) 1)",     // non-symbol head
        "(+ (twice 1) 2)",        // macro only in a subform: not expanded
        "42",
        "foo",
        "()",
    };
    for (size_t i = 0; i < sizeof(unchanged) / sizeof(unchanged[0]); i++) {
        Value *form = parse(&gc, unchanged[i]);
        bool expanded = true;
        Value *out = macroexpand_1(&gc, closure, form, &expanded);
        ck_assert_ptr_eq(out, form);
        ck_assert(!expanded);
        expanded = true;
        out = macroexpand(&gc, closure, form, &expanded);
        ck_assert_ptr_eq(out, form);
        ck_assert(!expanded);
    }

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_macroexpand_repeats_at_head)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define-macro inc (lambda (x) `(+ ,x 1)))");
    eval_string(&gc, closure, "(define-macro inc-via (lambda (x) `(inc ,x)))");

    bool expanded = false;
    ck_assert_str_eq(expand_repr(&gc, closure, "(inc-via 5)", false, &expanded), "(inc 5)");
    ck_assert(expanded);
    ck_assert_str_eq(expand_repr(&gc, closure, "(inc-via 5)", true, &expanded), "(+ 5 1)");
    ck_assert(expanded);

    // Stops at a special form: fn -> (define ...)
    ck_assert_str_eq(expand_repr(&gc, closure, "(fn id (x) x)", true, &expanded),
                     "(define id ((lambda () (define id (lambda (x) x)) id)))");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_macroexpand_resolves_in_caller_closure)
{
    GC gc;
    gc_init(&gc);
    Closure *global = make_closure(&gc, NULL);
    GC_ROOT(&gc, global);
    prelude(&gc, global);
    eval_string(&gc, global, "(define-macro m (lambda (x) `(outer ,x)))");

    // A child scope that shadows `m` with a different macro
    Closure *inner = make_closure(&gc, global);
    GC_ROOT(&gc, inner);
    eval_string(&gc, inner, "(define-macro m (lambda (x) `(inner ,x)))");

    bool expanded = false;
    ck_assert_str_eq(expand_repr(&gc, global, "(m 1)", false, &expanded), "(outer 1)");
    ck_assert_str_eq(expand_repr(&gc, inner, "(m 1)", false, &expanded), "(inner 1)");

    gc_free_all(&gc);
}
END_TEST

// --- expand-macro / expand-macro-once intrinsics (Lyra-level) ---

static const char *eval_repr(GC *gc, Closure *closure, const char *src) {
    Value *result = eval_string(gc, closure, src);
    ck_assert_ptr_nonnull(result);
    return utstring_body(repr(gc, result));
}

// A printed value with its uninterned symbols' serials dropped (test_support.h),
// for tests that check a gensym's name but not how many uninterned symbols
// exist. One buffer: use it once per assertion.
static char no_serials_buf[1024];
#define NO_SERIALS(s) without_serials((s), no_serials_buf, sizeof no_serials_buf)

// --- macro bodies run in the lexical scope of the macro's definition ---

START_TEST(test_macro_body_is_lexically_scoped)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define helper (lambda (x) (+ x 100)))");
    eval_string(&gc, closure, "(define-macro m (lambda (x) (helper x)))");

    // The caller shadows `helper`; the macro body must still see its own.
    Value *result = eval_string(&gc, closure, "((lambda (helper) (m 1)) (lambda (x) 0))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->data.as_int, 101);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_macro_expansion_define_affects_caller)
{
    GC gc;
    gc_init(&gc);
    Closure *global = make_closure(&gc, NULL);
    GC_ROOT(&gc, global);
    prelude(&gc, global);

    eval_string(&gc, global, "(define-macro defzz (lambda (v) `(define zz ,v)))");

    // Expansion is still evaluated in the caller's closure
    Closure *caller = make_closure(&gc, global);
    GC_ROOT(&gc, caller);
    eval_string(&gc, caller, "(defzz 5)");
    UT_string *key;
    utstring_new(key);
    utstring_printf(key, "zz");
    ck_assert_ptr_nonnull(get_var(caller, key));
    ck_assert_ptr_null(get_var(global, key));
    utstring_free(key);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_expand_macro_once_body_is_lexically_scoped)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define helper (lambda (x) `(from-definition ,x)))");
    eval_string(&gc, closure, "(define-macro m (lambda (x) (helper x)))");
    ck_assert_str_eq(
        eval_repr(&gc, closure, "((lambda (helper) (expand-macro-once '(m 1))) (lambda (x) 'from-caller))"),
        "(from-definition 1)");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_expand_macro_1_name_removed)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(expand-macro-1 '(let ((x 1)) x))",
                     "undefined variable: `expand-macro-1`");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro-once '(let ((x 1)) x))"), "(let ((x 1)) x)");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_expand_macro_once_intrinsic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define-macro inc (lambda (x) `(+ ,x 1)))");
    eval_string(&gc, closure, "(define-macro inc-via (lambda (x) `(inc ,x)))");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro-once '(inc-via 5))"), "(inc 5)");
    // Composes: it's a function, so its result can be fed back in
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro-once (expand-macro-once '(inc-via 5)))"), "(+ 5 1)");
    // ...and the form can be computed rather than literal
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro-once (cons 'inc '(7)))"), "(+ 7 1)");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_expand_macro_intrinsic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define-macro inc (lambda (x) `(+ ,x 1)))");
    eval_string(&gc, closure, "(define-macro inc-via (lambda (x) `(inc ,x)))");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro '(inc-via 5))"), "(+ 5 1)");

    // Head-only: a macro call in a subform is left alone
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro '(+ (inc 1) 2))"), "(+ (inc 1) 2)");

    // Stops at a special form, and the expansion is never evaluated
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro '(fn sq (n) (* n n)))"),
                     "(define sq ((lambda () (define sq (lambda (n) (* n n))) sq)))");
    ck_assert_panics(&gc, closure, "sq", "undefined variable: `sq`");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_expand_macro_non_macro_unchanged)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro '(if true 1 2))"), "(if true 1 2)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro-once '(lambda (x) x))"), "(lambda (x) x)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro '(+ 1 2))"), "(+ 1 2)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro '(nope 1))"), "(nope 1)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro 42)"), "42");
    ck_assert_str_eq(eval_repr(&gc, closure, "(expand-macro-once 'foo)"), "foo");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_expand_macro_shows_gensym)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure,
        "(define-macro safe-double (lambda (x) "
        "  (define tmp-sym (gensym)) "
        "  `(let ((,tmp-sym ,x)) (+ ,tmp-sym ,tmp-sym))))");

    // The hygiene machinery is visible in the expansion
    const char *expansion = eval_repr(&gc, closure, "(expand-macro-once '(safe-double 21))");
    ck_assert_str_eq(NO_SERIALS(expansion), "(let ((<unique G__0> 21)) (+ <unique G__0> <unique G__0>))");
    // ...and all three are the same symbol, so they print the same serial
    unsigned serial = 0;
    ck_assert_int_eq(sscanf(expansion, "(let ((<unique G__0 %u> 21))", &serial), 1);
    char same[128];
    snprintf(same, sizeof same, "(let ((<unique G__0 %u> 21)) (+ <unique G__0 %u> <unique G__0 %u>))",
             serial, serial, serial);
    ck_assert_str_eq(expansion, same);
    // ...and expanding really ran the body: the gensym counter moved
    ck_assert_str_eq(NO_SERIALS(eval_repr(&gc, closure, "(gensym)")), "<unique G__1>");


    gc_free_all(&gc);
}
END_TEST

START_TEST(test_not)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // not true => false
    Value *result = eval_string(&gc, closure, "(not true)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // not false => true
    result = eval_string(&gc, closure, "(not false)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    // not of truthy value (non-false) => false
    result = eval_string(&gc, closure, "(not 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // not of nil
    result = eval_string(&gc, closure, "(not nil)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_not_is_a_function)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Every value: not agrees with `if` truthiness (only false and nil are falsy).
    ck_assert_ptr_eq(eval_string(&gc, closure, "(not false)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(not nil)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(not '())"), TRUE);
    const char *truthy[] = {"true", "0", "0.0", "\"\"", "\"a\"", "'(1)", "'x", "(lambda (x) x)", "(dict)"};
    for (size_t i = 0; i < sizeof truthy / sizeof *truthy; i++) {
        char src[64];
        snprintf(src, sizeof src, "(not %s)", truthy[i]);
        ck_assert_msg(eval_string(&gc, closure, src) == FALSE, "%s should be false", src);
    }

    // It is a first-class function value, not a macro or special form.
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-function not)"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-macro not)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(is-special-form not)"), FALSE);
    ck_assert_str_eq(utstring_body(repr(&gc, eval_string(&gc, closure, "(map (list true false (list) 0) not)"))),
                     "(false true true false)");
    ck_assert_ptr_eq(eval_string(&gc, closure, "(apply not (list false))"), TRUE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(apply not '(1))"), FALSE);
    eval_string(&gc, closure, "(define negate not)");
    ck_assert_ptr_eq(eval_string(&gc, closure, "(negate false)"), TRUE);

    // The argument is evaluated exactly once, before the call.
    ck_assert_str_eq(eval_output(&gc, closure, "(not (begin (write \"x\") false))"), "x");

    // Arity errors, directly and through apply.
    ck_assert_panics(&gc, closure, "(not)", "not expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(not 1 2)", "not expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(apply not '())", "not expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(apply not '(1 2))", "not expects exactly 1 argument, but got 2");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_truthiness_agrees_everywhere)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_int_eq(eval_string(&gc, closure, "(if 0 1 2)")->data.as_int, 1);
    ck_assert_int_eq(eval_string(&gc, closure, "(if 0.0 1 2)")->data.as_int, 1);
    ck_assert_int_eq(eval_string(&gc, closure, "(if \"\" 1 2)")->data.as_int, 1);
    ck_assert_int_eq(eval_string(&gc, closure, "(if '() 1 2)")->data.as_int, 2);
    ck_assert_int_eq(eval_string(&gc, closure, "(if nil 1 2)")->data.as_int, 2);
    ck_assert_int_eq(eval_string(&gc, closure, "(if false 1 2)")->data.as_int, 2);
    ck_assert_int_eq(eval_string(&gc, closure, "(if true 1 2)")->data.as_int, 1);
    ck_assert_int_eq(eval_string(&gc, closure, "(if '(1) 1 2)")->data.as_int, 1);

    // if, not, and, or must agree on every value.
    const char *values[] = {"0", "1", "0.0", "\"\"", "\"a\"", "'()", "nil", "true", "false", "'(1)", "'x"};
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char src[128];
        snprintf(src, sizeof src, "(if %s 'T 'F)", values[i]);
        int truthy = strcmp(utstring_body(repr(&gc, eval_string(&gc, closure, src))), "T") == 0;

        snprintf(src, sizeof src, "(not %s)", values[i]);
        ck_assert_msg((eval_string(&gc, closure, src) == TRUE) == !truthy, "not disagrees on %s", values[i]);

        snprintf(src, sizeof src, "(if (and %s true) 'T 'F)", values[i]);
        ck_assert_msg(strcmp(utstring_body(repr(&gc, eval_string(&gc, closure, src))), truthy ? "T" : "F") == 0,
                      "and disagrees on %s", values[i]);

        snprintf(src, sizeof src, "(or %s 'fallback)", values[i]);
        int or_kept = strcmp(utstring_body(repr(&gc, eval_string(&gc, closure, src))), "fallback") != 0;
        ck_assert_msg(or_kept == truthy, "or disagrees on %s", values[i]);
    }

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_and_short_circuit)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // and with no args => true
    Value *result = eval_string(&gc, closure, "(and)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    // and with one arg => that arg
    result = eval_string(&gc, closure, "(and 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    // and with all true => last value
    result = eval_string(&gc, closure, "(and true 1 2 3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 3);

    // and with false => false (returns first false)
    result = eval_string(&gc, closure, "(and true false 'unreachable)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Test short-circuiting: gensym should NOT be called if first arg is false
    result = eval_string(&gc, closure, "(gensym)");  // Establish baseline G__0
    ck_assert_ptr_nonnull(result);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__0");

    // A falsy operand short-circuits to its own value: nil stays nil (#48)
    ck_assert_ptr_eq(eval_string(&gc, closure, "(and 1 nil 2)"), NIL);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(and 1 false 2)"), FALSE);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(and nil false)"), NIL);
    // The last operand's value is returned unchanged, falsy or not
    ck_assert_ptr_eq(eval_string(&gc, closure, "(and 1 nil)"), NIL);
    ck_assert_ptr_eq(eval_string(&gc, closure, "(and 1 '())"), NIL);
    // 0 is truthy for and (unlike if)
    ck_assert_int_eq(eval_string(&gc, closure, "(and 0 5)")->data.as_int, 5);

    result = eval_string(&gc, closure, "(and false (gensym))");  // gensym should not execute
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    result = eval_string(&gc, closure, "(gensym)");  // Should still be G__1, not G__2
    ck_assert_ptr_nonnull(result);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__1");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_or_short_circuit)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // or with no args => false
    Value *result = eval_string(&gc, closure, "(or)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // or with one arg => that arg
    result = eval_string(&gc, closure, "(or 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    // or with first true => first truthy value
    result = eval_string(&gc, closure, "(or false false 42 'unreachable)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    // or with all false => false
    result = eval_string(&gc, closure, "(or false false false)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Test short-circuiting: gensym should NOT be called if first arg is truthy
    result = eval_string(&gc, closure, "(gensym)");  // Establish baseline G__0
    ck_assert_ptr_nonnull(result);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__0");

    result = eval_string(&gc, closure, "(or 42 (gensym))");  // gensym should not execute
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    result = eval_string(&gc, closure, "(gensym)");  // Should still be G__1, not G__2
    ck_assert_ptr_nonnull(result);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__1");

    // Test that 'or' doesn't evaluate first arg twice (important for side effects)
    result = eval_string(&gc, closure, "(or (gensym) 'unreachable)");  // Uses G__2
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__2");

    result = eval_string(&gc, closure, "(gensym)");  // Should be G__3, proving gensym in 'or' was only called once
    ck_assert_ptr_nonnull(result);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__3");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_boolean_combinations)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Complex boolean expressions
    Value *result = eval_string(&gc, closure, "(and (or false true) (not false))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(or (and false true) (and true true))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(not (or false false))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_less_than)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Integer comparisons
    Value *result = eval_string(&gc, closure, "(< 1 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(< 2 1)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    result = eval_string(&gc, closure, "(< 2 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Float comparisons
    result = eval_string(&gc, closure, "(< 1.5 2.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(< 2.5 1.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Negative numbers
    result = eval_string(&gc, closure, "(< -5 -3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(< -3 -5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_less_than_or_equal)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Integer comparisons
    Value *result = eval_string(&gc, closure, "(<= 1 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(<= 2 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(<= 3 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Float comparisons
    result = eval_string(&gc, closure, "(<= 1.5 2.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(<= 2.5 2.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_greater_than)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Integer comparisons
    Value *result = eval_string(&gc, closure, "(> 2 1)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(> 1 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    result = eval_string(&gc, closure, "(> 2 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Float comparisons
    result = eval_string(&gc, closure, "(> 2.5 1.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_greater_than_or_equal)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Integer comparisons
    Value *result = eval_string(&gc, closure, "(>= 2 1)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(>= 2 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(>= 1 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, false);

    // Float comparisons
    result = eval_string(&gc, closure, "(>= 2.5 1.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    result = eval_string(&gc, closure, "(>= 2.5 2.5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    ck_assert_int_eq(result->data.as_boolean, true);

    gc_free_all(&gc);
}
END_TEST

// The reader's literals (#93) can't be bound by any binding form, nor can a
// symbol spelled like one (`*true`'s rest name, `@"true"`).
START_TEST(test_literals_cannot_be_bound)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    static const char *const FORMS[] = {
        "(define %s 1)",
        "(define-macro %s (lambda () 1))",
        "(lambda (%s) 1)",
        "(lambda (a %s) 1)",
        "(lambda ((a %s)) 1)",
        "(lambda (a (b (%s))) 1)",
        "(lambda (*%s) 1)",
        "(fn f (%s) 1)",
        "(fn f (a (b %s)) 1)",
        "(fn %s () 1)",
        "(let ((%s 1)) 1)",
        "(let ((a 1) (%s 2)) a)",
        "(match '(1) ((*%s) 1))",
        "(match '(1 2) ((a *%s) 1))",
        "(define @\"%s\" 1)",
        "(lambda (@\"%s\") 1)",
        "(let ((@\"%s\" 1)) 1)",
        "(match 1 (@\"%s\" 1))",
        "(match '(1) ((@\"%s\") 1))",
    };
    static const char *const LITERALS[] = {"true", "false", "nil", "inf", "-inf"};
    char src[128], want[128];
    for (size_t l = 0; l < sizeof LITERALS / sizeof *LITERALS; l++) {
        snprintf(want, sizeof want, "`%s` is a literal and can't be bound", LITERALS[l]);
        for (size_t f = 0; f < sizeof FORMS / sizeof *FORMS; f++) {
            snprintf(src, sizeof src, FORMS[f], LITERALS[l]);
            ck_assert_panics(&gc, closure, src, want);
        }
    }
    // `()` is nil, so it gets nil's message
    ck_assert_panics(&gc, closure, "(lambda (()) 1)", "`nil` is a literal and can't be bound");
    ck_assert_panics(&gc, closure, "(define () 1)", "`nil` is a literal and can't be bound");
    // `nan` is no literal, but it is reserved
    ck_assert_panics(&gc, closure, "(define @\"nan\" 1)", "`nan` is reserved and can't be bound: Lyra has no NaN");
    ck_assert_panics(&gc, closure, "(lambda (*@\"nan\") 1)", "`nan` is reserved and can't be bound: Lyra has no NaN");
    ck_assert_panics(&gc, closure, "(match '() ((*@\"nan\") 1))", "`nan` is reserved and can't be bound: Lyra has no NaN");
    // The checks come before the value is evaluated
    ck_assert_panics(&gc, closure, "(define true (panic \"evaluated\"))", "`true` is a literal and can't be bound");
    // Other non-symbols keep their messages, and near-miss names bind fine
    ck_assert_panics(&gc, closure, "(define 5 1)", "define expects a symbol as its name, but got 5");
    ck_assert_panics(&gc, closure, "(define (f x) x)",
                     "define expects a symbol as its name, but got (f x)");
    ck_assert_panics(&gc, closure, "(define (1 2) 3)", "define expects a symbol as its name, but got (1 2)");
    ck_assert_panics(&gc, closure, "(lambda (5) 1)", "a parameter must be a name or a pattern, but got 5");
    assert_eval_repr(&gc, closure, "(let ((truex 1) (-nan 2) (nil? 3)) (list truex -nan nil?))",
                     "(1 2 3)");
    assert_eval_repr(&gc, closure, "((lambda (@\"a b\") @\"a b\") 7)", "7");
    // Nothing was bound, and the prelude still works
    assert_eval_repr(&gc, closure, "(list true false nil inf -inf)", "(true false () inf -inf)");
    assert_eval_repr(&gc, closure, "(map '(true false nil 0) (lambda (x) (not x)))", "(false true true false)");
    gc_free_all(&gc);
}
END_TEST

// Regression for #282: in a pattern, `true`, `false`, `nil`, `inf` and `-inf`
// match by value; they used to be variables that matched anything.
START_TEST(test_match_literals_by_value)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    assert_eval_repr(&gc, closure, "(match false (true 'yes) (_ 'no))", "no");
    assert_eval_repr(&gc, closure, "(match true (false 'f) (true 't))", "t");
    assert_eval_repr(&gc, closure, "(match 7 (true 'yes) (false 'no) (nil 'empty) (_ 'other))", "other");
    assert_eval_repr(&gc, closure, "(match '(1 2) ((true nil) 'bad) ((a b) (list a b)))", "(1 2)");
    assert_eval_repr(&gc, closure, "(match (list true '()) ((true nil) 'ok) (_ 'no))", "ok");
    assert_eval_repr(&gc, closure, "(match '(false) ((true) 'bad) ((false) 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match nil (nil 'empty) (_ 'other))", "empty");
    assert_eval_repr(&gc, closure, "(match '(1) (nil 'empty) (_ 'other))", "other");
    assert_eval_repr(&gc, closure, "(match false (nil 'nil) (false 'false))", "false");
    assert_eval_repr(&gc, closure, "(match 1e309 (inf 'big) (_ 'no))", "big");
    assert_eval_repr(&gc, closure, "(match -1e309 (inf 'big) (-inf 'small))", "small");
    assert_eval_repr(&gc, closure, "(match 1.0 (inf 'big) (x x))", "1.0");
    ck_assert_panics(&gc, closure, "(match 5 (true 1) (nil 2))", "match: no pattern matched 5");
    // A quoted list holds the values too (#128)
    assert_eval_repr(&gc, closure, "(apply not '(false))", "true");
    assert_eval_repr(&gc, closure, "(= (car '(nil)) nil)", "true");
    gc_free_all(&gc);
}
END_TEST

// Regression for #366: a quoted `'()` or `'nil` element of a list pattern
// also matched when the value had no element there.
START_TEST(test_match_quoted_empty_list_element)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    assert_eval_repr(&gc, closure, "(match '() (('()) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '(1) ((a '()) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '(1) ((a 'nil) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '() (('nil) 'bad) (_ 'ok))", "ok");
    // Nested, repeated, and before a rest pattern
    assert_eval_repr(&gc, closure, "(match '(()) ((('())) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '(1 ()) ((a ('())) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '(()) (('() '()) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '() (('() *r) 'bad) (_ 'ok))", "ok");
    // An element that is there still matches
    assert_eval_repr(&gc, closure, "(match '(()) (('()) 'ok) (_ 'no))", "ok");
    assert_eval_repr(&gc, closure, "(match '(1 ()) ((a 'nil) a) (_ 'no))", "1");
    assert_eval_repr(&gc, closure, "(match '(() 2) (('() *r) r) (_ 'no))", "(2)");
    // The unquoted spellings and `,expr` already required the element
    assert_eval_repr(&gc, closure, "(match '(1) ((a ()) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '(1) ((a nil) 'bad) (_ 'ok))", "ok");
    assert_eval_repr(&gc, closure, "(match '(1) ((a ,(list)) 'bad) (_ 'ok))", "ok");
    // A value that isn't a list has no elements
    assert_eval_repr(&gc, closure, "(match 5 (('()) 'bad) (_ 'ok))", "ok");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_literal_int)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match literal integer
    Value *result = eval_string(&gc, closure,
        "(match 42 "
        "  (0 'zero) "
        "  (42 'forty-two) "
        "  (x 'other))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "forty-two");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_literal_symbol)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match literal symbol - use 'symbol to match specific symbol
    Value *result = eval_string(&gc, closure,
        "(match 'lambda "
        "  ('if 'if-form) "
        "  ('lambda 'lambda-form) "
        "  ('define 'define-form) "
        "  (x 'other))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "lambda-form");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_variable_binding)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match with variable binding (catch-all)
    Value *result = eval_string(&gc, closure,
        "(match 99 "
        "  (0 'zero) "
        "  (x x))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 99);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_list_pattern_fixed)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match list with fixed structure: ('lambda params body)
    Value *result = eval_string(&gc, closure,
        "(match '(lambda (x) (+ x 1)) "
        "  (('lambda params body) params) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 1);
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(list_index(result, 0)->data.as_symbol), "x");

    gc_free_all(&gc);
}
END_TEST

// ---- Spreads, `*x` (#295) -----------------------------------------------------

// At a call site, `*xs` spreads a list into the arguments: first, middle,
// final, several, empty, into intrinsics and derived functions alike.
START_TEST(test_spread_call_site)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define xs (list 1 2 3))");
    eval_string(&gc, closure, "(define ys '(7 8))");
    assert_eval_repr(&gc, closure, "(list *xs 4 5 6)", "(1 2 3 4 5 6)");
    assert_eval_repr(&gc, closure, "(list 0 *xs)", "(0 1 2 3)");
    assert_eval_repr(&gc, closure, "(list 0 *xs 4)", "(0 1 2 3 4)");
    assert_eval_repr(&gc, closure, "(list *xs *ys)", "(1 2 3 7 8)");
    assert_eval_repr(&gc, closure, "(list *xs *xs)", "(1 2 3 1 2 3)");
    assert_eval_repr(&gc, closure, "(list *xs 0 *ys 9 *xs)", "(1 2 3 0 7 8 9 1 2 3)");
    assert_eval_repr(&gc, closure, "(list *xs)", "(1 2 3)");
    assert_eval_repr(&gc, closure, "xs", "(1 2 3)");  // untouched by any of it
    // Empty lists contribute nothing, wherever they are
    assert_eval_repr(&gc, closure, "(list *nil)", "()");
    assert_eval_repr(&gc, closure, "(list 1 *nil 2 *'())", "(1 2)");
    assert_eval_repr(&gc, closure, "(list *nil *nil)", "()");
    assert_eval_repr(&gc, closure, "(+ *nil)", "0");
    // Intrinsics and derived functions, plain and variadic parameter lists
    assert_eval_repr(&gc, closure, "(+ *xs)", "6");
    assert_eval_repr(&gc, closure, "(- 10 *xs)", "4");
    assert_eval_repr(&gc, closure, "((lambda (a b c) (list c b a)) *xs)", "(3 2 1)");
    assert_eval_repr(&gc, closure, "((lambda (a b c d) (list d c b a)) 0 *xs)", "(3 2 1 0)");
    assert_eval_repr(&gc, closure, "((lambda (a *r) r) *xs)", "(2 3)");
    assert_eval_repr(&gc, closure, "((lambda (a b *r) (list a b r)) *ys *xs)", "(7 8 (1 2 3))");
    eval_string(&gc, closure, "(define pair-and (list ys 9))");
    assert_eval_repr(&gc, closure, "((lambda ((a b) c) (list a b c)) *pair-and)", "(7 8 9)");
    assert_eval_repr(&gc, closure, "(fn f3 (a b c) (+ a b c))", "<function>");
    assert_eval_repr(&gc, closure, "(f3 *xs)", "6");
    assert_eval_repr(&gc, closure, "(apply f3 (list *ys 1))", "16");
    // Arguments are still evaluated left to right around a spread
    ck_assert_panics(&gc, closure, "(list *undefined-name (panic \"later\"))", "undefined variable: `undefined-name`");
    ck_assert_panics(&gc, closure, "(list (panic \"earlier\") *undefined-name)", "earlier");
    ck_assert_panics(&gc, closure, "(list *ys (panic \"later\") *undefined-name)", "later");
    // The arity check counts the spread elements
    ck_assert_panics(&gc, closure, "((lambda (a b) a) *xs)", "a function expects exactly 2 arguments, but got 3");
    ck_assert_panics(&gc, closure, "((lambda (a b *r) a) *nil 1)",
                     "a function expects at least 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(cons *xs)", "cons expects exactly 2 arguments, but got 3");
    // A tail call through a spread still runs in constant stack
    eval_string(&gc, closure, "(fn count-down (n *more) (if (= n 0) 'done (count-down (- n 1) *more)))");
#ifdef LYRA_GC_STRESS
    assert_eval_repr(&gc, closure, "(count-down 100 *xs)", "done");
#else
    assert_eval_repr(&gc, closure, "(count-down 100000 *xs)", "done");
#endif
    gc_free_all(&gc);
}
END_TEST

// A final spread is shared as the tail of the argument list, as `append`
// shares its last argument; any other spread copies its list's cells (#295).
START_TEST(test_spread_shares_final_tail)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define xs (list 1 2 3))");
    eval_string(&gc, closure, "(define rest-of (lambda (*r) r))");
    Value *xs = eval_string(&gc, closure, "xs");  // bound, so it stays alive
    // A rest parameter sees the argument list itself
    ck_assert_ptr_eq(eval_string(&gc, closure, "(rest-of *xs)"), xs);
    ck_assert_ptr_eq(list_tail(eval_string(&gc, closure, "(rest-of 0 *xs)")), xs);
    ck_assert_ptr_eq(list_drop(eval_string(&gc, closure, "(rest-of *xs *xs)"), 3), xs);
    // Not the final argument: a copy, so the list's cells aren't shared
    Value *copied = eval_string(&gc, closure, "(rest-of *xs 4)");
    ck_assert_ptr_ne(copied, xs);
    ck_assert_ptr_ne(list_tail(copied), list_tail(xs));
    Value *twice = eval_string(&gc, closure, "(rest-of *xs *xs)");
    ck_assert_ptr_ne(twice, xs);
    // An empty final spread leaves the list proper
    assert_eval_repr(&gc, closure, "(rest-of *xs *nil)", "(1 2 3)");
    assert_eval_repr(&gc, closure, "(rest-of 1 *nil)", "(1)");
    gc_free_all(&gc);
}
END_TEST

// Spreading a long list allocates a cell per element of every non-final
// spread: under GC stress every one of those allocations collects.
START_TEST(test_spread_long_lists)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
#ifdef LYRA_GC_STRESS
    const char *build = "(define big (build 50 nil))";
    const char *want_two = "101", *want_three = "150";
#else
    const char *build = "(define big (build 5000 nil))";
    const char *want_two = "10001", *want_three = "15000";
#endif
    eval_string(&gc, closure, "(fn build (n acc) (if (= n 0) acc (build (- n 1) (cons n acc))))");
    eval_string(&gc, closure, build);
    eval_string(&gc, closure, "(fn len (*items) (foldl items (lambda (n _) (+ n 1)) 0))");
    assert_eval_repr(&gc, closure, "(len *big (car big) *big)", want_two);
    assert_eval_repr(&gc, closure, "(len *big *big *big)", want_three);
    assert_eval_repr(&gc, closure, "(= (list *big) big)", "true");
    gc_free_all(&gc);
}
END_TEST

// A spread anywhere but a call's arguments or a binding position panics,
// naming the spread (#295).
START_TEST(test_spread_errors)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define xs (list 1 2 3))");
    eval_string(&gc, closure, "(define n 5)");
    // Not a list
    ck_assert_panics(&gc, closure, "(list 1 *n)", "the spread `*n` expects a list, but got 5");
    ck_assert_panics(&gc, closure, "(list *n 1)", "the spread `*n` expects a list, but got 5");
    ck_assert_panics(&gc, closure, "(list *5)", "the spread `*5` expects a list, but got 5");
    ck_assert_panics(&gc, closure, "(list 1 *true)", "the spread `*true` expects a list, but got true");
    // `*(` is a read error (reader/README.md); with a space it is multiplication
    assert_eval_repr(&gc, closure, "(* (+ 1 2) 4)", "12");
    ck_assert_panics(&gc, closure, "(list *undefined-name)", "undefined variable: `undefined-name`");
    // Evaluated anywhere else: as a value, as a special form's operand
    const char *msg = "`*xs` can't be used here: a spread can only be a function call's argument, or a rest "
                      "parameter or pattern";
    ck_assert_panics(&gc, closure, "*xs", msg);
    ck_assert_panics(&gc, closure, "(define y *xs)", msg);
    ck_assert_panics(&gc, closure, "(if *xs 1 2)", msg);
    ck_assert_panics(&gc, closure, "(begin *xs)", msg);
    ck_assert_panics(&gc, closure, "(and 1 *xs)", msg);
    ck_assert_panics(&gc, closure, "(list (quote *xs) (if *xs 1 2))", msg);
    ck_assert_panics(&gc, closure, "((lambda () *xs))", msg);
    // Defining a spread
    ck_assert_panics(&gc, closure, "(define *x 1)",
                     "define can't bind `*x`: a spread can only be a function call's argument, or a rest "
                     "parameter or pattern");
    ck_assert_panics(&gc, closure, "(define-macro *m (lambda () 1))",
                     "define-macro can't bind `*m`: a spread can only be a function call's argument, or a rest "
                     "parameter or pattern");
    // Special forms that take a list don't spread into it
    ck_assert_panics(&gc, closure, "(lambda *xs 1)",
                     "lambda expects a parameter list, but got `*xs`");
    ck_assert_panics(&gc, closure, "(dict ('a 1) *xs)", "dict expects `(key value)` pairs, but got `*xs`");
    // A hand-written malformed form
    ck_assert_panics(&gc, closure, "(list (%spread))", "%spread expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(list (%spread xs xs))", "%spread expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(lambda ((%spread)) 1)", "%spread expects exactly 1 argument, but got 0");
    // Spelled out, it is the same form as the shorthand
    assert_eval_repr(&gc, closure, "(list 0 (%spread xs))", "(0 1 2 3)");
    assert_eval_repr(&gc, closure, "'*xs", "(%spread xs)");
    assert_eval_repr(&gc, closure, "(= '*xs '(%spread xs))", "true");
    // A user's own %spread doesn't change spreading, but is callable, like unquote
    assert_eval_repr(&gc, closure, "(define %spread (lambda (x) (list 'mine x)))", "<function>");
    assert_eval_repr(&gc, closure, "(list *xs)", "(1 2 3)");
    assert_eval_repr(&gc, closure, "(%spread 1)", "(mine 1)");
    gc_free_all(&gc);
}
END_TEST

// Macros see a spread as the form it is, and can build one (#295): `*,g`
// in a template makes a rest parameter of a gensym, and `*,x` a spread.
START_TEST(test_spread_in_macros)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define xs (list 1 2 3))");
    // A macro gets the unevaluated form
    eval_string(&gc, closure, "(define-macro show (lambda (a) `(quote ,a)))");
    assert_eval_repr(&gc, closure, "(show *xs)", "(%spread xs)");
    // ... and spliced into a call, it spreads there
    eval_string(&gc, closure, "(define-macro call-list (lambda (*args) `(list ,@args)))");
    assert_eval_repr(&gc, closure, "(call-list 0 *xs 4)", "(0 1 2 3 4)");
    eval_string(&gc, closure, "(define-macro spread-into-list (lambda (name) `(list 0 *,name)))");
    assert_eval_repr(&gc, closure, "(spread-into-list xs)", "(0 1 2 3)");
    // A rest parameter named by a gensym binds under the gensym itself
    eval_string(&gc, closure,
                "(define-macro collector (lambda () (define g (gensym)) `(lambda (first *,g) (list first ,g))))");
    assert_eval_repr(&gc, closure, "((collector) 1 2 3)", "(1 (2 3))");
    assert_eval_repr(&gc, closure, "((collector) 1)", "(1 ())");
    eval_string(&gc, closure,
                "(define-macro rest-match (lambda (v) (define g (gensym)) `(match ,v ((_ *,g) ,g))))");
    assert_eval_repr(&gc, closure, "(rest-match xs)", "(2 3)");
    // `fn` and `let` pass rest parameters through
    eval_string(&gc, closure, "(fn tail-of (a *more) more)");
    assert_eval_repr(&gc, closure, "(tail-of *xs)", "(2 3)");
    assert_eval_repr(&gc, closure, "(let ((a 1) (b 2)) (list a b *xs))", "(1 2 1 2 3)");
    gc_free_all(&gc);
}
END_TEST

// Rest parameters are spread forms: the name goes through the ordinary
// binding checks, and only the reader's form is one (#295).
START_TEST(test_spread_parameters)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    assert_eval_repr(&gc, closure, "((lambda (*r) r))", "()");
    assert_eval_repr(&gc, closure, "((lambda (*r) r) 1 2)", "(1 2)");
    assert_eval_repr(&gc, closure, "((lambda (a *_) a) 1 2 3)", "1");
    assert_eval_repr(&gc, closure, "((lambda (_ *_) 0) 1)", "0");
    assert_eval_repr(&gc, closure, "((lambda ((a *b) c) (list a b c)) '(1 2 3) 4)", "(1 (2 3) 4)");
    assert_eval_repr(&gc, closure, "((lambda (a (b *c) *d) (list a b c d)) 1 '(2) 3 4)", "(1 2 () (3 4))");
    // Earmuffs read as a spread too (#295 Q2'), so `*foo*` binds `foo*`
    assert_eval_repr(&gc, closure, "((lambda (*foo*) foo*) 1 2)", "(1 2)");
    // A symbol spelled with a star is a plain name, `*` included
    assert_eval_repr(&gc, closure, "((lambda (@\"*x\") @\"*x\") 5)", "5");
    assert_eval_repr(&gc, closure, "((lambda (*) (* 2 3)) +)", "5");
    // The name's checks
    ck_assert_panics(&gc, closure, "(lambda (*true) 1)", "`true` is a literal and can't be bound");
    ck_assert_panics(&gc, closure, "(lambda (a (b *nil)) 1)", "`nil` is a literal and can't be bound");
    ck_assert_panics(&gc, closure, "(lambda (*1) 1)", "a rest parameter must be a name, but got `*1`");
    ck_assert_panics(&gc, closure, "(lambda (*'x) 1)",
                     "a rest parameter must be a name, but got `*(quote x)`");
    ck_assert_panics(&gc, closure, "(lambda (a *a) 1)", "parameter list binds `a` more than once");
    ck_assert_panics(&gc, closure, "(lambda (*xs y) xs)", "the rest parameter `*xs` must come last");
    ck_assert_panics(&gc, closure, "(lambda ((*xs y)) xs)", "the rest parameter `*xs` must come last");
    gc_free_all(&gc);
}
END_TEST

// Rest patterns in `match` are spread forms (#295).
START_TEST(test_spread_patterns)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    assert_eval_repr(&gc, closure, "(match '(1 2 3) ((a *rest) rest))", "(2 3)");
    assert_eval_repr(&gc, closure, "(match '(1) ((a *rest) rest))", "()");
    assert_eval_repr(&gc, closure, "(match '(1 2 3) (*all all))", "(1 2 3)");
    assert_eval_repr(&gc, closure, "(match '() (*all all))", "()");
    assert_eval_repr(&gc, closure, "(match 5 (*all all) (_ 'not-a-list))", "not-a-list");
    assert_eval_repr(&gc, closure, "(match '(1 2) ((a *_) a))", "1");
    assert_eval_repr(&gc, closure, "(match '((1 2) 3) (((a *b) *c) (list a b c)))", "(1 (2) (3))");
    assert_eval_repr(&gc, closure, "(match '(add 1 2) (('add *args) (+ *args)))", "3");
    assert_eval_repr(&gc, closure, "(match '(1 2) ((*foo*) foo*))", "(1 2)");
    ck_assert_panics(&gc, closure, "(match '(1 2) ((*r a) 1))", "match: the rest pattern `*r` must come last");
    ck_assert_panics(&gc, closure, "(match '(1) ((*1) 1))", "a rest pattern must be a name, but got `*1`");
    ck_assert_panics(&gc, closure, "(match '(1) ((a *true) 1))", "`true` is a literal and can't be bound");
    ck_assert_panics(&gc, closure, "(match '(1) (*-inf 1))", "`-inf` is a literal and can't be bound");
    ck_assert_panics(&gc, closure, "(match '(1 2) ((a *a) 1))", "match pattern binds `a` more than once");
    // Checked before anything is evaluated, even in a clause never reached
    ck_assert_panics(&gc, closure, "(match (panic \"evaluated\") (_ 1) ((*2) 2))",
                     "a rest pattern must be a name, but got `*2`");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_list_pattern_variadic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match list with variadic pattern: ('apply fn *args)
    Value *result = eval_string(&gc, closure,
        "(match '(apply + 1 2 3) "
        "  (('apply fn *args) args) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_nested_patterns)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match nested structure: ('if cond then else)
    Value *result = eval_string(&gc, closure,
        "(match '(if (= x 0) 1 2) "
        "  (('if cond then else) cond) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);
    // First element should be '='
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(list_index(result, 0)->data.as_symbol), "=");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_with_guard)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match with guard condition (using if in the body)
    eval_string(&gc, closure,
        "(define even? (lambda (n) (= (car (cdr (divmod n 2))) 0)))");
    Value *result = eval_string(&gc, closure,
        "(match 4 "
        "  (n (if (even? n) 'even 'odd)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "even");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_empty_list)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match empty list (nil) - () in pattern context is literal nil
    Value *result = eval_string(&gc, closure,
        "(match '() "
        "  (() 'empty) "
        "  (x 'not-empty))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "empty");

    // Also test matching nil token
    result = eval_string(&gc, closure,
        "(match nil "
        "  (() 'empty) "
        "  (x 'not-empty))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "empty");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_nested_empty_list)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Match list containing nil: (())
    // Pattern (()) matches a list with one element that is nil
    Value *result = eval_string(&gc, closure,
        "(match '(()) "
        "  (() 'empty-list) "
        "  ((()) 'list-containing-nil) "
        "  (x 'other))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "list-containing-nil");

    // Match list containing nil and other elements
    result = eval_string(&gc, closure,
        "(match '(() 1 2) "
        "  ((() x y) (cons x (cons y '()))) "
        "  (other 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 2);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_wildcard)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Wildcard _ matches anything but doesn't bind
    // Extract body from lambda, ignoring params
    Value *result = eval_string(&gc, closure,
        "(match '(lambda (x y) (+ x y)) "
        "  (('lambda _ body) body) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(list_index(result, 0)->data.as_symbol), "+");

    // Multiple wildcards in same pattern
    result = eval_string(&gc, closure,
        "(match '(1 2 3 4 5) "
        "  ((a _ c _ e) (cons a (cons c (cons e '())))) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 3);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 5);

    // Wildcard in nested pattern
    result = eval_string(&gc, closure,
        "(match '(if (= x 0) 42 99) "
        "  (('if _ then _) then) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);

    // Wildcard with variadic
    result = eval_string(&gc, closure,
        "(match '(define foo (lambda (x) x)) "
        "  (('define name _) name) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "foo");

    // Variadic wildcard *_ - matches rest but doesn't bind
    result = eval_string(&gc, closure,
        "(match '(+ 1 2 3 4 5) "
        "  (('+ x *_) x) "
        "  (other 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 1);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_first_match_wins)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // First matching pattern should win
    Value *result = eval_string(&gc, closure,
        "(match 42 "
        "  (x 'first) "
        "  (42 'second) "
        "  (y 'third))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "first");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_compile_expr)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Realistic example: compile-expr function
    eval_string(&gc, closure,
        "(fn compile-expr (expr) "
        "  (match expr "
        "    (('lambda params body) (cons 'LAMBDA (cons params (cons body '())))) "
        "    (('if cond then else) (cons 'IF (cons cond (cons then (cons else '()))))) "
        "    (('define name val) (cons 'DEFINE (cons name (cons val '())))) "
        "    (other (cons 'LIT (cons other '())))))");

    // Test compiling lambda
    Value *result = eval_string(&gc, closure,
        "(compile-expr '(lambda (x) x))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(list_index(result, 0)->data.as_symbol), "LAMBDA");

    // Test compiling if
    result = eval_string(&gc, closure,
        "(compile-expr '(if true 1 2))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(list_index(result, 0)->data.as_symbol), "IF");

    // Test compiling literal
    result = eval_string(&gc, closure,
        "(compile-expr 42)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(list_index(result, 0)->data.as_symbol), "LIT");
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 42);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_list_length_mismatch)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Pattern with 3 elements shouldn't match list with 2 elements
    Value *result = eval_string(&gc, closure,
        "(match '(lambda (x)) "
        "  (('lambda params body) 'matched-three) "
        "  (x 'no-match))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "no-match");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_nested)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Nested match expressions - match inside match body
    eval_string(&gc, closure,
        "(fn classify (expr) "
        "  (match expr "
        "    (('lambda params body) "
        "      (match params "
        "        (('*args) 'variadic-lambda) "
        "        ((x) 'unary-lambda) "
        "        (args 'multi-lambda))) "
        "    (('define name val) "
        "      (match val "
        "        (('lambda p b) 'function-def) "
        "        (v 'variable-def))) "
        "    (other 'unknown)))");

    // Test variadic lambda
    Value *result = eval_string(&gc, closure,
        "(classify '(lambda (*args) args))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "variadic-lambda");

    // Test unary lambda
    result = eval_string(&gc, closure,
        "(classify '(lambda (x) x))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "unary-lambda");

    // Test multi-arg lambda
    result = eval_string(&gc, closure,
        "(classify '(lambda (x y z) x))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "multi-lambda");

    // Test function definition
    result = eval_string(&gc, closure,
        "(classify '(define foo (lambda (x) x)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "function-def");

    // Test variable definition
    result = eval_string(&gc, closure,
        "(classify '(define x 42))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "variable-def");

    // Test unknown form
    result = eval_string(&gc, closure,
        "(classify '(if true 1 2))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "unknown");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_no_side_effects_in_unmatched)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Side effects (gensym) should NOT occur in unmatched branches
    // gensym increments gc->gensym_counter, which is a real side effect

    // First, establish baseline - gensym should produce G__0
    Value *result = eval_string(&gc, closure, "(gensym)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__0");

    // Match on first pattern - gensym should only be called once (in matched branch)
    result = eval_string(&gc, closure,
        "(match 1 "
        "  (1 (gensym)) "
        "  (2 (gensym)) "
        "  (x (gensym)))");

    // Should be G__1 (only the matched branch executed)
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__1");

    // Next gensym should be G__2, not G__4 (proving unmatched branches didn't execute)
    result = eval_string(&gc, closure, "(gensym)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__2");

    // Match on second pattern
    result = eval_string(&gc, closure,
        "(match 2 "
        "  (1 (gensym)) "
        "  (2 (gensym)) "
        "  (x (gensym)))");

    // Should be G__3 (only second branch executed)
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__3");

    // Next gensym should be G__4
    result = eval_string(&gc, closure, "(gensym)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "G__4");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_print)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    FILE *tmp = tmpfile();
    ck_assert_ptr_nonnull(tmp);
    intrinsic_set_print_stream(tmp);

    Value *result = eval_string(&gc, closure, "(write \"hello\")");
    ck_assert_ptr_nonnull(result);
    ck_assert(is_nil(result));
    eval_string(&gc, closure, "(write \" world\")");
    eval_string(&gc, closure, "(write \"a\" \"b\" \"c\")");
    eval_string(&gc, closure, "(write)");
    // Non-string arguments are converted with `string` (#173)
    eval_string(&gc, closure, "(write \"x\" 42 'y 1.5 true '(1 \"a\"))");

    // print adds a newline; (print) is just a newline; a non-string is converted
    eval_string(&gc, closure, "(print \"p\" \"q\")");
    eval_string(&gc, closure, "(print)");
    eval_string(&gc, closure, "(print 1)");

    intrinsic_set_print_stream(NULL);
    rewind(tmp);
    char buf[128] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);
    ck_assert_str_eq(buf, "hello worldabcx42y1.5true(1 \"a\")pq\n\n1\n");


    gc_free_all(&gc);
}
END_TEST

START_TEST(test_panic_intrinsic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(panic \"boom\")", "boom");
    // Variadic like print: strings are concatenated with no separator
    ck_assert_panics(&gc, closure, "(panic \"bad value: \" (string 42))", "bad value: 42");
    ck_assert_panics(&gc, closure, "(panic)", "");
    // Non-strings are converted as `string` does (#193)
    ck_assert_panics(&gc, closure, "(panic 42)", "42");
    ck_assert_panics(&gc, closure, "(panic \"v=\" 1.5 \" \" '(1 \"a\") \" \" 'sym \" \" true)",
                     "v=1.5 (1 \"a\") sym true");

    // A panic deep inside nested calls unwinds all the way out
    eval_string(&gc, closure, "(define f (lambda (x) (if (= x 0) (panic \"bottom\") (f (- x 1)))))");
    ck_assert_panics(&gc, closure, "(+ 1 (f 50))", "bottom");

    // Plain panics request the default exit status
    ck_assert_panics(&gc, closure, "(panic \"x\")", "x");
    ck_assert_int_eq(panic_exit_status(), 1);


    gc_free_all(&gc);
}
END_TEST

START_TEST(test_panic_with_status)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(panic-with-status 3 \"bad \" \"config\")", "bad config");
    ck_assert_int_eq(panic_exit_status(), 3);
    ck_assert_panics(&gc, closure, "(panic-with-status 255)", "");
    ck_assert_int_eq(panic_exit_status(), 255);

    // A later plain panic goes back to the default status
    ck_assert_panics(&gc, closure, "(panic \"again\")", "again");
    ck_assert_int_eq(panic_exit_status(), 1);

    // Argument errors are ordinary panics (status 1)
    ck_assert_panics(&gc, closure, "(panic-with-status)", "panic-with-status expects at least 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(panic-with-status \"oops\")",
                     "panic-with-status expects an int exit status, but got \"oops\"");
    ck_assert_panics(&gc, closure, "(panic-with-status 0 \"ok?\")",
                     "panic-with-status expects an exit status from 1 to 255, but got 0");
    ck_assert_panics(&gc, closure, "(panic-with-status 256)",
                     "panic-with-status expects an exit status from 1 to 255, but got 256");
    ck_assert_int_eq(panic_exit_status(), 1);

    // Non-string message parts are converted as in panic (#193)
    ck_assert_panics(&gc, closure, "(panic-with-status 2 42)", "42");
    ck_assert_int_eq(panic_exit_status(), 2);
    ck_assert_panics(&gc, closure, "(panic-with-status 3 \"x\" '(1 2.5) nil)", "x(1 2.5)()");
    ck_assert_int_eq(panic_exit_status(), 3);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_panic_programmer_errors)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = module_new_program(&gc);  // contexts share its prelude root
    GC_ROOT(&gc, closure);

    // Undefined variables
    ck_assert_panics(&gc, closure, "nope", "undefined variable: `nope`");
    ck_assert_panics(&gc, closure, "(+ 1 nope)", "undefined variable: `nope`");
    ck_assert_panics(&gc, closure, "(nope 1 2)", "undefined variable: `nope`");

    // Calling something that isn't callable
    eval_string(&gc, closure, "(define five 5)");
    ck_assert_panics(&gc, closure, "(five 1)", "a call expects a function, but got 5");
    ck_assert_panics(&gc, closure, "((car '(1 2)) 3)", "a call expects a function, but got 1");
    ck_assert_panics(&gc, closure, "(1 2)", "a call expects a function, but got 1");
    ck_assert_panics(&gc, closure, "(\"s\" 2)", "a call expects a function, but got \"s\"");

    // Arity and type errors in intrinsics
    ck_assert_panics(&gc, closure, "(not)", "not expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(symbol \"a\" \"b\")", "symbol expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(symbol)", "symbol expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(gensym 1)", "gensym expects exactly 0 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(list-directory \".\" \".\")", "list-directory expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(load-file \"a\" \"b\")", "load-file expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(symbol 42)", "symbol expects a string or a symbol, but got 42");
    ck_assert_panics(&gc, closure, "(expand-macro-once)",
                     "expand-macro-once expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(load-file 42)", "load-file expects a string path, but got 42");
    ck_assert_panics(&gc, closure, "(read-file 7)", "read-file expects a string path, but got 7");
    ck_assert_panics(&gc, closure, "(write-file 7 \"x\")", "write-file expects a string path, but got 7");
    ck_assert_panics(&gc, closure, "(write-file \"f\" 7)", "write-file expects a string to write, but got 7");
    ck_assert_panics(&gc, closure, "(list-directory 7)", "list-directory expects a string path, but got 7");
    ck_assert_panics(&gc, closure, "(%eval-string)", "%eval-string expects at least 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(define-macro m 5)", "define-macro expects a function, but got 5");
    ck_assert_panics(&gc, closure, "(lambda (*xs y) xs)", "the rest parameter `*xs` must come last");
    ck_assert_panics(&gc, closure, "(lambda (1) 1)", "a parameter must be a name or a pattern, but got 1");
    // `**opts` is a read error (#295; test_parser.c), and a symbol spelled so is
    // an ordinary name
    assert_eval_repr(&gc, closure, "((lambda (a @\"**opts\") @\"**opts\") 1 2)", "2");
    ck_assert_panics(&gc, closure, "(match 3 (1 'one) (2 'two))", "match: no pattern matched 3");
    ck_assert_panics(&gc, closure, "`(a ,@(no-such-fn))", "undefined variable: `no-such-fn`");

    // %eval-string: parse errors panic, and panics inside the evaluated code propagate
    ck_assert_panics(&gc, closure, "(%eval-string \"(+ 1\")", "unclosed `(`: still open at the end of the input");
    ck_assert_panics(&gc, closure, "(%eval-string \"(panic \\\"inner\\\")\")", "inner");
    ck_assert_panics(&gc, closure, "(%eval-string 1)", "%eval-string expects a string, but got 1");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_loud_list_ops)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(car 5)", "car expects a list, but got 5");
    ck_assert_panics(&gc, closure, "(cdr \"s\")", "cdr expects a list, but got \"s\"");
    ck_assert_panics(&gc, closure, "(car)", "car expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(car '(1) '(2))", "car expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(cdr)", "cdr expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(cons 1)", "cons expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(cons 1 2)", "cons expects a list, but got 2");
    ck_assert_panics(&gc, closure, "(apply car)", "apply expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(apply car 5)", "apply expects a list, but got 5");
    ck_assert_panics(&gc, closure, "(apply 5 '(1))", "apply expects a function, but got 5");

    // car/cdr of nil stay nil
    ck_assert_str_eq(eval_repr(&gc, closure, "(car nil)"), "()");
    ck_assert_str_eq(eval_repr(&gc, closure, "(cdr '())"), "()");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_loud_arithmetic)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(+ 1 \"a\")", "+ expects numbers, but got \"a\"");
    ck_assert_panics(&gc, closure, "(+ 'x 1)", "+ expects numbers, but got x");
    ck_assert_panics(&gc, closure, "(- \"a\")", "- expects numbers, but got \"a\"");
    ck_assert_panics(&gc, closure, "(- 5 nil)", "- expects numbers, but got ()");
    ck_assert_panics(&gc, closure, "(* 2 true)", "* expects numbers, but got true");
    ck_assert_panics(&gc, closure, "(/ 1 \"a\")", "/ expects numbers, but got \"a\"");
    ck_assert_panics(&gc, closure, "(/ \"a\" 1)", "/ expects numbers, but got \"a\"");

    // Division by zero
    ck_assert_panics(&gc, closure, "(/)", "/ expects at least 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(/ 0)", "/ can't divide by zero");
    ck_assert_panics(&gc, closure, "(/ 0.0)", "/ can't divide by zero");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 4)"), "0.25");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 2.0)"), "0.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ -4)"), "-0.25");
    ck_assert_panics(&gc, closure, "(/ 1 0)", "/ can't divide by zero");
    ck_assert_panics(&gc, closure, "(/ 1.0 0.0)", "/ can't divide by zero");
    ck_assert_panics(&gc, closure, "(divmod 7 0)", "divmod can't divide by zero");
    // The least int / -1 wraps: quotient the least int, remainder 0. (x86 traps on both.)
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod -9223372036854775808 -1)"), "(-9223372036854775808 0)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod 7 -1)"), "(-7 0)");

    // divmod arity and types
    ck_assert_panics(&gc, closure, "(divmod 1)", "divmod expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(divmod 1 2 3)", "divmod expects exactly 2 arguments, but got 3");
    ck_assert_panics(&gc, closure, "(divmod 1 2.0)", "divmod expects ints, but got 1 and 2.0");
    ck_assert_panics(&gc, closure, "(divmod \"a\" 2)", "divmod expects ints, but got \"a\" and 2");

    // Valid uses are unchanged
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 1 2 3)"), "6");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 1.5 2.5)"), "4.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 10 3 2)"), "5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 5.5 1.0)"), "4.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 2 3 4)"), "24");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 7 2)"), "3.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod 7 2)"), "(3 1)");
    // divmod floors (Python style): remainder takes the divisor's sign
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod -7 2)"), "(-4 1)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod 7 -2)"), "(-4 -1)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod -8 2)"), "(-4 0)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(divmod -7 -2)"), "(3 -1)");

    gc_free_all(&gc);
}
END_TEST

// Floats are never NaN (#17, #218): an operation whose result would be NaN
// panics there, naming the operands it met. Infinities are fine. (1e309 reads
// as inf: float literals overflow to inf, #186.)
START_TEST(test_float_nan_panics)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    const char *nan_msg = ": the result is not a number (NaN)";
    char want[200];
#define ASSERT_NAN_PANIC(src, op, lhs, rhs)                                            \
    do {                                                                               \
        snprintf(want, sizeof want, "%s can't combine %s and %s%s", op, lhs, rhs, nan_msg); \
        ck_assert_panics(&gc, closure, src, want);                                     \
    } while (0)

    ASSERT_NAN_PANIC("(- 1e309 1e309)", "-", "inf", "inf");
    ASSERT_NAN_PANIC("(+ 1e309 -1e309)", "+", "inf", "-inf");
    ASSERT_NAN_PANIC("(+ -1e309 1e309)", "+", "-inf", "inf");
    ASSERT_NAN_PANIC("(- -1e309 -1e309)", "-", "-inf", "-inf");
    ASSERT_NAN_PANIC("(* 0.0 1e309)", "*", "0.0", "inf");
    ASSERT_NAN_PANIC("(* 1e309 0.0)", "*", "inf", "0.0");
    ASSERT_NAN_PANIC("(* -0.0 -1e309)", "*", "-0.0", "-inf");
    ASSERT_NAN_PANIC("(/ 1e309 1e309)", "/", "inf", "inf");
    ASSERT_NAN_PANIC("(/ -1e309 1e309)", "/", "-inf", "inf");
    // The running result can be what meets the operand: here the sum
    // overflowed to inf before -inf arrived, and the product was 0.0
    ASSERT_NAN_PANIC("(+ 1e308 1e308 -1e309)", "+", "inf", "-inf");
    ASSERT_NAN_PANIC("(* 1e309 2.0 0.0)", "*", "inf", "0.0");
    ASSERT_NAN_PANIC("(* 1e-200 1e-200 1e309)", "*", "0.0", "inf");
    ASSERT_NAN_PANIC("(/ 1e200 1e-200 1e309)", "/", "inf", "inf");
    // Computed operands, not just literals
    ASSERT_NAN_PANIC("(- (* 1e200 1e200) (* 1e160 1e160))", "-", "inf", "inf");
    // 0.0 / 0.0 is division by zero, checked first
    ck_assert_panics(&gc, closure, "(/ 0.0 0.0)", "/ can't divide by zero");
    ck_assert_panics(&gc, closure, "(/ 1e309 0.0)", "/ can't divide by zero");
#undef ASSERT_NAN_PANIC

    // Infinity itself is allowed, and so is everything near a NaN that isn't one
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 1e309 1e309)"), "inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 1e309 -1e309)"), "inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 1e309 -1e309)"), "-inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 1e309 -2.0)"), "-inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 1e309 1.0)"), "inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 1e309)"), "-inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 1e309)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ -1e309)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 1.0 1e309)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 1e309 2.0)"), "inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 0.0 1e308)"), "0.0");
    ck_assert(eval_string(&gc, closure, "(= 1e309 (* 1e200 1e200))") == TRUE);
    ck_assert(eval_string(&gc, closure, "(< -1e309 -1e308)") == TRUE);
    // Float to int conversions of inf still panic
    ck_assert_panics(&gc, closure, "(int 1e309)", "int can't convert inf: out of range");

    // Nothing reads as NaN: `nan` is a read error (#93), `inf` is a literal,
    // and float literals overflow to inf
    ck_assert(eval_string(&gc, closure, "(= (read \"nan\") missing)") == TRUE);
    ck_assert(eval_string(&gc, closure, "(is-symbol (read \"-nan\"))") == TRUE);
    ck_assert_str_eq(eval_repr(&gc, closure, "(read \"inf\")"), "inf");
    ck_assert(eval_string(&gc, closure, "(= inf 1e309)") == TRUE);
    ck_assert_str_eq(eval_repr(&gc, closure, "(read \"1e99999\")"), "inf");

    gc_free_all(&gc);
}
END_TEST

// A float sum starts from its first operand, so a sum of negative zeros is
// -0.0, as in IEEE 754 (#368). `=` can't tell the zeros apart: compare reprs.
START_TEST(test_float_signed_zero)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_str_eq(eval_repr(&gc, closure, "(+ -0.0)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ -0.0 -0.0)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ -0.0 -0.0 -0.0)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 0.0)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ -0.0 0.0)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 0.0 -0.0)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ -0.0 -0.0 0.0)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 1.0 -1.0)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -0.0 0.0)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 0.0)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -0.0)"), "0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* -0.0)"), "-0.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* -1.0 0.0)"), "-0.0");
    // The empty sum is the int 0
    ck_assert_str_eq(eval_repr(&gc, closure, "(+)"), "0");

    gc_free_all(&gc);
}
END_TEST

// Property (#218): float + - * / either give exactly the IEEE result, which is
// never NaN, or panic because the IEEE result would be NaN (or for division by
// zero). The operands are drawn from the edge cases (+-inf, +-0.0, +-max,
// subnormals) and random bit patterns, folded left as the intrinsics do.
static uint64_t nan_prop_rng = 0x5EED218ULL;

static uint32_t nan_prop_next(void) {
    nan_prop_rng ^= nan_prop_rng << 13;
    nan_prop_rng ^= nan_prop_rng >> 7;
    nan_prop_rng ^= nan_prop_rng << 17;
    return (uint32_t)(nan_prop_rng >> 16);
}

static double nan_prop_operand(void) {
    static const double edges[] = {0.0, -0.0, 1.0, -1.0, 0.5, 2.0, DBL_MAX, -DBL_MAX, DBL_MIN,
                                   -DBL_MIN, 4.9406564584124654e-324, 1e300, 1e-300, 3.141592653589793,
                                   0.1, 0.2};
    uint32_t pick = nan_prop_next() % 8;
    if (pick == 0) return (nan_prop_next() & 1) ? INFINITY : -INFINITY;
    if (pick <= 4) return edges[nan_prop_next() % (sizeof edges / sizeof *edges)];
    for (;;) {
        uint64_t bits = ((uint64_t)nan_prop_next() << 32) | nan_prop_next();
        double f;
        memcpy(&f, &bits, sizeof f);
        if (!isnan(f)) return f;
    }
}

// Text that reads back as exactly `f`: 17 significant digits always suffice
// for a double, and the "." and exponent keep -0.0 a float.
static void nan_prop_literal(char *buf, size_t cap, double f) {
    if (isinf(f)) snprintf(buf, cap, f > 0 ? "1e309" : "-1e309");
    else snprintf(buf, cap, "%.16e", f);
}

START_TEST(test_float_arithmetic_never_nan)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    int iterations = 3000;
#ifdef LYRA_GC_STRESS
    iterations = 300;
#endif
    const char *ops = "+-*/";
    int panicked_nan = 0, gave_inf = 0;
    for (int it = 0; it < iterations; it++) {
        char op = ops[nan_prop_next() % 4];
        int n = 2 + (int)(nan_prop_next() % 3);
        char src[400];
        size_t len = (size_t)snprintf(src, sizeof src, "(%c", op);
        double acc = 0.0;
        bool expect_nan = false, expect_div_zero = false;
        for (int i = 0; i < n; i++) {
            double x = nan_prop_operand();
            char lit[40];
            nan_prop_literal(lit, sizeof lit, x);
            len += (size_t)snprintf(src + len, sizeof src - len, " %s", lit);
            if (expect_nan || expect_div_zero) continue;  // the intrinsic stops at the first panic
            volatile double r;
            if (i == 0) {
                r = (op == '+') ? 0.0 + x : (op == '*') ? 1.0 * x : x;
            } else if (op == '/' && x == 0.0) {
                expect_div_zero = true;
                continue;
            } else {
                r = op == '+' ? acc + x : op == '-' ? acc - x : op == '*' ? acc * x : acc / x;
            }
            if (isnan(r)) expect_nan = true;
            acc = r;
        }
        snprintf(src + len, sizeof src - len, ")");

        Value *result = NULL;
        bool panicked = eval_panics(&gc, closure, src, &result);
        if (expect_div_zero) {
            ck_assert_msg(panicked && strcmp(panic_message(), "/ can't divide by zero") == 0,
                          "iter %d: %s should panic with division by zero", it, src);
        } else if (expect_nan) {
            ck_assert_msg(panicked, "iter %d: %s should panic: its IEEE result is NaN", it, src);
            ck_assert_msg(strstr(panic_message(), "the result is not a number (NaN)") != NULL,
                          "iter %d: %s panicked with: %s", it, src, panic_message());
            panicked_nan++;
        } else {
            ck_assert_msg(!panicked, "iter %d: %s panicked: %s", it, src, panic_message());
            ck_assert_msg(result->type == TYPE_FLOAT, "iter %d: %s is not a float", it, src);
            double got = result->data.as_float;
            ck_assert_msg(!isnan(got), "iter %d: %s gave NaN", it, src);
            ck_assert_msg(memcmp(&got, (const void *)&acc, sizeof got) == 0,
                          "iter %d: %s gave %.17g, but IEEE gives %.17g", it, src, got, acc);
            if (isinf(got)) gave_inf++;
        }
    }
    // The generator must reach both edges, or the property is vacuous
    ck_assert_int_gt(panicked_nan, 0);
    ck_assert_int_gt(gave_inf, 0);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_no_implicit_promotion)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(+ 1 2.5)", "+ can't combine 1 and 2.5: mixed int and float");
    ck_assert_panics(&gc, closure, "(+ 1.5 2)", "+ can't combine 1.5 and 2: mixed int and float");
    ck_assert_panics(&gc, closure, "(+ 1 2 3.0)", "+ can't combine 1 and 3.0: mixed int and float");
    ck_assert_panics(&gc, closure, "(- 5 1.0)", "- can't combine 5 and 1.0: mixed int and float");
    ck_assert_panics(&gc, closure, "(* 2.0 3)", "* can't combine 2.0 and 3: mixed int and float");
    ck_assert_panics(&gc, closure, "(/ 7 2.0)", "/ can't combine 7 and 2.0: mixed int and float");
    ck_assert_panics(&gc, closure, "(/ 7.0 2)", "/ can't combine 7.0 and 2: mixed int and float");

    // Nullary and unary forms keep their type
    ck_assert_str_eq(eval_repr(&gc, closure, "(+)"), "0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(*)"), "1");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 2.5)"), "-2.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 5)"), "-5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -3)"), "3");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 0)"), "0");
    ck_assert_panics(&gc, closure, "(-)", "- expects at least 1 argument, but got 0");
    // Int arithmetic wraps in two's complement
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -9223372036854775808)"), "-9223372036854775808");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 9223372036854775807 1)"), "-9223372036854775808");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -9223372036854775808 1)"), "9223372036854775807");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 9223372036854775807 2)"), "-2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* -9223372036854775808 -1)"), "-9223372036854775808");
    // ... at 64 bits, not 32 (#398)
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 2147483647 1)"), "2147483648");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -2147483648 1)"), "-2147483649");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- -2147483648)"), "2147483648");
    ck_assert_str_eq(eval_repr(&gc, closure, "(- 4294967296)"), "-4294967296");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 65536 65536)"), "4294967296");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 4294967296 4294967296)"), "0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 3037000500 3037000500)"), "-9223372036709301616");
    ck_assert_str_eq(eval_repr(&gc, closure, "(string -9223372036854775808 \" \" 9223372036854775807)"), "\"-9223372036854775808 9223372036854775807\"");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 2.5 2.0)"), "5.0");
    // Floats are doubles (#325)
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 0.1 0.2)"), "0.30000000000000004");
    ck_assert(eval_string(&gc, closure, "(= (+ 0.1 0.2) 0.3)") == FALSE);
    ck_assert(eval_string(&gc, closure, "(< 0.3 (+ 0.1 0.2))") == TRUE);
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 1 3)"), "0.3333333333333333");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 2147483647 1)"), "2147483647.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 16777216.0 1.0)"), "16777217.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 9007199254740992.0 1.0)"), "9007199254740992.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(* 1e308 10.0)"), "inf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(/ 5e-324 2.0)"), "0.0");
    ck_assert(eval_string(&gc, closure, "(< 0.0 (/ 2.2250738585072014e-308 2.0))") == TRUE);

    // Explicit conversion makes mixed arithmetic expressible
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ (float 1) 2.5)"), "3.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(+ 1 (int 2.9))"), "3");

    gc_free_all(&gc);
}
END_TEST

// Two ints that differ only above bit 31 are different everywhere: compared,
// matched, hashed and used as keys (#398).
START_TEST(test_ints_differing_above_32_bits)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert(eval_string(&gc, closure, "(= 1 4294967297)") == FALSE);
    ck_assert(eval_string(&gc, closure, "(= 4294967297 (+ 4294967296 1))") == TRUE);
    ck_assert(eval_string(&gc, closure, "(< 4294967296 1)") == FALSE);
    ck_assert(eval_string(&gc, closure, "(<= 4294967297 1)") == FALSE);
    ck_assert(eval_string(&gc, closure, "(> 4294967296 1)") == TRUE);
    ck_assert(eval_string(&gc, closure, "(>= -4294967296 0)") == FALSE);
    ck_assert(eval_string(&gc, closure, "(< -9223372036854775808 9223372036854775807)") == TRUE);
    // Exact above 2^53 too: nothing compares through a float
    ck_assert(eval_string(&gc, closure, "(< 9007199254740992 9007199254740993)") == TRUE);
    ck_assert(eval_string(&gc, closure, "(= 9007199254740992 9007199254740993)") == FALSE);
    ck_assert_panics(&gc, closure, "(< 9007199254740993 9007199254740992.0)",
                     "< can't compare 9007199254740993 and 9007199254740992.0: mixed int and float");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match 4294967297 (1 'low) (4294967297 'whole) (_ 'none))"), "whole");
    // Equal ints hash equally however they were made
    ck_assert_str_eq(eval_repr(&gc, closure, "(get (dict (4294967297 'a) (1 'b)) (+ 4294967296 1))"), "a");
    ck_assert_str_eq(eval_repr(&gc, closure, "(= missing (get (dict (4294967297 'a)) 1))"), "true");
    ck_assert_str_eq(eval_repr(&gc, closure, "(count (set 0 4294967296 -4294967296 -9223372036854775808 9223372036854775807 (+ 9223372036854775807 1)))"), "5");

    gc_free_all(&gc);
}
END_TEST

// An int that becomes an exit status is range-checked before it is cut to one.
START_TEST(test_panic_status_is_not_truncated)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    ck_assert_panics(&gc, closure, "(panic-with-status 4294967297 \"x\")",
                     "panic-with-status expects an exit status from 1 to 255, but got 4294967297");
    ck_assert_panics(&gc, closure, "(panic-with-status -4294967295 \"x\")",
                     "panic-with-status expects an exit status from 1 to 255, but got -4294967295");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_div_and_mod)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Rounded toward negative infinity; mod takes the divisor's sign
    static const struct { const char *a, *b, *div, *mod; } CASES[] = {
        {"7", "2", "3", "1"}, {"-7", "2", "-4", "1"}, {"7", "-2", "-4", "-1"}, {"-7", "-2", "3", "-1"},
        {"8", "2", "4", "0"}, {"-8", "2", "-4", "0"}, {"8", "-2", "-4", "0"}, {"-8", "-2", "4", "0"},
        {"0", "5", "0", "0"}, {"0", "-5", "0", "0"}, {"1", "3", "0", "1"}, {"-1", "3", "-1", "2"}, {"1", "-3", "-1", "-2"},
        {"7", "-1", "-7", "0"},
        // Needs all 64 bits of both operands
        {"4294967296", "3", "1431655765", "1"}, {"5", "4294967296", "0", "5"}, {"-5", "4294967296", "-1", "4294967291"},
        {"9007199254740993", "2", "4503599627370496", "1"},
        {"9223372036854775807", "-9223372036854775808", "-1", "-1"}, {"-9223372036854775808", "9223372036854775807", "-2", "9223372036854775806"},
        {"-9223372036854775808", "-9223372036854775808", "1", "0"}, {"-9223372036854775808", "1", "-9223372036854775808", "0"}, {"-9223372036854775808", "2", "-4611686018427387904", "0"},
        // Wraps, as divmod does; x86 traps on both unless they are special-cased
        {"-9223372036854775808", "-1", "-9223372036854775808", "0"},
    };
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        char src[128], want[128];
        snprintf(src, sizeof src, "(div %s %s)", CASES[i].a, CASES[i].b);
        ck_assert_msg(strcmp(eval_repr(&gc, closure, src), CASES[i].div) == 0, "%s should be %s", src, CASES[i].div);
        snprintf(src, sizeof src, "(mod %s %s)", CASES[i].a, CASES[i].b);
        ck_assert_msg(strcmp(eval_repr(&gc, closure, src), CASES[i].mod) == 0, "%s should be %s", src, CASES[i].mod);
        snprintf(src, sizeof src, "(divmod %s %s)", CASES[i].a, CASES[i].b);
        snprintf(want, sizeof want, "(%s %s)", CASES[i].div, CASES[i].mod);
        ck_assert_msg(strcmp(eval_repr(&gc, closure, src), want) == 0, "%s should be %s", src, want);
    }

    ck_assert_panics(&gc, closure, "(div 7 0)", "div can't divide by zero");
    ck_assert_panics(&gc, closure, "(mod 7 0)", "mod can't divide by zero");
    ck_assert_panics(&gc, closure, "(div 0 0)", "div can't divide by zero");
    ck_assert_panics(&gc, closure, "(div 1)", "div expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(mod 1 2 3)", "mod expects exactly 2 arguments, but got 3");
    ck_assert_panics(&gc, closure, "(div 1 2.0)", "div expects ints, but got 1 and 2.0");
    ck_assert_panics(&gc, closure, "(mod 1.0 2)", "mod expects ints, but got 1.0 and 2");
    ck_assert_panics(&gc, closure, "(div \"a\" 0)", "div expects ints, but got \"a\" and 0");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_int_float_conversion)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_str_eq(eval_repr(&gc, closure, "(int 42)"), "42");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int 2.9)"), "2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int -2.9)"), "-2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int -0.5)"), "0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(float 3)"), "3.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(float -3)"), "-3.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(float 2.5)"), "2.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float -2147483648))"), "-2147483648");

    ck_assert_str_eq(eval_repr(&gc, closure, "(floor 2.5)"), "2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(floor -2.5)"), "-3");
    ck_assert_str_eq(eval_repr(&gc, closure, "(ceiling 2.5)"), "3");
    ck_assert_str_eq(eval_repr(&gc, closure, "(ceiling -2.5)"), "-2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round 2.4)"), "2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round 2.6)"), "3");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round 0.5)"), "1");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round 1.5)"), "2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round 2.5)"), "3");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round -2.5)"), "-3");
    ck_assert_str_eq(eval_repr(&gc, closure, "(round -3.5)"), "-4");
    ck_assert_str_eq(eval_repr(&gc, closure, "(truncate -2.9)"), "-2");
    ck_assert_str_eq(eval_repr(&gc, closure, "(truncate 5)"), "5");
    ck_assert_panics(&gc, closure, "(truncate 1e19)", "truncate can't convert 10000000000000000000.0: out of range");
    ck_assert_str_eq(eval_repr(&gc, closure, "(floor 7)"), "7");
    ck_assert_panics(&gc, closure, "(floor 1e19)", "floor can't convert 10000000000000000000.0: out of range");
    ck_assert_panics(&gc, closure, "(round 'x)", "round expects a number, but got x");
    ck_assert_panics(&gc, closure, "(ceiling)", "ceiling expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(int)", "int expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(float 1 2)", "float expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(int \"42\")", "int expects a number, but got \"42\"");
    ck_assert_panics(&gc, closure, "(float 'x)", "float expects a number, but got x");
    ck_assert_panics(&gc, closure, "(int 1e300)", "int can't convert 1e300: out of range");
    ck_assert_panics(&gc, closure, "(int -1e19)", "int can't convert -10000000000000000000.0: out of range");
    // An int converts to the nearest double (#398): exactly up to 2^53, then
    // ties to even.
    ck_assert_str_eq(eval_repr(&gc, closure, "(float 16777217)"), "16777217.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float 4294967297))"), "4294967297");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float 9007199254740991))"), "9007199254740991");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float 9007199254740992))"), "9007199254740992");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float 9007199254740993))"), "9007199254740992");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float 9007199254740995))"), "9007199254740996");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float -9007199254740993))"), "-9007199254740992");
    // `/` converts the same way, which is why `div` exists.
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (/ 9007199254740993 1))"), "9007199254740992");
    ck_assert_str_eq(eval_repr(&gc, closure, "(div 9007199254740993 1)"), "9007199254740993");
    // The edges: -2^63 is an int and 2^63 isn't, and the check is on the
    // rounded value. The greatest double below 2^63 is 2^63 - 1024.
    ck_assert_str_eq(eval_repr(&gc, closure, "(int 2147483648.0)"), "2147483648");
    ck_assert_str_eq(eval_repr(&gc, closure, "(floor -4294967296.5)"), "-4294967297");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int 9223372036854774784.0)"), "9223372036854774784");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int -9223372036854775808.0)"), "-9223372036854775808");
    ck_assert_str_eq(eval_repr(&gc, closure, "(int (float -9223372036854775808))"), "-9223372036854775808");
    // (float 9223372036854775807) rounds up to 2^63, out of range
    ck_assert(eval_string(&gc, closure, "(= (float 9223372036854775807) 9223372036854775808.0)") == TRUE);
    static const char *const FNS[] = {"int", "truncate", "floor", "ceiling", "round"};
    static const char *const TOO_BIG[] = {"9223372036854775808.0", "-9223372036854777856.0", "inf", "-inf"};
    for (size_t f = 0; f < sizeof FNS / sizeof FNS[0]; f++) {
        for (size_t i = 0; i < sizeof TOO_BIG / sizeof TOO_BIG[0]; i++) {
            char src[64], want[128], value[64];
            snprintf(value, sizeof value, "%s", eval_repr(&gc, closure, TOO_BIG[i]));
            snprintf(src, sizeof src, "(%s %s)", FNS[f], TOO_BIG[i]);
            snprintf(want, sizeof want, "%s can't convert %s: out of range", FNS[f], value);
            ck_assert_panics(&gc, closure, src, want);
        }
    }

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_loud_comparison)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert_panics(&gc, closure, "(=)", "= expects exactly 2 arguments, but got 0");
    ck_assert_panics(&gc, closure, "(= 1)", "= expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(= 1 2 3)", "= expects exactly 2 arguments, but got 3");
    ck_assert_panics(&gc, closure, "(< 1)", "< expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(<= 1 2 3)", "<= expects exactly 2 arguments, but got 3");
    ck_assert_panics(&gc, closure, "(> 1)", "> expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(>=)", ">= expects exactly 2 arguments, but got 0");
    ck_assert_panics(&gc, closure, "(< 1 \"a\")", "< expects two numbers or two strings, but got 1 and \"a\"");
    ck_assert_panics(&gc, closure, "(> \"a\" 1)", "> expects two numbers or two strings, but got \"a\" and 1");
    ck_assert_str_eq(eval_repr(&gc, closure, "(> \"b\" \"a\")"), "true");  // strings compare bytewise
    ck_assert_panics(&gc, closure, "(< 1 2.0)", "< can't compare 1 and 2.0: mixed int and float");

    // = across different types is simply false (not an error)
    ck_assert_str_eq(eval_repr(&gc, closure, "(= 1 \"a\")"), "false");
    ck_assert_str_eq(eval_repr(&gc, closure, "(= 1 1.0)"), "false");
    ck_assert_str_eq(eval_repr(&gc, closure, "(< 1 2)"), "true");
    ck_assert_str_eq(eval_repr(&gc, closure, "(>= 2.5 2.5)"), "true");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_loud_eval_and_special_forms)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // () is nil, and evaluates to itself
    Value *result = eval_string(&gc, closure, "()");
    ck_assert_ptr_nonnull(result);
    ck_assert(is_nil(result));
    ck_assert_panics(&gc, closure, "(())", "a call expects a function, but got ()");

    // Special forms
    ck_assert_panics(&gc, closure, "(quote)", "quote expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(quote a b)", "quote expects exactly 1 argument, but got 2");
    ck_assert_panics(&gc, closure, "(quasiquote)", "quasiquote expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "`(a (unquote))", "unquote expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "`(a (unquote-splicing))",
                     "unquote-splicing expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "`(a ,@5)", "unquote-splicing expects a list, but got 5");
    ck_assert_panics(&gc, closure, "(if)",
                     "if expects a condition, a then-branch and an optional else-branch, but got 0 arguments");
    ck_assert_panics(&gc, closure, "(if true)",
                     "if expects a condition, a then-branch and an optional else-branch, but got 1 argument");
    ck_assert_panics(&gc, closure, "(if true 1 2 3)",
                     "if expects a condition, a then-branch and an optional else-branch, but got 4 arguments");
    ck_assert_panics(&gc, closure, "(define)", "define expects exactly 2 arguments, but got 0");
    ck_assert_panics(&gc, closure, "(define x)", "define expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(define 5 1)", "define expects a symbol as its name, but got 5");
    ck_assert_panics(&gc, closure, "(define (f x) x)",
                     "define expects a symbol as its name, but got (f x)");
    ck_assert_panics(&gc, closure, "(define (1 2) 3)", "define expects a symbol as its name, but got (1 2)");
    ck_assert_panics(&gc, closure, "(define-macro m)", "define-macro expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(lambda)", "lambda expects a parameter list, but got 0 arguments");

    // Type predicates take exactly one argument
    ck_assert_panics(&gc, closure, "(is-int)", "is-int expects exactly 1 argument, but got 0");
    ck_assert_panics(&gc, closure, "(is-nil 1 2)", "is-nil expects exactly 1 argument, but got 2");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_loud_call_arity)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define add (lambda (a b) (+ a b)))");
    ck_assert_panics(&gc, closure, "(add 1)", "add expects exactly 2 arguments, but got 1");
    ck_assert_panics(&gc, closure, "(add 1 2 3)", "add expects exactly 2 arguments, but got 3");
    ck_assert_panics(&gc, closure, "((lambda (x) x))", "a function expects exactly 1 argument, but got 0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(add 1 2)"), "3");

    // Variadics: a required prefix, then anything (including nothing)
    eval_string(&gc, closure, "(define rest (lambda (a *xs) xs))");
    ck_assert_panics(&gc, closure, "(rest)", "rest expects at least 1 argument, but got 0");
    ck_assert_str_eq(eval_repr(&gc, closure, "(rest 1)"), "()");
    ck_assert_str_eq(eval_repr(&gc, closure, "(rest 1 2 3)"), "(2 3)");
    ck_assert_str_eq(eval_repr(&gc, closure, "((lambda (*xs) xs))"), "()");

    // Destructuring
    eval_string(&gc, closure, "(define d (lambda ((a b)) (+ a b)))");
    ck_assert_panics(&gc, closure, "(d 5)", "the pattern `(a b)` expects a list of 2 elements, but got 5");
    ck_assert_panics(&gc, closure, "(d '(1))", "the pattern `(a b)` expects a list of 2 elements, but got (1)");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_repr_float_writes_into_string)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // repr of a float used to print straight to stdout and return an empty string
    ck_assert_str_eq(eval_repr(&gc, closure, "3.0"), "3.0");
    ck_assert_str_eq(eval_repr(&gc, closure, "3.14159"), "3.14159");
    ck_assert_str_eq(eval_repr(&gc, closure, "-2.5"), "-2.5");
    ck_assert_str_eq(eval_repr(&gc, closure, "'(1 2.5 \"x\" 4.0)"), "(1 2.5 \"x\" 4.0)");

    gc_free_all(&gc);
}
END_TEST

// Whole-file I/O. Files live in the working directory under names unique to
// this test and are removed afterwards. The non-ASCII file name is spelled
// with escapes so the test doesn't depend on the compiler's source encoding.
#define IO_TEST_NAME "lyra_io_test_file.tmp"
#define IO_TEST_UTF8_NAME "lyra_io_t\xc3\xa9st_\xe2\x82\xac.tmp"

static const char *eval_str_of(GC *gc, Closure *closure, const char *src) {
    Value *v = eval_string(gc, closure, src);
    return (v && v->type == TYPE_STRING) ? utstring_body(v->data.as_string) : NULL;
}

START_TEST(test_file_io_round_trip)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *r = eval_string(&gc, closure, "(write-file \"" IO_TEST_NAME "\" \"hello\\nworld\")");
    ck_assert(r == TRUE);
    ck_assert_str_eq(eval_str_of(&gc, closure, "(read-file \"" IO_TEST_NAME "\")"), "hello\nworld");

    // Writing again truncates
    eval_string(&gc, closure, "(write-file \"" IO_TEST_NAME "\" \"x\")");
    ck_assert_str_eq(eval_str_of(&gc, closure, "(read-file \"" IO_TEST_NAME "\")"), "x");

    remove(IO_TEST_NAME);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_file_io_missing_and_empty)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *r = eval_string(&gc, closure, "(read-file \"no/such/file.txt\")");
    ck_assert(r != NULL && is_nil(r));

    eval_string(&gc, closure, "(write-file \"" IO_TEST_NAME "\" \"\")");
    const char *s = eval_str_of(&gc, closure, "(read-file \"" IO_TEST_NAME "\")");
    ck_assert_ptr_nonnull(s);
    ck_assert_str_eq(s, "");

    remove(IO_TEST_NAME);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_file_io_binary_mode)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // CRLF and embedded NUL bytes must survive in both directions.
    const char raw[] = "a\r\nb\0c\r\n";
    const size_t raw_len = sizeof(raw) - 1;
    FILE *f = fopen(IO_TEST_NAME, "wb");
    ck_assert_ptr_nonnull(f);
    fwrite(raw, 1, raw_len, f);
    fclose(f);

    Value *v = eval_string(&gc, closure, "(read-file \"" IO_TEST_NAME "\")");
    ck_assert(v != NULL && v->type == TYPE_STRING);
    ck_assert_uint_eq(utstring_len(v->data.as_string), raw_len);
    ck_assert(memcmp(utstring_body(v->data.as_string), raw, raw_len) == 0);

    // Write it back out and compare the bytes on disk.
    eval_string(&gc, closure, "(write-file \"" IO_TEST_NAME "\" (read-file \"" IO_TEST_NAME "\"))");
    char back[32];
    f = fopen(IO_TEST_NAME, "rb");
    ck_assert_ptr_nonnull(f);
    size_t n = fread(back, 1, sizeof(back), f);
    fclose(f);
    ck_assert_uint_eq(n, raw_len);
    ck_assert(memcmp(back, raw, n) == 0);

    // A CRLF written from Lyra source stays CRLF on disk
    eval_string(&gc, closure, "(write-file \"" IO_TEST_NAME "\" \"a\\r\\nb\")");
    f = fopen(IO_TEST_NAME, "rb");
    ck_assert_ptr_nonnull(f);
    n = fread(back, 1, sizeof(back), f);
    fclose(f);
    ck_assert_uint_eq(n, 4);
    ck_assert(memcmp(back, "a\r\nb", 4) == 0);

    remove(IO_TEST_NAME);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_file_io_utf8_path_and_contents)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    Value *r = eval_string(&gc, closure,
        "(write-file \"" IO_TEST_UTF8_NAME "\" \"caf\xc3\xa9 \xe2\x82\xac\")");
    ck_assert(r == TRUE);
    ck_assert_str_eq(eval_str_of(&gc, closure, "(read-file \"" IO_TEST_UTF8_NAME "\")"),
                     "caf\xc3\xa9 \xe2\x82\xac");

    // On Windows plain fopen would have created a differently named file;
    // reaching it through the UTF-8 helper confirms the name is what we wrote.
    FILE *f = platform_fopen_utf8(IO_TEST_UTF8_NAME, "rb");
    ck_assert_ptr_nonnull(f);
    fclose(f);
#ifdef _WIN32
    _wremove(L"lyra_io_t\x00e9st_\x20ac.tmp");
#else
    remove(IO_TEST_UTF8_NAME);
#endif
    gc_free_all(&gc);
}
END_TEST

// load-file reads exact bytes (binary mode: CRLF kept, a Ctrl-Z byte doesn't
// end the read) from a UTF-8 path.
START_TEST(test_load_file_binary_and_utf8_path)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    FILE *f = platform_fopen_utf8(IO_TEST_UTF8_NAME, "wb");
    ck_assert_ptr_nonnull(f);
    fwrite("a\r\nb\x1a" "c\r\n", 1, 8, f);
    fclose(f);

    const char *s = eval_str_of(&gc, closure, "(load-file \"" IO_TEST_UTF8_NAME "\")");
    ck_assert_ptr_nonnull(s);
    ck_assert_str_eq(s, "a\r\nb\x1a" "c\r\n");

#ifdef _WIN32
    _wremove(L"lyra_io_t\x00e9st_\x20ac.tmp");
#else
    remove(IO_TEST_UTF8_NAME);
#endif
    gc_free_all(&gc);
}
END_TEST

// A module directory and file with non-ASCII names, CRLF line endings.
#define MOD_TEST_DIR "t\xc3\xabst_m\xc3\xb6" "dule"
START_TEST(test_import_utf8_path_and_crlf)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = module_new_program(&gc);  // contexts share its prelude root
    GC_ROOT(&gc, closure);

#ifdef _WIN32
    _wmkdir(L"t\x00ebst_m\x00f6" L"dule");
#else
    mkdir(MOD_TEST_DIR, 0755);
#endif
    FILE *f = platform_fopen_utf8(MOD_TEST_DIR "/t\xc3\xabst_f\xc3\xaf" "le.lyra", "wb");
    ck_assert_ptr_nonnull(f);
    const char *src = "(export crlf-a)\r\n(define crlf-a 42)\r\n";
    fwrite(src, 1, strlen(src), f);
    fclose(f);

    eval_string(&gc, closure, "(import \"" MOD_TEST_DIR "/t\xc3\xabst_f\xc3\xaf" "le.lyra\" (crlf-a))");
    Value *v = eval_string(&gc, closure, "crlf-a");
    ck_assert_ptr_nonnull(v);
    ck_assert(v->type == TYPE_INT);
    ck_assert_int_eq(v->data.as_int, 42);

#ifdef _WIN32
    _wremove(L"t\x00ebst_m\x00f6" L"dule/t\x00ebst_f\x00ef" L"le.lyra");
    _wrmdir(L"t\x00ebst_m\x00f6" L"dule");
#else
    remove(MOD_TEST_DIR "/t\xc3\xabst_f\xc3\xaf" "le.lyra");
    rmdir(MOD_TEST_DIR);
#endif
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_file_io_failures_and_errors)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Writing into a directory that doesn't exist fails with nil, no panic
    Value *result = NULL;
    ck_assert(!eval_panics(&gc, closure, "(write-file \"no/such/dir/f.txt\" \"x\")", &result));
    ck_assert(result != NULL && is_nil(result));

    // Wrong argument types are programmer errors
    ck_assert(eval_panics(&gc, closure, "(read-file 5)", &result));
    ck_assert(eval_panics(&gc, closure, "(write-file \"" IO_TEST_NAME "\" 5)", &result));
    ck_assert(eval_panics(&gc, closure, "(write-file 5 \"x\")", &result));

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_panic_io_failures_are_not_panics)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // I/O failures will become err results in a later task; for now they
    // still report and return nil rather than panicking.
    Value *result = NULL;
    ck_assert(!eval_panics(&gc, closure, "(load-file \"no/such/file.lyra\")", &result));
    ck_assert_ptr_nonnull(result);
    ck_assert(is_nil(result));

    result = NULL;
    ck_assert(!eval_panics(&gc, closure, "(list-directory \"no/such/dir\")", &result));
    ck_assert_ptr_nonnull(result);
    ck_assert(is_nil(result));

    gc_free_all(&gc);
}
END_TEST

// Catch a panic in an inner handler, then raise a new one that must reach the
// outer handler. Returns true if it did.
static bool nested_panic_reaches_outer(GC *gc, Closure *closure) {
    PanicHandler outer;
    panic_push(&outer, gc);
    if (setjmp(outer.env) != 0) {
        return true;
    }
    if (eval_panics(gc, closure, "(panic \"inner\")", NULL)) {
        lyra_panic("outer");
    }
    panic_pop(&outer);
    return false;
}

START_TEST(test_panic_session_survives)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define x 10)");

    // Definitions that completed before the panic are kept; nothing is rolled back
    ck_assert_panics(&gc, closure, "(begin (define y 20) (panic \"stop\") (define z 30))", "stop");
    Value *result = eval_string(&gc, closure, "(+ x y)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->data.as_int, 30);
    ck_assert_panics(&gc, closure, "z", "undefined variable: `z`");

    // Panic in the middle of building an argument list and a quasiquote,
    // then collect: the half-built, now-unreachable cells must be safe to sweep
    ck_assert_panics(&gc, closure, "(+ 1 2 (panic \"mid-args\") 4)", "mid-args");
    ck_assert_panics(&gc, closure, "`(1 2 ,(panic \"mid-qq\") 4)", "mid-qq");
    ck_assert_panics(&gc, closure, "(map '(1 2 3 4) (lambda (n) (if (= n 3) (panic \"in map\") n)))",
                     "in map");
    gc_collect(&gc, closure);

    // The interpreter still works normally afterwards
    result = eval_string(&gc, closure, "(map '(1 2 3) (lambda (n) (* n x)))");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 30);

    // Handlers nest: an inner caught panic doesn't disturb an outer handler,
    // and once both are popped a successful evaluation needs no handler at all
    ck_assert(nested_panic_reaches_outer(&gc, closure));
    ck_assert_str_eq(panic_message(), "outer");
    result = eval_string(&gc, closure, "(+ 1 1)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->data.as_int, 2);

    gc_free_all(&gc);
}
END_TEST

// --- Execution contexts: panic and stack-guard state is per context ---

// Raise a panic with `message` and `status` under a handler installed in the
// current context; return true if that handler caught it.
static bool panic_caught_here(GC *gc, int status, const char *message) {
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) == 0) {
        lyra_panic_with_status(status, "%s", message);
    }
    return true;
}

// What test_exec_context_isolates_panic_state sees inside its protected
// region, recorded there and asserted only after the handler is gone (a
// failed ck_assert longjmps in Check's no-fork mode). Static, so it survives
// the longjmp without `volatile`.
static struct {
    ExecContext *previous;
    bool swapped_out_was_task;
    size_t fresh_length;
    int fresh_status;
    PanicHandler *fresh_innermost;
    uintptr_t fresh_limit, task_limit, main_limit_before, main_limit_after;
    bool caught;
    PanicHandler *task_innermost_after;
    char task_message[32];
    size_t task_length;
    int task_status;
    ExecContext *current_after;
    char main_message_after[32];
    int main_status_after;
    PanicHandler *main_innermost_after;
    bool past_task_panic, past_task_panic_at_landing;
    int outer_landings;
    bool fresh_location_empty, main_location_kept;
    char landing_message[32];
} ctx_seen;

START_TEST(test_exec_context_isolates_panic_state)
{
    GC gc;
    gc_init(&gc);
    ExecContext *main_ctx = exec_context_current();
    ck_assert_ptr_nonnull(main_ctx);

    ck_assert(panic_caught_here(&gc, PANIC_DEFAULT_STATUS, "in main"));
    ck_assert_str_eq(panic_message(), "in main");
    memset(&ctx_seen, 0, sizeof ctx_seen);

    // An outer handler stays installed in the main context while another
    // context runs: a panic there must not reach it. Checked below by counting
    // landings here (exactly one, after the task's panic was caught, carrying
    // the main context's own message).
    PanicHandler outer;
    panic_push(&outer, &gc);
    if (setjmp(outer.env) == 0) {
        // A marker no real position looks like: the task's panic must
        // record its position in its own context, not over this
        main_ctx->diagnostic.line = SIZE_MAX;
        ExecContext task;
        exec_context_init(&task);
        ctx_seen.main_limit_before = main_ctx->stack_guard_limit;
        ctx_seen.previous = exec_context_set_current(&task);

        // A fresh context: no message, default status, no handlers, an
        // uninitialized stack guard
        ctx_seen.fresh_length = panic_message_length();
        ctx_seen.fresh_status = panic_exit_status();
        ctx_seen.fresh_innermost = task.panic_innermost;
        ctx_seen.fresh_limit = task.stack_guard_limit;
        ctx_seen.fresh_location_empty = panic_location()[0] == '\0';
        stack_guard_check();  // initializes this context's limit only
        ctx_seen.task_limit = task.stack_guard_limit;

        ctx_seen.caught = panic_caught_here(&gc, 7, "in task");
        ctx_seen.past_task_panic = true;  // not set if it jumped to `outer`
        ctx_seen.task_innermost_after = task.panic_innermost;
        ctx_seen.task_length = panic_message_length();
        ctx_seen.task_status = panic_exit_status();
        snprintf(ctx_seen.task_message, sizeof ctx_seen.task_message, "%s", panic_message());

        ctx_seen.swapped_out_was_task = exec_context_set_current(ctx_seen.previous) == &task;

        // Back in the main context, its own state is untouched
        ctx_seen.current_after = exec_context_current();
        snprintf(ctx_seen.main_message_after, sizeof ctx_seen.main_message_after, "%s", panic_message());
        ctx_seen.main_status_after = panic_exit_status();
        ctx_seen.main_innermost_after = main_ctx->panic_innermost;
        ctx_seen.main_limit_after = main_ctx->stack_guard_limit;
        ctx_seen.main_location_kept = panic_diagnostic() == &main_ctx->diagnostic &&
                                      main_ctx->diagnostic.line == SIZE_MAX;

        // and the outer handler still catches the main context's panics
        lyra_panic("to outer");
    } else {
        // Back on the main context first, so a wrong landing (still inside the
        // task context) can't leave its state installed for later tests
        if (exec_context_current() != main_ctx) exec_context_set_current(main_ctx);
        // Every landing here is recorded: the task's panic must not be one
        ctx_seen.outer_landings++;
        if (ctx_seen.outer_landings == 1) {
            ctx_seen.past_task_panic_at_landing = ctx_seen.past_task_panic;
            snprintf(ctx_seen.landing_message, sizeof ctx_seen.landing_message, "%s", panic_message());
        }
    }
    ck_assert_int_eq(ctx_seen.outer_landings, 1);
    ck_assert(ctx_seen.past_task_panic_at_landing);
    ck_assert_str_eq(ctx_seen.landing_message, "to outer");
    ck_assert_str_eq(panic_message(), "to outer");
    ck_assert_ptr_null(main_ctx->panic_innermost);

    ck_assert_ptr_eq(ctx_seen.previous, main_ctx);
    ck_assert_uint_eq(ctx_seen.fresh_length, 0);
    ck_assert_int_eq(ctx_seen.fresh_status, PANIC_DEFAULT_STATUS);
    ck_assert_ptr_null(ctx_seen.fresh_innermost);
    ck_assert(ctx_seen.fresh_limit == UINTPTR_MAX);
    ck_assert(ctx_seen.task_limit != UINTPTR_MAX);
    ck_assert(ctx_seen.caught);
    ck_assert_ptr_null(ctx_seen.task_innermost_after);
    ck_assert_str_eq(ctx_seen.task_message, "in task");
    ck_assert_uint_eq(ctx_seen.task_length, strlen("in task"));
    ck_assert_int_eq(ctx_seen.task_status, 7);
    ck_assert(ctx_seen.swapped_out_was_task);
    ck_assert_ptr_eq(ctx_seen.current_after, main_ctx);
    ck_assert_str_eq(ctx_seen.main_message_after, "in main");
    ck_assert_int_eq(ctx_seen.main_status_after, PANIC_DEFAULT_STATUS);
    ck_assert_ptr_eq(ctx_seen.main_innermost_after, &outer);
    ck_assert(ctx_seen.main_limit_after == ctx_seen.main_limit_before);
    ck_assert(ctx_seen.fresh_location_empty);
    ck_assert(ctx_seen.main_location_kept);
    gc_free_all(&gc);
}
END_TEST

// --- GC marking is iterative: huge and deep structures don't overflow the C stack ---

// A closure key for `name`
static UT_string *gc_test_name(GC *gc, const char *name) {
    UT_string *key = gc_alloc_string(gc);
    utstring_printf(key, "%s", name);
    return key;
}

// The long and deep lists below are as long as the C stack is deep (sized
// from the real stack, test_support.h), so a marker that recursed once per
// element would overflow it.
START_TEST(test_gc_long_list)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    gc_set_auto_collect(&gc, false);  // the list is built unrooted in C; only explicit collections
    int n = depth_to_exhaust_stack();
    Value *list = NIL;
    for (int i = 0; i < n; i++) list = list_append(&gc, make_int(&gc, i), list);
    UT_string *key = gc_test_name(&gc, "big");
    set_var(&gc, closure, key, list);

    gc_collect(&gc, closure);
    ck_assert_uint_gt(gc.num_objects, 2 * (size_t)n);  // everything survived: n cells, n ints
    ck_assert_int_eq(list_length(list), n);
    ck_assert_int_eq(list_head(list)->data.as_int, n - 1);

    // Dropping the only reference frees it all
    del_var(closure, key);
    gc_collect(&gc, closure);
    ck_assert_uint_lt(gc.num_objects, 100);
    gc_free_all(&gc);
}
END_TEST

// A list cell is one GC object (its Value and Cons together), and a root on it
// keeps what its car and cdr reach.
START_TEST(test_gc_cons_cell_is_one_object)
{
    GC gc;
    gc_init(&gc);
    Value *list = NULL;
    size_t roots = gc_root_depth(&gc);
    GC_ROOT(&gc, list);
    list = list_append(&gc, make_int(&gc, 2), NIL);
    list = list_append(&gc, make_int(&gc, 1), list);
    ck_assert_uint_eq(gc.num_objects, 4);  // two cells, two ints

    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 4);
    ck_assert_int_eq(list_head(list)->data.as_int, 1);
    ck_assert_int_eq(list_head(list_tail(list))->data.as_int, 2);

    // A tail outlives the cell in front of it
    list = list_tail(list);
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 2);
    ck_assert_int_eq(list_head(list)->data.as_int, 2);

    gc_root_restore(&gc, roots);
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 0);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_gc_deeply_nested_list)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    gc_set_auto_collect(&gc, false);  // built unrooted in C; only explicit collections
    // ((( ... (1) ... )))
    int n = depth_to_exhaust_stack();
    Value *nested = list_append(&gc, make_int(&gc, 1), NIL);
    for (int i = 0; i < n; i++) nested = list_append(&gc, nested, NIL);
    set_var(&gc, closure, gc_test_name(&gc, "deep"), nested);

    gc_collect(&gc, closure);
    Value *v = nested;
    int depth = 0;
    while (v->type == TYPE_CONS) {
        v = list_head(v);
        depth++;
    }
    ck_assert_int_eq(depth, n + 1);
    ck_assert_int_eq(v->data.as_int, 1);
    gc_free_all(&gc);
}
END_TEST

// --- Stack guard: exhausting the C stack is an ordinary panic ---

START_TEST(test_stack_overflow_deep_recursion_panics)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(fn deep (n) (if (= n 0) 0 (+ 1 (deep (- n 1)))))");
#ifdef LYRA_GC_STRESS
    // Under stress every allocation marks the whole heap, which grows with
    // the recursion, so using up the real stack (8 MiB on Linux) takes
    // minutes. A 64 KiB budget still reaches the guard, the panic and the
    // unwind. (The guard trips below stack_guard_limit, so raising the limit
    // to just under this frame shrinks the stack it allows.)
    uintptr_t saved_limit = exec_context_current()->stack_guard_limit;
    char probe;
    exec_context_current()->stack_guard_limit = STACK_POSITION(probe) - 64 * 1024;
#endif
    bool overflowed = eval_panics(&gc, closure, "(deep 1000000)", NULL);
#ifdef LYRA_GC_STRESS
    exec_context_current()->stack_guard_limit = saved_limit;
#endif
    ck_assert_msg(overflowed, "expected a panic from: (deep 1000000)");
    ck_assert_str_eq(panic_message(), STACK_OVERFLOW_MESSAGE);

    // The stack unwound with the panic: evaluation works again afterwards
    Value *result = NULL;
    bool panicked = eval_panics(&gc, closure, "(deep 10)", &result);
    ck_assert(!panicked);
    ck_assert_int_eq(result->data.as_int, 10);
    gc_free_all(&gc);
}
END_TEST

// ((( ... (1) ... ))), `depth` levels deep.
static Value *deep_nest(GC *gc, int depth) {
    Value *nested = list_append(gc, make_int(gc, 1), NIL);
    for (int i = 0; i < depth; i++) nested = list_append(gc, nested, NIL);
    return nested;
}

typedef enum { DEEP_REPR, DEEP_EQUAL, DEEP_HASH, DEEP_HASHABLE } DeepOp;

// Run `op` on deep nests under a panic handler; true if it panicked.
// (No ck_assert inside the protected region; see eval_panics.)
static bool deep_op_panics(GC *gc, DeepOp op, Value *a, Value *b) {
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) == 0) {
        switch (op) {
            case DEEP_REPR: repr(gc, a); break;
            case DEEP_EQUAL: values_equal(a, b); break;
            case DEEP_HASH: value_hash(a); break;
            case DEEP_HASHABLE: value_unhashable_part(a); break;
        }
        panic_pop(&handler);
        return false;
    }
    return true;
}

START_TEST(test_stack_overflow_in_c_recursion_panics)
{
    GC gc;
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);  // built unrooted in C; nothing collects
    // Deep enough to exhaust the real stack at one C frame per level
    // (test_support.h), so each op panics only if its guard works.
    int deep = depth_to_exhaust_stack();
    Value *a = deep_nest(&gc, deep);
    Value *b = deep_nest(&gc, deep);

    DeepOp ops[] = {DEEP_REPR, DEEP_EQUAL, DEEP_HASH, DEEP_HASHABLE};
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        ck_assert_msg(deep_op_panics(&gc, ops[i], a, b), "op %d did not panic", (int)i);
        ck_assert_str_eq(panic_message(), STACK_OVERFLOW_MESSAGE);
    }

    // Shallow nests still work
    ck_assert(!deep_op_panics(&gc, DEEP_EQUAL, deep_nest(&gc, 100), deep_nest(&gc, 100)));
    gc_free_all(&gc);
}
END_TEST

// Every call makes a closure with a variable table; sweeping dead ones must
// release the table without touching the (possibly already freed) Variables.
START_TEST(test_gc_sweeps_call_closures)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure, "(define f (lambda (a b) (+ a b)))");
    gc_collect(&gc, closure);
    size_t baseline = gc.num_objects;

    // 40 collections, each sweeping the dead closures of the calls since the last
    for (int i = 0; i < 4000; i++) {
        Value *r = eval_string(&gc, closure, "(f 1 2)");
        ck_assert_int_eq(r->data.as_int, 3);
        if (i % 100 == 0) gc_collect(&gc, closure);
    }
    gc_collect(&gc, closure);
    ck_assert_uint_le(gc.num_objects, baseline + 50);
    ck_assert_int_eq(eval_string(&gc, closure, "(f 4 5)")->data.as_int, 9);
    gc_free_all(&gc);
}
END_TEST

// --- Collection during evaluation (#60) ---

// The shadow stack: rooted variables survive a collection (and are read at
// collection time, so reassigning one while rooted is fine); unrooted
// objects don't; statics and NULL in a slot are skipped.
START_TEST(test_gc_shadow_stack_roots)
{
    GC gc;
    gc_init(&gc);
    Value *kept = NULL;
    Value *reassigned = NULL;
    Value *static_value = NIL;
    Closure *empty = NULL;
    size_t roots = gc_root_depth(&gc);
    GC_ROOT(&gc, kept);
    GC_ROOT(&gc, reassigned);
    GC_ROOT(&gc, static_value);
    GC_ROOT(&gc, empty);
    kept = make_int(&gc, 1);
    reassigned = make_int(&gc, 2);
    make_int(&gc, 3);  // garbage
    reassigned = make_int(&gc, 4);  // the 2 is garbage now
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 2);
    ck_assert_int_eq(kept->data.as_int, 1);
    ck_assert_int_eq(reassigned->data.as_int, 4);

    gc_root_restore(&gc, roots);
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 0);
    gc_free_all(&gc);
}
END_TEST

// The pending tail call is a root of its own (#415): nothing else holds these
// objects, and none of them is on the shadow stack.
START_TEST(test_gc_pending_tail_call_is_a_root)
{
    GC gc;
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);  // built unrooted in C; only explicit collections

    Closure *closure = make_closure(&gc, NULL);
    Value *expr = list_append(&gc, make_int(&gc, 7), NIL);
    eval_tail(&gc, closure, expr);
    ck_assert_uint_eq(gc.root_count, 0);
    ck_assert_uint_eq(gc.num_objects, 3);  // the closure, a cell, an int
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 3);
    ck_assert_int_eq(list_head(gc.pending.expr)->data.as_int, 7);

    // The next request replaces it: `expr` is garbage now
    Callable *callable = gc_alloc_callable(&gc);
    Value *args = list_append(&gc, make_int(&gc, 8), NIL);
    apply_tail(&gc, closure, callable, args);
    ck_assert_uint_eq(gc.num_objects, 6);
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 4);  // the closure, the callable, a cell, an int
    ck_assert_ptr_eq(gc.pending.callable, callable);
    ck_assert_int_eq(list_head(gc.pending.args)->data.as_int, 8);

    // Picked up, it keeps nothing alive
    gc.pending = (PendingCall){0};
    gc_collect(&gc, NULL);
    ck_assert_uint_eq(gc.num_objects, 0);
    gc_free_all(&gc);
}
END_TEST

// `run` clears the pending call when it picks it up, so a finished call isn't
// kept alive by it.
START_TEST(test_gc_pending_tail_call_is_cleared)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    const char *programs[] = {"(if true (+ 1 2) 0)", "(apply + '(1 2))"};
    for (size_t i = 0; i < sizeof programs / sizeof *programs; i++) {
        ck_assert_int_eq(eval(&gc, closure, (char *)programs[i])->data.as_int, 3);
        ck_assert_ptr_null(gc.pending.closure);
        ck_assert_ptr_null(gc.pending.expr);
        ck_assert_ptr_null(gc.pending.callable);
        ck_assert_ptr_null(gc.pending.args);
    }
    gc_free_all(&gc);
}
END_TEST

// A panic unwinds past the evaluator's gc_root_restore calls; the handler
// puts the shadow stack back to its depth at panic_push.
START_TEST(test_gc_panic_restores_root_depth)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    size_t depth = gc_root_depth(&gc);
    ck_assert_panics(&gc, closure, "(+ 1 (car (list-of-nothing)))",
                     "undefined variable: `list-of-nothing`");
    ck_assert_uint_eq(gc_root_depth(&gc), depth);
    ck_assert_panics(&gc, closure,
                     "(begin (define deep (lambda (n) (if (= n 0) (panic \"bottom\") (+ 1 (deep (- n 1)))))) (deep 50))",
                     "bottom");
    ck_assert_uint_eq(gc_root_depth(&gc), depth);
    // Still works, collections included
    gc_collect(&gc, NULL);
    ck_assert_int_eq(eval_string(&gc, closure, "(+ 1 2)")->data.as_int, 3);
    gc_free_all(&gc);
}
END_TEST

// Collections run inside one top-level form, and what the evaluation still
// needs survives them: a long non-tail recursion builds a list while the
// heap is collected many times underneath it.
START_TEST(test_gc_collects_during_evaluation)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);
    eval_string(&gc, closure,
        "(define build (lambda (n) (if (= n 0) nil (cons (string \"item\" (string n)) (build (- n 1))))))");
    size_t before = gc.collections;
    Value *result = eval_string(&gc, closure, "(map (build 1000) (lambda (s) (count s)))");
    ck_assert_uint_gt(gc.collections, before);
    ck_assert_int_eq(list_length(result), 1000);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 8);    // "item1000"
    ck_assert_int_eq(list_index(result, 999)->data.as_int, 5);  // "item1"
    gc_free_all(&gc);
}
END_TEST

#ifdef LYRA_GC_STRESS
// Stress mode really is on: every allocation collects.
START_TEST(test_gc_stress_mode_collects_every_allocation)
{
    GC gc;
    gc_init(&gc);
    size_t before = gc.collections;
    make_int(&gc, 1);
    make_int(&gc, 2);
    ck_assert_uint_eq(gc.collections, before + 2);
    gc_free_all(&gc);
}
END_TEST
#endif

// --- Uninterned symbols: unique and gensym ---

static bool eval_bool(GC *gc, Closure *closure, const char *src) {
    Value *result = eval_string(gc, closure, src);
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_BOOLEAN);
    return result->data.as_boolean;
}

START_TEST(test_unique_identity)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define file-not-found (unique 'file-not-found))");

    // Equal to itself, and to nothing else
    ck_assert(eval_bool(&gc, closure, "(= file-not-found file-not-found)"));
    ck_assert(!eval_bool(&gc, closure, "(= file-not-found 'file-not-found)"));
    ck_assert(!eval_bool(&gc, closure, "(= 'file-not-found file-not-found)"));
    ck_assert(!eval_bool(&gc, closure, "(= (unique 'x) (unique 'x))"));
    ck_assert(eval_bool(&gc, closure, "(is-symbol file-not-found)"));

    // Still compares by identity after being stored and passed around
    eval_string(&gc, closure, "(define same (lambda (a) a))");
    ck_assert(eval_bool(&gc, closure, "(= (same file-not-found) file-not-found)"));
    ck_assert(eval_bool(&gc, closure, "(= (car (cons file-not-found nil)) file-not-found)"));

    // Printing marks it; converting to a string keeps only the name,
    // and going back through `symbol` yields the interned symbol
    ck_assert_str_eq(NO_SERIALS(eval_repr(&gc, closure, "file-not-found")), "<unique file-not-found>");
    ck_assert_str_eq(eval_repr(&gc, closure, "(string file-not-found)"), "\"file-not-found\"");
    ck_assert(!eval_bool(&gc, closure, "(= (symbol (string file-not-found)) file-not-found)"));
    ck_assert(eval_bool(&gc, closure, "(= (symbol (string file-not-found)) 'file-not-found)"));
    // `symbol` of a symbol is the identity, uninterned included
    ck_assert(eval_bool(&gc, closure, "(= (symbol file-not-found) file-not-found)"));

    // Interned symbols are unaffected
    ck_assert(eval_bool(&gc, closure, "(= 'a 'a)"));
    ck_assert(!eval_bool(&gc, closure, "(= 'a 'b)"));

    // The name may be a string, or left out
    ck_assert_str_eq(NO_SERIALS(eval_repr(&gc, closure, "(unique \"file-not-found\")")), "<unique file-not-found>");
    ck_assert(!eval_bool(&gc, closure, "(= (unique \"file-not-found\") file-not-found)"));
    ck_assert_str_eq(NO_SERIALS(eval_repr(&gc, closure, "(unique)")), "<unique unique>");
    ck_assert(!eval_bool(&gc, closure, "(= (unique) (unique))"));
    ck_assert(!eval_bool(&gc, closure, "(= (unique) 'unique)"));

    // Anything else panics
    ck_assert_panics(&gc, closure, "(unique 42)", "unique expects a symbol or string name, but got 42");
    ck_assert_panics(&gc, closure, "(unique 'a 'b)", "unique expects at most 1 argument, but got 2");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_gensym_cannot_be_forged)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define g (gensym))");
    ck_assert_str_eq(NO_SERIALS(eval_repr(&gc, closure, "g")), "<unique G__0>");
    ck_assert(eval_bool(&gc, closure, "(is-symbol g)"));
    ck_assert(eval_bool(&gc, closure, "(= g g)"));
    // Typing the printed name no longer produces an equal symbol
    ck_assert(!eval_bool(&gc, closure, "(= g 'G__0)"));
    ck_assert(!eval_bool(&gc, closure, "(= g (symbol \"G__0\"))"));

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_uninterned_bindings_do_not_collide)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // The user has variables whose names match what the macros will generate
    eval_string(&gc, closure, "(define G__0 100)");
    eval_string(&gc, closure, "(define tmp 200)");

    // gensym'd binding wrapped around user code: the user's G__0 must show through
    eval_string(&gc, closure,
        "(define-macro with-gensym (lambda (body) "
        "  (define t (gensym)) "
        "  `(let ((,t 1)) ,body)))");
    Value *result = eval_string(&gc, closure, "(with-gensym G__0)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 100);

    // Same with a unique whose print name is the user's variable name
    eval_string(&gc, closure,
        "(define-macro with-unique (lambda (body) "
        "  (define t (unique 'tmp)) "
        "  `(let ((,t 1)) (+ ,t ,body))))");
    result = eval_string(&gc, closure, "(with-unique tmp)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 201);

    // Two uniques with the same print name are two distinct variables
    eval_string(&gc, closure,
        "(define-macro two (lambda () "
        "  (define a (unique 'v)) "
        "  (define b (unique 'v)) "
        "  `((lambda (,a ,b) (cons ,a (cons ,b nil))) 1 2)))");
    ck_assert_str_eq(eval_repr(&gc, closure, "(two)"), "(1 2)");

    // The user's variables were never touched
    ck_assert_str_eq(eval_repr(&gc, closure, "(cons G__0 (cons tmp nil))"), "(100 200)");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_uninterned)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    eval_string(&gc, closure, "(define fnf (unique 'fnf))");

    // A quoted-symbol pattern is the interned symbol: it does not match the unique
    ck_assert_str_eq(eval_repr(&gc, closure, "(match fnf ('fnf 'forged) (_ 'other))"), "other");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons fnf nil) (('fnf) 'forged) (_ 'other))"),
                     "other");

    // A pattern holding the unique itself as a quoted literal does match it
    // (built by a macro, since the reader cannot write an uninterned symbol)
    eval_string(&gc, closure,
        "(define-macro is-fnf (lambda (v) "
        "  `(match ,v ((quote ,fnf) true) (_ false))))");
    ck_assert(eval_bool(&gc, closure, "(is-fnf fnf)"));
    ck_assert(!eval_bool(&gc, closure, "(is-fnf 'fnf)"));
    ck_assert(!eval_bool(&gc, closure, "(is-fnf (unique 'fnf))"));

    // A gensym used as a pattern variable binds without disturbing the user's G__0
    eval_string(&gc, closure, "(define G__0 100)");
    eval_string(&gc, closure,
        "(define-macro inc-match (lambda (v) "
        "  (define g (gensym)) "
        "  `(match ,v (,g (+ ,g G__0)))))");
    Value *result = eval_string(&gc, closure, "(inc-match 5)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 105);

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_match_value_patterns)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // A unique held in a variable
    eval_string(&gc, closure, "(define fnf (unique 'file-not-found))");
    eval_string(&gc, closure, "(define lookalike (unique 'file-not-found))");
    ck_assert_str_eq(eval_repr(&gc, closure,
        "(match fnf (,lookalike 'lookalike) ('file-not-found 'interned) (,fnf 'fnf) (_ 'none))"), "fnf");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match lookalike (,fnf 'fnf) (_ 'none))"), "none");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match 'file-not-found (,fnf 'fnf) (_ 'none))"), "none");

    // An interned symbol held in a variable
    eval_string(&gc, closure, "(define op 'add)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match 'add (,op 'yes) (_ 'no))"), "yes");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match 'sub (,op 'yes) (_ 'no))"), "no");

    // Non-symbol values, and arbitrary expressions
    eval_string(&gc, closure, "(define n 42)");
    eval_string(&gc, closure, "(define s \"hi\")");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match 42 (,n 'yes) (_ 'no))"), "yes");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match 43 (,n 'yes) (,(+ n 1) 'next) (_ 'no))"), "next");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match \"hi\" (,s 'yes) (_ 'no))"), "yes");
    // Lists compare structurally, like quoted list literals
    eval_string(&gc, closure, "(define pair (cons 1 (cons 2 nil)))");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons 1 (cons 2 nil)) (,pair 'same) (_ 'no))"), "same");

    // Nested inside a list pattern, alongside ordinary bindings
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons fnf (cons 5 nil)) ((,lookalike x) 'wrong) ((,fnf x) x) (_ 'no))"), "5");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons 1 (cons fnf nil)) ((a ,fnf) a) (_ 'no))"), "1");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons 1 (cons 2 nil)) ((a ,fnf) a) (_ 'no))"), "no");

    // ,expr evaluates in the scope around match, not against bindings from the
    // same pattern: here ,x is the outer x (1), and the pattern then binds x to 2
    eval_string(&gc, closure, "(define x 1)");
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons 2 (cons 1 nil)) ((x ,x) x) (_ 'no))"), "2");
    ck_assert_str_eq(eval_repr(&gc, closure, "x"), "1");

    // Value patterns are only evaluated when their clause is tried
    eval_string(&gc, closure, "(match 1 (1 'one) (,(gensym) 'never))");
    ck_assert_str_eq(NO_SERIALS(eval_repr(&gc, closure, "(gensym)")), "<unique G__0>");

    // A macro can emit a value pattern by building the (unquote ...) form
    eval_string(&gc, closure,
        "(define-macro is-tag (lambda (v tag) "
        "  `(match ,v (,(cons 'unquote (cons tag nil)) true) (_ false))))");
    ck_assert(eval_bool(&gc, closure, "(is-tag fnf fnf)"));
    ck_assert(!eval_bool(&gc, closure, "(is-tag lookalike fnf)"));

    // ,@ has no meaning in a pattern
    ck_assert_panics(&gc, closure, "(match pair ((1 ,@rest) 'no) (_ 'no))",
                     "match: `,@rest` isn't allowed in a pattern");

    gc_free_all(&gc);
}
END_TEST

START_TEST(test_eq_structural_lists)
{
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Lists compare by contents, not by cons-cell identity
    ck_assert(eval_bool(&gc, closure, "(= '(1 2) '(1 2))"));
    ck_assert(eval_bool(&gc, closure, "(= (cons 1 (cons 2 nil)) '(1 2))"));
    ck_assert(!eval_bool(&gc, closure, "(= '(1 2) '(1 3))"));
    ck_assert(!eval_bool(&gc, closure, "(= '(1 2) '(1 2 3))"));
    ck_assert(!eval_bool(&gc, closure, "(= '(1 2 3) '(1 2))"));
    ck_assert(!eval_bool(&gc, closure, "(= '(1) 1)"));
    ck_assert(eval_bool(&gc, closure, "(= nil '())"));
    ck_assert(!eval_bool(&gc, closure, "(= nil '(1))"));

    // Nested lists, with the per-atom rules applied at every level
    ck_assert(eval_bool(&gc, closure, "(= '(a (b \"c\" (1 2.5)) ()) '(a (b \"c\" (1 2.5)) ()))"));
    ck_assert(!eval_bool(&gc, closure, "(= '(a (b c)) '(a (b d)))"));
    ck_assert(!eval_bool(&gc, closure, "(= '((1)) '((1.0)))"));

    // Lists containing uniques: identity inside, names don't count
    eval_string(&gc, closure, "(define u (unique 'tag))");
    eval_string(&gc, closure, "(define v (unique 'tag))");
    ck_assert(eval_bool(&gc, closure, "(= (cons u (cons 1 nil)) (cons u (cons 1 nil)))"));
    ck_assert(!eval_bool(&gc, closure, "(= (cons u (cons 1 nil)) (cons v (cons 1 nil)))"));
    ck_assert(!eval_bool(&gc, closure, "(= (cons u nil) '(tag))"));
    ck_assert(eval_bool(&gc, closure, "(= (cons (cons u nil) nil) (cons (cons u nil) nil))"));

    // Functions are equal only to themselves
    ck_assert(eval_bool(&gc, closure, "(= car car)"));
    ck_assert(!eval_bool(&gc, closure, "(= car cdr)"));
    ck_assert(!eval_bool(&gc, closure, "(= (lambda (x) x) (lambda (x) x))"));

    // match's literal list patterns agree with =
    ck_assert_str_eq(eval_repr(&gc, closure, "(match (cons 1 (cons 2 nil)) ('(1 2) 'yes) (_ 'no))"), "yes");

    gc_free_all(&gc);
}
END_TEST

// --- Proper tail calls (#48) ---
//
// Before the evaluator became a trampoline, every Lyra call cost several C
// frames, and a few thousand nested calls overflowed the 1 MB Windows stack.
// These loops run far past that, so they only pass if tail calls run in
// constant C stack. The GC collects during evaluation, so memory stays
// bounded too (test_tail_loop_bounded_memory checks that).
//
// The tests run in two TCases with different loop lengths, set by each
// TCase's fixture:
//
// - TailCalls (default tier) gives the stack guard a small budget,
//   TEST_STACK_BUDGET (test_support.h) below the test's frame, in place of the real end of the
//   stack. A loop that grew the C stack by even one minimal frame
//   (TEST_MIN_FRAME_BYTES) per iteration would use up the budget within
//   TAIL_LOOP_BUDGETED iterations and panic. So these short loops make the
//   same constant-stack claim as the long ones, cheaply, and on every
//   platform alike.
//   test_tail_loop_length_exhausts_stack_as_non_tail checks the budget is
//   real: a non-tail recursion that deep does panic.
// - TailCallsHeavy (heavy tier, test_support.h) runs the same tests on the
//   real stack with loops far longer than any stack could hold: 1,000,000
//   (the self- and mutually recursive loops), 200,000 (through the Z
//   combinator) and 20,000 iterations (through each tail position; each
//   overflowed the 1 MB Windows stack before the trampoline). These also run
//   many more collections.
//
// Under LYRA_GC_STRESS every allocation runs a full collection, so both
// TCases use short loops on the real stack to keep the run time sane. They
// still cover every path, which is what stress mode is for; the stack-depth
// claims are made by the normal build.

// Twice the iterations it takes to use up the budget at one minimal frame each
#define TAIL_LOOP_BUDGETED (2 * TEST_STACK_BUDGET / TEST_MIN_FRAME_BYTES)

static int tail_loop_long;   // the self- and mutually recursive loops
static int tail_loop_z;      // the loop through the Z combinator
static int tail_loop_short;  // loops through each tail position, map/filter
static uintptr_t saved_stack_guard_limit;
static bool tail_stack_budgeted;  // stack_guard_limit is raised to the budget

static void tail_fixture_setup(bool heavy) {
    saved_stack_guard_limit = exec_context_current()->stack_guard_limit;
#ifdef LYRA_GC_STRESS
    (void)heavy;
    tail_loop_long = tail_loop_z = 3000;
    tail_loop_short = 300;
#else
    if (heavy) {
        tail_loop_long = 1000000;
        tail_loop_z = 200000;
        tail_loop_short = 20000;
    } else {
        tail_loop_long = tail_loop_z = tail_loop_short = TAIL_LOOP_BUDGETED;
        // The guard trips below stack_guard_limit, so raising the limit to
        // just under this frame shrinks the stack it allows.
        char probe;
        exec_context_current()->stack_guard_limit = STACK_POSITION(probe) - TEST_STACK_BUDGET;
        tail_stack_budgeted = true;
    }
#endif
}

static void tail_setup_budgeted(void) { tail_fixture_setup(false); }
static void tail_setup_heavy(void) { tail_fixture_setup(true); }
static void tail_teardown(void) {
    exec_context_current()->stack_guard_limit = saved_stack_guard_limit;
    tail_stack_budgeted = false;
}

typedef struct {
    GC gc;
    Closure *global;
} TailInterp;

static void tail_interp_init(TailInterp *in) {
    gc_init(&in->gc);
    // The budget is for the program under test. The prelude runs on the whole
    // stack, as it does in main.c.
    uintptr_t limit = exec_context_current()->stack_guard_limit;
    if (tail_stack_budgeted) exec_context_current()->stack_guard_limit = saved_stack_guard_limit;
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    exec_context_current()->stack_guard_limit = limit;
    GC_ROOT(&in->gc, in->global);
}

// Define `name` (a function of one argument n) from `definition`, call it
// with n, and assert the result repr is `expected`.
static void assert_tail_loop(const char *definition, const char *call_fmt, int n,
                             const char *expected) {
    TailInterp in;
    tail_interp_init(&in);
    Value *defined = eval_string(&in.gc, in.global, definition);
    ck_assert_msg(defined != NULL, "definition failed: %s", definition);

    char call_src[128];
    snprintf(call_src, sizeof call_src, call_fmt, n);
    Value *result = eval_string(&in.gc, in.global, call_src);
    ck_assert_ptr_nonnull(result);
    ck_assert_str_eq(utstring_body(repr(&in.gc, result)), expected);
    gc_free_all(&in.gc);
}

// A long tail loop runs in bounded memory: the GC collects during the loop,
// and the heap never grows much past four times what is live (GC_GROWTH).
// Without collection during evaluation, each iteration's closure, variables and
// argument list accumulate (millions of objects for these loops).
static void assert_loop_memory_bounded(const char *definition, const char *call_fmt, int n) {
    TailInterp in;
    tail_interp_init(&in);
    ck_assert_ptr_nonnull(eval_string(&in.gc, in.global, definition));
    gc_collect(&in.gc, NULL);
    size_t baseline = in.gc.num_objects;  // the prelude and the definition
    in.gc.peak_objects = in.gc.num_objects;
    size_t collections_before = in.gc.collections;

    char call_src[128];
    snprintf(call_src, sizeof call_src, call_fmt, n);
    Value *result = eval_string(&in.gc, in.global, call_src);
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, n);

    // The threshold is four times the live heap (at least 1000 objects), and a
    // simple loop keeps only a handful of objects live beyond the baseline.
    ck_assert_uint_lt(in.gc.peak_objects, 4 * baseline + 1000);
    ck_assert_uint_gt(in.gc.collections, collections_before);
    gc_free_all(&in.gc);
}

START_TEST(test_tail_loop_bounded_memory)
{
    assert_loop_memory_bounded(
        "(define count-down (lambda (n acc) "
        "  (if (= n 0) acc (count-down (- n 1) (+ acc 1)))))",
        "(count-down %d 0)", tail_loop_long);
    // Through the Z combinator: variadic lambdas, apply and argument lists
    // on every iteration
    assert_loop_memory_bounded(
        "(begin "
        "  (define Z (lambda (f) "
        "    ((lambda (x) (f (lambda (*args) (apply (x x) args)))) "
        "     (lambda (x) (f (lambda (*args) (apply (x x) args))))))) "
        "  (define count-up (Z (lambda (self) (lambda (i n) (if (= i n) i (self (+ i 1) n)))))))",
        "(count-up 0 %d)", tail_loop_z);
}
END_TEST

// The control for every other test here: the same loop as a *non*-tail
// recursion, tail_loop_long deep, does exhaust the stack the TCase allows.
// So a tail loop of that length that doesn't panic really runs in constant
// stack. (Not under LYRA_GC_STRESS, whose short loops fit in the real stack.)
#ifndef LYRA_GC_STRESS
START_TEST(test_tail_loop_length_exhausts_stack_as_non_tail)
{
    TailInterp in;
    tail_interp_init(&in);
    eval_string(&in.gc, in.global,
        "(define count-down (lambda (n) (if (= n 0) 0 (+ 1 (count-down (- n 1))))))");

    char src[64];
    snprintf(src, sizeof src, "(count-down %d)", tail_loop_long);
    Value *result = NULL;
    bool panicked = eval_panics(&in.gc, in.global, src, &result);
    ck_assert_msg(panicked, "a %d-deep non-tail recursion fit in the stack", tail_loop_long);
    ck_assert_str_eq(panic_message(), STACK_OVERFLOW_MESSAGE);
    gc_free_all(&in.gc);
}
END_TEST
#endif

// A multi-form `fn` body keeps its last form in tail position (#287).
START_TEST(test_tail_fn_multiple_body_forms)
{
    char expected[16];
    snprintf(expected, sizeof expected, "%d", tail_loop_long);
    assert_tail_loop(
        "(fn count-down (n acc) (define m (- n 1)) (if (= n 0) acc (count-down m (+ acc 1))))",
        "(count-down %d 0)", tail_loop_long, expected);
}
END_TEST

START_TEST(test_tail_self_recursion)
{
    char expected[16];
    snprintf(expected, sizeof expected, "%d", tail_loop_long);
    assert_tail_loop(
        "(define count-down (lambda (n acc) "
        "  (if (= n 0) acc (count-down (- n 1) (+ acc 1)))))",
        "(count-down %d 0)", tail_loop_long, expected);
}
END_TEST

// Tail calls reuse run's C frame, so a loop far longer than any stack could
// hold as nested calls never reaches the stack guard.
START_TEST(test_stack_guard_ignores_tail_loop)
{
    TailInterp in;
    tail_interp_init(&in);
    eval_string(&in.gc, in.global,
        "(define count-down (lambda (n acc) (if (= n 0) acc (count-down (- n 1) (+ acc 1)))))");

    char src[64];
    snprintf(src, sizeof src, "(count-down %d 0)", tail_loop_long);
    Value *result = NULL;
    bool panicked = eval_panics(&in.gc, in.global, src, &result);
    ck_assert_msg(!panicked, "tail loop panicked: %s", panic_message());
    ck_assert_int_eq(result->data.as_int, tail_loop_long);
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_tail_mutual_recursion)
{
    TailInterp in;
    tail_interp_init(&in);
    eval_string(&in.gc, in.global,
        "(define is-even (lambda (n) (if (= n 0) true (is-odd (- n 1)))))");
    eval_string(&in.gc, in.global,
        "(define is-odd (lambda (n) (if (= n 0) false (is-even (- n 1)))))");

    char src[64];
    snprintf(src, sizeof src, "(is-even %d)", tail_loop_long);
    ck_assert_ptr_eq(eval_string(&in.gc, in.global, src), TRUE);
    gc_collect(&in.gc, in.global);  // drop the first loop's garbage before the second
    snprintf(src, sizeof src, "(is-odd %d)", tail_loop_long);
    ck_assert_ptr_eq(eval_string(&in.gc, in.global, src), FALSE);
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_tail_positions_in_special_forms)
{
    // Last form of begin (after a non-tail form)
    assert_tail_loop(
        "(define f (lambda (n) (begin (+ n 1) (if (= n 0) 'done (f (- n 1))))))",
        "(f %d)", tail_loop_short, "done");
    // Else branch, with the call in the then branch's position swapped
    assert_tail_loop(
        "(define f (lambda (n) (if (> n 0) (f (- n 1)) 'done)))",
        "(f %d)", tail_loop_short, "done");
    // Last body form of a lambda with several body forms
    assert_tail_loop(
        "(define f (lambda (n) (define m (- n 1)) (if (< m 0) 'done (f m))))",
        "(f %d)", tail_loop_short, "done");
    // ...and the last form of a body-level `begin` holding definitions (#121)
    assert_tail_loop(
        "(define f (lambda (n) (begin (define m (- n 1)) (if (< m 0) 'done (f m)))))",
        "(f %d)", tail_loop_short, "done");
    // ...and of a `match` clause body with a definition
    assert_tail_loop(
        "(define f (lambda (n) (match n (k (define m (- k 1)) (if (< m 0) 'done (f m))))))",
        "(f %d)", tail_loop_short, "done");
    // let body
    assert_tail_loop(
        "(define f (lambda (n) (if (= n 0) 'done (let ((m (- n 1))) (+ m 1) (f m)))))",
        "(f %d)", tail_loop_short, "done");
    // ...with several bindings, destructuring and a definition too
    assert_tail_loop(
        "(define f (lambda (n) (if (= n 0) 'done (let ((m (- n 1)) ((k) (list m)) (g f)) (define j k) (g j)))))",
        "(f %d)", tail_loop_short, "done");
    // match clause body
    assert_tail_loop(
        "(define f (lambda (n) (match n (0 'done) (k (+ k 1) (f (- k 1))))))",
        "(f %d)", tail_loop_short, "done");
    // apply of a derived function
    assert_tail_loop(
        "(define f (lambda (n) (if (= n 0) 'done (apply f (cons (- n 1) nil)))))",
        "(f %d)", tail_loop_short, "done");
    // Last operand of or
    assert_tail_loop(
        "(define f (lambda (n) (or (= n 0) (f (- n 1)))))",
        "(f %d)", tail_loop_short, "true");
    // Last operand of and
    assert_tail_loop(
        "(define f (lambda (n) (and (> n 0) (f (- n 1)))))",
        "(f %d)", tail_loop_short, "false");
    // The expansion of a user macro is evaluated in the macro call's position
    assert_tail_loop(
        "(begin "
        "  (define-macro unless (lambda (c body) `(if ,c nil ,body))) "
        "  (define f (lambda (n) (unless (= n 0) (f (- n 1))))))",
        "(f %d)", tail_loop_short, "()");
    // fn-defined (recursion through the name bound in fn's private frame)
    assert_tail_loop(
        "(fn f (n) (if (= n 0) 'done (f (- n 1))))",
        "(f %d)", tail_loop_short, "done");
}
END_TEST

// Non-tail calls still nest and return to their continuation correctly.
START_TEST(test_tail_calls_keep_non_tail_semantics)
{
    TailInterp in;
    tail_interp_init(&in);
    eval_string(&in.gc, in.global,
        "(define sum-to (lambda (n) (if (= n 0) 0 (+ n (sum-to (- n 1))))))");
    ck_assert_int_eq(eval_string(&in.gc, in.global, "(sum-to 100)")->data.as_int, 5050);
    // A tail call inside a non-tail argument returns into that argument
    eval_string(&in.gc, in.global,
        "(define g (lambda (n) (if (= n 0) 7 (g (- n 1)))))");
    ck_assert_int_eq(eval_string(&in.gc, in.global, "(+ 1 (g 1000) (begin 2))")->data.as_int, 10);
    // Empty bodies are nil; or with no operands is false
    ck_assert_ptr_eq(eval_string(&in.gc, in.global, "(begin)"), NIL);
    ck_assert_ptr_eq(eval_string(&in.gc, in.global, "((lambda ()))"), NIL);
    ck_assert_ptr_eq(eval_string(&in.gc, in.global, "(or)"), FALSE);
    ck_assert_ptr_eq(eval_string(&in.gc, in.global, "(or false nil)"), NIL);
    // apply of an intrinsic (apply of a macro panics: test_macro_apply_panics)
    ck_assert_int_eq(eval_string(&in.gc, in.global, "(apply + '(1 2 3))")->data.as_int, 6);
    gc_free_all(&in.gc);
}
END_TEST

// Bind `name` to the list (0 1 ... n-1), built in C.
static void define_range(TailInterp *in, const char *name, int n) {
    Value *list = NIL;
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, list);
    for (int i = n - 1; i >= 0; i--) {
        Value *item = make_int(&in->gc, i);
        list = list_append(&in->gc, item, list);
    }
    set_var(&in->gc, in->global, gc_test_name(&in->gc, name), list);
    gc_root_restore(&in->gc, roots);
}

// map and filter accumulate and then reverse, in foldl's loop, so they run
// in constant C stack too. (foldr is genuinely non-tail and isn't tested here.)
START_TEST(test_tail_map_filter_long_list)
{
    TailInterp in;
    tail_interp_init(&in);
    define_range(&in, "xs", tail_loop_short);

    Value *mapped = eval_string(&in.gc, in.global, "(map xs (lambda (x) (* x 2)))");
    ck_assert_int_eq(list_length(mapped), tail_loop_short);
    ck_assert_int_eq(list_index(mapped, 0)->data.as_int, 0);
    ck_assert_int_eq(list_index(mapped, tail_loop_short - 1)->data.as_int, 2 * (tail_loop_short - 1));

    Value *evens = eval_string(&in.gc, in.global,
        "(filter xs (lambda (x) (= (car (cdr (divmod x 2))) 0)))");
    ck_assert_int_eq(list_length(evens), tail_loop_short / 2);
    ck_assert_int_eq(list_index(evens, 1)->data.as_int, 2);

    Value *sum = eval_string(&in.gc, in.global, "(foldl xs + 0)");
    ck_assert_int_eq(sum->data.as_int, (tail_loop_short / 2) * (tail_loop_short - 1));
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_tail_foldr_long_list)
{
    // foldr runs in constant stack (#278): over the budgeted stack, or a
    // million elements in the heavy tier.
    TailInterp in;
    tail_interp_init(&in);
    define_range(&in, "xs", tail_loop_long);

    Value *sum = eval_string(&in.gc, in.global, "(foldr xs (lambda (x acc) (+ acc 1)) 0)");
    ck_assert_int_eq(sum->data.as_int, tail_loop_long);

    // Order is preserved: consing rebuilds the list, and f meets the last element first.
    Value *copy = eval_string(&in.gc, in.global, "(foldr xs cons nil)");
    ck_assert_int_eq(list_length(copy), tail_loop_long);
    ck_assert_int_eq(list_index(copy, 0)->data.as_int, 0);
    ck_assert_int_eq(list_index(copy, tail_loop_long - 1)->data.as_int, tail_loop_long - 1);
    Value *first = eval_string(&in.gc, in.global,
        "(foldr xs (lambda (x acc) (if (is-nil acc) x acc)) nil)");
    ck_assert_int_eq(first->data.as_int, tail_loop_long - 1);
    gc_free_all(&in.gc);
}
END_TEST

// --- Environment frames (inline parameter slots, hash table on overflow) ---
//
// A call frame holds its parameters in inline slots and spills anything else
// into a lazily created hash table. These pin down that lookup semantics are
// the same whichever of the two a binding lives in.

// Evaluate `src` in a fresh interpreter and assert its result's repr.
static void assert_frame_eval(const char *src, const char *expected) {
    TailInterp in;
    tail_interp_init(&in);
    Value *result = eval_string(&in.gc, in.global, src);
    ck_assert_msg(result != NULL, "no result from: %s", src);
    ck_assert_str_eq(utstring_body(repr(&in.gc, result)), expected);
    gc_free_all(&in.gc);
}

START_TEST(test_frame_parameters)
{
    assert_frame_eval("((lambda (a b c) (- a (- b c))) 10 5 1)", "6");
    // Destructuring and variadics fill slots too
    assert_frame_eval("((lambda ((a b) c) (+ a (+ b c))) '(1 2) 3)", "6");
    assert_frame_eval("((lambda (a *rest) rest) 1 2 3)", "(2 3)");
    assert_frame_eval("((lambda (a *rest) rest) 1)", "()");
    assert_frame_eval("((lambda (*rest) rest))", "()");
    assert_frame_eval("(apply (lambda (a b) (+ a b)) '(1 2))", "3");
    // Inner parameters shadow outer ones and globals
    assert_frame_eval("(begin (define x 1) ((lambda (x) ((lambda (x) x) 3)) 2))", "3");
}
END_TEST

// Evaluate `src` in a fresh interpreter and assert that it panics with `message`.
static void assert_frame_panics(const char *src, const char *message) {
    TailInterp in;
    tail_interp_init(&in);
    ck_assert_panics(&in.gc, in.global, src, message);
    gc_free_all(&in.gc);
}

// --- Repeated parameter names, and `_` as a throwaway (#65) ---

START_TEST(test_duplicate_parameters_are_errors)
{
    assert_frame_panics("((lambda (x x) x) 2 3)", "parameter list binds `x` more than once");
    assert_frame_panics("(lambda (a b a) 1)", "parameter list binds `a` more than once");
    // Through destructuring and variadics
    assert_frame_panics("(lambda ((a b) a) 1)", "parameter list binds `a` more than once");
    assert_frame_panics("(lambda (a *a) 1)", "parameter list binds `a` more than once");
    // define-macro and fn go through lambda; let has its own check
    assert_frame_panics("(define-macro m (lambda (x x) x))", "parameter list binds `x` more than once");
    assert_frame_panics("(let ((x 1) (x 2)) x)", "let binds `x` more than once");
    assert_frame_panics("(fn f (x x) x)", "parameter list binds `x` more than once");
    // Distinct names are fine, including shadowing across nested lambdas
    assert_frame_eval("((lambda (x) ((lambda (x) x) 2)) 1)", "2");
}
END_TEST

START_TEST(test_duplicate_parameter_error_fires_at_definition)
{
    // Nothing is called: defining the lambda is enough
    assert_frame_panics("(define bad (lambda (x x) x))", "parameter list binds `x` more than once");
    // ... but a lambda form that is never evaluated is not checked
    assert_frame_eval("(if false (lambda (x x) 1) 2)", "2");
    // A repeated name in a match pattern fires before any clause is tried,
    // even if an earlier clause would have matched
    assert_frame_panics("(match 5 ((a) 1) ((x x) 2))", "match pattern binds `x` more than once");
}
END_TEST

START_TEST(test_throwaway_parameters)
{
    assert_frame_eval("((lambda (_ _) 1) 10 20)", "1");
    assert_frame_eval("((lambda (_ x _) x) 1 2 3)", "2");
    assert_frame_eval("((lambda (a _ _ b) (+ a b)) 1 2 3 4)", "5");
    assert_frame_eval("((lambda (_ *rest) rest) 1 2 3)", "(2 3)");
    // *_ collects nothing; any number of arguments (including none) is fine
    assert_frame_eval("((lambda (a *_) a) 1 2 3 4)", "1");
    assert_frame_eval("((lambda (a *_) a) 1)", "1");
    assert_frame_eval("((lambda (*_) 7))", "7");
    assert_frame_eval("((lambda (_ *_) 7) 1 2)", "7");
    // Arity is still enforced
    assert_frame_panics("((lambda (_ _) 1) 1)", "a function expects exactly 2 arguments, but got 1");
    assert_frame_panics("((lambda (a *_) 1))", "a function expects at least 1 argument, but got 0");
    // Destructuring, with _ in the pattern
    assert_frame_eval("((lambda ((_ b) _) b) '(1 2) 3)", "2");
    assert_frame_eval("((lambda ((a *_)) a) '(1 2 3))", "1");
    // The general (non-direct) call path too
    assert_frame_eval("(apply (lambda (_ x _) x) '(1 2 3))", "2");
    // let bindings, and a macro's parameters
    assert_frame_eval("(let ((_ 1) (_ 2) (x 3)) x)", "3");
    assert_frame_eval("(begin (define-macro m (lambda (_ x) x)) (m (undefined-thing) 5))", "5");
}
END_TEST

START_TEST(test_throwaway_cannot_be_read)
{
    const char *msg = "`_` is a throwaway and can't be read";
    assert_frame_panics("((lambda (_) _) 1)", msg);
    assert_frame_panics("((lambda (_ x) (+ x _)) 1 2)", msg);
    assert_frame_panics("((lambda (_) (_ 1)) 1)", msg);   // as a call head
    assert_frame_panics("_", msg);
    // A `_` can't be defined either, so there is never a global `_` to read
    assert_frame_panics("(define _ 9)", "define can't define `_`: it is a throwaway and can't be read");
    assert_frame_panics("(define-macro _ (lambda (x) x))",
                        "define-macro can't define `_`: it is a throwaway and can't be read");
    assert_frame_panics("(fn _ (x) x)", "define can't define `_`: it is a throwaway and can't be read");
    // Other ways to read or export `_` by name
    assert_frame_panics("(export _)", "export can't export `_`: it is a throwaway and can't be read");
    assert_frame_panics("(export x _)", "export can't export `_`: it is a throwaway and can't be read");
    assert_frame_panics("(import \"m.lyra\" (_))", "import can't import `_`: it is a throwaway and can't be read");
    assert_frame_panics("(%eval-string \"_\")", "`_` is a throwaway and can't be read");
    // The name is rejected before the value is evaluated (no side effects)
    assert_frame_eval("(begin (define n 0) (if false (define _ (define n 1)) 0) n)", "0");
    assert_frame_panics("(begin (define n 0) (define _ (define n 1)))",
                        "define can't define `_`: it is a throwaway and can't be read");
    // Not evaluated, so not a read: it is a definition-time non-event
    assert_frame_eval("(begin (define f (lambda (_) _)) 3)", "3");
    assert_frame_eval("(quote (_ 1))", "(_ 1)");
    assert_frame_eval("(match '(1 2) ((_ x) x))", "2");
    // *_ is a different name, not a read of _
    assert_frame_eval("((lambda (*_) 4) 1 2)", "4");
}
END_TEST

// What evaluating `src` in a fresh interpreter writes.
static void assert_frame_output(const char *src, const char *expected) {
    TailInterp in;
    tail_interp_init(&in);
    ck_assert_str_eq(eval_output(&in.gc, in.global, src), expected);
    gc_free_all(&in.gc);
}

START_TEST(test_throwaway_arguments_are_still_evaluated)
{
    // Direct path (plain parameter list): each throwaway argument still ran
    assert_frame_output("((lambda (_ _ x) (write x)) (write 1) (write 2) 3)", "123");
    // A variadic throwaway evaluates its arguments too
    assert_frame_output("((lambda (a *_) (write a)) 1 (write 2) (write 3) (write 4))", "2341");
    // General path (destructuring forces it)
    assert_frame_output("((lambda ((a) _ *_) (write a)) (list (write 1)) (write 2) (write 3))", "123()");
}
END_TEST

START_TEST(test_match_repeated_names)
{
    assert_frame_panics("(match '(1 2) ((x x) x))", "match pattern binds `x` more than once");
    assert_frame_panics("(match '(1 (2 3)) ((x (y x)) x))", "match pattern binds `x` more than once");
    assert_frame_panics("(match '(1 2) ((x *x) x))", "match pattern binds `x` more than once");
    // _ and *_ repeat freely, in any clause
    assert_frame_eval("(match '(1 2 3) ((_ _ x) x))", "3");
    assert_frame_eval("(match '(1 2 3 4) ((_ _ *_) 'ok))", "ok");
    assert_frame_eval("(match '(1 (2 3)) ((_ (_ x)) x))", "3");
    // Quoted literals and value patterns aren't bindings
    assert_frame_eval("(match '(a a) (('a 'a) 'ok))", "ok");
    assert_frame_eval("(begin (define y 1) (match '(1 1) ((,y ,y) 'ok)))", "ok");
    assert_frame_eval("(begin (define y 1) (match '(1 5) ((,y x) x)))", "5");
    // The equality constraint is spelled with a value pattern
    assert_frame_eval("(begin (define x 1) (match '(1 2) ((,x ,x) 'both) ((,x y) y)))", "2");
}
END_TEST

START_TEST(test_frame_define_in_body)
{
    // New names beyond the parameters fill the frame's extra slots
    assert_frame_eval("((lambda (a) (define b 2) (define c 3) (+ a (+ b c))) 1)", "6");
    // A zero-parameter frame gets slots for its body's definitions
    assert_frame_eval("((lambda () (define b 2) b))", "2");
    // A closure sees a later define in the frame it captured (letrec*)
    assert_frame_eval("((lambda () (define f (lambda () y)) (define y 9) (f)))", "9");
    // A body-level `begin` defines into the calling frame
    assert_frame_eval("((lambda (x) (begin (define y 2)) (+ x y)) 1)", "3");
    // `match` clause frames, including a define in the clause body
    assert_frame_eval("(match '(1 2) ((a b) (define c 3) (+ a (+ b c))))", "6");

    // None of these leak into the global scope
    TailInterp in;
    tail_interp_init(&in);
    eval_string(&in.gc, in.global, "((lambda (a) (define b 2) (begin (define c 3)) c) 1)");
    ck_assert_panics(&in.gc, in.global, "a", "undefined variable: `a`");
    ck_assert_panics(&in.gc, in.global, "b", "undefined variable: `b`");
    ck_assert_panics(&in.gc, in.global, "c", "undefined variable: `c`");
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_frame_closures_capture)
{
    TailInterp in;
    tail_interp_init(&in);
    eval_string(&in.gc, in.global, "(define make-adder (lambda (n) (lambda (x) (+ x n))))");
    eval_string(&in.gc, in.global, "(define add3 (make-adder 3))");
    eval_string(&in.gc, in.global, "(define add10 (make-adder 10))");
    eval_string(&in.gc, in.global, "(define keep ((lambda (big) (lambda () big)) '(1 2 3)))");

    // Captured frames, and their slots' keys and values, survive a collection
    gc_collect(&in.gc, in.global);
    ck_assert_str_eq(eval_repr(&in.gc, in.global, "`(,(add3 1) ,(add10 1) ,(keep))"), "(4 11 (1 2 3))");
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_frame_arity_mismatch_evaluates_arguments_first)
{
    TailInterp in;
    tail_interp_init(&in);
    // Arguments are still all evaluated, left to right, before the arity panic
    FILE *tmp = tmpfile();
    ck_assert_ptr_nonnull(tmp);
    intrinsic_set_print_stream(tmp);
    bool first = eval_panics(&in.gc, in.global, "((lambda (x) x) (write 1) (write 2))", NULL);
    char first_message[200];
    snprintf(first_message, sizeof first_message, "%s", panic_message());
    bool second = eval_panics(&in.gc, in.global, "((lambda (a b *r) a) (write 3))", NULL);
    intrinsic_set_print_stream(NULL);
    rewind(tmp);
    char out[64] = {0};
    out[fread(out, 1, sizeof out - 1, tmp)] = '\0';
    fclose(tmp);
    ck_assert(first);
    ck_assert_str_eq(first_message, "a function expects exactly 1 argument, but got 2");
    ck_assert(second);
    ck_assert_str_eq(panic_message(), "a function expects at least 2 arguments, but got 1");
    ck_assert_str_eq(out, "123");
    gc_free_all(&in.gc);
}
END_TEST

// `fn` binds the function's own name in a private frame (#61, replacing the
// Z combinator), keeping the self-reference fixed at definition.
START_TEST(test_fn_self_reference)
{
    // Redefining the outer name doesn't redirect the old function's recursion
    assert_frame_eval(
        "(begin (fn f (n) (if (= n 0) 'orig (f (- n 1)))) "
        "       (define g f) "
        "       (define f (lambda (n) 'new)) "
        "       (g 3))", "orig");
    // Inside the body, the name is the very function bound outside
    assert_frame_eval("(begin (fn f (n) f) (= (f 0) f))", "true");
    // fn in a body defines into that frame only
    assert_frame_eval("((lambda () (fn local (n) (if (= n 0) 0 (local (- n 1)))) (local 5)))", "0");
    assert_frame_panics(
        "(begin ((lambda () (fn local (n) (if (= n 0) 0 (local (- n 1)))) (local 5))) local)",
        "undefined variable: `local`");
    // Mutual recursion between fns still resolves through the global scope
    assert_frame_eval(
        "(begin (fn ev (n) (if (= n 0) true (od (- n 1)))) "
        "       (fn od (n) (if (= n 0) false (ev (- n 1)))) "
        "       (ev 10))", "true");
}
END_TEST

// `fn` takes several body forms like `lambda` (#287): run in order, last
// value returned, last form in tail position.
START_TEST(test_fn_multiple_body_forms)
{
    assert_frame_eval("(begin (fn f (x) 1 2 (+ x 10)) (f 5))", "15");
    // Side effects happen in order
    assert_frame_output("(begin (fn f () (write 1) (write 2) (write 3)) (f))", "123");
    // Body defines are local to the call and visible to later forms
    assert_frame_eval("(begin (fn f (x) (define y (* x 2)) (+ x y)) (f 4))", "12");
    // Destructuring and *rest still work with a multi-form body
    assert_frame_eval("(begin (fn f ((a b) *rest) a (+ a b)) (f '(1 2) 9))", "3");
    assert_frame_eval("(begin (fn f (x *rest) x rest) (f 1 2 3))", "(2 3)");
    // Self-reference still works
    assert_frame_eval("(begin (fn f (n) 0 (if (= n 0) 'ok (f (- n 1)))) (f 3))", "ok");
    // No body forms: same as an empty `lambda` body, which returns nil
    assert_frame_eval("(begin (fn f ()) (f))", "()");
}
END_TEST

START_TEST(test_frame_c_api)
{
    GC gc;
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);  // holds unrooted objects in C locals
    Closure *global = make_closure(&gc, NULL);
    Closure *frame = make_frame(&gc, global, 2);
    UT_string *a = gc_test_name(&gc, "a");
    UT_string *b = gc_test_name(&gc, "b");
    UT_string *c = gc_test_name(&gc, "c");
    Value *one = make_int(&gc, 1), *two = make_int(&gc, 2), *three = make_int(&gc, 3);

    set_var(&gc, global, a, one);
    set_var(&gc, frame, a, two);
    set_var(&gc, frame, b, two);
    set_var(&gc, frame, c, three);  // past capacity: spills into the hash table
    ck_assert_uint_eq(frame->count, 2);
    ck_assert_ptr_eq(get_var(frame, a), two);
    ck_assert_ptr_eq(get_var(frame, c), three);

    // An equal key that's a different string object finds the same binding
    set_var(&gc, frame, gc_test_name(&gc, "a"), three);
    ck_assert_ptr_eq(get_var(frame, a), three);
    ck_assert_uint_eq(frame->count, 2);

    // Deleting a slot binding uncovers the parent's and frees the slot
    del_var(frame, a);
    ck_assert_ptr_eq(get_var(frame, a), one);
    ck_assert_ptr_eq(get_var(frame, b), two);
    ck_assert_uint_eq(frame->count, 1);
    del_var(frame, c);
    ck_assert_ptr_null(get_var(frame, c));

    gc_collect(&gc, frame);
    ck_assert_ptr_eq(get_var(frame, b), two);
    ck_assert_int_eq(get_var(frame, a)->data.as_int, 1);
    gc_free_all(&gc);
}
END_TEST

// ---- Macros are compile-time only: one expansion per call site (#120) ----

// A fresh interpreter for the macro tests below.
typedef struct MacroInterp {
    GC gc;
    Closure *global;
} MacroInterp;

static void macro_interp_init(MacroInterp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    GC_ROOT(&in->gc, in->global);
}

#define MACRO_RUN(in, src) eval_string(&(in)->gc, (in)->global, (src))
#define MACRO_REPR(in, src) eval_repr(&(in)->gc, (in)->global, (src))

START_TEST(test_macro_redefinition_keeps_expanded_code)
{
    MacroInterp in;
    macro_interp_init(&in);
    // The example from #120
    MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 2 ,x)))");
    MACRO_RUN(&in, "(fn usetwice () (twice 3))");
    ck_assert_str_eq(MACRO_REPR(&in, "(usetwice)"), "6");
    MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 3 ,x)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(usetwice)"), "6");
    // Code expanded afterwards sees the new definition
    ck_assert_str_eq(MACRO_REPR(&in, "(twice 3)"), "9");
    MACRO_RUN(&in, "(fn usetwice2 () (twice 3))");
    ck_assert_str_eq(MACRO_REPR(&in, "(usetwice2)"), "9");
    // Rebinding the name to a function doesn't reach expanded code either
    MACRO_RUN(&in, "(define twice (lambda (x) 'function))");
    ck_assert_str_eq(MACRO_REPR(&in, "(usetwice)"), "6");
    ck_assert_str_eq(MACRO_REPR(&in, "(usetwice2)"), "9");
    ck_assert_str_eq(MACRO_REPR(&in, "(twice 3)"), "function");
    // ...and the expanded code survives a collection
    gc_collect(&in.gc, in.global);
    ck_assert_str_eq(MACRO_REPR(&in, "(usetwice)"), "6");
    gc_free_all(&in.gc);
}
END_TEST

// The macro body runs once per call site, however often the site is evaluated:
// count expansions by how far the gensym counter moved.
START_TEST(test_macro_expands_each_call_site_once)
{
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in,
        "(define-macro my-let1 (lambda (x body) "
        "  (define t (gensym)) "
        "  `(let ((,t ,x)) (+ ,t ,body))))");
    MACRO_RUN(&in, "(fn f (n) (my-let1 n 1))");
    ck_assert_str_eq(MACRO_REPR(&in, "(map '(1 2 3 4 5) f)"), "(2 3 4 5 6)");
    // One expansion: the macro made G__0, so the next gensym is G__1
    ck_assert_str_eq(NO_SERIALS(MACRO_REPR(&in, "(gensym)")), "<unique G__1>");
    // A second call site is a second expansion
    MACRO_RUN(&in, "(fn g (n) (my-let1 n 2))");
    ck_assert_str_eq(MACRO_REPR(&in, "(map '(1 2 3) g)"), "(3 4 5)");
    ck_assert_str_eq(NO_SERIALS(MACRO_REPR(&in, "(gensym)")), "<unique G__3>");
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_macro_apply_panics)
{
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 2 ,x)))");
    ck_assert_panics(&in.gc, in.global, "(apply twice '(3))",
        "apply: `twice` is a macro, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    // The example from #120, and the other ways to get a macro as a value
    ck_assert_panics(&in.gc, in.global, "(apply let '(((a 1)) a))",
        "apply: `let` is a special form, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    ck_assert_panics(&in.gc, in.global, "(apply if '(false 1 2))",
        "apply: `if` is a special form, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    ck_assert_panics(&in.gc, in.global, "((if true let let) ((a 1)) a)",
        "`let` is a special form, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    ck_assert_panics(&in.gc, in.global, "((if true twice twice) 3)",
        "`twice` is a macro, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    // The name is the one define-macro bound, wherever the value travels
    MACRO_RUN(&in, "(define alias twice)");
    ck_assert_panics(&in.gc, in.global, "(apply alias '(3))",
        "apply: `twice` is a macro, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    // Calling it through any name but its own panics too: an alias...
    ck_assert_panics(&in.gc, in.global, "(alias 3)",
        "`twice` is a macro, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    MACRO_RUN(&in, "(define t twice)");
    ck_assert_panics(&in.gc, in.global, "(t 3)",
        "`twice` is a macro, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    // ...a parameter (a local, which the message names), and a special form
    // through one
    ck_assert_panics(&in.gc, in.global, "((lambda (m) (m 3)) twice)",
        "`twice` is a macro, which can only be called by name, not through a local variable: "
        "macros are expanded at compile time, not applied at run time");
    ck_assert_panics(&in.gc, in.global, "((lambda (m) (m true 1 2)) if)",
        "`if` is a special form, which can only be called by name, not through a local variable: "
        "macros are expanded at compile time, not applied at run time");
    // Still usable by name afterwards
    ck_assert_str_eq(MACRO_REPR(&in, "(twice 4)"), "8");
    gc_free_all(&in.gc);
}
END_TEST

// Passing a macro to a prelude higher-order function panics, and leaves that
// function (and `let`, whose transformer calls `map`) working (review of PR
// #129).
START_TEST(test_macro_via_higher_order_function_panics)
{
    const char *twice_msg = "`twice` is a macro, which can only be called by name, not through a local variable: "
                            "macros are expanded at compile time, not applied at run time";
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 2 ,x)))");
    ck_assert_panics(&in.gc, in.global, "(map '(1 2 3) twice)", twice_msg);
    ck_assert_panics(&in.gc, in.global, "(filter '(1 2 3) twice)", twice_msg);
    ck_assert_panics(&in.gc, in.global, "(foldl '(1 2 3) twice 0)", twice_msg);
    ck_assert_panics(&in.gc, in.global, "(map '(true false) if)",
        "`if` is a special form, which can only be called by name, not through a local variable: "
        "macros are expanded at compile time, not applied at run time");
    ck_assert_str_eq(MACRO_REPR(&in, "(map '(1 2 3) (lambda (x) (+ x 100)))"), "(101 102 103)");
    ck_assert_str_eq(MACRO_REPR(&in, "(filter '(1 2 3) (lambda (x) (> x 1)))"), "(2 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "(foldl '(1 2 3) + 0)"), "6");
    ck_assert_str_eq(MACRO_REPR(&in, "(let ((a 1) (b 2)) (+ a b))"), "3");

    // A macro named like the prelude's parameter `f` passes the own-name
    // check inside map/filter/foldl/foldr, but the head resolves to a
    // parameter binding, so it panics too (review rounds 2 and 3 of PR #129)
    const char *f_msg = "`f` is a macro, which can only be called by name, not through a local variable: "
                        "macros are expanded at compile time, not applied at run time";
    MACRO_RUN(&in, "(define-macro f (lambda (x) `(* 2 ,x)))");
    ck_assert_panics(&in.gc, in.global, "(map '(1 2 3) f)", f_msg);
    ck_assert_panics(&in.gc, in.global, "(filter '(1 2 3) f)", f_msg);
    ck_assert_panics(&in.gc, in.global, "(foldl '(1 2 3) f 0)", f_msg);
    ck_assert_panics(&in.gc, in.global, "(foldr '(1 2 3) f 0)", f_msg);
    // ...and a same-named `let` binding (let binds through lambda parameters)
    ck_assert_panics(&in.gc, in.global, "(let ((f f)) (f 3))", f_msg);
    ck_assert_panics(&in.gc, in.global, "((lambda (twice) (twice 3)) twice)", twice_msg);
    ck_assert_str_eq(MACRO_REPR(&in, "(map '(1 2 3) (lambda (x) (+ x 100)))"), "(101 102 103)");
    ck_assert_str_eq(MACRO_REPR(&in, "(filter '(1 2 3) (lambda (x) (> x 1)))"), "(2 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "(foldl '(1 2 3) (lambda (acc x) (+ acc x)) 0)"), "6");
    ck_assert_str_eq(MACRO_REPR(&in, "(foldr '(1 2 3) (lambda (x acc) (cons x acc)) nil)"), "(1 2 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "(let ((a 1) (b 2)) (+ a b))"), "3");
    // A call by its own name is still expanded once, and a `let` that rebinds the
    // name to a function shadows the macro as usual
    MACRO_RUN(&in, "(fn usef () (f 3))");
    ck_assert_str_eq(MACRO_REPR(&in, "(usef)"), "6");
    MACRO_RUN(&in, "(define-macro f (lambda (x) `(* 3 ,x)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(usef)"), "6");
    ck_assert_str_eq(MACRO_REPR(&in, "(let ((f (lambda (x) (+ x 1)))) (f 3))"), "4");
    gc_free_all(&in.gc);
}
END_TEST

// An imported macro is bound by `define` in the importer's scope under its
// own name, so it is called normally and expanded once like any other (#120).
#define MACRO_IMPORT_DIR "lyra_macro_import_mod"
START_TEST(test_imported_macro_expands_once)
{
#ifdef _WIN32
    _mkdir(MACRO_IMPORT_DIR);
#else
    mkdir(MACRO_IMPORT_DIR, 0755);
#endif
    FILE *file = fopen(MACRO_IMPORT_DIR "/m.lyra", "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(export dbl) "
          "(define-macro dbl (lambda (x) (gensym) `(* 2 ,x)))\n", file);
    fclose(file);

    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in, "(import \"lyra_macro_import_mod/m.lyra\" (dbl))");
    MACRO_RUN(&in, "(fn g (n) (dbl n))");
    ck_assert_str_eq(MACRO_REPR(&in, "(map '(1 2 3 4) g)"), "(2 4 6 8)");
    // One expansion for g's call site: the transformer made one gensym
    ck_assert_str_eq(NO_SERIALS(MACRO_REPR(&in, "(gensym)")), "<unique G__1>");
    ck_assert_str_eq(MACRO_REPR(&in, "(dbl 5)"), "10");
    // Redefining it doesn't reach g
    MACRO_RUN(&in, "(define-macro dbl (lambda (x) `(* 3 ,x)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(g 5)"), "10");
    ck_assert_str_eq(MACRO_REPR(&in, "(dbl 5)"), "15");
    gc_free_all(&in.gc);

    remove(MACRO_IMPORT_DIR "/m.lyra");
#ifdef _WIN32
    _rmdir(MACRO_IMPORT_DIR);
#else
    rmdir(MACRO_IMPORT_DIR);
#endif
}
END_TEST

// The C entry point call() refuses macros the same way apply does.
START_TEST(test_call_refuses_macros)
{
    MacroInterp in;
    macro_interp_init(&in);
    Value *twice = MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 2 ,x)))");
    GC_ROOT(&in.gc, twice);
    ck_assert_int_eq(twice->type, TYPE_MACRO);
    Value *args = parse(&in.gc, "(3)");
    GC_ROOT(&in.gc, args);
    volatile bool panicked = true;
    PanicHandler handler;
    panic_push(&handler, &in.gc);
    if (setjmp(handler.env) == 0) {
        call(&in.gc, in.global, twice->data.as_macro, args);
        panic_pop(&handler);
        panicked = false;
    }
    ck_assert(panicked);
    ck_assert_str_eq(panic_message(),
        "`twice` is a macro, which can only be called by name: "
        "macros are expanded at compile time, not applied at run time");
    gc_free_all(&in.gc);
}
END_TEST

// Expanding never changes data: a quoted list shaped like a macro call, a
// macro argument that is both quoted and evaluated in the expansion, and data
// handed to expand-macro or %eval all read as before.
START_TEST(test_macro_expansion_leaves_data_alone)
{
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 2 ,x)))");

    // `',e` and `,e` are the same cons in the expansion
    MACRO_RUN(&in, "(define-macro show (lambda (e) `(cons ',e (cons ,e nil))))");
    MACRO_RUN(&in, "(fn f () (show (twice 3)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(f)"), "((twice 3) 6)");
    ck_assert_str_eq(MACRO_REPR(&in, "(f)"), "((twice 3) 6)");
    ck_assert(eval_bool(&in.gc, in.global, "(= (car (f)) '(twice 3))"));

    // Quoted data is never expanded, and expand-macro always expands afresh
    MACRO_RUN(&in, "(define q '(twice 3))");
    ck_assert_str_eq(MACRO_REPR(&in, "q"), "(twice 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "(expand-macro q)"), "(* 2 3)");
    MACRO_RUN(&in, "(define-macro twice (lambda (x) `(* 3 ,x)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(expand-macro q)"), "(* 3 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "(expand-macro-once q)"), "(* 3 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "q"), "(twice 3)");
    ck_assert_str_eq(MACRO_REPR(&in, "(f)"), "((twice 3) 6)");

    // The caller's list carries nothing from one %eval into a later one, so
    // each %eval expands with the context's current macro
    MACRO_RUN(&in, "(define e (%make-eval-env))");
    MACRO_RUN(&in, "(%eval '(define-macro m (lambda () 1)) e)");
    MACRO_RUN(&in, "(define form '(m))");
    ck_assert_str_eq(MACRO_REPR(&in, "(%eval form e)"), "1");
    MACRO_RUN(&in, "(%eval '(define-macro m (lambda () 2)) e)");
    ck_assert_str_eq(MACRO_REPR(&in, "(%eval form e)"), "2");
    ck_assert_str_eq(MACRO_REPR(&in, "form"), "(m)");
    // A function defined through %eval is still expanded once
    MACRO_RUN(&in, "(%eval '(fn usem () (m)) e)");
    ck_assert_str_eq(MACRO_REPR(&in, "(%eval '(usem) e)"), "2");
    MACRO_RUN(&in, "(%eval '(define-macro m (lambda () 3)) e)");
    ck_assert_str_eq(MACRO_REPR(&in, "(%eval '(usem) e)"), "2");
    gc_free_all(&in.gc);
}
END_TEST

// gensym hygiene holds when one expansion is evaluated many times, including
// in nested frames of a recursion that each bind the same gensym.
START_TEST(test_macro_expansion_keeps_hygiene)
{
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in,
        "(define-macro my-or (lambda (a b) "
        "  (define t (gensym)) "
        "  `(let ((,t ,a)) (if ,t ,t ,b))))");
    // The user's own G__0 and t show through
    MACRO_RUN(&in, "(define G__0 'user)");
    MACRO_RUN(&in, "(define t 'user-t)");
    MACRO_RUN(&in, "(fn pick (x) (my-or x (cons G__0 (cons t nil))))");
    ck_assert_str_eq(MACRO_REPR(&in, "(pick false)"), "(user user-t)");
    ck_assert_str_eq(MACRO_REPR(&in, "(pick 5)"), "5");
    ck_assert_str_eq(MACRO_REPR(&in, "(pick nil)"), "(user user-t)");
    // Each recursive frame binds the gensym afresh
    MACRO_RUN(&in,
        "(define-macro with-n (lambda (v body) "
        "  (define t (gensym)) "
        "  `(let ((,t ,v)) (cons ,t ,body))))");
    MACRO_RUN(&in, "(fn count-down (n) (if (= n 0) nil (with-n n (count-down (- n 1)))))");
    ck_assert_str_eq(MACRO_REPR(&in, "(count-down 4)"), "(4 3 2 1)");
    ck_assert_str_eq(MACRO_REPR(&in, "(count-down 2)"), "(2 1)");
    gc_free_all(&in.gc);
}
END_TEST

// A macro whose expansion uses another macro: each call site in the chain is
// expanded once, so redefining the inner macro doesn't reach expanded code.
START_TEST(test_macro_expansion_nested)
{
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in, "(define-macro inc (lambda (x) `(+ ,x 1)))");
    MACRO_RUN(&in, "(define-macro inc-via (lambda (x) `(inc ,x)))");
    MACRO_RUN(&in, "(define-macro inc2 (lambda (x) `(inc (inc ,x))))");
    MACRO_RUN(&in, "(fn f (n) (+ (inc-via n) (inc2 n)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(f 10)"), "23");
    MACRO_RUN(&in, "(define-macro inc (lambda (x) `(+ ,x 100)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(f 10)"), "23");
    // New call sites expand through the new inner macro
    ck_assert_str_eq(MACRO_REPR(&in, "(inc-via 10)"), "110");
    ck_assert_str_eq(MACRO_REPR(&in, "(inc2 10)"), "210");
    // A macro call as another macro call's argument
    MACRO_RUN(&in, "(fn g (n) (inc-via (inc n)))");
    ck_assert_str_eq(MACRO_REPR(&in, "(g 1)"), "201");
    ck_assert_str_eq(MACRO_REPR(&in, "(g 2)"), "202");
    gc_free_all(&in.gc);
}
END_TEST

// A macro that expands to a call of itself on fewer arguments.
START_TEST(test_macro_expansion_recursive)
{
    MacroInterp in;
    macro_interp_init(&in);
    MACRO_RUN(&in,
        "(define-macro my-and (lambda (*xs) "
        "  (if (is-nil xs) true "
        "    (if (is-nil (cdr xs)) (car xs) "
        "      `(if ,(car xs) (my-and ,@(cdr xs)) false)))))");
    MACRO_RUN(&in, "(fn all3 (a b c) (my-and a b c))");
    ck_assert_str_eq(MACRO_REPR(&in, "(all3 1 2 3)"), "3");
    ck_assert_str_eq(MACRO_REPR(&in, "(all3 1 false 3)"), "false");
    ck_assert_str_eq(MACRO_REPR(&in, "(all3 nil 2 3)"), "false");
    ck_assert_str_eq(MACRO_REPR(&in, "(my-and)"), "true");
    // One expansion per level, each made once: a
    // loop through a recursive expansion in tail position stays correct
    MACRO_RUN(&in, "(fn loop (n) (my-and true true (if (= n 0) 'done (loop (- n 1)))))");
    ck_assert_str_eq(MACRO_REPR(&in, "(loop 1000)"), "done");
    gc_free_all(&in.gc);
}
END_TEST

Suite *eval_suite(void)
{
    Suite *s;
    TCase *tc_core;

    s = suite_create("Eval");
    tc_core = tcase_create("Core");

    tcase_add_test(tc_core, test_prelude);
    tcase_add_test(tc_core, test_eval_integer);
    tcase_add_test(tc_core, test_print);
    tcase_add_test(tc_core, test_panic_intrinsic);
    tcase_add_test(tc_core, test_panic_with_status);
    tcase_add_test(tc_core, test_panic_programmer_errors);
    tcase_add_test(tc_core, test_loud_list_ops);
    tcase_add_test(tc_core, test_loud_arithmetic);
    tcase_add_test(tc_core, test_float_nan_panics);
    tcase_add_test(tc_core, test_float_signed_zero);
    tcase_add_test(tc_core, test_float_arithmetic_never_nan);
    tcase_add_test(tc_core, test_loud_comparison);
    tcase_add_test(tc_core, test_no_implicit_promotion);
    tcase_add_test(tc_core, test_int_float_conversion);
    tcase_add_test(tc_core, test_ints_differing_above_32_bits);
    tcase_add_test(tc_core, test_panic_status_is_not_truncated);
    tcase_add_test(tc_core, test_div_and_mod);
    tcase_add_test(tc_core, test_loud_eval_and_special_forms);
    tcase_add_test(tc_core, test_loud_call_arity);
    tcase_add_test(tc_core, test_repr_float_writes_into_string);
    tcase_add_test(tc_core, test_panic_io_failures_are_not_panics);
    tcase_add_test(tc_core, test_file_io_round_trip);
    tcase_add_test(tc_core, test_file_io_missing_and_empty);
    tcase_add_test(tc_core, test_file_io_binary_mode);
    tcase_add_test(tc_core, test_file_io_utf8_path_and_contents);
    tcase_add_test(tc_core, test_load_file_binary_and_utf8_path);
    tcase_add_test(tc_core, test_import_utf8_path_and_crlf);
    tcase_add_test(tc_core, test_file_io_failures_and_errors);
    tcase_add_test(tc_core, test_panic_session_survives);
    tcase_add_test(tc_core, test_gc_long_list);
    tcase_add_test(tc_core, test_gc_cons_cell_is_one_object);
    tcase_add_test(tc_core, test_gc_deeply_nested_list);
    tcase_add_test(tc_core, test_stack_overflow_deep_recursion_panics);
    tcase_add_test(tc_core, test_stack_overflow_in_c_recursion_panics);
    tcase_add_test(tc_core, test_gc_sweeps_call_closures);
    tcase_add_test(tc_core, test_gc_shadow_stack_roots);
    tcase_add_test(tc_core, test_gc_pending_tail_call_is_a_root);
    tcase_add_test(tc_core, test_gc_pending_tail_call_is_cleared);
    tcase_add_test(tc_core, test_gc_panic_restores_root_depth);
    tcase_add_test(tc_core, test_exec_context_isolates_panic_state);
    tcase_add_test(tc_core, test_gc_collects_during_evaluation);
#ifdef LYRA_GC_STRESS
    tcase_add_test(tc_core, test_gc_stress_mode_collects_every_allocation);
#endif
    tcase_add_test(tc_core, test_eval_float);
    tcase_add_test(tc_core, test_eval_string);
    tcase_add_test(tc_core, test_eval_add);
    tcase_add_test(tc_core, test_eval_add_multiple);
    tcase_add_test(tc_core, test_eval_sub);
    tcase_add_test(tc_core, test_eval_mul);
    tcase_add_test(tc_core, test_eval_div);
    tcase_add_test(tc_core, test_eval_nested_arithmetic);
    tcase_add_test(tc_core, test_eval_quote);
    tcase_add_test(tc_core, test_eval_quote_symbol);
    tcase_add_test(tc_core, test_eval_quote_number);
    tcase_add_test(tc_core, test_eval_quote_nested);
    tcase_add_test(tc_core, test_eval_quote_empty_list);
    tcase_add_test(tc_core, test_eval_define);
    tcase_add_test(tc_core, test_eval_if_true);
    tcase_add_test(tc_core, test_eval_if_false);
    tcase_add_test(tc_core, test_eval_lambda);
    tcase_add_test(tc_core, test_eval_lambda_call);
    tcase_add_test(tc_core, test_eval_lambda_with_arithmetic);
    tcase_add_test(tc_core, test_eval_closure);
    tcase_add_test(tc_core, test_eval_z_combinator_factorial);
    tcase_add_test(tc_core, test_eval_quasiquote_simple);
    tcase_add_test(tc_core, test_eval_quasiquote_with_unquote);
    tcase_add_test(tc_core, test_eval_quasiquote_nested);
    tcase_add_test(tc_core, test_eval_unquote_splicing);
    tcase_add_test(tc_core, test_eval_quasiquote_nested_depth);
    tcase_add_test(tc_core, test_eval_quasiquote_r7rs_examples);
    tcase_add_test(tc_core, test_eval_stray_unquote);
    tcase_add_test(tc_core, test_eval_quasiquote_nested_splicing);
    tcase_add_test(tc_core, test_eval_quasiquote_nested_arity);
    tcase_add_test(tc_core, test_eval_macro_defining_macro);
    tcase_add_test(tc_core, test_eval_fn_macro_simple);
    tcase_add_test(tc_core, test_eval_fn_macro_factorial);
    tcase_add_test(tc_core, test_eval_variadic_args);
    tcase_add_test(tc_core, test_eval_lambda_destructure_simple);
    tcase_add_test(tc_core, test_eval_lambda_destructure_nested);
    tcase_add_test(tc_core, test_eval_lambda_destructure_mixed);
    tcase_add_test(tc_core, test_eval_lambda_destructure_variadic);
    tcase_add_test(tc_core, test_eval_apply);
    tcase_add_test(tc_core, test_foldl);
    tcase_add_test(tc_core, test_foldr);
    tcase_add_test(tc_core, test_list_function);
    tcase_add_test(tc_core, test_foldl_vs_foldr);
    tcase_add_test(tc_core, test_foldr_argument_order);
    tcase_add_test(tc_core, test_list_first_old_order_panics);
    tcase_add_test(tc_core, test_is_list);
    tcase_add_test(tc_core, test_is_macro_and_is_special_form);
    tcase_add_test(tc_core, test_reverse);
    tcase_add_test(tc_core, test_map);
    tcase_add_test(tc_core, test_filter);
    tcase_add_test(tc_core, test_let_macro);
    tcase_add_test(tc_core, test_gensym);
    tcase_add_test(tc_core, test_gensym_in_macro);
    tcase_add_test(tc_core, test_unique_identity);
    tcase_add_test(tc_core, test_gensym_cannot_be_forged);
    tcase_add_test(tc_core, test_uninterned_bindings_do_not_collide);
    tcase_add_test(tc_core, test_match_uninterned);
    tcase_add_test(tc_core, test_match_value_patterns);
    tcase_add_test(tc_core, test_eq_structural_lists);
    tcase_add_test(tc_core, test_macroexpand_1_user_macro);
    tcase_add_test(tc_core, test_macroexpand_leaves_let_alone);
    tcase_add_test(tc_core, test_macroexpand_does_not_evaluate);
    tcase_add_test(tc_core, test_macroexpand_1_leaves_non_macro_forms);
    tcase_add_test(tc_core, test_macroexpand_repeats_at_head);
    tcase_add_test(tc_core, test_macroexpand_resolves_in_caller_closure);
    tcase_add_test(tc_core, test_macro_body_is_lexically_scoped);
    tcase_add_test(tc_core, test_macro_expansion_define_affects_caller);
    tcase_add_test(tc_core, test_expand_macro_once_body_is_lexically_scoped);
    tcase_add_test(tc_core, test_expand_macro_once_intrinsic);
    tcase_add_test(tc_core, test_expand_macro_1_name_removed);
    tcase_add_test(tc_core, test_expand_macro_intrinsic);
    tcase_add_test(tc_core, test_expand_macro_non_macro_unchanged);
    tcase_add_test(tc_core, test_expand_macro_shows_gensym);
    tcase_add_test(tc_core, test_not);
    tcase_add_test(tc_core, test_not_is_a_function);
    tcase_add_test(tc_core, test_truthiness_agrees_everywhere);
    tcase_add_test(tc_core, test_and_short_circuit);
    tcase_add_test(tc_core, test_or_short_circuit);
    tcase_add_test(tc_core, test_boolean_combinations);
    tcase_add_test(tc_core, test_less_than);
    tcase_add_test(tc_core, test_less_than_or_equal);
    tcase_add_test(tc_core, test_greater_than);
    tcase_add_test(tc_core, test_greater_than_or_equal);
    tcase_add_test(tc_core, test_match_literal_int);
    tcase_add_test(tc_core, test_literals_cannot_be_bound);
    tcase_add_test(tc_core, test_match_literals_by_value);
    tcase_add_test(tc_core, test_match_quoted_empty_list_element);
    tcase_add_test(tc_core, test_match_literal_symbol);
    tcase_add_test(tc_core, test_match_variable_binding);
    tcase_add_test(tc_core, test_match_list_pattern_fixed);
    tcase_add_test(tc_core, test_match_list_pattern_variadic);
    tcase_add_test(tc_core, test_spread_call_site);
    tcase_add_test(tc_core, test_spread_shares_final_tail);
    tcase_add_test(tc_core, test_spread_long_lists);
    tcase_add_test(tc_core, test_spread_errors);
    tcase_add_test(tc_core, test_spread_in_macros);
    tcase_add_test(tc_core, test_spread_parameters);
    tcase_add_test(tc_core, test_spread_patterns);
    tcase_add_test(tc_core, test_match_nested_patterns);
    tcase_add_test(tc_core, test_match_with_guard);
    tcase_add_test(tc_core, test_match_empty_list);
    tcase_add_test(tc_core, test_match_nested_empty_list);
    tcase_add_test(tc_core, test_match_wildcard);
    tcase_add_test(tc_core, test_match_first_match_wins);
    tcase_add_test(tc_core, test_match_compile_expr);
    tcase_add_test(tc_core, test_match_list_length_mismatch);
    tcase_add_test(tc_core, test_match_nested);
    tcase_add_test(tc_core, test_match_no_side_effects_in_unmatched);

    // Recurses (non-tail) 100 deep, so it can't run under TailCalls' small
    // stack budget
    tcase_add_test(tc_core, test_tail_calls_keep_non_tail_semantics);
    tcase_add_test(tc_core, test_macro_redefinition_keeps_expanded_code);
    tcase_add_test(tc_core, test_macro_expands_each_call_site_once);
    tcase_add_test(tc_core, test_macro_apply_panics);
    tcase_add_test(tc_core, test_macro_via_higher_order_function_panics);
    tcase_add_test(tc_core, test_call_refuses_macros);
    tcase_add_test(tc_core, test_imported_macro_expands_once);
    tcase_add_test(tc_core, test_macro_expansion_leaves_data_alone);
    tcase_add_test(tc_core, test_macro_expansion_keeps_hygiene);
    tcase_add_test(tc_core, test_macro_expansion_nested);
    tcase_add_test(tc_core, test_macro_expansion_recursive);

    suite_add_tcase(s, tc_core);

    // The same tail-call loops twice: short under a small stack budget, and
    // long on the real stack in the heavy tier (see "Tail calls" above).
    // Under GC stress or in the heavy tier they run well past Check's 4 s
    // default timeout.
    TCase *tc_tails[2] = {tcase_create("TailCalls"), tcase_create("TailCallsHeavy")};
    tcase_add_checked_fixture(tc_tails[0], tail_setup_budgeted, tail_teardown);
    tcase_add_checked_fixture(tc_tails[1], tail_setup_heavy, tail_teardown);
    tcase_set_tags(tc_tails[1], TEST_TIER_HEAVY);
    for (int i = 0; i < 2; i++) {
        TCase *tc_tail = tc_tails[i];
        tcase_set_timeout(tc_tail, 600);
        tcase_add_test(tc_tail, test_tail_loop_bounded_memory);
        tcase_add_test(tc_tail, test_tail_self_recursion);
        tcase_add_test(tc_tail, test_tail_fn_multiple_body_forms);
        tcase_add_test(tc_tail, test_tail_mutual_recursion);
        tcase_add_test(tc_tail, test_tail_positions_in_special_forms);
        tcase_add_test(tc_tail, test_tail_map_filter_long_list);
        tcase_add_test(tc_tail, test_tail_foldr_long_list);
        tcase_add_test(tc_tail, test_stack_guard_ignores_tail_loop);
#ifndef LYRA_GC_STRESS
        tcase_add_test(tc_tail, test_tail_loop_length_exhausts_stack_as_non_tail);
#endif
        suite_add_tcase(s, tc_tail);
    }

    TCase *tc_frames = tcase_create("Frames");
    tcase_add_test(tc_frames, test_frame_parameters);
    tcase_add_test(tc_frames, test_duplicate_parameters_are_errors);
    tcase_add_test(tc_frames, test_duplicate_parameter_error_fires_at_definition);
    tcase_add_test(tc_frames, test_throwaway_parameters);
    tcase_add_test(tc_frames, test_throwaway_arguments_are_still_evaluated);
    tcase_add_test(tc_frames, test_throwaway_cannot_be_read);
    tcase_add_test(tc_frames, test_match_repeated_names);
    tcase_add_test(tc_frames, test_frame_define_in_body);
    tcase_add_test(tc_frames, test_frame_closures_capture);
    tcase_add_test(tc_frames, test_frame_arity_mismatch_evaluates_arguments_first);
    tcase_add_test(tc_frames, test_frame_c_api);
    tcase_add_test(tc_frames, test_fn_self_reference);
    tcase_add_test(tc_frames, test_fn_multiple_body_forms);
    suite_add_tcase(s, tc_frames);

    return s;
}

// `test_eval` runs the default tier, `test_eval --heavy` the heavy one.
int main(int argc, char **argv)
{
    SRunner *sr = srunner_create(eval_suite());
    int number_failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);

    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
