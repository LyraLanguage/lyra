// Constructor patterns in `match` (#409): the expander's part (walk_pattern in
// src/eval/body.c), the check for a missed variant (src/eval/match_check.c) and
// matching itself (src/builtins/intrinsics_forms.c).
//
// Covers matching and binding by constructor, nested and mixed with every other
// kind of pattern; which names mean a constructor (local variables, aliases,
// macros, definitions below, imports); the errors for a pattern variable called
// like a constructor, a wrong number of fields and a rest pattern; what counts
// as covering every case, with the case each error shows; and that a chain of
// values longer than the stack matches in a loop. test_check_agrees_with_matching
// compares the check with matching itself on random patterns.
//
// Defining types and everything else about them is in test_type.c.
//
// Module files are written into the working directory and removed afterwards.
#include <check.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "builtins/module.h"
#include "eval/body.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "panic/panic.h"
#include "reader/parser.h"
#include "test_support.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/value.h"

#define TYPES "(type S (Circle r) (Rect w h) (Unit) (deriving Eq Repr)) (type O (Some x) (None) (deriving Repr)) "

// Run `src` as a file, as main.c does, and return the last value's repr, or
// the panic's message with `*panicked` set.
static const char *run(const char *src, bool *panicked) {
    static char out[1024];
    GC gc;
    gc_init(&gc);
    Closure *global = module_new_program(&gc);
    GC_ROOT(&gc, global);
    Value *forms = NIL, *result = NIL;
    GC_ROOT(&gc, forms);
    GC_ROOT(&gc, result);
    PanicHandler handler;
    panic_push(&handler, &gc);
    if (setjmp(handler.env) == 0) {
        ParseSource ps;
        parse_source_init(&ps, src, strlen(src));
        for (;;) {
            ParseStatus status;
            Value *form = parse_next(&gc, &ps, &status, false);
            if (status != PARSE_OK) break;
            forms = gc_alloc_cons_value(&gc, form, forms);
        }
        forms = module_hoist_imports(&gc, global, list_reverse(&gc, forms));
        module_track_definitions(&gc, global);
        module_declare_file(&gc, global, forms);
        for (; !is_nil(forms); forms = list_tail(forms)) result = eval_top_level(&gc, global, list_head(forms));
        snprintf(out, sizeof out, "%s", utstring_body(repr(&gc, result)));
        panic_pop(&handler);
        *panicked = false;
    } else {
        snprintf(out, sizeof out, "%s", panic_message());
        *panicked = true;
    }
    gc_free_all(&gc);
    return out;
}

static void assert_result(const char *src, const char *expected) {
    bool panicked;
    const char *got = run(src, &panicked);
    ck_assert_msg(!panicked, "%s panicked: %s", src, got);
    ck_assert_msg(strcmp(got, expected) == 0, "%s gave %s, expected %s", src, got, expected);
}

static void assert_panics(const char *src, const char *message) {
    bool panicked;
    const char *got = run(src, &panicked);
    ck_assert_msg(panicked, "expected a panic from %s, got %s", src, got);
    ck_assert_msg(strcmp(got, message) == 0, "%s panicked with \"%s\", expected \"%s\"", src, got, message);
}

// `(match value clauses...)`, with the types above.
static void assert_match(const char *value, const char *clauses, const char *expected) {
    char src[1000];
    snprintf(src, sizeof src, TYPES "(match %s %s)", value, clauses);
    assert_result(src, expected);
}

// The function is never called: these are errors when it is expanded.
static void assert_match_error(const char *clauses, const char *message) {
    char src[1000];
    snprintf(src, sizeof src, TYPES "(lambda (v k) (match v %s))", clauses);
    assert_panics(src, message);
}

static void assert_misses(const char *clauses, const char *missed) {
    char message[300];
    snprintf(message, sizeof message, "this `match` can miss %s: add a clause for it, or one for `_`", missed);
    assert_match_error(clauses, message);
}

static void assert_covers(const char *clauses) {
    char src[1000];
    snprintf(src, sizeof src, TYPES "(lambda (v k) (match v %s))", clauses);
    assert_result(src, "<function>");
}

