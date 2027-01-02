// Tests for evaluation contexts, `%make-eval-env` and `%eval`
// (src/builtins/intrinsics_eval.c, #46), and for the `%eval-string` rename:
// isolation, persistence, shadowing prelude names without breaking the
// prelude, tail position, GC, `import` in a context, and building or using one
// near the end of the stack (#316).
#include <check.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "types/repr.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "panic/exec_context.h"
#include "types/value.h"
#include "stack_sweep.h"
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

static Value *run(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    Value *result = eval_top_level(&in->gc, in->global, parsed);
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
        eval_top_level(&in->gc, in->global, parsed);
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
    ASSERT_TRUE(&in, "(= (repr e) \"<eval-env>\")");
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
    ASSERT_TRUE(&in, "(= (%eval '(foldl (map '(1 2 3) (lambda (x) (* x x))) + 0) e) 14)");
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
    ASSERT_PANICS(&in, "inner", "undefined variable: `inner`");
    // ...or other contexts
    ASSERT_PANICS(&in, "(%eval 'inner f)", "undefined variable: `inner`");
    // In: the caller's definitions aren't visible in a context
    run(&in, "(define outer 2)");
    ASSERT_PANICS(&in, "(%eval 'outer e)", "undefined variable: `outer`");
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
    run(&in, "(%eval '(define-macro fn (lambda (*xs) ''shadowed)) e)");
    ASSERT_TRUE(&in, "(= (%eval '(fn a () 1) e) 'shadowed)");
    ASSERT_TRUE(&in, "(= ((lambda () (fn a () 1) (a))) 1)");
    // And the caller's redefinitions don't reach a context
    run(&in, "(define cdr car)");
    ASSERT_TRUE(&in, "(= (%eval '(cdr '(1 2)) f) '(2))");
    interp_free(&in);
}
END_TEST

// A context's definitions shadow the prelude's names for the context's own
// code only: the prelude's functions keep resolving their helpers in the
// prelude's root (#286), and the context's functions see the shadowing name.
START_TEST(test_eval_shadowing_leaves_prelude_alone)
{
    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    // The list functions look `is-list` up in the prelude's root, so this one
    // would make them panic if it reached them
    run(&in, "(%eval '(define is-list (lambda (l) false)) e)");
    ASSERT_TRUE(&in, "(= (%eval '(is-list '(1 2)) e) false)");
    run(&in, "(%eval '(define reverse (lambda (l) 42)) e)");
    ASSERT_TRUE(&in, "(= (%eval '(map '(1 2 3) (lambda (x) (* x 10))) e) '(10 20 30))");
    ASSERT_TRUE(&in, "(= (%eval '(reverse '(1 2)) e) 42)");
    run(&in, "(%eval '(fn rev-twice (l) (reverse (reverse l))) e)");
    ASSERT_TRUE(&in, "(= (%eval '(rev-twice '(1 2)) e) 42)");
    // A context may still redefine its own names (and the prelude name again)
    run(&in, "(%eval '(define reverse (lambda (l) 7)) e)");
    ASSERT_TRUE(&in, "(= (%eval '(reverse '(1 2)) e) 7)");
    ASSERT_TRUE(&in, "(= (%eval '(map '(1 2) (lambda (x) x)) e) '(1 2))");
    // %eval-string at the context's top level defines into the same frame
    run(&in, "(%eval '(%eval-string \"(define foldl 5)\") e)");
    ASSERT_TRUE(&in, "(= (%eval 'foldl e) 5)");
    ASSERT_TRUE(&in, "(= (%eval '(filter '(1 2 1 3) (lambda (x) (> x 1))) e) '(2 3))");
    gc_collect(&in.gc, in.global);
    ASSERT_TRUE(&in, "(= (%eval '(map '(1 2 3) (lambda (x) (* x 10))) e) '(10 20 30))");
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
    // (the interned symbol with its print name is a different name)
    char g1_unbound[64];
    snprintf(g1_unbound, sizeof g1_unbound, "undefined variable: `%s`",
             utstring_body(run(&in, "(string g1)")->data.as_string));
    ASSERT_PANICS(&in, "(%eval (symbol (string g1)) e)", g1_unbound);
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
    ASSERT_PANICS(&in, "(%eval 1 (lambda () 1))", "%eval expects an evaluation context, but got <function>");
    ASSERT_PANICS(&in, "(%eval 1)", "%eval expects exactly 2 arguments, but got 1");
    ASSERT_PANICS(&in, "(%eval 1 e e)", "%eval expects exactly 2 arguments, but got 3");
    ASSERT_PANICS(&in, "(%make-eval-env 1)", "%make-eval-env expects exactly 0 arguments, but got 1");
    // A panic inside the context unwinds to the caller's handler, as usual
    ASSERT_PANICS(&in, "(%eval '(panic \"inner\") e)", "inner");
    ASSERT_PANICS(&in, "(%eval '(car 1) e)", "car expects a list, but got 1");
    // Definitions made before the panic stay; the context is still usable
    ASSERT_PANICS(&in, "(%eval '(begin (define before 1) (panic \"stop\") (define after 2)) e)", "stop");
    ASSERT_TRUE(&in, "(= (%eval 'before e) 1)");
    ASSERT_PANICS(&in, "(%eval 'after e)", "undefined variable: `after`");
    // A context value is evaluated as itself
    ASSERT_TRUE(&in, "(= (%eval e e) e)");
    interp_free(&in);
}
END_TEST

