// Static block scope for `define` (#121, src/eval/body.c): a body's
// definitions cover the whole body (letrec*), a name is defined once per
// body and once per file's top level, a `define` anywhere but the top level
// of a body or a file panics, and only the REPL (here, the test's global
// closure, which is fed forms one at a time like the REPL) may redefine.
// "Case N" is the Nth case of the research on #121.
//
// Module files are written under a directory of this test's own and removed
// afterwards (Check forks per test on Linux, not on Windows).
//
// Also covered: macro calls at body level, and a program's definitions
// shadowing prelude names (case 9, #286).
#include <check.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#define remove_dir(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(path) mkdir(path, 0755)
#define remove_dir(path) rmdir(path)
#endif
#include "eval/eval.h"
#include "eval/body.h"
#include "eval/closure.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/intrinsics.h"
#include "builtins/module.h"
#include "gc/gc.h"
#include "types/repr.h"
#include "types/list.h"
#include "panic/panic.h"
#include "types/value.h"
#include "test_support.h"

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    GC_ROOT(&in->gc, in->global);
}

static void interp_free(Interp *in) {
    gc_free_all(&in->gc);
}

// Evaluate every form of `src` at the top level, in order, and return the
// last value's repr; a panic is caught, and then `*panicked` is set and the
// result is the message. Assertions stay outside the protected region.
static const char *eval_all(Interp *in, const char *src, bool *panicked) {
    static char out[2048];
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    Value *result = NIL;
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, result);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        for (;;) {
            ParseStatus status;
            Value *form = parse_next(&in->gc, &ps, &status, false);
            if (status != PARSE_OK) break;
            result = eval_top_level(&in->gc, in->global, form);
        }
        snprintf(out, sizeof out, "%s", utstring_body(repr(&in->gc, result)));
        panic_pop(&handler);
        *panicked = false;
    } else {
        snprintf(out, sizeof out, "%s", panic_message());
        *panicked = true;
    }
    gc_root_restore(&in->gc, roots);
    return out;
}

static const char *run_repr(Interp *in, const char *src) {
    bool panicked;
    const char *got = eval_all(in, src, &panicked);
    ck_assert_msg(!panicked, "%s panicked: %s", src, got);
    return got;
}

#define ASSERT_REPR(in, src, expected) ck_assert_str_eq(run_repr((in), (src)), (expected))

#define ASSERT_PANICS(in, src, msg)                                            \
    do {                                                                       \
        bool panicked_;                                                        \
        const char *got_ = eval_all((in), (src), &panicked_);                  \
        ck_assert_msg(panicked_, "expected a panic from %s, got %s", (src), got_); \
        ck_assert_str_eq(got_, (msg));                                         \
    } while (0)

// In a fresh interpreter
static void assert_fresh_repr(const char *src, const char *expected) {
    Interp in;
    interp_init(&in);
    ASSERT_REPR(&in, src, expected);
    interp_free(&in);
}

static void assert_fresh_panics(const char *src, const char *msg) {
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, src, msg);
    interp_free(&in);
}

#define NOT_HERE "only allowed at the top level of a body or a file, not inside an expression"
#define DEFINE_NOT_HERE "define is " NOT_HERE "; to bind a name inside one, use `let`"
#define DEFINE_MACRO_NOT_HERE "define-macro is " DEFINE_MACRO_PLACE

// ---- The research's cases ---------------------------------------------------

// Case 1: a second define of a name in one body was a mutation closures saw.
// Now it's an error when the body's lambda is evaluated (here, when `fn`
// defines g), naming both positions.
START_TEST(test_case1_body_redefinition_is_an_error)
{
    assert_fresh_panics("(fn g () (begin (define v 1) (define h (lambda () v)) (define v 2) (h)))",
                        "`v` is defined twice in one body (first at line 1, column 25): "
                        "a body can define a name only once");
    // Without the begin. (A define-macro in a body is an error of its own,
    // #167: test_eager_expansion.c.)
    assert_fresh_panics("(lambda () (define a 1) (define a 2))",
                        "`a` is defined twice in one body (first at line 1, column 20): "
                        "a body can define a name only once");
    // A macro that expands to the second definition is seen too
    assert_fresh_panics("(begin (define-macro def-a (lambda () `(define a 2))) "
                        "       (lambda () (define a 1) (def-a)))",
                        "`a` is defined twice in one body (first at line 1, column 81): "
                        "a body can define a name only once");
}
END_TEST

