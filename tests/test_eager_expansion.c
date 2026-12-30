// Eager macro expansion (#167, src/eval/body.c): every macro call in a
// top-level form is expanded before the form runs, as a compiler does. A
// top-level `begin` is split (Q1), `define-macro` anywhere but a top level
// is an error at expansion time (Q2), a call that reaches a macro defined
// after its code was expanded panics (Q3), and each top-level form is
// expanded and then run before the next is expanded (Q4).
//
// The walker's coverage is tested with `bad`, a macro whose transformer
// panics: wherever the walker expands, defining a function that is never
// called panics; wherever it must not (data, shadowed names), it doesn't.
//
// The expander returns new code and never writes into the code it is given,
// so code reached in two contexts is expanded for each (#355): see "Shared
// code" below, with a seeded generated test. LYRA_EXPANSION_FUZZ_ITERS=<n>
// runs more programs and LYRA_EXPANSION_FUZZ_SEED=<s> starts at another seed.
//
// Also covered: that the walker knows every special form, `let`'s syntax and
// evaluation and the names nothing can bind (#399), the depth limit (#370),
// `%eval` and module files.
//
// Module files are written under a directory of this test's own and removed
// afterwards (Check forks per test on Linux, not on Windows).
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
#include "builtins/module.h"
#include "doc/doc.h"
#include "gc/gc.h"
#include "types/repr.h"
#include "types/list.h"
#include "types/symbol.h"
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
    // `bad` panics whenever it is expanded
    ParseSource ps;
    const char *src = "(define-macro bad (lambda (*_) (panic \"bad was expanded\")))";
    parse_source_init(&ps, src, strlen(src));
    eval_top_level(&in->gc, in->global, parse_next(&in->gc, &ps, NULL, false));
}

static void interp_free(Interp *in) {
    gc_free_all(&in->gc);
}

// Evaluate every form of `src` at the top level, in order (as the REPL and a
// file do), and return the last value's repr; a panic is caught, and then
// `*panicked` is set and the result is the message. Assertions stay outside
// the protected region.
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

#define ASSERT_PANICS(in, src, msg)                                                \
    do {                                                                           \
        bool panicked_;                                                            \
        const char *got_ = eval_all((in), (src), &panicked_);                      \
        ck_assert_msg(panicked_, "expected a panic from %s, got %s", (src), got_); \
        ck_assert_str_eq(got_, (msg));                                             \
    } while (0)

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

#define BAD "bad was expanded"
#define DEFINE_MACRO_NOT_HERE "define-macro is " DEFINE_MACRO_PLACE
#define LATER(name) "`" name "` is a macro defined after this code was expanded: define macros before using them"

// ---- When a call is expanded -------------------------------------------------

// The #120 example: a macro redefined between a function's definition and
// its first call. The function was expanded when it was defined, as a
// compiler would expand it (6; lazy expansion gave 9).
START_TEST(test_redefinition_after_definition)
{
    assert_fresh_repr("(define-macro twice (lambda (x) `(* 2 ,x)))\n"
                      "(fn usetwice () (twice 3))\n"
                      "(define-macro twice (lambda (x) `(* 3 ,x)))\n"
                      "(usetwice)",
                      "6");
    // Code expanded after the redefinition sees the new one
    assert_fresh_repr("(define-macro twice (lambda (x) `(* 2 ,x)))\n"
                      "(define-macro twice (lambda (x) `(* 3 ,x)))\n"
                      "(fn usetwice () (twice 3))\n"
                      "(usetwice)",
                      "9");
}
END_TEST

// Code that never runs is expanded too: a function's body when it is
// defined, an untaken branch, a lambda inside an argument.
START_TEST(test_code_that_never_runs_is_expanded)
{
    assert_fresh_panics("(fn f () (bad))", BAD);
    assert_fresh_panics("(fn f (x) (if x 1 (bad)))", BAD);
    assert_fresh_panics("(if false (bad) 1)", BAD);
    assert_fresh_panics("(define g (list (lambda () (bad))))", BAD);
    // ...and before any of the top-level form runs
    Interp in;
    interp_init(&in);
    run_repr(&in, "(define hits 0)");
    ASSERT_PANICS(&in, "(list (%eval-string \"(define hits 1)\") (bad))", BAD);
    ASSERT_REPR(&in, "hits", "0");
    interp_free(&in);
}
END_TEST

// A macro error is reported at the call, when the function is defined.
START_TEST(test_expansion_errors_are_positioned)
{
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, "(fn f (x)\n  (if x 1 (bad)))", BAD);
    // (line 1 is the `panic` call in bad's transformer, defined in interp_init)
    ck_assert_str_eq(panic_location(), "  at line 1, column 32\n  while expanding `bad` at line 2, column 11");
    // A malformed call of a prelude macro inside a function
    ASSERT_PANICS(&in, "(fn g ()\n  (fn))", "wrong number of arguments: expected at least 2, but got 0");
    ck_assert_str_eq(panic_location(), "  at line 2, column 3\n  while expanding `fn` at line 2, column 3");
    interp_free(&in);
}
END_TEST

// ---- Q3: define before use ---------------------------------------------------

// A call expanded before its macro existed is a function call; when it is
// reached, the macro it finds panics, at the call.
START_TEST(test_macro_defined_after_use)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, "(fn f ()\n  (later 20))");
    run_repr(&in, "(define-macro later (lambda (x) `(+ ,x 1)))");
    ASSERT_PANICS(&in, "(f)", LATER("later"));
    ck_assert_str_eq(panic_location(), "  at line 2, column 3");
    // Code expanded after the definition works
    ASSERT_REPR(&in, "(fn g () (later 20)) (g)", "21");
    interp_free(&in);

    // At body level too, where a late macro that expands to a `define` used
    // to report "not inside an expression" (#326)
    assert_fresh_panics("(fn f () (def-later) 1)\n"
                        "(define-macro def-later (lambda () `(define x 1)))\n"
                        "(f)",
                        LATER("def-later"));
}
END_TEST

#define THROUGH_LOCAL(name, kind)                                         \
    "`" name "` is a " kind ", which can only be called by name, not through a local variable: " \
    "macros are expanded at compile time, not applied at run time"

// A macro obtained as a value and bound by a body's `define` is a local,
// like a parameter: calling it panics as a macro called through a local
// variable, also under the macro's own name, where it looks like a call by
// name (it used to say the macro was defined too late, #341).
START_TEST(test_macro_in_body_local)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, "(define-macro f (lambda (x) `(* 2 ,x)))\n"
                  "(fn k () f)\n"
                  "(fn g ()\n"
                  "  (define f (k))\n"
                  "  (f 3))");
    ASSERT_PANICS(&in, "(g)", THROUGH_LOCAL("f", "macro"));
    ck_assert_str_eq(panic_location(), "  at line 5, column 3");
    // Under another name, and a special form
    ASSERT_PANICS(&in, "(fn h () (define m (k)) (m 3)) (h)", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(fn ki () if) (fn j () (define i (ki)) (i true 1 2)) (j)",
                  THROUGH_LOCAL("if", "special form"));
    // A `define` in a `let` body and in a `match` clause body, and the
    // binders themselves: a `let` binding and a pattern variable
    ASSERT_PANICS(&in, "(let () (define f (k)) (f 3))", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(match 1 (_ (define f (k)) (f 3)))", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(let ((f (k))) (f 3))", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(match (k) (f (f 3)))", THROUGH_LOCAL("f", "macro"));
    // The macro still works by name, and a local
    // holding a function is called as usual
    ASSERT_REPR(&in, "(f 4)", "8");
    ASSERT_REPR(&in, "(fn l () (define f (lambda (x) (+ x 1))) (f 3)) (l)", "4");
    interp_free(&in);
}
END_TEST

#define DIR "eager_mods"

static void write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    ck_assert_msg(file != NULL, "could not write %s", path);
    fputs(text, file);
    fclose(file);
}

// ---- The depth limit (#370) -----------------------------------------------------

// On Windows CMakeLists.txt gives this executable `lyra`'s 8 MiB stack, for the
// expansions here that nest. cli_process_test has more of them, run by `lyra`.

#define TOO_DEEP(name)                                                                           \
    "`" name "` is still expanding after 1024 levels: a macro that calls itself must stop by testing its " \
    "arguments, because it expands before the code runs"

// `(down n)` expands n + 1 times, one after the other, and gives `done`.
#define DOWN "(define-macro down (lambda (n) (if (= n 0) ''done `(down ,(- n 1)))))\n"

