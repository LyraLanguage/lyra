// Tests for evaluation contexts, `%make-eval-env` and `%eval`
// (src/intrinsics_eval.c, #46), and for the `%eval-string` rename.
#include <check.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "../src/eval.h"
#include "../src/parser.h"
#include "../src/prelude.h"
#include "../src/closure.h"
#include "../src/gc.h"
#include "../src/repr.h"
#include "../src/panic.h"
#include "../src/stack_guard.h"
#include "../src/types/value.h"
#include "test_support.h"

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = make_closure(&in->gc, NULL);
    GC_ROOT(&in->gc, in->global);
    prelude(&in->gc, in->global);
}

static void interp_free(Interp *in) {
    gc_free_all(&in->gc);
}

static Value *run(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    Value *result = eval_s_expr(&in->gc, in->global, parsed);
    ck_assert_msg(result != NULL, "evaluation failed: %s", src);
    return result;
}

static bool run_true(Interp *in, const char *src) {
    Value *v = run(in, src);
    ck_assert_msg(v->type == TYPE_BOOLEAN, "expected a boolean from %s", src);
    return v->data.as_boolean;
}

// Whether evaluating `src` panics; if so, the message must be `message`.
static bool panics_with(Interp *in, const char *src, const char *message) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        eval_s_expr(&in->gc, in->global, parsed);
        panic_pop(&handler);
        return false;
    }
    ck_assert_msg(strcmp(panic_message(), message) == 0, "%s panicked with \"%s\", expected \"%s\"",
                  src, panic_message(), message);
    return true;
}

#define ASSERT_TRUE(in, src) ck_assert_msg(run_true((in), (src)), "expected true: %s", (src))
#define ASSERT_PANICS(in, src, msg) ck_assert_msg(panics_with((in), (src), (msg)), "expected a panic: %s", (src))

START_TEST(test_eval_basics)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    ASSERT_TRUE(&in, "(= (%eval '(+ 1 2) e) 3)");
    ASSERT_TRUE(&in, "(= (%eval 42 e) 42)");
    ASSERT_TRUE(&in, "(= (%eval '(quote (a b)) e) '(a b))");
    // A form built as data, and one from `read`: the point of %eval
    ASSERT_TRUE(&in, "(= (%eval `(* 6 7) e) 42)");
    ASSERT_TRUE(&in, "(= (%eval (read \"(+ 1 (* 2 3))\") e) 7)");
    // Opaque: prints like a function, equal only to itself, not a function
    ASSERT_TRUE(&in, "(= (repr e) \"#<eval-env>\")");
    ASSERT_TRUE(&in, "(= e e)");
    ASSERT_TRUE(&in, "(not (= e (%make-eval-env)))");
    ASSERT_TRUE(&in, "(not (is-function e))");
    interp_free(&in);
}
END_TEST

START_TEST(test_eval_sees_prelude)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    ASSERT_TRUE(&in, "(= (%eval '(foldl + 0 (map (lambda (x) (* x x)) '(1 2 3))) e) 14)");
    ASSERT_TRUE(&in, "(= (%eval '(let ((a 1) (b 2)) (+ a b)) e) 3)");
    ASSERT_TRUE(&in, "(= (%eval '(begin (fn sq (x) (* x x)) (sq 5)) e) 25)");
    interp_free(&in);
}
END_TEST

START_TEST(test_eval_definitions_persist)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval '(define x 10) e)");
    run(&in, "(%eval '(fn add-x (y) (+ x y)) e)");
    ASSERT_TRUE(&in, "(= (%eval '(add-x 5) e) 15)");
    // A macro defined by one call is used by a later one
    run(&in, "(%eval '(define-macro twice (lambda (form) `(begin ,form ,form))) e)");
    run(&in, "(%eval '(define n 0) e)");
    ASSERT_TRUE(&in, "(= (%eval '(twice (define n (+ n 1))) e) 2)");
    // Redefinition replaces within the context
    run(&in, "(%eval '(define x 100) e)");
    ASSERT_TRUE(&in, "(= (%eval '(add-x 5) e) 105)");
    interp_free(&in);
}
END_TEST