// Evaluate `src` with the stack guard allowed only TEST_STACK_BUDGET bytes
// below this frame (test_support.h, as test_eval.c's TailCalls TCase does);
// true if it panicked with the stack overflow message.
static bool overflows_budget(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    uintptr_t saved = exec_context_current()->stack_guard_limit;
    char probe;
    exec_context_current()->stack_guard_limit = STACK_POSITION(probe) - TEST_STACK_BUDGET;
    volatile bool panicked = false;
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        eval_top_level(&in->gc, in->global, parsed);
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
    snprintf(src, sizeof src, "(%%eval '(countdown %d) e)", 2 * TEST_STACK_BUDGET / TEST_MIN_FRAME_BYTES);
    ck_assert(!overflows_budget(&in, src));
    // Control: the same depth, not in tail position, does use up the budget
    snprintf(src, sizeof src, "(%%eval '(countup %d) e)", 2 * TEST_STACK_BUDGET / TEST_MIN_FRAME_BYTES);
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
    run(&in, "(%eval '(define data (map '(1 2 3) (lambda (x) (* x 2)))) e)");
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
    ASSERT_TRUE(&in, "(= (%eval '(foldl (map (foldl '(1 2 3 4 5 6 7 8 9 10) (lambda (acc i) (cons i acc)) nil) "
                     "  (lambda (x) (+ x 1))) + 0) e) 65)");
    interp_free(&in);
}
END_TEST

// import inside a context: the registry of loaded modules is the context's
// own (on its frame), so each context loads its own instance of a module.
#define EVAL_ENV_MOD "lyra_evalenv_mod.lyra"
START_TEST(test_eval_import_in_context)
{
    FILE *file = fopen(EVAL_ENV_MOD, "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(export em-val token) (define em-val 42) (define token (unique \"t\"))\n", file);
    fclose(file);

    Interp in; interp_init(&in);
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(define f (%make-eval-env))");
    run(&in, "(%eval '(import \"" EVAL_ENV_MOD "\" (em-val token)) e)");
    ASSERT_TRUE(&in, "(= (%eval 'em-val e) 42)");
    // Nothing reached the caller or the other context
    ASSERT_PANICS(&in, "em-val", "undefined variable: `em-val`");
    // The other context loads the module for itself: a separate instance
    run(&in, "(%eval '(import \"" EVAL_ENV_MOD "\" (em-val token)) f)");
    ASSERT_TRUE(&in, "(= (%eval 'em-val f) 42)");
    ASSERT_TRUE(&in, "(not (= (%eval 'token e) (%eval 'token f)))");
    // Importing again in the same context reuses its instance
    run(&in, "(%eval '(define first-token token) e)");
    run(&in, "(%eval '(import \"" EVAL_ENV_MOD "\" (token)) e)");
    ASSERT_TRUE(&in, "(= (%eval 'token e) (%eval 'first-token e))");
    interp_free(&in);

    remove(EVAL_ENV_MOD);
}
END_TEST

// import binds the names asked for and nothing else (#144): no loader
// helpers and none of the module's private names. A user's own names of the
// old helpers survive.
#define IMPORT_HYGIENE_MOD "lyra_import_hygiene_mod.lyra"
START_TEST(test_import_is_hygienic)
{
    FILE *file = fopen(IMPORT_HYGIENE_MOD, "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(export hy-val) (define hy-helper 1) (define hy-val (+ hy-helper 41))\n", file);
    fclose(file);

    Interp in; interp_init(&in);
    run(&in, "(define find-export 7)");
    run(&in, "(import \"" IMPORT_HYGIENE_MOD "\" (hy-val))");
    ASSERT_TRUE(&in, "(= hy-val 42)");
    ASSERT_TRUE(&in, "(= find-export 7)");
    ASSERT_PANICS(&in, "hy-helper", "undefined variable: `hy-helper`");
    interp_free(&in);

    remove(IMPORT_HYGIENE_MOD);
}
END_TEST

// eval-string is internal now (#46): `%eval-string`, and the old name is gone.
START_TEST(test_eval_string_renamed)
{
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "eval-string", "undefined variable: `eval-string`");
    ASSERT_TRUE(&in, "(= (%eval-string \"(+ 1 2) (* 2 3)\") 6)");
    ASSERT_PANICS(&in, "(eval-string \"1\")", "undefined variable: `eval-string`");
    ASSERT_PANICS(&in, "(%eval-string 1)", "%eval-string expects a string, but got 1");
    // Inside a context it evaluates in the context, like any other code there
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval '(%eval-string \"(define from-string 1)\") e)");
    ASSERT_TRUE(&in, "(= (%eval 'from-string e) 1)");
    ASSERT_PANICS(&in, "from-string", "undefined variable: `from-string`");
    interp_free(&in);
}
END_TEST