// An expansion that never ends panics at the call the user wrote, whether each
// step returns quoted code or builds it, at a top level, in a function never
// called, and in `expand-macro`.
START_TEST(test_endless_expansion_panics)
{
    static const struct {
        const char *src, *name, *location;
    } cases[] = {
        {"(define-macro m (lambda () `(m)))\n (m)", "m", "  at line 2, column 2"},
        {"(define-macro m (lambda () `(m)))\n(fn f ()\n  (m)\n  1)", "m", "  at line 3, column 3"},
        {"(define-macro m (lambda () `(m)))\n(fn f () (list 1\n  (m)))", "m", "  at line 3, column 3"},
        {"(define-macro a (lambda () `(b)))\n(define-macro b (lambda () `(a)))\n(b)", "b", "  at line 3, column 1"},
        // A call the user wrote in another macro's argument is the innermost
        {"(define-macro m (lambda () `(m)))\n(define-macro id (lambda (x) `(begin ,x)))\n(fn f () (id\n (m)))", "m",
         "  at line 4, column 2"},
        // Quoted
        {"(define-macro a (lambda () '(b)))\n(define-macro b (lambda () '(a)))\n(lambda () (a))", "a",
         "  at line 3, column 12"},
        // A list with no position, shared or not
        {"(define p (list 'q))\n(define-macro q (lambda () p))\n(fn f () (list 1 (q)))", "q", "  at line 3, column 18"},
        {"(define-macro m (lambda () `(m)))\n(expand-macro\n '(m))", "m", "  at line 3, column 3"},
        {"(define-macro a (lambda () '(b)))\n(define-macro b (lambda () '(a)))\n(expand-macro '(a))", "a",
         "  at line 3, column 16"},
    };
#ifdef LYRA_GC_STRESS
    const size_t step = 3;  // each case takes a while
#else
    const size_t step = 1;
#endif
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i += step) {
        Interp in;
        interp_init(&in);
        char expected[256];
        snprintf(expected, sizeof expected, TOO_DEEP("%s"), cases[i].name);
        ASSERT_PANICS(&in, cases[i].src, expected);
        ck_assert_msg(strcmp(panic_location(), cases[i].location) == 0, "%s: panicked%s", cases[i].src,
                      panic_location());
        // The session still works, and counts from zero again
        ASSERT_REPR(&in, "(fn ok () 1) (ok)", "1");
        ASSERT_REPR(&in, DOWN "(down 40)", "done");
        interp_free(&in);
    }
}
END_TEST

// The macro named is the one at the call reported, not whichever is expanded
// when the limit is reached: `m`, which comes back by way of the innocent
// `my-when`, alternates with it. So each kind of case is tried with an even
// and an odd number of expansions around it (`fn` is one). cli_process_test
// has the same for a macro that comes back by way of `fn`.
START_TEST(test_endless_expansion_names_its_macro)
{
    static const struct {
        const char *call, *location;
    } cases[] = {
        {"\n(m)", "  at line 2, column 1"},
        {"\n(my-when true (m))", "  at line 2, column 15"},
        {"\n(lambda () (m))", "  at line 2, column 12"},
        {"\n(fn f () (m))", "  at line 2, column 10"},
        // Not another form of the same body
        {"\n(fn f () (my-when true 1) (m) (my-when true 2))", "  at line 2, column 27"},
        // No position but that of the `expand-macro` call
        {"(define form (list 'm))\n(expand-macro form)", "  at line 2, column 1"},
        {"(define form (list 'my-when true (list 'm)))\n(expand-macro (expand-macro-once form))",
         "  at line 2, column 1"},
    };
    static const char *const macros[] = {"(define-macro m (lambda () `(my-when true (m))))",
                                         "(define-macro m (lambda () (list 'my-when true (list 'm))))"};
#ifdef LYRA_GC_STRESS
    const size_t step = 3;
#else
    const size_t step = 1;
#endif
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i += step) {
        for (size_t k = 0; k < sizeof macros / sizeof macros[0]; k++) {
            if (k == 0 && i >= 5) continue;  // its template has positions
            Interp in;
            interp_init(&in);
            run_repr(&in, "(define-macro my-when (lambda (c x) x))");
            run_repr(&in, macros[k]);
            ASSERT_PANICS(&in, cases[i].call, TOO_DEEP("m"));
            ck_assert_msg(strcmp(panic_location(), cases[i].location) == 0, "%s: panicked%s", cases[i].call,
                          panic_location());
            interp_free(&in);
        }
    }
}
END_TEST

// The macro blamed is the runaway one, however it carries the user's code
// along: every case is a macro `m` (at first with `n`) that never ends, called
// on line 4, with calls of the innocent `my-when` in its arguments, its
// template or both.
START_TEST(test_endless_expansion_blames_the_runaway_macro)
{
    static const struct {
        const char *defs, *call;  // on lines 2 and 3 (one or two lines), and 4
        int column;
        const char *name;
    } cases[] = {
#define WHILE "\n(define-macro m (lambda (c *body) `(if ,c (begin ,@body (m ,c ,@body)) nil)))"
        // Its body: one call, two nested, several, and one with arguments of its own
        {WHILE, "(fn f (x) (m (< x 3) (my-when true x)))", 11, "m"},
        {WHILE, "(fn f (x) (m (< x 3) (my-when true (my-when true x))))", 11, "m"},
        {WHILE, "(lambda (x) (m (< x 3) x (my-when true x) (my-when x 1)))", 13, "m"},
        {WHILE, "(fn f (x) (m (< x 3) (list (my-when true (list (my-when true x))))))", 11, "m"},
        // Its condition, and both
        {WHILE, "(fn f (x) (m (my-when true (< x 3)) x))", 11, "m"},
        {WHILE, "(fn f (x) (m (my-when true (< x 3)) (my-when true (my-when true x))))", 11, "m"},
        // Inside an innocent call, or the argument of another runaway one
        {WHILE, "(fn f (x) (my-when true (m x (my-when true x))))", 25, "m"},
        {WHILE, "(m 1 (m 2 (my-when true 3)))", 6, "m"},
        // The argument first or last, wrapped again by each step, or twice
        {"\n(define-macro m (lambda (x) `(begin ,x (m ,x))))", "(m (my-when true (my-when true 1)))", 1, "m"},
        {"\n(define-macro m (lambda (x) `(begin (m ,x) ,x)))", "(m (my-when true 1))", 1, "m"},
        {"\n(define-macro m (lambda (x) `(begin ,x (m (my-when true ,x)))))", "(m (my-when true 1))", 1, "m"},
        {"\n(define-macro m (lambda (x) `(my-when true (begin ,x (m ,x)))))", "(m (my-when true 1))", 1, "m"},
        // Two macros calling each other, each repeating the argument
        {"(define-macro m (lambda (x) `(begin ,x (n ,x))))\n(define-macro n (lambda (x) `(begin ,x (m ,x))))",
         "(m (my-when true 1))", 1, "m"},
        {"(define-macro m (lambda (x) `(begin ,x (n ,x))))\n(define-macro n (lambda (x) `(begin ,x (m ,x))))",
         "(lambda () (n (my-when true 1)))", 12, "n"},
        // Quoted code, alone and around the argument
        {"\n(define-macro m (lambda () '(my-when true (m))))", "(m)", 1, "m"},
        {"\n(define-macro m (lambda () '(my-when true (m))))", "(lambda () (m))", 12, "m"},
        {"\n(define-macro m (lambda () '(my-when true (m))))", "(my-when true (m))", 15, "m"},
        {"(define-macro m (lambda () '(my-when true (n))))\n(define-macro n (lambda () '(my-when true (m))))",
         "(n)", 1, "n"},
        {"\n(define-macro m (lambda (x) (list 'begin x '(m (my-when true 1)))))", "(m (my-when true 2))", 1,
         "m"},
        // Built without a template
        {"\n(define-macro m (lambda (x) (list 'begin x (list 'm x))))", "(m (my-when true 1))", 1, "m"},
#undef WHILE
    };
#ifdef LYRA_GC_STRESS
    const size_t step = 8;
#else
    const size_t step = 1;
#endif
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i += step) {
        char src[600], expected[256];
        snprintf(src, sizeof src, "(define-macro my-when (lambda (c x) x))\n%s\n%s", cases[i].defs, cases[i].call);
        Interp in;
        interp_init(&in);
        bool panicked;
        const char *got = eval_all(&in, src, &panicked);
        snprintf(expected, sizeof expected, TOO_DEEP("%s"), cases[i].name);
        ck_assert_msg(panicked && strcmp(got, expected) == 0, "%s: %s", src, got);
        snprintf(expected, sizeof expected, "  at line 4, column %d", cases[i].column);
        ck_assert_msg(strcmp(panic_location(), expected) == 0, "%s: panicked%s", src, panic_location());
        interp_free(&in);
    }
}
END_TEST