START_TEST(test_eval_isolation)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(define f (%make-eval-env))");
    // Out: a context's definitions don't reach the caller...
    run(&in, "(%eval '(define inner 1) e)");
    ASSERT_TRUE(&in, "(is-nil (get-var 'inner))");
    // ...or other contexts
    ASSERT_TRUE(&in, "(is-nil (%eval '(get-var 'inner) f))");
    ASSERT_PANICS(&in, "(%eval 'inner f)", "undefined variable: `inner`");
    // In: the caller's definitions aren't visible in a context
    run(&in, "(define outer 2)");
    ASSERT_TRUE(&in, "(is-nil (%eval '(get-var 'outer) e))");
    ASSERT_PANICS(&in, "(%eval 'outer e)", "undefined variable: `outer`");
    // The same name in two contexts and the caller: three bindings
    run(&in, "(define same 'caller)");
    run(&in, "(%eval '(define same 'e) e)");
    run(&in, "(%eval '(define same 'f) f)");
    ASSERT_TRUE(&in, "(= `(,same ,(%eval 'same e) ,(%eval 'same f)) '(caller e f))");
    // A value can still be passed in as part of the form
    ASSERT_TRUE(&in, "(= (%eval `(+ ,outer 1) e) 3)");
    interp_free(&in);
}
END_TEST

START_TEST(test_eval_shadows_prelude)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(define f (%make-eval-env))");
    run(&in, "(%eval '(define car cdr) e)");
    ASSERT_TRUE(&in, "(= (%eval '(car '(1 2)) e) '(2))");
    // Neither the caller nor another context is affected
    ASSERT_TRUE(&in, "(= (car '(1 2)) 1)");
    ASSERT_TRUE(&in, "(= (%eval '(car '(1 2)) f) 1)");
    // A macro the prelude defines can be shadowed too
    run(&in, "(%eval '(define-macro let (lambda (*xs) ''shadowed)) e)");
    ASSERT_TRUE(&in, "(= (%eval '(let ((a 1)) a) e) 'shadowed)");
    ASSERT_TRUE(&in, "(= (let ((a 1)) a) 1)");
    // And the caller's redefinitions don't reach a context
    run(&in, "(define cdr car)");
    ASSERT_TRUE(&in, "(= (%eval '(cdr '(1 2)) f) '(2))");
    interp_free(&in);
}
END_TEST

// Code run through %eval gets the same gensym/unique behaviour as ordinary
// evaluation: one counter per interpreter, so names never collide.
START_TEST(test_eval_gensym_hygiene)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    // A hygienic macro defined in the context doesn't capture the user's `t`
    run(&in, "(%eval '(define-macro my-or (lambda (a b) "
             "  (define t (gensym)) "
             "  `(let ((,t ,a)) (if ,t ,t ,b)))) e)");
    ASSERT_TRUE(&in, "(= (%eval '(let ((t 5)) (my-or false t)) e) 5)");
    ASSERT_TRUE(&in, "(= (%eval '(let ((t 5)) (my-or 1 t)) e) 1)");
    // gensyms made inside and outside a context are all distinct
    run(&in, "(define g1 (gensym))");
    run(&in, "(define g2 (%eval '(gensym) e))");
    run(&in, "(define g3 (%eval '(gensym) (%make-eval-env)))");
    ASSERT_TRUE(&in, "(not (or (= g1 g2) (= g2 g3) (= g1 g3)))");
    ASSERT_TRUE(&in, "(not (= (%eval '(unique 'x) e) (unique 'x)))");
    // An uninterned symbol in a form is a name by identity in the context too
    run(&in, "(%eval `(define ,g1 7) e)");
    ASSERT_TRUE(&in, "(= (%eval g1 e) 7)");
    ASSERT_TRUE(&in, "(is-nil (%eval `(get-var ',(symbol (string g1))) e))");
    // Expansion inside the context also works through expand-macro-once
    ASSERT_TRUE(&in, "(= (car (%eval '(expand-macro-once '(my-or 1 2)) e)) 'let)");
    interp_free(&in);
}
END_TEST

START_TEST(test_eval_errors_and_panics)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    ASSERT_PANICS(&in, "(%eval 1 2)", "%eval expects an evaluation context, but got 2");
    ASSERT_PANICS(&in, "(%eval 1 (lambda () 1))", "%eval expects an evaluation context, but got #<function>");
    ASSERT_PANICS(&in, "(%eval 1)", "%eval expects exactly 2 arguments, but got 1");
    ASSERT_PANICS(&in, "(%eval 1 e e)", "%eval expects exactly 2 arguments, but got 3");
    ASSERT_PANICS(&in, "(%make-eval-env 1)", "%make-eval-env expects exactly 0 arguments, but got 1");
    // A panic inside the context unwinds to the caller's handler, as usual
    ASSERT_PANICS(&in, "(%eval '(panic \"inner\") e)", "inner");
    ASSERT_PANICS(&in, "(%eval '(car 1) e)", "car expects a list, but got 1");
    // Definitions made before the panic stay; the context is still usable
    ASSERT_PANICS(&in, "(%eval '(begin (define before 1) (panic \"stop\") (define after 2)) e)", "stop");
    ASSERT_TRUE(&in, "(= (%eval 'before e) 1)");
    ASSERT_TRUE(&in, "(is-nil (%eval '(get-var 'after) e))");
    // A context value is evaluated as itself
    ASSERT_TRUE(&in, "(= (%eval e e) e)");
    interp_free(&in);
}
END_TEST