START_TEST(test_matching) {
    const char *area = "((Circle r) (* 3 r)) ((Rect w h) (* w h)) ((Unit) 0)";
    assert_match("(Circle 2)", area, "6");
    assert_match("(Rect 2 5)", area, "10");
    assert_match("(Unit)", area, "0");
    // Nested, and mixed with other patterns
    const char *mixed = "((Some (Rect 1 h)) (list 'one h)) ((Some (Rect 'a \"b\")) 'ab) ((Some (a *rest)) (list a rest))"
                        " ((Some ,(+ 40 2)) 'answer) ((Some '(x)) 'never) ((Some _) 'other) ((None) 'none)";
    assert_match("(Some (Rect 1 2))", mixed, "(one 2)");
    assert_match("(Some (Rect 'a \"b\"))", mixed, "ab");
    assert_match("(Some '(1 2 3))", mixed, "(1 (2 3))");
    assert_match("(Some 42)", mixed, "answer");
    assert_match("(Some (Rect 2 1))", mixed, "other");
    assert_match("(None)", mixed, "none");
    assert_match("(list (Circle 1) 7 (Unit))", "(((Circle r) *more) (list r more)) (_ 0)", "(1 (7 (Unit)))");
    assert_match("(list 1 (Some 2))", "((a (None)) a) ((a (Some b)) (list a b))", "(1 2)");
    // What isn't a value of the type doesn't match, a list spelled like one included
    assert_match("'(Circle 1)", "((Circle r) r) (_ 'no)", "no");
    assert_match("5", "((Unit) 1) (_ 'no)", "no");
    assert_panics(TYPES "(match 5 ((Some x) x) ((None) 0))", "match: no pattern matched 5");
    // Without Eq, too: matching doesn't compare values
    assert_result("(type P (P x)) (match (P 3) ((P x) x))", "3");
    // The names in a pattern are bound in the body only
    assert_match("(Some 1)", "((Some a) (define b (+ a 1)) (list a b)) ((None) 0)", "(1 2)");
}
END_TEST

START_TEST(test_which_names_are_constructors) {
    // Above the type, in a `begin`, and by a macro above
    assert_result("(fn f (o) (match o ((Some x) x) ((None) 0))) (type O (Some x) (None)) (f (Some 4))", "4");
    assert_result("(fn f (o) (match o ((A x) x))) (begin (type O (A x))) (f (A 4))", "4");
    assert_result("(define-macro mk (lambda (n) `(type ,n (,n x)))) (mk A) (match (A 4) ((A x) x))", "4");
    // From a macro that writes the `match`
    assert_result(TYPES "(define-macro get-or (lambda (o d) (let ((g (gensym))) `(match ,o ((Some ,g) ,g) ((None) ,d)))))"
                        "(list (get-or (Some 1) 2) (get-or (None) 2))", "(1 2)");
    // A local variable of the name hides it
    assert_result(TYPES "((lambda (Some) (match '(1 2) ((Some x) (list Some x)))) 0)", "(1 2)");
    assert_result(TYPES "(let ((Some 1)) (match 5 (Some Some)))", "5");
    // Another name for one is a variable
    assert_result(TYPES "(define C Circle) (match '(1 2) ((C x) (list C x)))", "(1 2)");
    // In every pattern position, a constructor is no variable
    const char *nullary = "`None` is a constructor, so a pattern can't bind it as a variable: write (None) to match its values";
    assert_match_error("(None 1)", nullary);
    assert_match_error("((Some None) 1) (_ 2)", nullary);
    assert_match_error("((1 None) 1)", nullary);
    assert_match_error("((1 *None) 1)", nullary);
    assert_match_error("(Rect 1)",
                       "`Rect` is a constructor, so a pattern can't bind it as a variable: write (Rect _ _) to match its values");
    // Quoted, it is a symbol
    assert_match("'(None 1)", "(('None x) x)", "1");
    assert_match("'None", "('None 1)", "1");
}
END_TEST

START_TEST(test_later_constructors) {
    // One that only becomes known below a pattern that used the name
    assert_panics("(define-macro mk (lambda () `(type O (A x))))\n(fn f (v) (match v ((A x) x)))\n(mk)",
                  "`A` becomes a constructor only here, but a pattern above already uses the name (first at line 2, "
                  "column 22): move this definition above it");
    FILE *file = fopen("matcht_mod.lyra", "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(export A B) (type O (A x) (B)) ", file);
    fclose(file);
    assert_result("(match (A 1) ((A x) x) ((B) 0)) (import \"matcht_mod.lyra\" (A B))", "1");
    // The module's other constructors count, imported or not
    assert_panics("(import \"matcht_mod.lyra\" (A)) (match (A 1) ((A x) x))",
                  "this `match` can miss (B): add a clause for it, or one for `_`");
    assert_panics("(fn f (v) (match v ((A x) x)))\n(begin (import \"matcht_mod.lyra\" (A B)))",
                  "`A` becomes a constructor only here, but a pattern above already uses the name (first at line 1, "
                  "column 22): move this definition above it");
    assert_result("(begin (import \"matcht_mod.lyra\" (A B))) (match (A 1) ((A x) x) ((B) 0))", "1");
    remove("matcht_mod.lyra");
}
END_TEST