// 1,024 expansions are allowed and one more isn't, wherever they are.
START_TEST(test_expansion_depth_limit)
{
    Interp in;
    interp_init(&in);
    run_repr(&in, DOWN
             // `down`, in a `lambda` that itself came out of one expansion
             "(define-macro nested (lambda (n) `(lambda () (list (down ,n)))))\n"
             "(define-macro in-begin (lambda (n) `(begin 1 (down ,n))))\n"
             "(define-macro in-define (lambda (n) `(define x (down ,n))))");
    static const struct {
        const char *before, *after;
        int most;  // the largest argument that stays within the limit
        const char *named;  // the macro the user called, if it isn't `down`
    } places[] = {
        {"(down ", ")", 1023, NULL},
        {"(expand-macro '(down ", "))", 1023, NULL},
        {"(lambda () (down ", "))", 1023, NULL},
        {"(lambda () (down ", ") 1)", 1023, NULL},
        {"(lambda () (define x (down ", ")) x)", 1023, NULL},
        {"(fn f () (down ", "))", 1022, NULL},  // `fn` is a macro too
        {"(let ((x (down ", "))) x)", 1023, NULL},
        {"(match 1 (1 (down ", ")))", 1023, NULL},
        {"`(1 ,(down ", "))", 1023, NULL},
        {"(%eval-string \"(down ", ")\")", 1023, NULL},
        {"(lambda () (nested ", "))", 1022, "nested"},
        {"(lambda () 1 (begin 2 (nested ", ")) 3)", 1022, "nested"},
        {"(list (nested ", "))", 1022, "nested"},
        {"(in-begin ", ")", 1022, "in-begin"},  // a top-level `begin`, which is split
        {"(lambda () (in-begin ", "))", 1022, "in-begin"},
        {"(in-define ", ")", 1022, "in-define"},
        {"(lambda () (in-define ", "))", 1022, "in-define"},
    };
#ifdef LYRA_GC_STRESS
    const size_t step = 5;
#else
    const size_t step = 1;
#endif
    for (size_t i = 0; i < sizeof places / sizeof places[0]; i += step) {
        char src[200];
        snprintf(src, sizeof src, "%s%d%s", places[i].before, places[i].most, places[i].after);
        run_repr(&in, src);
        snprintf(src, sizeof src, "%s%d%s", places[i].before, places[i].most + 1, places[i].after);
        char expected[256];
        snprintf(expected, sizeof expected, TOO_DEEP("%s"), places[i].named != NULL ? places[i].named : "down");
        ASSERT_PANICS(&in, src, expected);
    }
    interp_free(&in);
}
END_TEST

#ifdef LYRA_GC_STRESS
#define MANY 20
#else
#define MANY 1100
#endif

// Only depth counts: calls side by side don't add up, however many there are,
// in a list, in a body (where some are deep and nested calls follow others) or
// in a top-level `begin`.
START_TEST(test_expansions_side_by_side_do_not_add_up)
{
    static char src[MANY * 40 + 200];
    static const char *const around[][2] = {
        {"(fn f () (list ", "))"}, {"(fn f () ", ")"}, {"(begin ", ")"}, {"(fn f () (begin ", "))"}};
    Interp in;
    interp_init(&in);
    run_repr(&in, DOWN "(define-macro one (lambda () 1))\n(define-macro thunk (lambda (n) `(lambda () (down ,n))))");
    for (size_t i = 0; i < sizeof around / sizeof around[0]; i++) {
        size_t len = (size_t)snprintf(src, sizeof src, "%s", around[i][0]);
        for (int k = 0; k < MANY; k++) len += (size_t)snprintf(src + len, sizeof src - len, "(one) ");
        snprintf(src + len, sizeof src - len, "%s", around[i][1]);
        run_repr(&in, src);
    }
#ifndef LYRA_GC_STRESS
    // Each form of a body counts on from its own expansions, not another's:
    // `(down 600)` first, then code with 601 of its own inside
    run_repr(&in, "(fn f () (down 600) (list (down 600)) (begin (thunk 600) (list (thunk 600))) (down 600))");
    ASSERT_PANICS(&in, "(lambda () (list 1) (begin (one) (thunk 1023)) (down 600))", TOO_DEEP("thunk"));
    ck_assert_str_eq(panic_location(), "  at line 1, column 34");
#endif
    interp_free(&in);
}
END_TEST

// A file's forms don't add up either (eval_top_level_form in
// intrinsics_module.c has a loop of its own): imported, and run directly.
START_TEST(test_expansions_across_a_file_do_not_add_up)
{
    make_dir(DIR);
    static char src[MANY * 40 + 200];
    size_t len = (size_t)snprintf(src, sizeof src, "(export f0)\n");
    for (int k = 0; k < MANY; k++) len += (size_t)snprintf(src + len, sizeof src - len, "(fn f%d () %d)\n", k, k);
    write_file(DIR "/many.lyra", src);
    Interp in;
    interp_init(&in);
    ASSERT_REPR(&in, "(import \"" DIR "/many.lyra\" (f0)) (f0)", "0");
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    ParseStatus status;
    parse_next(&in.gc, &ps, &status, false);  // the `export`
    PanicHandler handler;
    panic_push(&handler, &in.gc);
    volatile int forms = 0;
    if (setjmp(handler.env) == 0) {
        for (;;) {
            Value *form = parse_next(&in.gc, &ps, &status, false);
            if (status != PARSE_OK) break;
            module_eval_entry_form(&in.gc, in.global, form);
            forms++;
        }
        panic_pop(&handler);
    }
    ck_assert_msg(forms == MANY, "stopped after %d forms: %s", forms, panic_message());

    // What one form expands to does count, through a top-level `begin` too
    write_file(DIR "/many.lyra", DOWN "(define-macro def (lambda (n) `(begin (define x (down ,n)))))\n(export x)\n(def 1022)\n");
    ASSERT_REPR(&in, "(%eval '(begin (import \"" DIR "/many.lyra\" (x)) x) (%make-eval-env))", "done");
    write_file(DIR "/many.lyra", DOWN "(define-macro def (lambda (n) `(begin (define x (down ,n)))))\n(export x)\n(def 1023)\n");
    ASSERT_PANICS(&in, "(%eval '(import \"" DIR "/many.lyra\" (x)) (%make-eval-env))", TOO_DEEP("def"));
    ck_assert_str_eq(panic_location(), "  at " DIR "/many.lyra:4:1");
    interp_free(&in);
    remove(DIR "/many.lyra");
    remove_dir(DIR);
}
END_TEST

// Code that runs while other code is being expanded counts from zero, and the
// expansion around it goes on from its own count: a macro's body that
// evaluates code, imports a file or calls `expand-macro`.
START_TEST(test_code_run_by_a_macro_counts_from_zero)
{
#ifndef LYRA_GC_STRESS
    make_dir(DIR);
    write_file(DIR "/deep.lyra", DOWN "(export x)\n(define x (down 1000))\n");
    static const char *const inner[] = {
        "(%eval-string \"(down 1000)\")",
        "(expand-macro '(down 1000))",
        "(%eval '(begin (import \"" DIR "/deep.lyra\" (x)) x) (%make-eval-env))",
    };
    for (size_t i = 0; i < sizeof inner / sizeof inner[0]; i++) {
        for (int extra = 0; extra <= 1; extra++) {
            Interp in;
            interp_init(&in);
            char src[600];
            // 1000 levels, then the inner code, then 24 more, or 25
            snprintf(src, sizeof src,
                     DOWN "(define-macro outer (lambda (n)\n"
                     "  (if (= n 0) (begin %s `(down %d)) `(outer ,(- n 1)))))\n"
                     "((lambda () (outer 999)))",
                     inner[i], 23 + extra);
            if (extra == 0) {
                ASSERT_REPR(&in, src, "done");
            } else {
                ASSERT_PANICS(&in, src, TOO_DEEP("outer"));
            }
            interp_free(&in);
        }
    }
    remove(DIR "/deep.lyra");
    remove_dir(DIR);
#endif
}
END_TEST

// Within one body, a macro redefined before the first call reaches neither
// a body-level call nor a nested one: both were expanded with the function
// (#326 expanded only the body-level one early).
START_TEST(test_redefinition_reaches_no_call_site)
{
    assert_fresh_repr("(define-macro m (lambda () 1))\n"
                      "(fn f () (define a (m)) (list a (list (m))))\n"
                      "(define-macro m (lambda () 2))\n"
                      "(f)",
                      "(1 (1))");
}
END_TEST

// ---- Q1, Q4: one top-level form at a time; `begin` is split ------------------

START_TEST(test_top_level_begin_is_split)
{
    assert_fresh_repr("(begin (define-macro m (lambda (x) `(* 3 ,x))) (m 21))", "63");
    // Nested, and produced by a macro
    assert_fresh_repr("(begin (begin (define-macro m (lambda () 7))) (m))", "7");
    assert_fresh_repr("(define-macro defmac2 (lambda (name)\n"
                      "  `(define-macro ,name (lambda (x) (list 'list x x)))))\n"
                      "(begin (defmac2 dup2) (dup2 8))",
                      "(8 8)");
    assert_fresh_repr("(define-macro def-and-use (lambda ()\n"
                      "  `(begin (define-macro inner (lambda () 5)) (inner))))\n"
                      "(def-and-use)",
                      "5");
    // A begin that isn't at the top level is one expression: the macro is
    // defined in it, which is an error (Q2)
    assert_fresh_panics("(print (begin (define-macro m (lambda () 1)) (m)))", DEFINE_MACRO_NOT_HERE);
}
END_TEST