// Evaluate `src` with the stack guard allowed only STACK_BUDGET bytes below
// this frame (as test_eval.c's TailCalls TCase does); true if it panicked
// with the stack overflow message.
#define STACK_BUDGET (8 * 1024)
static bool overflows_budget(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    uintptr_t saved = exec_context_current()->stack_guard_limit;
    char probe;
    exec_context_current()->stack_guard_limit = (uintptr_t)&probe - STACK_BUDGET;
    volatile bool panicked = false;
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        eval_s_expr(&in->gc, in->global, parsed);
        panic_pop(&handler);
    } else {
        panicked = true;
    }
    exec_context_current()->stack_guard_limit = saved;
    if (panicked) ck_assert_str_eq(panic_message(), STACK_OVERFLOW_MESSAGE);
    return panicked;
}

// %eval evaluates its form in tail position: a loop that recurses through it
// runs in constant C stack. Twice the iterations that would use up the
// budget at one minimal frame each.
START_TEST(test_eval_tail_position)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval `(define self ,e) e)");
    run(&in, "(%eval '(fn countdown (n) (if (= n 0) 0 (%eval `(countdown ,(- n 1)) self))) e)");
    run(&in, "(%eval '(fn countup (n) (if (= n 0) 0 (+ 1 (%eval `(countup ,(- n 1)) self)))) e)");
    char src[128];
    snprintf(src, sizeof src, "(%%eval '(countdown %d) e)", 2 * STACK_BUDGET / TEST_MIN_FRAME_BYTES);
    ck_assert(!overflows_budget(&in, src));
    // Control: the same depth, not in tail position, does use up the budget
    snprintf(src, sizeof src, "(%%eval '(countup %d) e)", 2 * STACK_BUDGET / TEST_MIN_FRAME_BYTES);
    ck_assert(overflows_budget(&in, src));
    interp_free(&in);
}
END_TEST

// A context keeps its whole environment alive through collections, also
// when only the context value is reachable.
START_TEST(test_eval_env_survives_gc)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval '(define data (map (lambda (x) (* x 2)) '(1 2 3))) e)");
    run(&in, "(%eval '(fn get-data () data) e)");
    gc_collect(&in.gc, in.global);
    ASSERT_TRUE(&in, "(= (%eval '(get-data) e) '(2 4 6))");
    // Contexts that become unreachable are collected without trouble
    run(&in, "(define drop (lambda () (%eval '(define big '(1 2 3)) (%make-eval-env))))");
    run(&in, "(drop)");
    run(&in, "(drop)");
    gc_collect(&in.gc, in.global);
    ASSERT_TRUE(&in, "(= (%eval 'data e) '(2 4 6))");
    // Allocation-heavy evaluation with collections happening throughout
    ASSERT_TRUE(&in, "(= (%eval '(foldl + 0 (map (lambda (x) (+ x 1)) "
                     "  (foldl (lambda (acc i) (cons i acc)) nil '(1 2 3 4 5 6 7 8 9 10)))) e) 65)");
    interp_free(&in);
}
END_TEST

