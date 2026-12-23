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
    // A malformed `let` (a prelude macro) inside a function
    ASSERT_PANICS(&in, "(fn g ()\n  (let (5) 1))", "car expects a list, but got 5");
    ck_assert_str_eq(panic_location(), "  at line 2, column 3\n  while expanding `let` at line 2, column 3");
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
    ASSERT_PANICS(&in, "(fn ki () if) (fn j () (define if (ki)) (if true 1 2)) (j)",
                  THROUGH_LOCAL("if", "special form"));
    // A `define` in a `let` body and in a `match` clause body, and the
    // binders themselves: a `let` binding and a pattern variable
    ASSERT_PANICS(&in, "(let () (define f (k)) (f 3))", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(match 1 (_ (define f (k)) (f 3)))", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(let ((f (k))) (f 3))", THROUGH_LOCAL("f", "macro"));
    ASSERT_PANICS(&in, "(match (k) (f (f 3)))", THROUGH_LOCAL("f", "macro"));
    // Nothing was memoized: the macro still works by name, and a local
    // holding a function is called as usual
    ASSERT_REPR(&in, "(f 4)", "8");
    ASSERT_REPR(&in, "(fn l () (define f (lambda (x) (+ x 1))) (f 3)) (l)", "4");
    interp_free(&in);
}
END_TEST

// ---- Memo cycles (#342) ------------------------------------------------------

#define NEVER_ENDS(name) "`" name "` expands to a form it was itself expanded from, so its expansion would never end"

// Two macros that return each other's quoted call: the second expansion of
// `a` returns the list `b`'s expansion came from, so following the memos
// would never end. It panics at the call, even in a function never called,
// at a top level, and for a macro that returns its own quoted call.
START_TEST(test_memo_cycle_panics)
{
    const char *ab = "(define-macro a (lambda () '(b)))\n"
                     "(define-macro b (lambda () '(a)))\n";
    Interp in;
    interp_init(&in);
    run_repr(&in, ab);
    ASSERT_PANICS(&in, "(fn g ()\n  (a))", NEVER_ENDS("a"));
    ck_assert_str_eq(panic_location(), "  at line 2, column 3");
    ASSERT_PANICS(&in, "(a)", NEVER_ENDS("a"));
    ck_assert_str_eq(panic_location(), "  at line 1, column 1");
    // From the other end, after those memos were left behind: the message
    // names the macro whose expansion closes the cycle
    ASSERT_PANICS(&in, "(fn h () (print 1) (b))", NEVER_ENDS("a"));
    // The session still works
    ASSERT_REPR(&in, "(fn ok () 1) (ok)", "1");
    interp_free(&in);
    assert_fresh_panics("(define-macro m (lambda () '(m)))\n(m)", NEVER_ENDS("m"));
    assert_fresh_panics("(define-macro m (lambda () '(m)))\n(fn f () (list (m)))", NEVER_ENDS("m"));
    // A shared constant expanded again without a cycle is fine
    assert_fresh_repr("(define-macro two (lambda () 2))\n"
                      "(define-macro one (lambda () '(two)))\n"
                      "(fn f () (list (one) (one)))\n"
                      "(list (one) (f))",
                      "(2 (2 2))");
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
    // In a macro's expansion, and in the prelude's `let` and `fn`
    assert_fresh_panics("(define-macro wrap (lambda (e) `(list ,e)))\n(fn f () (wrap (bad)))", BAD);
    assert_fresh_panics("(fn f () (let ((x (bad))) x))", BAD);
    assert_fresh_panics("(fn f () (let ((x 1)) (bad)))", BAD);
    assert_fresh_panics("(fn f () (fn g () (bad)) g)", BAD);
    // A macro's transformer is expanded when it is defined
    assert_fresh_panics("(define-macro m (lambda () (bad)))", BAD);
}
END_TEST

// A local binding shadows a macro or special form of that name, in its whole
// scope (letrec* for a body's definitions, #121).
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
    // Special forms too
    assert_fresh_repr("(fn f (if) (if 1 2 3)) (f list)", "(1 2 3)");
    assert_fresh_repr("(fn f (define-macro) (define-macro 1)) (f list)", "(1)");
    assert_fresh_repr("(fn f (lambda) (lambda (list 1))) (f (lambda (x) x))", "(1)");
    // ...but `quote` and `quasiquote` are read by name, as the evaluator does
    assert_fresh_repr("(fn f (quote) (quote (bad))) (f list)", "(bad)");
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

#define DIR "eager_mods"

static void write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    ck_assert_msg(file != NULL, "could not write %s", path);
    fputs(text, file);
    fclose(file);
}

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
    // A program's function named like a prelude macro is a function to code
    // expanded after it
    ASSERT_REPR(&in, "(define let (lambda (x) (list 'called x)))\n"
                     "(fn h () (let 5))\n"
                     "(h)",
                     "(called 5)");
    // ...and a macro defined after use still panics when reached
    run_repr(&in, "(fn k () (later 1))");
    run_repr(&in, "(define-macro later (lambda (x) x))");
    ASSERT_PANICS(&in, "(k)", LATER("later"));
    interp_free(&in);
}
END_TEST

// ---- The walker knows every special form ---------------------------------------

// Every special form must be known to the walker, or the macro calls inside
// one would never be expanded (and would panic as defined too late). This
// fails when a special form is added without teaching the walker its syntax
// (body.c, known_syntax).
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
            seen++;
        }
    }
    for (Variable *var = root->defs; var != NULL; var = var->hh.next) {
        Value *v = var->value;
        if (v->type == TYPE_MACRO && v->data.as_macro->type == INTRINSIC_MACRO) {
            ck_assert_msg(expand_knows_special_form(v), "the expander doesn't know `%s`", utstring_body(var->key));
            seen++;
        }
    }
    ck_assert_uint_ge(seen, 12);
    // The special forms that aren't bindings (the evaluator reads them by name)
    for (size_t i = 0; i < builtin_doc_count; i++) {
        if (builtin_docs[i].kind != DOC_SPECIAL_FORM) continue;
        UT_string *key = gc_alloc_string(&in.gc);
        utstring_printf(key, "%s", builtin_docs[i].name);
        Value *bound = get_var(in.global, key);
        if (bound != NULL) {
            ck_assert_msg(expand_knows_special_form(bound), "the expander doesn't know `%s`", builtin_docs[i].name);
        } else {
            ck_assert_msg(expand_knows_syntax_name(builtin_docs[i].name), "the expander doesn't know `%s`",
                          builtin_docs[i].name);
        }
    }
    // An ordinary function or macro isn't a special form it knows
    UT_string *key = gc_alloc_string(&in.gc);
    utstring_printf(key, "map");
    ck_assert(!expand_knows_special_form(get_var(in.global, key)));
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
    tcase_add_test(when, test_memo_cycle_panics);
    tcase_add_test(when, test_redefinition_reaches_no_call_site);
    tcase_add_test(when, test_top_level_begin_is_split);
    tcase_add_test(when, test_one_form_at_a_time);
    tcase_add_test(when, test_define_macro_only_at_top_level);
    suite_add_tcase(s, when);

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
    suite_add_tcase(s, walker);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(eager_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