// Each top-level form is expanded and run before the next is expanded:
// earlier forms' effects happen even if a later one fails to expand.
START_TEST(test_one_form_at_a_time)
{
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, "(define first 1)\n(fn f () (bad))\n(define third 3)", BAD);
    ASSERT_REPR(&in, "first", "1");
    ASSERT_PANICS(&in, "third", "undefined variable: `third`");
    interp_free(&in);
}
END_TEST

// ---- Q2: define-macro only at a top level ------------------------------------

START_TEST(test_define_macro_only_at_top_level)
{
    // In a function body, also one never called, a `let` and a `match` clause
    assert_fresh_panics("(fn f () (define-macro m (lambda () 1)) (m))", DEFINE_MACRO_NOT_HERE);
    assert_fresh_panics("(define g (lambda () (begin (define-macro m (lambda () 1)))))", DEFINE_MACRO_NOT_HERE);
    assert_fresh_panics("(let ((x 1)) (define-macro m (lambda () x)) (m))", DEFINE_MACRO_NOT_HERE);
    assert_fresh_panics("(match 1 (k (define-macro m (lambda () k))))", DEFINE_MACRO_NOT_HERE);
    // In an `if` branch (#120's case), at the top level or in a function
    assert_fresh_panics("(if true (define-macro m (lambda () 1)))", DEFINE_MACRO_NOT_HERE);
    assert_fresh_panics("(fn k (c) (if c (define-macro q (lambda () 1)) (define-macro q (lambda () 2))) (q))",
                        DEFINE_MACRO_NOT_HERE);
    // Through %eval-string in a body, whose forms are expressions
    assert_fresh_panics("((lambda () (%eval-string \"(define-macro m (lambda () 1))\")))", DEFINE_MACRO_NOT_HERE);
    // Reported at the define-macro
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, "(fn f ()\n  1\n  (define-macro m (lambda () 1)))", DEFINE_MACRO_NOT_HERE);
    ck_assert_str_eq(panic_location(), "  at line 3, column 3");
    interp_free(&in);
    // At a top level, in an evaluation context too, it's fine
    assert_fresh_repr("(define e (%make-eval-env))\n"
                      "(%eval '(begin (define-macro m (lambda () 7)) (m)) e)",
                      "7");
}
END_TEST

// ---- The walker: what is code and what isn't ---------------------------------

START_TEST(test_quoted_data_is_not_expanded)
{
    assert_fresh_repr("(fn f () '(bad 1)) (f)", "(bad 1)");
    assert_fresh_repr("(fn f () (quote (bad))) (f)", "(bad)");
    // Template text is data; only its holes are code
    assert_fresh_repr("(fn f () `(bad ,(+ 1 2))) (f)", "(bad 3)");
    assert_fresh_panics("(fn f () `(x ,(bad)))", BAD);
    assert_fresh_panics("(fn f () `(x ,@(bad)))", BAD);
    // A nested template's holes belong to the inner template (#183): only
    // depth-0 holes are expanded
    assert_fresh_repr("(fn f (x) `(a `(b ,(bad ,x)))) (f 5)", "(a (quasiquote (b (unquote (bad 5)))))");
    assert_fresh_panics("(fn f (x) `(a `(b ,(c ,(bad)))))", BAD);
    assert_fresh_repr("(define xs '(p q)) (fn f () `(a `(b ,,@xs))) (f)",
                      "(a (quasiquote (b (unquote p) (unquote q))))");
    // `doc` takes a name, not an expression
    assert_fresh_repr("(fn f () 1) (fn g () (doc bad) 2) 3", "3");
    // A data list that shares structure with expanded code reads as before
    assert_fresh_repr("(define-macro twice (lambda (x) `(* 2 ,x)))\n"
                      "(define code '(twice 4))\n"
                      "(define e (%make-eval-env))\n"
                      "(%eval '(define-macro twice (lambda (x) `(* 2 ,x))) e)\n"
                      "(list (%eval code e) code)",
                      "(8 (twice 4))");
}
END_TEST

START_TEST(test_match_patterns)
{
    // A pattern variable shadows the macro in its clause
    assert_fresh_repr("(fn f (v) (match v ((bad) (bad 1)))) (f (list list))", "(1)");
    assert_fresh_repr("(fn f (v) (match v ((a *bad) (if true bad (bad))))) (f (list 1 2))", "(2)");
    // A value pattern is an expression, evaluated in match's scope
    assert_fresh_panics("(fn f (v) (match v (,(bad) 1)))", BAD);
    assert_fresh_panics("(fn f (v) (match v ((x ,(bad)) 1)))", BAD);
    // ...where the clause's variables aren't bound
    assert_fresh_panics("(fn f (v) (match v ((bad ,(bad)) 1)))", BAD);
    // Quoted literals in a pattern are data, and bind nothing
    assert_fresh_panics("(fn f (v) (match v ('bad (bad))))", BAD);
    assert_fresh_panics("(fn f (v) (match v ((x 'bad) (bad))))", BAD);
    // The scrutinee and the clause bodies are expressions
    assert_fresh_panics("(fn f () (match (bad) (_ 1)))", BAD);
    // `_` binds nothing
    assert_fresh_panics("(fn f (v) (match v (_ (bad))))", BAD);
}
END_TEST

START_TEST(test_dict_pairs)
{
    assert_fresh_panics("(fn f () (dict ((bad) 1)))", BAD);
    assert_fresh_panics("(fn f () (dict (1 (bad))))", BAD);
    assert_fresh_repr("(define-macro twice (lambda (x) `(* 2 ,x)))\n"
                      "(fn f () (dict ((twice 1) (twice 2))))\n"
                      "(get (f) 2)",
                      "4");
}
END_TEST

START_TEST(test_expression_positions)
{
    // Arguments, a head expression, and the operands of if/and/or/begin
    assert_fresh_panics("(fn f () (list 1 (bad)))", BAD);
    assert_fresh_panics("(fn f () ((lambda () (bad))))", BAD);
    assert_fresh_panics("(fn f () (and true (bad)))", BAD);
    assert_fresh_panics("(fn f () (or false (bad)))", BAD);
    assert_fresh_panics("(fn f () (list (begin 1 (bad))))", BAD);
    // A `define`'s value, at a top level and in a body
    assert_fresh_panics("(define x (lambda () (bad)))", BAD);
    assert_fresh_panics("(fn f () (define y (bad)) y)", BAD);
    // In a macro's expansion, and in a `let` and the prelude's `fn`
    assert_fresh_panics("(define-macro wrap (lambda (e) `(list ,e)))\n(fn f () (wrap (bad)))", BAD);
    assert_fresh_panics("(fn f () (let ((x (bad))) x))", BAD);
    assert_fresh_panics("(fn f () (let ((x 1)) (bad)))", BAD);
    assert_fresh_panics("(fn f () (fn g () (bad)) g)", BAD);
    // A macro's transformer is expanded when it is defined
    assert_fresh_panics("(define-macro m (lambda () (bad)))", BAD);
}
END_TEST

// A local binding shadows a macro of that name, in its whole scope (letrec*
// for a body's definitions, #121).
START_TEST(test_local_bindings_shadow)
{
    // Parameters: plain, destructured, rest; a `let` binding; nested scopes
    assert_fresh_repr("(fn f (bad) (bad 1)) (f list)", "(1)");
    assert_fresh_repr("(fn f ((a bad)) (bad a)) (f (list 1 list))", "(1)");
    assert_fresh_repr("(fn f (*bad) bad (if true 1 (bad))) (f)", "1");
    // A rest parameter `*bad` reads as (%spread bad) (#295) and binds `bad`
    assert_fresh_repr("(fn f (a *bad) (if true bad (bad))) (f 1 2 3)", "(2 3)");
    assert_fresh_repr("((lambda (*bad) (if true bad (bad))) 4 5)", "(4 5)");
    // ...but a symbol spelled @\"*bad\" is an ordinary name, not `bad`
    assert_fresh_panics("(fn f (@\"*bad\") (bad))", BAD);
    assert_fresh_repr("(let ((bad list)) (bad 2))", "(2)");
    assert_fresh_repr("(fn f (bad) (lambda () (bad 3))) ((f list))", "(3)");
    // A body's definition covers the whole body, so an earlier nested call
    // is a call of the local, used before its definition
    Interp in;
    interp_init(&in);
    run_repr(&in, "(fn f () (define r (bad)) (define bad (lambda () 1)) r)");
    ASSERT_PANICS(&in, "(f)",
                  "`bad` is used before its definition: a `define` in a body covers the whole body, "
                  "so the outer binding isn't visible here");
    ASSERT_REPR(&in, "(fn g () (define bad (lambda () 1)) (bad)) (g)", "1");
    interp_free(&in);
    // The shadowing ends with its scope
    assert_fresh_panics("(fn f (bad) 1) (fn g () (bad))", BAD);
}
END_TEST