// import inside a context: the module registry and the loaded marker are the
// context's own, since a context has its own root closure.
#define EVAL_ENV_MOD_DIR "lyra_evalenv_mod"
START_TEST(test_eval_import_in_context)
{
#ifdef _WIN32
    _mkdir(EVAL_ENV_MOD_DIR);
#else
    mkdir(EVAL_ENV_MOD_DIR, 0755);
#endif
    FILE *file = fopen(EVAL_ENV_MOD_DIR "/m.lyra", "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(module lyra_evalenv_mod (export em-val) (define em-val 42))\n", file);
    fclose(file);

    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(define f (%make-eval-env))");
    run(&in, "(%eval '(import lyra_evalenv_mod (em-val)) e)");
    ASSERT_TRUE(&in, "(= (%eval 'em-val e) 42)");
    // import leaks no helpers into the importing scope (#144)
    ASSERT_TRUE(&in, "(is-nil (%eval '(get-var 'find-export) e))");
    ASSERT_TRUE(&in, "(is-nil (%eval '(get-var 'find-mod) e))");
    ASSERT_TRUE(&in, "(= (%eval '(get-var '*module-loaded-lyra_evalenv_mod*) e) true)");
    ASSERT_TRUE(&in, "(not (is-nil (%eval '*module-exports* e)))");
    // Nothing reached the caller or the other context
    ASSERT_TRUE(&in, "(is-nil (get-var 'em-val))");
    ASSERT_TRUE(&in, "(is-nil (get-var '*module-loaded-lyra_evalenv_mod*))");
    ASSERT_TRUE(&in, "(is-nil *module-exports*)");
    ASSERT_TRUE(&in, "(is-nil (%eval '*module-exports* f))");
    // The other context loads the module for itself
    run(&in, "(%eval '(import lyra_evalenv_mod (em-val)) f)");
    ASSERT_TRUE(&in, "(= (%eval 'em-val f) 42)");
    interp_free(&in);

    remove(EVAL_ENV_MOD_DIR "/m.lyra");
#ifdef _WIN32
    _rmdir(EVAL_ENV_MOD_DIR);
#else
    rmdir(EVAL_ENV_MOD_DIR);
#endif
}
END_TEST

// import's helpers are hoisted out of its expansion (#144, #145 review): a
// user's own `find-export` survives an import, and a local binding named
// `car` doesn't break the lookup.
#define IMPORT_HYGIENE_DIR "lyra_import_hygiene_mod"
START_TEST(test_import_is_hygienic)
{
#ifdef _WIN32
    _mkdir(IMPORT_HYGIENE_DIR);
#else
    mkdir(IMPORT_HYGIENE_DIR, 0755);
#endif
    FILE *file = fopen(IMPORT_HYGIENE_DIR "/m.lyra", "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(module lyra_import_hygiene_mod (export hy-val) (define hy-val 42))\n", file);
    fclose(file);

    Interp in; interp_init(&in);
    run(&in, "(define find-export 7)");
    run(&in, "(import lyra_import_hygiene_mod (hy-val))");
    ASSERT_TRUE(&in, "(= hy-val 42)");
    ASSERT_TRUE(&in, "(= find-export 7)");
    interp_free(&in);

    Interp in2; interp_init(&in2);
    run(&in2, "(define f (lambda (car) (begin (import lyra_import_hygiene_mod (hy-val)) hy-val)))");
    ASSERT_TRUE(&in2, "(= (f 0) 42)");
    interp_free(&in2);

    remove(IMPORT_HYGIENE_DIR "/m.lyra");
#ifdef _WIN32
    _rmdir(IMPORT_HYGIENE_DIR);
#else
    rmdir(IMPORT_HYGIENE_DIR);
#endif
}
END_TEST

// eval-string is internal now (#46): `%eval-string`, and the old name is gone.
START_TEST(test_eval_string_renamed)
{
    Interp in; interp_init(&in);
    ASSERT_TRUE(&in, "(is-nil (get-var 'eval-string))");
    ASSERT_TRUE(&in, "(= (%eval-string \"(+ 1 2) (* 2 3)\") 6)");
    ASSERT_PANICS(&in, "(eval-string \"1\")", "undefined variable used as function/macro: `eval-string`");
    ASSERT_PANICS(&in, "(%eval-string 1)", "%eval-string requires a string argument");
    // Inside a context it evaluates in the context, like any other code there
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval '(%eval-string \"(define from-string 1)\") e)");
    ASSERT_TRUE(&in, "(= (%eval 'from-string e) 1)");
    ASSERT_TRUE(&in, "(is-nil (get-var 'from-string))");
    interp_free(&in);
}
END_TEST

static Suite *eval_env_suite(void) {
    Suite *s = suite_create("EvalEnv");
    TCase *tc = tcase_create("EvalEnv");
    tcase_add_test(tc, test_eval_basics);
    tcase_add_test(tc, test_eval_sees_prelude);
    tcase_add_test(tc, test_eval_definitions_persist);
    tcase_add_test(tc, test_eval_isolation);
    tcase_add_test(tc, test_eval_shadows_prelude);
    tcase_add_test(tc, test_eval_gensym_hygiene);
    tcase_add_test(tc, test_eval_errors_and_panics);
    tcase_add_test(tc, test_eval_tail_position);
    tcase_add_test(tc, test_eval_env_survives_gc);
    tcase_add_test(tc, test_eval_import_in_context);
    tcase_add_test(tc, test_import_is_hygienic);
    tcase_add_test(tc, test_eval_string_renamed);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(eval_env_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
