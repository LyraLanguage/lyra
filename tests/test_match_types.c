// Constructor patterns in `match` (#409): the expander's part (walk_pattern in
// src/eval/body.c), the check for a missed variant (src/eval/match_check.c) and
// matching itself (src/builtins/intrinsics_forms.c).
//
// Covers matching and binding by constructor, nested and mixed with every other
// kind of pattern; which names mean a constructor (local variables, aliases,
// macros, definitions below, imports); the errors for a pattern variable called
// like a constructor, a wrong number of fields and a rest pattern; what counts
// as covering every case, with the case each error shows; and that a chain of
// values longer than the stack matches in a loop, and that the check is quick for
// a type with many constructors. test_check_agrees_with_matching compares the
// check with matching itself on random patterns: two types, lists, literals
// and pairs.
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
#include "types/symbol.h"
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
                  "this `match` can miss (B), but `B` isn't in scope here: import it, or add a clause for `_`");
    // ... or if the name means something else, where a clause for it wouldn't help
    assert_panics("(import \"matcht_mod.lyra\" (A)) (define B 1) (match (A 1) ((A x) x))",
                  "this `match` can miss (B), but `B` means something else here: rename that, or add a clause for `_`");
    assert_panics("(import \"matcht_mod.lyra\" (A B)) (lambda (v B) (match v ((A x) x)))",
                  "this `match` can miss (B), but `B` means something else here: rename that, or add a clause for `_`");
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
    // A list of any length, as it would be written in a clause
    assert_misses("((Rect (*r) (None)) 1) ((Circle _) 1) ((Unit) 1)", "(Rect (*_) (Some _))");
    // A literal beside constructors, lists or both booleans leaves the rest open
    assert_misses("((Some 0) 1) ((Some ()) 2) ((Some (a *b)) 2) ((None) 3)", "(Some _)");
    assert_misses("((Some 0) 1) ((Some true) 2) ((Some false) 2) ((None) 3)", "(Some _)");
    assert_misses("((Some 0) 1) ((Some (Some _)) 2) ((Some (None)) 2) ((None) 3)", "(Some _)");
    assert_misses("((Some ,k) 1) ((Some (Some _)) 2) ((Some (None)) 2) ((None) 3)", "(Some _)");
    assert_covers("((Some 0) 1) ((Some ()) 2) ((Some (a *b)) 2) ((Some _) 2) ((None) 3)");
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

// The `match` a simplifier has: a rule for each field, then the rest. Trying
// every constructor of the type in each field would take minutes here.
START_TEST(test_large_type) {
    static char src[40000];
    int used = snprintf(src, sizeof src, "(type K");
    for (int i = 0; i < 40; i++) used += snprintf(src + used, sizeof src - used, " (K%d a b c d)", i);
    used += snprintf(src + used, sizeof src - used, ") (lambda (v w) (match (list v w)");
    for (int side = 0; side < 2; side++) {
        for (int field = 0; field < 4; field++) {
            used += snprintf(src + used, sizeof src - used, " ((%s(K2", side == 0 ? "" : "_ ");
            for (int i = 0; i < 4; i++) used += snprintf(src + used, sizeof src - used, i == field ? " (K3 _ _ _ _)" : " _");
            used += snprintf(src + used, sizeof src - used, ")%s) %d)", side == 0 ? " _" : "", field);
        }
    }
    int before_last = used;
    snprintf(src + used, sizeof src - used, " (_ 'rest)))");
    assert_result(src, "<function>");
    // Without the last clause, the case shown is the first
    snprintf(src + before_last, sizeof src - before_last, "))");
    assert_panics(src, "this `match` can miss ((K0 _ _ _ _) (K0 _ _ _ _)): add a clause for it, or one for `_`");
}
END_TEST

// ---- The check against matching itself ---------------------------------------

// A small random generator, so that a failure repeats.
static uint32_t random_state;
static uint32_t random_below(uint32_t n) {
    random_state = random_state * 1664525u + 1013904223u;
    return (random_state >> 16) % n;
}

typedef struct Text {
    char chars[30000];
    size_t used;
} Text;

static void add_text(Text *out, const char *text) {
    size_t length = strlen(text);
    ck_assert_uint_lt(out->used + length, sizeof out->chars);
    memcpy(out->chars + out->used, text, length + 1);
    out->used += length;
}

// What a field holds: `t` or `u`, the types below; `l`, a list of `u`; `n`, a
// number, string or symbol; or `b`, a boolean.
#define RANDOM_TYPES "(type T (A u) (B u l) (C)) (type U (D n) (E b) (F t)) "

typedef struct RandomVariant {
    char type;
    const char *name, *fields;
} RandomVariant;

static const RandomVariant VARIANTS[] = {{'t', "A", "u"}, {'t', "B", "ul"}, {'t', "C", ""},
                                         {'u', "D", "n"}, {'u', "E", "b"}, {'u', "F", "t"}};

// A random pattern for what `field` says, or a random value, as an expression.
static void add_random(Text *out, char field, int depth, bool pattern) {
    static const char *atoms[] = {"0", "1", "\"s\"", "'q"};
    if (pattern && (depth == 0 || random_below(3) == 0)) {
        add_text(out, "_");
    } else if (field == 'n') {
        add_text(out, atoms[random_below(4)]);
    } else if (field == 'b') {
        add_text(out, random_below(2) ? "true" : "false");
    } else if (field == 'l') {
        uint32_t count = depth == 0 ? 0 : random_below(3);
        bool rest = pattern && random_below(2);
        add_text(out, pattern ? "(" : "(list");
        for (uint32_t i = 0; i < count; i++) {
            if (!pattern || i > 0) add_text(out, " ");
            add_random(out, 'u', depth - 1, pattern);
        }
        if (rest) add_text(out, count > 0 ? " *_" : "*_");
        add_text(out, ")");
    } else {
        // At the bottom of a value, a constructor that holds no `t` or `u`
        const RandomVariant *variant = &VARIANTS[(field == 'u' ? 3 : 0) + (depth <= 0 ? (field == 'u' ? 0 : 2) : random_below(3))];
        add_text(out, "(");
        add_text(out, variant->name);
        for (const char *f = variant->fields; *f != '\0'; f++) {
            add_text(out, " ");
            add_random(out, *f, depth - 1, pattern);
        }
        add_text(out, ")");
    }
}