START_TEST(test_malformed) {
    assert_match_error("((Rect w) 1) (_ 2)",
                       "the pattern for the constructor `Rect` needs a pattern for each field, as in (Rect w h), but has 1");
    assert_match_error("((Some (None 1)) 1) (_ 2)",
                       "the pattern for the constructor `None` needs a pattern for each field, as in (None), but has 1");
    assert_match_error("((Rect w *h) 1) (_ 2)",
                       "the pattern for the constructor `Rect` can't have a rest pattern: it needs one pattern for each field");
    assert_match("(Rect 1 2)", "((Rect _ _) 'ok) (_ 2)", "ok");
    assert_panics(TYPES "(match (Rect 1 2) ((Rect a a) 1) (_ 2))", "match pattern binds `a` more than once");
}
END_TEST

START_TEST(test_missed_cases) {
    assert_misses("((Circle r) 1) ((Rect w h) 2)", "(Unit)");
    assert_misses("((Unit) 1) ((Rect w h) 2)", "(Circle _)");
    assert_covers("((Unit) 1) ((Rect w h) 2) ((Circle r) 3)");
    assert_covers("((Unit) 1) (other 2)");
    // Everything a field can hold
    assert_misses("((Some 0) 1) ((None) 2)", "(Some _)");
    assert_misses("((Some 'a) 1) ((Some \"b\") 1) ((None) 2)", "(Some _)");
    assert_misses("((Some ,k) 1) ((None) 2)", "(Some _)");
    assert_covers("((Some 0) 1) ((Some n) 1) ((None) 2)");
    assert_misses("((Some (Circle r)) 1) ((None) 2)", "(Some (Rect _ _))");
    assert_misses("((Some (Circle 0)) 1) ((Some (Rect _ _)) 1) ((Some (Unit)) 1) ((None) 2)", "(Some (Circle _))");
    assert_misses("((Some true) 1) ((None) 2)", "(Some false)");
    assert_covers("((Some true) 1) ((Some false) 1) ((None) 2)");
    assert_misses("((Rect (Some _) (None)) 1) ((Rect (None) _) 1) ((Rect _ (Some (Unit))) 1) ((Circle _) 1) ((Unit) 1)",
                  "(Rect (Some _) (Some (Circle _)))");
    // Clauses that cover it only together
    assert_covers("((Rect (None) true) 1) ((Rect _ false) 1) ((Rect (Some _) true) 1) ((Circle _) 1) ((Unit) 1)");
    // Lists in a field, of every length
    assert_misses("((Some ()) 1) ((None) 2)", "(Some (_ *_))");
    assert_misses("((Some (a *b)) 1) ((None) 2)", "(Some ())");
    assert_misses("((Some ()) 1) ((Some (a)) 1) ((None) 2)", "(Some (_ _ *_))");
    assert_misses("((Some ()) 1) ((Some ((Unit) *_)) 1) ((None) 2)", "(Some ((Circle _) *_))");
    assert_covers("((Some ()) 1) ((Some (a *b)) 1) ((None) 2)");
}
END_TEST

START_TEST(test_lists_as_tuples) {
    // Around constructors, only their variants count
    assert_covers("(((Some a) (Some b)) 1) (((None) _) 2) ((_ (None)) 3)");
    assert_misses("(((Some a) (Some b)) 1) (((None) _) 2)", "((Some _) (None))");
    assert_misses("(((Some a) x) 1)", "((None) _)");
    assert_covers("((0 (Some _)) 1) ((0 (None)) 1) (('end) 1)");
    assert_misses("((0 (Some _)) 1) ((1 (None)) 1)", "(0 (None))");
    assert_misses("((0 (Some _)) 1) ((_ (None)) 1)", "(_ (Some _))");
    assert_misses("(((Some a) *rest) 1)", "((None) *_)");
    // One with no constructor isn't checked
    assert_covers("(0 1)");
    assert_covers("((a b) 1)");
    // Nor is one whose clauses are malformed, which `match` reports
    assert_panics(TYPES "(match 1 ((Some x) 1) 5)", "match: invalid clause 5 (expected a list)");
}
END_TEST

START_TEST(test_longer_than_the_stack) {
    // Walking a list type in a loop, and a pattern deep in a value's last fields
#ifdef LYRA_GC_STRESS
#define LENGTH "300"
#else
#define LENGTH "100000"
#endif
    assert_result("(type L (Cons h t) (Nil))"
                  "(fn build (n l) (if (= n 0) l (build (- n 1) (Cons n l))))"
                  "(fn size (l n) (match l ((Nil) n) ((Cons _ t) (size t (+ n 1)))))"
                  "(= (size (build " LENGTH " (Nil)) 0) " LENGTH ")", "true");
}
END_TEST