// The duplicate is reported where the second definition's name is.
START_TEST(test_body_duplicate_is_reported_at_the_second_name)
{
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, "(lambda ()\n  (define a 1)\n  (define a 2))",
                  "`a` is defined twice in one body (first at line 2, column 11): "
                  "a body can define a name only once");
    ck_assert_str_eq(panic_location(), "  at line 3, column 11");
    interp_free(&in);
}
END_TEST

// Case 2: a `define` in an `if` branch panics when it is reached.
START_TEST(test_case2_define_in_if_is_an_error)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, "(fn f (c) (begin (if c (define x 1) nil) x))");
    ASSERT_PANICS(&in, "(f true)", DEFINE_NOT_HERE);
    // Not reached, so nothing is defined: x is just unbound
    ASSERT_PANICS(&in, "(f false)", "undefined variable: `x`");
    interp_free(&in);
}
END_TEST

// Case 3, the one working program that would otherwise change meaning: the
// local x covers the whole body, so reading it early is an error, not 10.
START_TEST(test_case3_local_covers_the_whole_body)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, "(define x 10)");
    run_repr(&in, "(fn f () (begin (define y x) (define x 20) (list y x)))");
    ASSERT_PANICS(&in, "(f)",
                  "`x` is used before its definition: a `define` in a body covers the whole body, "
                  "so the outer binding isn't visible here");
    // The panic points at the read
    ck_assert_str_eq(panic_location(), "  at line 1, column 27");
    interp_free(&in);
}
END_TEST

// Case 4: a `define` used as an expression.
START_TEST(test_case4_define_as_an_expression)
{
    assert_fresh_panics("(begin (fn f () (+ 1 (define z 5))) (f))", DEFINE_NOT_HERE);
    // So is a `begin` in an expression: it's an expression too
    assert_fresh_panics("((lambda () (+ 1 (begin (define z 5) z))))", DEFINE_NOT_HERE);
    assert_fresh_panics("((lambda () (if true (begin (define z 5) z))))", DEFINE_NOT_HERE);
    // define-macro is an error when the code is expanded (#167), not reached
    assert_fresh_panics("((lambda () (list (define-macro m (lambda () 1)))))", DEFINE_MACRO_NOT_HERE);
}
END_TEST

// Case 5: a forward reference that is evaluated early.
START_TEST(test_case5_forward_reference)
{
    assert_fresh_panics("(begin (fn f () (begin (define a b) (define b 2) a)) (f))",
                        "`b` is used before its definition");
    // The same through a call: the function reads b when it runs, too early
    assert_fresh_panics("((lambda () (define get-b (lambda () b)) (define a (get-b)) (define b 2) a))",
                        "`b` is used before its definition");
    // And as a call head
    assert_fresh_panics("((lambda () (define a (g)) (define g (lambda () 1)) a))",
                        "`g` is used before its definition");
    // Read after its definition has run, it's fine
    assert_fresh_repr("((lambda () (define get-b (lambda () b)) (define b 2) (get-b)))", "2");
}
END_TEST

// Case 6: mutually recursive local definitions (letrec*).
START_TEST(test_case6_mutual_recursion_in_a_body)
{
    assert_fresh_repr("((lambda () "
                      "   (define ev (lambda (n) (if (= n 0) true (od (- n 1))))) "
                      "   (define od (lambda (n) (if (= n 0) false (ev (- n 1))))) "
                      "   (ev 10)))",
                      "true");
    assert_fresh_repr("((lambda () "
                      "   (fn ev (n) (if (= n 0) true (od (- n 1)))) "
                      "   (fn od (n) (if (= n 0) false (ev (- n 1)))) "
                      "   (list (ev 7) (od 7))))",
                      "(false true)");
}
END_TEST

// Case 7: top-level functions call each other in any order.
START_TEST(test_case7_top_level_order)
{
    assert_fresh_repr("(fn a () (b)) (fn b () 42) (a)", "42");
}
END_TEST

// Case 8 at the REPL (and the test's global closure): redefinition is
// allowed, and reaches callers, as before.
START_TEST(test_case8_repl_may_redefine)
{
    assert_fresh_repr("(fn helper () \"old\") (fn user () (helper)) (fn helper () \"new\") (user)", "\"new\"");
    assert_fresh_repr("(define x 1) (define x (+ x 1)) x", "2");
    // An evaluation context's top level is REPL-like too
    assert_fresh_repr("(define e (%make-eval-env)) (%eval '(define q 1) e) (%eval '(define q 2) e) (%eval 'q e)",
                      "2");
}
END_TEST

// ---- Bodies -------------------------------------------------------------------