// ---- Near the end of the stack (#316) ----
// Making a program runs the prelude, which parses Lyra source, and
// `%eval-string` parses its argument, so with the stack nearly used up the
// parser's own guard can trip inside either. That must be the ordinary
// stack-overflow panic: not a crash (the prelude used to evaluate the NULL
// form a failed parse returns) and not a parse error for good code. The
// sweeps (stack_sweep.h) try budgets from none up to the first that suffices.
// `import` is swept the same way in test_module_fuzz.c.

typedef struct ProgramAttempt {
    GC gc;
    Closure *program;
} ProgramAttempt;

static void program_body(void *arg) {
    ProgramAttempt *a = arg;
    a->program = module_new_program(&a->gc);
}

// Each attempt makes a whole interpreter, in a GC of its own.
static bool program_attempt(void *arg, int budget) {
    ProgramAttempt *a = arg;
    gc_init(&a->gc);
    a->program = NULL;
    bool overflowed = overflows_stack_budget(&a->gc, budget, program_body, a);
    if (!overflowed) {
        GC_ROOT(&a->gc, a->program);
        UT_string *key;
        utstring_new(key);
        utstring_printf(key, "let");  // the prelude's last definition
        bool complete = get_var(a->program, key) != NULL;
        utstring_free(key);
        ck_assert_msg(complete, "budget %d: the prelude neither panicked nor finished", budget);
    }
    gc_free_all(&a->gc);
    return overflowed;
}

// The prelude's first guard check is in the parser, reading its first form,
// so the sweep's first budgets always trip there.
START_TEST(test_new_program_near_stack_limit)
{
    ProgramAttempt a;
    sweep_stack_budgets(program_attempt, &a);
}
END_TEST

typedef struct EvalAttempt {
    Interp in;
    Value *form;
    Value *result;
} EvalAttempt;

static void eval_body(void *arg) {
    EvalAttempt *a = arg;
    a->result = eval_s_expr(&a->in.gc, a->in.global, a->form);
}

static bool eval_attempt(void *arg, int budget) {
    EvalAttempt *a = arg;
    return overflows_stack_budget(&a->in.gc, budget, eval_body, a);
}

static void eval_attempt_init(EvalAttempt *a, const char *src) {
    interp_init(&a->in);
    a->form = parse(&a->in.gc, src);
    ck_assert_msg(a->form != NULL, "parse failed: %s", src);
    GC_ROOT(&a->in.gc, a->form);
}

// A context shares the interpreter's prelude (#346), so making one parses
// nothing and needs almost no stack: far less than making a program.
START_TEST(test_make_eval_env_near_stack_limit)
{
    EvalAttempt a;
    eval_attempt_init(&a, "(%make-eval-env)");
    int context = sweep_stack_budgets(eval_attempt, &a);
    ck_assert_int_eq(a.result->type, TYPE_EVAL_ENV);
    interp_free(&a.in);
    ProgramAttempt p;
    ck_assert_msg(program_attempt(&p, context), "making a context takes as much stack as running the prelude");
}
END_TEST

START_TEST(test_eval_string_near_stack_limit)
{
    // A few nested quotes: a parse that goes deeper than the evaluation
    // before it, and an evaluation that is shallow (it returns the data).
    // Kept shallow so that the sweep, which trips the parser's loud
    // diagnostic on every budget inside the parse, prints dozens of lines to
    // stderr rather than hundreds.
    char src[128];
    int n = snprintf(src, sizeof src, "(%%eval-string \"");
    for (int i = 0; i < 8; i++) src[n++] = '\'';
    snprintf(src + n, sizeof src - (size_t)n, "x\")");
    EvalAttempt a;
    eval_attempt_init(&a, src);
    sweep_stack_budgets(eval_attempt, &a);
    ck_assert_int_eq(a.result->type, TYPE_CONS);
    interp_free(&a.in);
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
    tcase_add_test(tc, test_eval_shadowing_leaves_prelude_alone);
    tcase_add_test(tc, test_eval_gensym_hygiene);
    tcase_add_test(tc, test_eval_errors_and_panics);
    tcase_add_test(tc, test_eval_tail_position);
    tcase_add_test(tc, test_eval_env_survives_gc);
    tcase_add_test(tc, test_eval_import_in_context);
    tcase_add_test(tc, test_import_is_hygienic);
    tcase_add_test(tc, test_eval_string_renamed);
    suite_add_tcase(s, tc);

    // test_new_program runs a prelude per budget, slow under LYRA_GC_STRESS
    TCase *sweeps = tcase_create("EvalEnvStackSweeps");
    tcase_set_timeout(sweeps, 60);
    tcase_add_test(sweeps, test_new_program_near_stack_limit);
    tcase_add_test(sweeps, test_make_eval_env_near_stack_limit);
    tcase_add_test(sweeps, test_eval_string_near_stack_limit);
    suite_add_tcase(s, sweeps);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(eval_env_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