// A spread argument `*xs` (#295) is an expression: a macro call in it is
// expanded with the function. (`*(` is a read error, so the spread form is
// written out as the reader would make it.)
START_TEST(test_spread_arguments)
{
    assert_fresh_panics("(fn f () (list 1 (%spread (bad))))", BAD);
    assert_fresh_repr("(define-macro pair (lambda (x) `(list ,x ,x)))\n"
                      "(fn f () (list 0 (%spread (pair 1))))\n"
                      "(define-macro pair (lambda (x) `(list ,x)))\n"
                      "(f)",
                      "(0 1 1)");
    // The usual spelling, through a name
    assert_fresh_repr("(fn f (xs) (list 0 *xs)) (f (list 1 2))", "(0 1 2)");
    // A rest pattern binds its name, which shadows the macro in the clause
    assert_fresh_repr("(fn f (v) (match v ((*bad) (if true bad (bad))))) (f '(1 2))", "(1 2)");
}
END_TEST

// %eval and %eval-string expand their forms too, in the context or the
// closure they evaluate in.
START_TEST(test_eval_entry_points)
{
    assert_fresh_panics("(define e (%make-eval-env))\n"
                        "(%eval '(define-macro bad2 (lambda () (panic \"bad2\"))) e)\n"
                        "(%eval '(fn f () (bad2)) e)",
                        "bad2");
    assert_fresh_panics("(%eval-string \"(fn f () (bad))\")", BAD);
    assert_fresh_panics("((lambda () (%eval-string \"(lambda () (bad))\")))", BAD);
    // A parameter shadows a macro in %eval-string's code in a body
    assert_fresh_repr("((lambda (bad) (%eval-string \"(bad 4)\")) list)", "(4)");
}
END_TEST

// ---- Files -------------------------------------------------------------------

// A module's forms are top-level forms: a macro it defines is used by the
// forms after it; one used before its definition panics when reached.
START_TEST(test_module_files)
{
    make_dir(DIR);
    write_file(DIR "/m.lyra",
               "(export g h)\n"
               "(define-macro inc (lambda (x) `(+ ,x 1)))\n"
               "(fn g (x) (inc x))\n"
               "(fn h (x) (late x))\n"
               "(define-macro late (lambda (x) `(* ,x 2)))\n");
    Interp in;
    interp_init(&in);
    ASSERT_REPR(&in, "(import \"" DIR "/m.lyra\" (g h)) (g 41)", "42");
    ASSERT_PANICS(&in, "(h 1)", LATER("late"));
    ck_assert_str_eq(panic_location(), "  at " DIR "/m.lyra:4:11");
    interp_free(&in);
    // A body-level define-macro in a module is reported when it loads
    write_file(DIR "/m.lyra", "(export g)\n(fn g () (define-macro m (lambda () 1)) (m))\n");
    interp_init(&in);
    ASSERT_PANICS(&in, "(import \"" DIR "/m.lyra\" (g))", DEFINE_MACRO_NOT_HERE);
    ck_assert_str_eq(panic_location(), "  at " DIR "/m.lyra:2:10");
    interp_free(&in);
    remove(DIR "/m.lyra");
    remove_dir(DIR);
}
END_TEST

// A program runs in a child frame of the prelude's root (#286), as `lyra`
// sets it up for a script: a macro its top level defines is seen by the
// forms after it, and its own definitions shadow prelude names for the
// walker as for the evaluator.
START_TEST(test_program_frame)
{
    Interp in;
    gc_init(&in.gc);
    in.global = module_new_program(&in.gc);
    GC_ROOT(&in.gc, in.global);
    module_track_definitions(&in.gc, in.global);  // a script's top level, as main.c marks it
    ASSERT_REPR(&in, "(define-macro twice (lambda (x) `(* 2 ,x)))\n"
                     "(fn f () (twice 4))\n"
                     "(begin (define-macro thrice (lambda (x) `(* 3 ,x))) (fn g () (thrice 2)))\n"
                     "(list (f) (g))",
                     "(8 6)");
    // ...and a macro defined after use still panics when reached
    run_repr(&in, "(define k (lambda () (later 1)))");
    run_repr(&in, "(define-macro later (lambda (x) x))");
    ASSERT_PANICS(&in, "(k)", LATER("later"));
    interp_free(&in);
    // A program's function named like a prelude macro is a function to code
    // expanded after it. (Another program: a file that defines `fn` can't
    // use the prelude's above it, #400.)
    interp_init(&in);
    module_track_definitions(&in.gc, in.global);
    ASSERT_REPR(&in, "(define fn (lambda (x) (list 'called x)))\n"
                     "(define h (lambda () (fn 5)))\n"
                     "(h)",
                     "(called 5)");
    interp_free(&in);
}
END_TEST

// ---- Shared code (#355) ----------------------------------------------------------
//
// The same conses can be reached in several contexts: a macro's quoted
// constant goes to every caller, and an argument can be put in the expansion
// twice. Each use is expanded for its own scope and with the macros defined
// then, whatever was expanded before it.

// `b` is a macro (`(macro 1)`), and `a` returns the constant `(b 1)`
#define DEFINE_B "(define-macro b (lambda (x) `(list 'macro ,x)))\n"
#define DEFINE_A "(define-macro a (lambda () '(b 1)))\n"
#define FN "(lambda (x) (list 'fn x))"

START_TEST(test_shared_code_in_two_scopes)
{
    // An argument used in two scopes, by a plain template: both orders
    assert_fresh_repr(DEFINE_B "(define-macro both (lambda (e) `(list ,e ((lambda (b) ,e) " FN "))))\n(both (b 1))",
                      "((macro 1) (fn 1))");
    assert_fresh_repr(DEFINE_B "(define-macro both (lambda (e) `(list ((lambda (b) ,e) " FN ") ,e)))\n(both (b 1))",
                      "((fn 1) (macro 1))");
    // A constant, with the name shadowed by a parameter: whichever is first
    assert_fresh_repr(DEFINE_B DEFINE_A "(define first (a))\n(fn f (b) (a))\n(list first (f " FN ") (a))",
                      "((macro 1) (fn 1) (macro 1))");
    assert_fresh_repr(DEFINE_B DEFINE_A "(fn f (b) (a))\n(list (f " FN ") (a) (f " FN "))",
                      "((fn 1) (macro 1) (fn 1))");
    // ...by a `let`, a `match` variable and a body's `define`
    assert_fresh_repr(DEFINE_B DEFINE_A "(list (a) (let ((b " FN ")) (a)) (a))", "((macro 1) (fn 1) (macro 1))");
    assert_fresh_repr(DEFINE_B DEFINE_A "(list (a) (match " FN " (b (a))) (a))", "((macro 1) (fn 1) (macro 1))");
    assert_fresh_repr(DEFINE_B DEFINE_A "(define first (a))\n(fn f () (define b " FN ") (a))\n(list first (f) (a))",
                      "((macro 1) (fn 1) (macro 1))");
    // A new outer list around a shared inner one
    assert_fresh_repr(DEFINE_B "(define inner '(b 1))\n(define-macro a (lambda () `(list 0 ,inner)))\n"
                               "(define first (a))\n(fn f (b) (a))\n(list first (f " FN ") (a) inner)",
                      "((0 (macro 1)) (0 (fn 1)) (0 (macro 1)) (b 1))");
}
END_TEST

// Redefining a macro reaches everything expanded afterwards (#167, Q4), and
// nothing expanded before.
START_TEST(test_shared_code_after_redefinition)
{
#define REDEFINE_B "(define-macro b (lambda (x) `(list 'new ,x)))\n"
    assert_fresh_repr(DEFINE_B DEFINE_A "(define first (a))\n(fn f () (a))\n" REDEFINE_B
                      "(fn g () (a))\n(list first (f) (a) (g) (f))",
                      "((macro 1) (macro 1) (new 1) (new 1) (macro 1))");
    // Rebound to a function
    assert_fresh_repr(DEFINE_B DEFINE_A "(define first (a))\n(define b " FN ")\n(list first (a))",
                      "((macro 1) (fn 1))");
    // Expanded before `b` was a macro, `f` calls a function: a later use of
    // the same constant doesn't change that
    assert_fresh_panics(DEFINE_A "(fn f () (a))\n" DEFINE_B "(a)\n(f)", LATER("b"));
    assert_fresh_repr(DEFINE_A "(define b " FN ")\n(fn f () (a))\n(define first (f))\n" DEFINE_B "(list first (a))",
                      "((fn 1) (macro 1))");
    // The same data evaluated in two contexts, and it reads as before
    assert_fresh_repr("(define form '(b 1))\n(define e (%make-eval-env))\n(define g (%make-eval-env))\n"
                      "(%eval '(define-macro b (lambda (x) `(list 'e ,x))) e)\n"
                      "(%eval '(define-macro b (lambda (x) `(list 'g ,x))) g)\n"
                      "(list (%eval form e) (%eval form g) (%eval form e) form)",
                      "((e 1) (g 1) (e 1) (b 1))");
}
END_TEST