// A body can't define one of its parameters: that would be a second binding
// of the name in the one scope.
START_TEST(test_defining_a_parameter_is_an_error)
{
    assert_fresh_panics("(lambda (x) (define x 5) x)",
                        "`x` is defined in a body where it is already a parameter: "
                        "give the definition another name");
    // So the rebinding idiom is an error in a body, with a pointer to why
    assert_fresh_panics("(fn add-one (d) (define d (assoc d 'a 1)) d)",
                        "`d` is defined in a body where it is already a parameter: "
                        "give the definition another name");
    // Destructured and rest parameters count, and so do a `let`'s variables
    assert_fresh_panics("(lambda ((a b) *rest) (define rest 1))",
                        "`rest` is defined in a body where it is already a parameter: "
                        "give the definition another name");
    assert_fresh_panics("(let ((x 1)) (define x 2) x)",
                        "`x` is defined in a body where it is already a variable of the `let`: "
                        "give the definition another name");
    assert_fresh_panics("(let (((a *rest) '(1 2))) (define rest 2) a)",
                        "`rest` is defined in a body where it is already a variable of the `let`: "
                        "give the definition another name");
    // ...and a `match` clause's pattern variables, when the clause runs
    assert_fresh_panics("(match '(1 2) ((a b) (define a 3) a))",
                        "`a` is defined in a body where it is already a variable of the clause's pattern: "
                        "give the definition another name");
    // An outer function's parameter is another scope: shadowing it is fine
    assert_fresh_repr("((lambda (x) ((lambda () (define x 5) x))) 1)", "5");
}
END_TEST

// Errors in a body's definitions are found when its lambda is evaluated,
// even if it's never called (P11).
START_TEST(test_body_errors_at_definition_time)
{
    assert_fresh_panics("(define f (lambda () (define a 1) (define a 2)))",
                        "`a` is defined twice in one body (first at line 1, column 30): "
                        "a body can define a name only once");
    assert_fresh_panics("(define f (lambda () (define (g x) x)))",
                        "define expects a symbol as its name, but got (g x); to define a function, "
                        "write (fn g (...) ...)");
    assert_fresh_panics("(define f (lambda () (define _ 1)))",
                        "define cannot define `_`: it is a throwaway and cannot be read");
    assert_fresh_panics("(define f (lambda () (define a)))", "define expects exactly 2 arguments, but got 1");
    // ...and a malformed one that isn't at body level when it runs
    assert_fresh_panics("((lambda () (if true (define (g x) x))))",
                        "define expects a symbol as its name, but got (g x); to define a function, "
                        "write (fn g (...) ...)");
}
END_TEST

// Body-level means written in the body, inside a `begin` there, or as a
// macro call's expansion there.
START_TEST(test_body_level_forms)
{
    assert_fresh_repr("((lambda () (begin (define a 1) (begin (define b 2))) (+ a b)))", "3");
    assert_fresh_repr("(begin "
                      "  (define-macro def2 (lambda (a b) `(begin (define ,a 1) (define ,b 2)))) "
                      "  ((lambda () (def2 p q) (list p q))))",
                      "(1 2)");
    // A begin as the last form returns its last form's value; so does a
    // define (its value)
    assert_fresh_repr("((lambda () (begin (define a 1) a)))", "1");
    assert_fresh_repr("((lambda () (define a 7)))", "7");
    // Many definitions (past any inline slots)
    assert_fresh_repr("((lambda (p) (define a 1) (define b 2) (define c 3) (define d 4) (define e 5) "
                      "  (define f 6) (define g 7) (define h 8) (define i 9) (define j 10) "
                      "  (+ p a b c d e f g h i j)) 100)",
                      "155");
    // Each call gets fresh, uninitialized locals
    assert_fresh_repr("(begin (fn f (n) (define m (* n 2)) m) (list (f 1) (f 2) (f 3)))", "(2 4 6)");
    // A macro's transformer body is a body too
    assert_fresh_repr("(begin (define-macro m (lambda (x) (define y (list 'quote x)) y)) (m hi))", "hi");
}
END_TEST

// A body-level call whose head is a parameter or a local isn't a macro call,
// even if a global macro has that name: it isn't expanded.
START_TEST(test_shadowed_macro_names)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, "(define-macro sq (lambda (x) `(* ,x ,x)))");
    ASSERT_REPR(&in, "((lambda (sq) (sq '(1 2))) car)", "1");
    ASSERT_REPR(&in, "((lambda () (define sq (lambda (x) 'local)) (sq 3)))", "local");
    ASSERT_REPR(&in, "(sq 3)", "9");
    // A local that an earlier call already used as the macro is an error:
    // the local would cover that call too
    ASSERT_PANICS(&in, "(lambda () (sq 3) (define sq 1))",
                  "`sq` is defined in a body that calls it earlier as a macro: give the definition another name");
    // ...also inside a function that is never called: its code is expanded
    // when it is defined (#167)
    ASSERT_PANICS(&in, "(fn make () (lambda () (sq 3) (define sq 1)))",
                  "`sq` is defined in a body that calls it earlier as a macro: give the definition another name");
    interp_free(&in);
}
END_TEST