// Write a value that the pattern `pattern` matches, as an expression, with a
// symbol that no other pattern has for each `_`.
static void add_value_of(Text *out, Value *pattern) {
    if (pattern->type == TYPE_SYMBOL) {
        add_text(out, "'other");
        return;
    }
    char text[200];
    if (pattern->type != TYPE_CONS || is_nil(pattern) || symbol_is(list_head(pattern), "quote")) {
        GC gc;
        gc_init(&gc);
        snprintf(text, sizeof text, "%s", utstring_body(repr(&gc, pattern)));
        gc_free_all(&gc);
        add_text(out, text);
        return;
    }
    add_text(out, "(");
    Value *head = list_head(pattern);
    bool is_variant = false;
    for (size_t i = 0; i < sizeof VARIANTS / sizeof VARIANTS[0]; i++) is_variant |= symbol_is(head, VARIANTS[i].name);
    if (is_variant) {
        add_text(out, utstring_body(head->data.as_symbol));
        pattern = list_tail(pattern);
    } else {
        add_text(out, "list");
    }
    for (; !is_nil(pattern); pattern = list_tail(pattern)) {
        if (reader_is_spread(list_head(pattern))) break;  // an empty rest
        add_text(out, " ");
        add_value_of(out, list_head(pattern));
    }
    add_text(out, ")");
}

START_TEST(test_check_agrees_with_matching) {
    // Random clauses for a `t`, or for a `t` and a `u` in a list, without a clause
    // for `_`. If the check accepts them, none of many random values may fall
    // through. If not, a value of the case it shows must, and a clause with
    // that case, as it is written, must be accepted and match the value.
#ifdef LYRA_GC_STRESS
    int rounds = 4, value_count = 5;
#else
    int rounds = 300, value_count = 40;
#endif
    int accepted = 0, rejected = 0;
    static Text clauses, src;
    random_state = 409;
    for (int round = 0; round < rounds; round++) {
        bool pair = random_below(3) == 0;
        clauses.used = 0;
        add_text(&clauses, "");
        int count = 3 + (int)random_below(12);
        for (int i = 0; i < count; i++) {
            add_text(&clauses, pair ? "((" : "(");
            size_t start = clauses.used;
            do {  // a `_` here would cover everything
                clauses.used = start;
                add_random(&clauses, 't', 1 + (int)random_below(3), true);
            } while (!pair && strcmp(clauses.chars + start, "_") == 0);
            if (pair) {
                add_text(&clauses, " ");
                add_random(&clauses, 'u', 1 + (int)random_below(3), true);
            }
            add_text(&clauses, pair ? ") 1) " : " 1) ");
        }
        // Names a constructor in any case, so that it is checked
        add_text(&clauses, pair ? "(((C) (D 0)) 1)" : "((C) 1)");

        src.used = 0;
        add_text(&src, RANDOM_TYPES "(fn f (v) (match v ");
        add_text(&src, clauses.chars);
        add_text(&src, ")) (map f (list");
        for (int i = 0; i < value_count; i++) {
            add_text(&src, pair ? " (list " : " ");
            add_random(&src, 't', (int)random_below(5), false);
            if (pair) {
                add_text(&src, " ");
                add_random(&src, 'u', (int)random_below(5), false);
                add_text(&src, ")");
            }
        }
        add_text(&src, ")) 'all");
        bool panicked;
        char got[1024];
        snprintf(got, sizeof got, "%s", run(src.chars, &panicked));
        if (!panicked) {
            accepted++;
            continue;
        }
        rejected++;
        const char *before = "this `match` can miss ", *after = ": add a clause for it, or";
        char *end = strstr(got, after);
        ck_assert_msg(strncmp(got, before, strlen(before)) == 0 && end != NULL, "%s: %s", clauses.chars, got);
        *end = '\0';
        const char *missed = got + strlen(before);

        GC gc;
        gc_init(&gc);
        gc_set_auto_collect(&gc, false);
        ParseSource ps;
        parse_source_init(&ps, missed, strlen(missed));
        ParseStatus status;
        Value *pattern = parse_next(&gc, &ps, &status, false);
        ck_assert_int_eq(status, PARSE_OK);
        src.used = 0;
        add_text(&src, RANDOM_TYPES "(let ((v ");
        add_value_of(&src, pattern);
        gc_free_all(&gc);
        add_text(&src, ")) (list (match v ");
        add_text(&src, clauses.chars);
        add_text(&src, " (_ 'missed)) (match v (");
        add_text(&src, missed);
        add_text(&src, " 'shown) (_ 'not))))");
        const char *result = run(src.chars, &panicked);
        ck_assert_msg(!panicked && strcmp(result, "(missed shown)") == 0, "%s: %s", src.chars, result);
    }
#ifndef LYRA_GC_STRESS
    ck_assert_int_gt(accepted, 10);
    ck_assert_int_gt(rejected, 50);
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
    tcase_add_test(tc, test_large_type);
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