// Module A's macro returns a constant that uses `fn`. Module B shadows
// `fn`, module C doesn't: each gets its own, whichever is loaded first.
START_TEST(test_shared_code_across_modules)
{
    make_dir(DIR);
    write_file(DIR "/a.lyra", "(export m)\n(define-macro m (lambda () '((lambda () (fn n () 1) (n)))))\n");
    write_file(DIR "/b.lyra", "(import \"a.lyra\" (m))\n(export b-result)\n"
                              "(define-macro fn (lambda (*xs) '(define n (lambda () 'b-fn))))\n(define b-result (list (m) (m)))\n");
    write_file(DIR "/c.lyra", "(import \"a.lyra\" (m))\n(export c-result)\n(define c-result (list (m) (m)))\n");
    const char *import_b = "(import \"" DIR "/b.lyra\" (b-result))\n";
    const char *import_c = "(import \"" DIR "/c.lyra\" (c-result))\n";
    for (int b_first = 0; b_first < 2; b_first++) {
        char src[512];
        snprintf(src, sizeof src, "%s%s(list b-result c-result)", b_first ? import_b : import_c,
                 b_first ? import_c : import_b);
        assert_fresh_repr(src, "((b-fn b-fn) (1 1))");
    }
    remove(DIR "/a.lyra");
    remove(DIR "/b.lyra");
    remove(DIR "/c.lyra");
    remove_dir(DIR);
}
END_TEST