// ---- The check against matching itself ---------------------------------------

// A small random generator, so that a failure repeats.
static uint32_t random_state;
static uint32_t random_below(uint32_t n) {
    random_state = random_state * 1664525u + 1013904223u;
    return (random_state >> 16) % n;
}

// A random pattern for a field that holds a value of `T`, below.
static void append_random_pattern(char *out, size_t cap, int depth) {
    size_t used = strlen(out);
    uint32_t pick = random_below(depth > 0 ? 6 : 3);
    if (pick < 2) {
        snprintf(out + used, cap - used, "_");
    } else if (pick == 2) {
        snprintf(out + used, cap - used, "(C)");
    } else {
        snprintf(out + used, cap - used, pick == 3 ? "(A " : "(B ");
        append_random_pattern(out, cap, depth - 1);
        if (pick != 3) {
            snprintf(out + strlen(out), cap - strlen(out), " ");
            append_random_pattern(out, cap, depth - 1);
        }
        snprintf(out + strlen(out), cap - strlen(out), ")");
    }
}

START_TEST(test_check_agrees_with_matching) {
    // Random clauses, each tried on every value up to four constructors deep, one
    // deeper than the patterns: if the check accepts a `match`, no value may fall through, and if it doesn't,
    // the case it shows must be one that does.
#ifdef LYRA_GC_STRESS
    int rounds = 2;
#else
    int rounds = 150;
#endif
    int accepted = 0, rejected = 0;
    random_state = 409;
    for (int round = 0; round < rounds; round++) {
        char clauses[600] = "", src[2400];
        int count = 1 + (int)random_below(6);
        for (int i = 0; i < count; i++) {
            strcat(clauses, "(");
            append_random_pattern(clauses, sizeof clauses, 2);
            strcat(clauses, " true) ");
        }
        // Names a constructor in any case, so that it is checked
        strcat(clauses, "((A (C)) true)");
        static const char *values =
            "(type T (A x) (B x y) (C))"
            "(fn with-all (v vs rest) (match vs (() rest) ((w *more) (with-all v more (cons (B v w) rest)))))"
            "(fn pairs (vs all rest) (match vs (() rest) ((v *more) (pairs more all (with-all v all rest)))))"
            "(fn grow (vs) (cons (C) (pairs vs vs (map A vs))))"
            "(define values (grow (grow (grow (list (C))))))";
        snprintf(src, sizeof src, "%s (fn f (v) (match v %s)) (map f values) 'all", values, clauses);
        bool panicked;
        char got[1024];
        snprintf(got, sizeof got, "%s", run(src, &panicked));
        if (!panicked) {
            ck_assert_str_eq(got, "all");
            accepted++;
            continue;
        }
        rejected++;
        const char *before = "this `match` can miss ", *after = ": add a clause";
        ck_assert_msg(strncmp(got, before, strlen(before)) == 0, "%s: %s", clauses, got);
        char *missed = got + strlen(before);
        char *end = strstr(missed, after);
        ck_assert_ptr_nonnull(end);
        *end = '\0';
        // With a catch-all the clauses are accepted. The shown case must have
        // values that reach it.
        snprintf(src, sizeof src,
                 "%s (fn f (v) (match v %s (_ false))) (fn shown (v) (match v (%s true) (_ false)))"
                 "(is-nil (filter (lambda (v) (and (shown v) (not (f v)))) values))",
                 values, clauses, missed);
        const char *none = run(src, &panicked);
        ck_assert_msg(!panicked && strcmp(none, "false") == 0, "%s doesn't miss %s: %s", clauses, missed, none);
    }
#ifndef LYRA_GC_STRESS
    ck_assert_int_gt(accepted, 10);
    ck_assert_int_gt(rejected, 10);
#else
    (void)accepted;
    (void)rejected;
#endif
}
END_TEST

static Suite *match_types_suite(void) {
    Suite *s = suite_create("Constructor patterns");
    TCase *tc = tcase_create("Core");
    tcase_set_timeout(tc, 120);
    tcase_add_test(tc, test_matching);
    tcase_add_test(tc, test_which_names_are_constructors);
    tcase_add_test(tc, test_later_constructors);
    tcase_add_test(tc, test_malformed);
    tcase_add_test(tc, test_missed_cases);
    tcase_add_test(tc, test_lists_as_tuples);
    tcase_add_test(tc, test_longer_than_the_stack);
    tcase_add_test(tc, test_check_agrees_with_matching);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(match_types_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