// A define-macro in a body is an error when the body is expanded (#167,
// Q2), whether or not it would run.
START_TEST(test_local_define_macro)
{
    assert_fresh_panics("((lambda () (define-macro twice (lambda (x) `(* 2 ,x))) (twice 21)))",
                        DEFINE_MACRO_NOT_HERE);
    assert_fresh_panics("(fn never-called () (twice 21) (define-macro twice (lambda (x) `(* 2 ,x))))",
                        DEFINE_MACRO_NOT_HERE);
}
END_TEST

// Body definitions stay in their frame.
START_TEST(test_locals_do_not_leak)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, "((lambda () (define inner 1) (begin (define inner2 2)) inner))");
    ASSERT_PANICS(&in, "inner", "undefined variable: `inner`");
    ASSERT_PANICS(&in, "inner2", "undefined variable: `inner2`");
    run_repr(&in, "(match 1 (k (define in-clause k)))");
    ASSERT_PANICS(&in, "in-clause", "undefined variable: `in-clause`");
    interp_free(&in);
}
END_TEST

// `%eval-string` evaluates top-level forms only at a top level; in a body
// its forms are expressions, so they can't define into the frame.
START_TEST(test_eval_string_in_a_body)
{
    assert_fresh_repr("(begin (%eval-string \"(define top 3)\") top)", "3");
    assert_fresh_panics("((lambda (x) (%eval-string \"(define y 10)\") x) 1)", DEFINE_NOT_HERE);
}
END_TEST

// The uninitialized marker never escapes as a value: helpers that look a
// name up see a local that hasn't been defined yet as unbound.
START_TEST(test_uninitialized_is_not_a_value)
{
    // expand-macro on a call of a not-yet-defined local leaves it alone
    assert_fresh_repr("((lambda () (define a (expand-macro '(b))) (define b (lambda () 1)) a))", "(b)");
    assert_fresh_repr("((lambda () (define a (expand-macro '(c 1))) (define c 2) a))", "(c 1)");
}
END_TEST

// ---- Top levels -----------------------------------------------------------

// A top-level `begin` has its forms at the top level; a `define` anywhere
// else in a top-level form panics, at the REPL as in a file.
START_TEST(test_top_level_forms)
{
    assert_fresh_repr("(begin (define a 1) (begin (define b 2))) (list a b)", "(1 2)");
    assert_fresh_panics("(if true (define x 1))", DEFINE_NOT_HERE);
    assert_fresh_panics("(list (define x 1))", DEFINE_NOT_HERE);
    // A macro that expands to definitions, at the top level
    assert_fresh_repr("(define-macro def2 (lambda (a b) `(begin (define ,a 1) (define ,b 2)))) (def2 p q) (list p q)",
                      "(1 2)");
}
END_TEST

// ---- Files ------------------------------------------------------------------

#define DIR "defscope_mods"

static void write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    ck_assert_msg(file != NULL, "could not write %s", path);
    fputs(text, file);
    fclose(file);
}

static void import_module_panics(const char *source, const char *message, const char *location) {
    make_dir(DIR);
    write_file(DIR "/m.lyra", source);
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, "(import \"" DIR "/m.lyra\" (x))", message);
    if (location != NULL) ck_assert_str_eq(panic_location(), location);
    interp_free(&in);
    remove(DIR "/m.lyra");
    remove_dir(DIR);
}

// Case 8 in a file: defining a name twice at a file's top level is an error
// that names both positions and says only the REPL may redefine.
START_TEST(test_case8_file_redefinition_is_an_error)
{
    import_module_panics("(export x)\n(fn helper () \"old\")\n(fn x () (helper))\n(fn helper () \"new\")\n",
                         "`helper` is defined twice at the top level (first at " DIR "/m.lyra:2:5); "
                         "only the REPL allows redefinition",
                         "  at " DIR "/m.lyra:4:5");
    // define, define-macro and a begin's definitions all count
    import_module_panics("(export x)\n(define x 1)\n(begin (define-macro x (lambda () 1)))\n",
                         "`x` is defined twice at the top level (first at " DIR "/m.lyra:2:9); "
                         "only the REPL allows redefinition",
                         NULL);
    // So does an import, which defines its names in the file
    make_dir(DIR);
    write_file(DIR "/lib.lyra", "(export y) (define y 1)\n");
    import_module_panics("(import \"lib.lyra\" (y))\n(export x)\n(define x 1)\n(define y 2)\n",
                         "`y` is defined twice at the top level (first at " DIR "/m.lyra:1:21); "
                         "only the REPL allows redefinition",
                         NULL);
    make_dir(DIR);
    write_file(DIR "/lib.lyra", "(export y) (define y 1)\n");
    import_module_panics("(import \"lib.lyra\" (y))\n(import \"lib.lyra\" (y))\n(export x)\n(define x y)\n",
                         "`y` is defined twice at the top level (first at " DIR "/m.lyra:1:21); "
                         "only the REPL allows redefinition",
                         NULL);
    remove(DIR "/lib.lyra");
    remove_dir(DIR);
}
END_TEST