// A panic in a list the expander copied is reported where the original is.
START_TEST(test_copied_code_keeps_positions)
{
    static const struct { const char *src, *location; } cases[] = {
        {"(fn f ()\n  (car (two)))\n(f)", "  at line 2, column 3"},
        {"(fn f ()\n  (list (two)\n    (car (two))))\n(f)", "  at line 3, column 5"},
        {"(fn f ()\n  (define a (two))\n  (define b\n    (car (two)))\n  b)\n(f)", "  at line 4, column 5"},
        {"(fn f ()\n  (begin (two)\n   (car (two))))\n(f)", "  at line 3, column 4"},
        {"(fn f ()\n  (match (two)\n    (x (car (two)))))\n(f)", "  at line 3, column 8"},
        {"(fn f ()\n  (let ((x (two)))\n    (car (two))))\n(f)", "  at line 3, column 5"},
        {"(fn f ()\n  `(a ,(car (two))))\n(f)", "  at line 2, column 8"},
        {"(if (two)\n  (car (two)))", "  at line 2, column 3"},
        {"(define x\n  (car (two)))", "  at line 2, column 3"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Interp in;
        interp_init(&in);
        run_repr(&in, "(define-macro two (lambda () 2))");
        ASSERT_PANICS(&in, cases[i].src, "car expects a list, but got 2");
        ck_assert_msg(strcmp(panic_location(), cases[i].location) == 0, "%s: %s", cases[i].src, panic_location());
        interp_free(&in);
    }
}
END_TEST

// Generated programs, each in two spellings that must behave alike: in the
// `shared` one, macros return quoted constants and use an argument several
// times, so the same conses are expanded in many contexts; in the `fresh`
// one, each of those uses is a list of its own, read from text. They shadow
// macros with parameters, `let`, `match` variables and local definitions,
// and redefine them, as the REPL allows. With expansions stored on the source
// (before #355), about one program in fifteen differed.
typedef struct Gen {
    uint32_t state;
    char shared[1024], fresh[2048];
} Gen;

static uint32_t gen_below(Gen *g, uint32_t n) {
    g->state ^= g->state << 13;
    g->state ^= g->state >> 17;
    g->state ^= g->state << 5;
    return (g->state >> 8) % n;
}

static void gen_add(char *buf, size_t cap, const char *text) {
    size_t len = strlen(buf), more = strlen(text);
    ck_assert_msg(len + more < cap, "generated form too long");
    memcpy(buf + len, text, more + 1);
}

static void gen_emit2(Gen *g, const char *shared, const char *fresh) {
    gen_add(g->shared, sizeof g->shared, shared);
    gen_add(g->fresh, sizeof g->fresh, fresh);
}

// `text` in both spellings, with each `%d` replaced by `n`.
static void gen_emit(Gen *g, const char *text, int n) {
    char buf[128];
    snprintf(buf, sizeof buf, text, n, n);
    gen_emit2(g, buf, buf);
}

#define GEN_MACROS 4

// An expression that may call the macros m0 to m<macros - 1>; `v` is bound
// if `has_v`.
static void gen_expr(Gen *g, int macros, int depth, bool has_v) {
    uint32_t pick = gen_below(g, 100);
    if (depth == 0 || pick < 15) {
        gen_emit(g, has_v && gen_below(g, 2) ? "v" : "%d", (int)gen_below(g, 3));
    } else if (pick < 50 && macros > 0) {
        gen_emit(g, "(m%d ", (int)gen_below(g, (uint32_t)macros));
        gen_expr(g, macros, depth - 1, has_v);
        gen_emit(g, ")", 0);
    } else if (pick < 60) {
        gen_emit(g, "(list ", 0);
        gen_expr(g, macros, depth - 1, has_v);
        gen_emit(g, " ", 0);
        gen_expr(g, macros, depth - 1, has_v);
        gen_emit(g, ")", 0);
    } else {
        int name = (int)gen_below(g, GEN_MACROS);
        const char *before, *after;
        if (pick < 72) {
            before = "((lambda (m%d) ", after = ") (lambda (x) (list 'param%d x)))";
        } else if (pick < 82) {
            before = "(let ((v %d)) ", after = ")", has_v = true;
        } else if (pick < 91) {
            before = "((lambda () (define m%d (lambda (x) (list 'local%d x))) ", after = "))";
        } else {
            before = "(match (lambda (x) (list 'matched x)) (m%d ", after = "))";
        }
        gen_emit(g, before, name);
        gen_expr(g, macros, depth - 1, has_v);
        gen_emit(g, after, name);
    }
}

// The next top-level form. A macro calls only macros numbered below it, so
// every expansion ends.
static void gen_form(Gen *g, int step) {
    g->shared[0] = g->fresh[0] = '\0';
    uint32_t pick = gen_below(g, 100);
    int name = (int)gen_below(g, GEN_MACROS);
    const char *arg_shared = ",x", *arg_fresh = ",(read (repr x))";
    if (step >= GEN_MACROS && pick < 20) {
        gen_emit(g, "(f%d)", (int)gen_below(g, 2));
    } else if (step >= GEN_MACROS && pick < 45) {
        gen_emit(g, "(define f%d (lambda () ", (int)gen_below(g, 2));
        gen_expr(g, GEN_MACROS, 3, false);
        gen_emit(g, "))", 0);
    } else if (step >= GEN_MACROS && pick < 70) {
        gen_expr(g, GEN_MACROS, 3, false);
    } else if (pick < 75) {
        gen_emit(g, "(define m%d (lambda (x) (list 'function x)))", name);
    } else if (pick < 85) {
        // A quoted constant
        gen_emit(g, "(define-macro m%d (lambda (x) ", name);
        gen_emit2(g, "'", "(read \"");
        gen_expr(g, name, 2, false);
        gen_emit2(g, "", "\")");
        gen_emit(g, "))", 0);
    } else {
        // Its argument twice, once where a macro may be shadowed
        gen_emit(g, "(define-macro m%d (lambda (x) `(list ", name);
        gen_emit(g, "'macro%d ", step);
        gen_emit2(g, arg_shared, arg_fresh);
        gen_emit(g, " ((lambda (m%d) ", (int)gen_below(g, GEN_MACROS));
        gen_emit2(g, arg_shared, arg_fresh);
        gen_emit(g, ") (lambda (x) (list 'twice x))))))", 0);
    }
}

static long env_number(const char *name, long otherwise) {
    const char *text = getenv(name);
    return text != NULL && *text != '\0' ? strtol(text, NULL, 10) : otherwise;
}

START_TEST(test_generated_shared_code)
{
#ifdef LYRA_GC_STRESS
    const long default_programs = 2;
#else
    const long default_programs = 150;
#endif
    const int forms = 24;
    long programs = env_number("LYRA_EXPANSION_FUZZ_ITERS", default_programs);
    long seed = env_number("LYRA_EXPANSION_FUZZ_SEED", 1);
    static char program[64 * 1024];
    Interp in;
    interp_init(&in);
    for (long p = 0; p < programs; p++, seed++) {
        // Each spelling runs in a context of its own, a top level that may
        // redefine names; `in.global` (rooted) is whichever is running
        size_t roots = gc_root_depth(&in.gc);
        Closure *shared_top = module_new_context(&in.gc, in.global);
        GC_ROOT(&in.gc, shared_top);
        Closure *fresh_top = module_new_context(&in.gc, in.global);
        GC_ROOT(&in.gc, fresh_top);
        Gen g = {.state = (uint32_t)seed * 2654435761u + 1};
        program[0] = '\0';
        for (int step = 0; step < forms; step++) {
            gen_form(&g, step);
            gen_add(program, sizeof program, g.shared);
            gen_add(program, sizeof program, "\n");
            char shared_result[2048];
            bool shared_panicked, fresh_panicked;
            in.global = shared_top;
            snprintf(shared_result, sizeof shared_result, "%s", eval_all(&in, g.shared, &shared_panicked));
            in.global = fresh_top;
            const char *fresh_result = eval_all(&in, g.fresh, &fresh_panicked);
            ck_assert_msg(shared_panicked == fresh_panicked && strcmp(shared_result, fresh_result) == 0,
                          "seed %ld: the last form gives %s, but %s if no code is shared:\n%s", seed, shared_result,
                          fresh_result, program);
        }
        gc_root_restore(&in.gc, roots);
    }
    interp_free(&in);
}
END_TEST

// ---- The walker knows every special form ---------------------------------------

// Every special form must be known to the walker, or the macro calls inside
// one would never be expanded (and would panic as defined too late). This
// fails when a special form is added without teaching the walker its syntax
// (body.c, known_syntax), whose names are also the ones nothing can bind.
START_TEST(test_walker_knows_every_special_form)
{
    Interp in;
    interp_init(&in);
    // The built-ins are bound in the prelude's root, above the program's frame
    Closure *root = in.global->parent;
    ck_assert_ptr_nonnull(root);
    size_t seen = 0;
    for (size_t i = 0; i < root->count; i++) {
        Value *v = root->slots[i].value;
        if (v->type == TYPE_MACRO && v->data.as_macro->type == INTRINSIC_MACRO) {
            ck_assert_msg(expand_knows_special_form(v), "the expander doesn't know `%s`",
                          utstring_body(root->slots[i].key));
            ck_assert(is_special_form_name(make_symbol(&in.gc, root->slots[i].key)));
            seen++;
        }
    }
    for (Variable *var = root->defs; var != NULL; var = var->hh.next) {
        Value *v = var->value;
        if (v->type == TYPE_MACRO && v->data.as_macro->type == INTRINSIC_MACRO) {
            ck_assert_msg(expand_knows_special_form(v), "the expander doesn't know `%s`", utstring_body(var->key));
            ck_assert_msg(is_special_form_name(make_symbol(&in.gc, var->key)), "`%s` can be bound",
                          utstring_body(var->key));
            seen++;
        }
    }
    ck_assert_uint_ge(seen, 17);
    // Every documented special form is one of them
    for (size_t i = 0; i < builtin_doc_count; i++) {
        if (builtin_docs[i].kind != DOC_SPECIAL_FORM) continue;
        UT_string *key = gc_alloc_string(&in.gc);
        utstring_printf(key, "%s", builtin_docs[i].name);
        Value *bound = get_var(in.global, key);
        ck_assert_msg(bound != NULL && expand_knows_special_form(bound), "the expander doesn't know `%s`",
                      builtin_docs[i].name);
    }
    // An ordinary function or macro isn't a special form it knows
    UT_string *key = gc_alloc_string(&in.gc);
    utstring_printf(key, "map");
    ck_assert(!expand_knows_special_form(get_var(in.global, key)));
    interp_free(&in);
}
END_TEST

// ---- `let` is a special form, and special forms can't be bound (#399) ----------

#define RESERVED(name) "`" name "` is a special form and can't be bound"

START_TEST(test_let_checks_its_syntax_when_expanded)
{
    static const struct { const char *let, *message, *location; } cases[] = {
        {"(let)", "let expects a list of bindings", "  at line 2, column 3"},
        {"(let 5 1)", "let expects a list of bindings, but got 5", "  at line 2, column 8"},
        {"(let x 1)", "let expects a list of bindings, but got x", "  at line 2, column 8"},
        {"(let *x 1)", "let expects a list of bindings, but got *x", "  at line 2, column 8"},
        {"(let (x 1) x)", "let expects each binding to be (name value), but got x", "  at line 2, column 9"},
        {"(let ((a 1) 5) a)", "let expects each binding to be (name value), but got 5", "  at line 2, column 15"},
        {"(let ((a 1) ()) a)", "let expects each binding to be (name value), but got ()", "  at line 2, column 3"},
        {"(let ((a 1) (x)) x)", "let expects each binding to be (name value), but got (x)", "  at line 2, column 15"},
        {"(let ((x 1 2)) x)", "let expects each binding to be (name value), but got (x 1 2)",
         "  at line 2, column 9"},
        {"(let ((5 1)) 1)", "let expects each binding to be (name value), but got (5 1)", "  at line 2, column 9"},
        {"(let (*xs) 1)", "let expects each binding to be (name value), but got *xs", "  at line 2, column 9"},
        {"(let ((*xs '(1 2))) xs)",
         "let can't bind *xs: a spread can only be a function call's argument, or a rest parameter or pattern",
         "  at line 2, column 9"},
        {"(let ((true 1)) 1)", "`true` is a literal and can't be bound", "  at line 2, column 9"},
        {"(let ((@\"nan\" 1)) 1)", "`nan` is reserved and can't be bound: Lyra has no NaN", "  at line 2, column 9"},
        // In a destructuring pattern
        {"(let (((a 5) '(1 2))) a)", "invalid parameter: 5", "  at line 2, column 9"},
        {"(let (((a *r b) '(1 2))) a)", "variadic parameter *r must be the last parameter", "  at line 2, column 9"},
        {"(let (((a @\"nil\") '(1 2))) a)", "`nil` is a literal and can't be bound", "  at line 2, column 9"},
        // Repeated names are reported at the second
        {"(let ((x 1) (x 2)) x)", "let binds `x` more than once", "  at line 2, column 16"},
        {"(let ((x 1) ((a *x) '(1 2))) x)", "let binds `x` more than once", "  at line 2, column 20"},
        {"(let (((x x) '(1 2))) x)", "let binds `x` more than once", "  at line 2, column 13"},
        // The body and the values are expanded too
        {"(let ((x (bad))) x)", BAD, NULL},
        {"(let () (let ((x 1 2)) x))", "let expects each binding to be (name value), but got (x 1 2)",
         "  at line 2, column 17"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        // In a function that never runs
        char src[256];
        snprintf(src, sizeof src, "(fn f ()\n  %s)", cases[i].let);
        Interp in;
        interp_init(&in);
        ASSERT_PANICS(&in, src, cases[i].message);
        if (cases[i].location != NULL) {
            ck_assert_msg(strcmp(panic_location(), cases[i].location) == 0, "%s: %s", src, panic_location());
        }
        interp_free(&in);
    }
    // A `let` a macro builds, from code without positions
    assert_fresh_panics("(define-macro m (lambda () (list 'let (list (list 'x)) 'x))) (fn f () (m))",
                        "let expects each binding to be (name value), but got (x)");
}
END_TEST

START_TEST(test_let_evaluation)
{
    assert_fresh_repr("(let ((x 1) (y 2)) (define z (+ x y)) (list x y z))", "(1 2 3)");
    assert_fresh_repr("(let () 5)", "5");
    assert_fresh_repr("(let ((x 1)))", "()");
    // The values are evaluated in order
    assert_fresh_panics("(let ((a (panic \"first\")) (b (panic \"second\"))) 1)", "first");
    // Destructuring and throwaways, as in a parameter list
    assert_fresh_repr("(let (((a (b *c)) '(1 (2 3 4))) (_ 5) (_ 6) (d 7)) (list a b c d))", "(1 2 (3 4) 7)");
    assert_fresh_repr("(let (((a *_) '(1 2 3))) a)", "1");
    assert_fresh_panics("(let ((_ (panic \"evaluated\"))) 1)", "evaluated");
    assert_fresh_panics("(let ((_ 1)) _)", "`_` is a throwaway and cannot be read");
    assert_fresh_panics("(let (((a b) '(1))) a)", "wrong number of arguments: expected 2, but got 1");
    assert_fresh_panics("(let (((a b) 5)) a)", "cannot destructure 5: expected a list");
    // Each evaluation has its own variables
    assert_fresh_repr("(map (lambda (f) (f)) (map (lambda (n) (let ((x n)) (lambda () x))) '(1 2 3)))", "(1 2 3)");
    // An uninterned name is a variable of its own
    assert_fresh_repr("(define-macro m (lambda (e) (define g (gensym)) `(let ((,g 1)) (+ ,g ,e))))\n"
                      "(let ((G__0 10)) (m G__0))",
                      "11");
    // A `define` in the body, by an outer alias of `define` that the `let`
    // rebinds: it is a call
    assert_fresh_repr("(define def define) (let ((def list) (x 1)) (def x 2))", "(1 2)");
}
END_TEST

// Each value sees the names bound before it, and no others of the `let`
// (#383 item 25).
START_TEST(test_let_is_sequential)
{
    assert_fresh_repr("(let ((x 1) (y (+ x 1)) (z (+ x y))) (list x y z))", "(1 2 3)");
    assert_fresh_repr("(define x 5) (let ((x 1) (y x)) (list x y))", "(1 1)");
    assert_fresh_repr("(let ((x 1) (y 2)) (let ((x y) (y x)) (list x y)))", "(2 2)");
    assert_fresh_repr("(let (((a *b) '(1 2 3)) ((c d) b) (e (list a c d))) e)", "(1 2 3)");
    assert_fresh_repr("(let ((x 1) (_ x) (y x)) y)", "1");
    // A name in its own value, or in an earlier one, is an outer variable
    assert_fresh_repr("(define x 1) (let ((x (+ x 1))) x)", "2");
    assert_fresh_repr("(define x 1) (let ((a 5) (x (+ x a)) (b x)) (list x b))", "(6 6)");
    assert_fresh_panics("(let ((a 1) (b x) (x 2)) b)", "undefined variable: `x`");
    assert_fresh_panics("(let ((a 1) (x (+ x 1))) x)", "undefined variable: `x`");
    // ...also in a closure called once everything is bound, and if it is the
    // body that defines the name
    assert_fresh_repr("(let ((x 1) (f (lambda () x)) (y (f))) (list (f) y))", "(1 1)");
    assert_fresh_repr("(define x 9) (let ((a 1) (f (lambda () (list a x))) (x 2)) (list (f) x))", "((1 9) 2)");
    assert_fresh_repr("(define x 9) (let ((a 1) (x (lambda () x))) (x))", "9");
    assert_fresh_repr("(define x 9) (let ((a 1) (f (lambda () x))) (define x 2) (list (f) x))", "(9 2)");
    // A macro's name is shadowed in the values after its binding only
    assert_fresh_repr("(let ((bad list) (x (bad 1))) x)", "(1)");
    assert_fresh_panics("(let ((x (bad)) (bad list)) x)", BAD);
    assert_fresh_panics("(let ((a 1) (bad (bad))) 1)", BAD);
    // Macro calls in later values are expanded, and the body may not redefine
    // any of the names
    assert_fresh_repr("(define-macro twice (lambda (x) `(* 2 ,x))) (let ((x 1) (y (twice x)) (z (twice y))) z)", "4");
    assert_fresh_panics("(fn f () (let ((x 1) (y 2)) (define x 3) y))",
                        "`x` is defined in a body where it is already a variable of the `let`: "
                        "give the definition another name");
    // `expand-macro` shows it as written
    assert_fresh_repr("(expand-macro '(let ((x 1) (y x)) y))", "(let ((x 1) (y x)) y)");

    // An error is reported in the value it is in, or at the `let` itself
    static const struct { const char *src, *message, *location; } cases[] = {
        {"(let ((x 5)\n      (y (car x)))\n  y)", "car expects a list, but got 5", "  at line 2, column 10"},
        {"(let ((x 5)\n      (y x)\n      (z y))\n  (car z))", "car expects a list, but got 5",
         "  at line 4, column 3"},
        {"(let ((x 5)\n      (y zz))\n  y)", "undefined variable: `zz`", "  at line 2, column 10"},
        {"(list\n (let ((x 5)\n       ((a b) x))\n  a))", "cannot destructure 5: expected a list",
         "  at line 2, column 2"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Interp in;
        interp_init(&in);
        ASSERT_PANICS(&in, cases[i].src, cases[i].message);
        ck_assert_msg(strcmp(panic_location(), cases[i].location) == 0, "%s: %s", cases[i].src, panic_location());
        interp_free(&in);
    }
}
END_TEST

// Every special form's name, in every position that binds one.
START_TEST(test_special_forms_cannot_be_bound)
{
    static const char *binders[] = {
        "(define %s 3)",
        "(define-macro %s (lambda () 1))",
        "(fn %s () 1)",
        "(fn f () (define %s 3) 1)",
        "(if true (define %s 3))",
        "(fn f (%s) 1)",
        "(lambda (a *%s) 1)",
        "(lambda (*%s) 1)",
        "(lambda ((a (%s)) b) 1)",
        "(fn f () (let ((%s 1)) 1))",
        "(fn f () (let (((a *%s) '(1))) 1))",
        "(fn f (x) (match x (%s 1)))",
        "(fn f (x) (match x ((a %s 1) 1)))",
        "(fn f (x) (match x ((a (b *%s)) 1)))",
        "(import \"no-such-file.lyra\" (%s))",
        "(export %s)",
    };
    size_t names = 0;
    for (size_t i = 0; i < builtin_doc_count; i++) {
        const char *name = builtin_docs[i].name;
        if (builtin_docs[i].kind != DOC_SPECIAL_FORM) continue;
        names++;
        char message[96];
        snprintf(message, sizeof message, "`%s` is a special form and can't be bound", name);
        Interp in;
        interp_init(&in);
        for (size_t b = 0; b < sizeof binders / sizeof binders[0]; b++) {
            char src[128];
            snprintf(src, sizeof src, binders[b], name);
            ASSERT_PANICS(&in, src, message);
        }
        interp_free(&in);
    }
    ck_assert_uint_eq(names, 17);

    // Reported at the name, also when a macro puts it there
    Interp in;
    interp_init(&in);
    ASSERT_PANICS(&in, "(fn f (x\n   if) 1)", RESERVED("if"));
    ck_assert_str_eq(panic_location(), "  at line 2, column 4");
    ASSERT_PANICS(&in, "(define\n  let 3)", RESERVED("let"));
    ck_assert_str_eq(panic_location(), "  at line 2, column 3");
    run_repr(&in, "(define-macro bind (lambda (n) `(let ((,n 1)) 2)))");
    ASSERT_REPR(&in, "(bind ok)", "2");
    ASSERT_PANICS(&in, "(bind\n if)", RESERVED("if"));
    ck_assert_str_eq(panic_location(), "  at line 2, column 2");
    // An uninterned symbol that prints the same is another name, a macro may
    // be rebound, and the names are ordinary as data
    ASSERT_REPR(&in, "(define-macro m (lambda () (define g (unique 'if)) `(let ((,g 5)) (if true ,g 1)))) (m)", "5");
    ASSERT_REPR(&in, "(match '(if a b) (('if x y) (list x y)))", "(a b)");
    ASSERT_REPR(&in, "(define fn 3) fn", "3");
    interp_free(&in);
}
END_TEST

static Suite *eager_suite(void) {
    Suite *s = suite_create("EagerExpansion");
    TCase *when = tcase_create("When");
    tcase_add_test(when, test_redefinition_after_definition);
    tcase_add_test(when, test_code_that_never_runs_is_expanded);
    tcase_add_test(when, test_expansion_errors_are_positioned);
    tcase_add_test(when, test_macro_defined_after_use);
    tcase_add_test(when, test_macro_in_body_local);
    tcase_add_test(when, test_redefinition_reaches_no_call_site);
    tcase_add_test(when, test_top_level_begin_is_split);
    tcase_add_test(when, test_one_form_at_a_time);
    tcase_add_test(when, test_define_macro_only_at_top_level);
    suite_add_tcase(s, when);

    TCase *depth = tcase_create("Depth");
    tcase_set_timeout(depth, 30);
    tcase_add_test(depth, test_endless_expansion_panics);
    tcase_add_test(depth, test_endless_expansion_names_its_macro);
    tcase_add_test(depth, test_endless_expansion_blames_the_runaway_macro);
    tcase_add_test(depth, test_expansion_depth_limit);
    tcase_add_test(depth, test_expansions_side_by_side_do_not_add_up);
    tcase_add_test(depth, test_expansions_across_a_file_do_not_add_up);
    tcase_add_test(depth, test_code_run_by_a_macro_counts_from_zero);
    suite_add_tcase(s, depth);

    TCase *shared = tcase_create("Shared");
    tcase_set_timeout(shared, 60);
    tcase_add_test(shared, test_shared_code_in_two_scopes);
    tcase_add_test(shared, test_shared_code_after_redefinition);
    tcase_add_test(shared, test_shared_code_across_modules);
    tcase_add_test(shared, test_copied_code_keeps_positions);
    tcase_add_test(shared, test_generated_shared_code);
    suite_add_tcase(s, shared);

    TCase *walker = tcase_create("Walker");
    tcase_add_test(walker, test_quoted_data_is_not_expanded);
    tcase_add_test(walker, test_match_patterns);
    tcase_add_test(walker, test_dict_pairs);
    tcase_add_test(walker, test_expression_positions);
    tcase_add_test(walker, test_local_bindings_shadow);
    tcase_add_test(walker, test_spread_arguments);
    tcase_add_test(walker, test_eval_entry_points);
    tcase_add_test(walker, test_module_files);
    tcase_add_test(walker, test_program_frame);
    tcase_add_test(walker, test_walker_knows_every_special_form);
    tcase_add_test(walker, test_let_checks_its_syntax_when_expanded);
    tcase_add_test(walker, test_let_evaluation);
    tcase_add_test(walker, test_let_is_sequential);
    tcase_add_test(walker, test_special_forms_cannot_be_bound);
    suite_add_tcase(s, walker);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(eager_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