// Case 7 in a file, and prelude names: a file may define a name the prelude
// has (it isn't the file's), as before.
START_TEST(test_file_top_level_order_and_prelude_names)
{
    make_dir(DIR);
    write_file(DIR "/m.lyra", "(export x)\n(fn x () (later))\n(fn later () 42)\n(define reverse 5)\n");
    Interp in;
    interp_init(&in);
    ASSERT_REPR(&in, "(import \"" DIR "/m.lyra\" (x)) (x)", "42");
    interp_free(&in);
    remove(DIR "/m.lyra");
    remove_dir(DIR);
}
END_TEST

// Case 9: a program (as main.c builds one: module_new_program, tracked like
// a script or -c code) that defines a prelude name shadows it for its own
// code only; the prelude's `map` keeps its own `reverse` (#286). Defining
// the prelude name is a first definition, not a duplicate; defining it
// again is.
START_TEST(test_case9_program_shadows_prelude_names)
{
    Interp in;
    gc_init(&in.gc);
    in.global = module_new_program(&in.gc);
    GC_ROOT(&in.gc, in.global);
    module_track_definitions(&in.gc, in.global);
    ASSERT_REPR(&in, "(define reverse (lambda (l) 42)) (map (lambda (x) (* x 10)) '(1 2 3))", "(10 20 30)");
    ASSERT_REPR(&in, "(reverse '(1 2))", "42");
    ASSERT_REPR(&in, "(fn twice-rev (l) (reverse (reverse l))) (twice-rev '(1 2))", "42");
    gc_collect(&in.gc, in.global);
    ASSERT_REPR(&in, "(foldr cons nil '(1 2 3))", "(1 2 3)");
    bool panicked;
    const char *got = eval_all(&in, "(define reverse 5)", &panicked);
    ck_assert_msg(panicked, "a second definition of reverse should panic");
    ck_assert_msg(strstr(got, "`reverse` is defined twice at the top level") != NULL, "got: %s", got);
    interp_free(&in);
}
END_TEST

static Suite *define_scope_suite(void) {
    Suite *s = suite_create("DefineScope");
    TCase *tc = tcase_create("Cases");
    tcase_add_test(tc, test_case1_body_redefinition_is_an_error);
    tcase_add_test(tc, test_body_duplicate_is_reported_at_the_second_name);
    tcase_add_test(tc, test_case2_define_in_if_is_an_error);
    tcase_add_test(tc, test_case3_local_covers_the_whole_body);
    tcase_add_test(tc, test_case4_define_as_an_expression);
    tcase_add_test(tc, test_case5_forward_reference);
    tcase_add_test(tc, test_case6_mutual_recursion_in_a_body);
    tcase_add_test(tc, test_case7_top_level_order);
    tcase_add_test(tc, test_case8_repl_may_redefine);
    tcase_add_test(tc, test_case8_file_redefinition_is_an_error);
    tcase_add_test(tc, test_case9_program_shadows_prelude_names);
    suite_add_tcase(s, tc);

    TCase *bodies = tcase_create("Bodies");
    tcase_add_test(bodies, test_defining_a_parameter_is_an_error);
    tcase_add_test(bodies, test_body_errors_at_definition_time);
    tcase_add_test(bodies, test_body_level_forms);
    tcase_add_test(bodies, test_shadowed_macro_names);
    tcase_add_test(bodies, test_local_define_macro);
    tcase_add_test(bodies, test_locals_do_not_leak);
    tcase_add_test(bodies, test_eval_string_in_a_body);
    tcase_add_test(bodies, test_uninitialized_is_not_a_value);
    suite_add_tcase(s, bodies);

    TCase *top = tcase_create("TopLevel");
    tcase_add_test(top, test_top_level_forms);
    tcase_add_test(top, test_file_top_level_order_and_prelude_names);
    suite_add_tcase(s, top);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(define_scope_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
