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
// a type with many constructors, or gives up. test_check_agrees_with_brute_force
// compares the check, on random patterns of every kind, with a second statement
// of its rules.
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

#ifndef RANDOM_ROUNDS
#define RANDOM_ROUNDS 100
#endif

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
            Value *form = parse_next(&gc, &ps, &status, NULL);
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
                  "`A` becomes a constructor only here, but a pattern above already uses the name "
                  "(first at <string>:2:22): move this definition above it");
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
                  "`A` becomes a constructor only here, but a pattern above already uses the name "
                  "(first at <string>:1:22): move this definition above it");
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
    // A list of one list of any length is not a list of any length
    assert_misses("((Some ()) 1) ((Some (name (*params))) 2) ((None) 3)", "(Some (_))");
    assert_misses("((Some ((*r))) 1) ((None) 3)", "(Some ())");
    assert_misses("((Some (name (*params))) 1) ((Some (a *b)) 1) ((None) 3)", "(Some ())");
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
    // The variants count at each length, whatever the clauses for the others
    assert_misses("((x) 1) (((Some a) y) 2)", "((None) _)");
    assert_misses("(((Some a) y) 2) ((x) 1) ((0 1 2) 3)", "((None) _)");
    assert_covers("((x) 1) (((Some a) y) 2) (((None) y) 3)");
    // What can come in one place doesn't depend on the order of the places
    assert_misses("((0 (Some _)) 1) ((1 (None)) 2)", "(0 (None))");
    assert_misses("(((Some _) 0) 1) (((None) 1) 2)", "((Some _) 1)");
    assert_misses("((0 (Some _)) 1) ((_ (None)) 2)", "(_ (Some _))");
    assert_misses("(((Some _) 0) 1) (((None) _) 2)", "((Some _) _)");
    // Nor on that of a constructor's fields
    assert_misses("((Rect 0 (Some _)) 1) ((Rect _ (Some _)) 1) ((Rect (Some _) (None)) 2) ((Rect (None) (None)) 2)"
                  " ((Circle _) 1) ((Unit) 1)", "(Rect 0 (None))");
    assert_misses("((Rect (Some _) 0) 1) ((Rect (Some _) _) 1) ((Rect (None) (Some _)) 2) ((Rect (None) (None)) 2)"
                  " ((Circle _) 1) ((Unit) 1)", "(Rect (None) 0)");
    // One with no constructor isn't checked
    assert_covers("(0 1)");
    assert_covers("((a b) 1)");
    // Nor is one whose clauses are malformed, which `match` reports
    assert_panics(TYPES "(match 1 ((Some x) 1) 5)", "match expects each clause to be `(pattern body ...)`, but got 5");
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
    for (int i = 0; i < 50; i++) used += snprintf(src + used, sizeof src - used, " (K%d a b c d)", i);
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

// ck_assert_msg writes to a file each time, which takes minutes here.
#define REQUIRE(condition, ...)                   \
    do {                                          \
        if (!(condition)) ck_abort_msg(__VA_ARGS__); \
    } while (0)

// A small random generator, so that a failure repeats.
static uint32_t random_state;
static uint32_t random_below(uint32_t n) {
    random_state = random_state * 1664525u + 1013904223u;
    return (random_state >> 16) % n;
}

typedef struct Text {
    char chars[60000];
    size_t used;
} Text;

static void add_text(Text *out, const char *text) {
    size_t length = strlen(text);
    REQUIRE(out->used + length < sizeof out->chars, "the text is too long");
    memcpy(out->chars + out->used, text, length + 1);
    out->used += length;
}

// Few enough that the test also ends, in seconds, if the check doesn't give up
#define NESTED_LISTS 12

// Patterns that combine in very many ways: at first, each is about three of the fields.
START_TEST(test_gives_up) {
#ifndef LYRA_GC_STRESS  // the search takes about a second without
    static Text src;
    random_state = 1;
    src.used = 0;
    add_text(&src, "(type R (R");
    char name[8];
    for (int i = 0; i < 50; i++) {
        snprintf(name, sizeof name, " f%d", i);
        add_text(&src, name);
    }
    add_text(&src, ")) (lambda (v) (match v");
    for (int clause = 0; clause < 260; clause++) {
        const char *fields[50] = {0};
        for (int i = 0; i < 3; i++) fields[random_below(50)] = random_below(2) ? " true" : " false";
        add_text(&src, " ((R");
        for (int i = 0; i < 50; i++) add_text(&src, fields[i] != NULL ? fields[i] : " _");
        add_text(&src, ") 1)");
    }
    size_t clauses_end = src.used;
    add_text(&src, "))");
    assert_panics(src.chars, "the patterns of this `match` combine in too many ways to check whether it misses a case: "
                             "add a clause for `_`");
    src.used = clauses_end;
    add_text(&src, " (_ 2)))");
    assert_result(src.chars, "<function>");

    // Lists in lists, where each clause has an exact length at another level. The
    // kinds of value double with each level, so it must stop while listing them.
    src.used = 0;
    add_text(&src, TYPES "(lambda (v) (match v");
    for (int exact = 0; exact < NESTED_LISTS; exact++) {
        add_text(&src, " (");
        for (int i = 0; i < NESTED_LISTS; i++) add_text(&src, "(");
        add_text(&src, "(Some _)");
        for (int i = 0; i < NESTED_LISTS; i++) add_text(&src, i == exact ? " _)" : " *_)");
        add_text(&src, " 1)");
    }
    clauses_end = src.used;
    add_text(&src, "))");
    assert_panics(src.chars, "the patterns of this `match` combine in too many ways to check whether it misses a case: "
                             "add a clause for `_`");
    src.used = clauses_end;
    add_text(&src, " (_ 2)))");
    assert_result(src.chars, "<function>");
#endif
}
END_TEST

// ---- The check against brute force ---------------------------------------------

// Random clauses go to the check, and what it says is compared with a second
// statement of the rules in match_check.h, written the other way around: about
// one value, whether some clause must cover it (`must_be_covered`), and
// whether one does (`matches`).

// What a position is meant to hold: `t` or `u`, the types below; `l`, a list of
// `u`; `m`, a list of anything; `n`, a number, string or symbol; `b`, a boolean; or `a`,
// any of these.
#define RANDOM_TYPES "(type T (A u) (B u l) (C)) (type U (D a) (E b) (F t) (G m))"

typedef struct RandomVariant {
    char type;
    const char *name, *fields;
} RandomVariant;

static const RandomVariant VARIANTS[] = {{'t', "A", "u"}, {'t', "B", "ul"}, {'t', "C", ""}, {'u', "D", "a"},
                                         {'u', "E", "b"}, {'u', "F", "t"},  {'u', "G", "m"}};

// A random pattern for a position. Without `_` and rests, it is also a value, as
// one would write a pattern for it.
static void add_random(Text *out, char kind, int depth, bool pattern) {
    static const char *atoms[] = {"0", "1", "\"s\"", "'q", "'other"};
    if (pattern && (depth <= 0 || random_below(3) == 0)) {
        add_text(out, "_");
        return;
    }
    if (kind == 'a') kind = "nnbblmtu"[random_below(8)];
    if (kind == 'n') {
        add_text(out, atoms[random_below(pattern ? 4 : 5)]);
    } else if (kind == 'b') {
        add_text(out, random_below(2) ? "true" : "false");
    } else if (kind == 'l' || kind == 'm') {
        uint32_t count = depth <= 0 ? 0 : random_below(3);
        add_text(out, "(");
        for (uint32_t i = 0; i < count; i++) {
            if (i > 0) add_text(out, " ");
            add_random(out, kind == 'l' ? 'u' : 'a', depth - 1, pattern);
        }
        if (pattern && random_below(2)) add_text(out, count > 0 ? " *_" : "*_");
        add_text(out, ")");
    } else {
        // At the bottom of a value, a constructor that holds no `t` or `u`
        const RandomVariant *variant = kind == 't' ? &VARIANTS[depth <= 0 ? 2 : random_below(3)]
                                                   : &VARIANTS[3 + (depth <= 0 ? 1 : random_below(4))];
        add_text(out, "(");
        add_text(out, variant->name);
        for (const char *f = variant->fields; *f != '\0'; f++) {
            add_text(out, " ");
            add_random(out, *f, depth - 1, pattern);
        }
        add_text(out, ")");
    }
}

static Value *parse_text(GC *gc, const char *text) {
    ParseSource ps;
    parse_source_init(&ps, text, strlen(text));
    ParseStatus status;
    Value *value = parse_next(gc, &ps, &status, NULL);
    REQUIRE(status == PARSE_OK, "can't read %s", text);
    return value;
}

static bool is_any(Value *p) { return p->type == TYPE_SYMBOL; }
static bool is_atom(Value *p) {
    return p->type != TYPE_SYMBOL && (p->type != TYPE_CONS || (!is_nil(p) && symbol_is(list_head(p), "quote")));
}
static const RandomVariant *variant_of(Value *p) {
    if (p->type != TYPE_CONS || is_nil(p)) return NULL;
    for (size_t i = 0; i < sizeof VARIANTS / sizeof VARIANTS[0]; i++) {
        if (symbol_is(list_head(p), VARIANTS[i].name)) return &VARIANTS[i];
    }
    return NULL;
}
static bool is_list(Value *p) { return !is_any(p) && !is_atom(p) && variant_of(p) == NULL; }
static bool has_rest(Value *list) {
    return !is_nil(list) && reader_is_spread(list_index(list, list_length(list) - 1));
}
static bool accepts_length(Value *list, int length) {
    return has_rest(list) ? length >= list_length(list) - 1 : length == list_length(list);
}

static bool matches(Value *p, Value *v) {
    if (is_any(p)) return true;
    if (is_atom(p)) return values_equal(p, v);
    if (is_atom(v) || variant_of(p) != variant_of(v)) return false;
    if (is_list(p) && !accepts_length(p, list_length(v))) return false;
    if (variant_of(p) != NULL) p = list_tail(p), v = list_tail(v);
    for (; !is_nil(p) && !reader_is_spread(list_head(p)); p = list_tail(p), v = list_tail(v)) {
        if (!matches(list_head(p), list_head(v))) return false;
    }
    return true;
}

#define MAX_PATTERNS 90
typedef struct Patterns {
    Value *items[MAX_PATTERNS];
    int count;
} Patterns;

static void add_pattern(Patterns *to, Value *p) {
    REQUIRE(to->count < MAX_PATTERNS, "too many patterns");
    to->items[to->count++] = p;
}

// The patterns of `from` for part `i` of a list of `length`, or of a value of `variant`.
static Patterns part_patterns(const Patterns *from, const RandomVariant *variant, int length, int i) {
    static Value any = {.type = TYPE_SYMBOL};
    Patterns result = {.count = 0};
    for (int k = 0; k < from->count; k++) {
        Value *p = from->items[k];
        if (is_any(p)) {
            add_pattern(&result, &any);
        } else if (variant != NULL) {
            if (variant_of(p) == variant) add_pattern(&result, list_index(p, i + 1));
        } else if (is_list(p) && accepts_length(p, length)) {
            add_pattern(&result, i < list_length(p) - (has_rest(p) ? 1 : 0) ? list_index(p, i) : &any);
        }
    }
    return result;
}

typedef struct Kinds {
    bool any, lists, types[2], yes, no, other_atoms;
} Kinds;

static Kinds kinds_of(const Patterns *patterns) {
    Kinds kinds = {0};
    for (int k = 0; k < patterns->count; k++) {
        Value *p = patterns->items[k];
        if (is_any(p)) kinds.any = true;
        else if (variant_of(p) != NULL) kinds.types[variant_of(p)->type == 'u'] = true;
        else if (is_list(p)) kinds.lists = true;
        else if (p->type != TYPE_BOOLEAN) kinds.other_atoms = true;
        else *(p->data.as_boolean ? &kinds.yes : &kinds.no) = true;
    }
    return kinds;
}

// Whether a value of a kind no pattern in the position is about must be covered.
static bool others_come(const Kinds *kinds, bool strict) {
    bool complete = kinds->types[0] || kinds->types[1] || kinds->lists || (kinds->yes && kinds->no);
    return (strict || kinds->any) && (!complete || kinds->other_atoms || kinds->yes != kinds->no);
}

static bool must_be_covered(Value *v, const Patterns *patterns, bool strict) {
    Kinds kinds = kinds_of(patterns);
    const RandomVariant *variant = variant_of(v);
    int length = 0;
    if (is_atom(v)) {
        for (int k = 0; k < patterns->count; k++) {
            if (is_atom(patterns->items[k]) && values_equal(patterns->items[k], v)) return true;
        }
        return others_come(&kinds, strict);
    } else if (variant != NULL) {
        if (!kinds.types[variant->type == 'u']) return others_come(&kinds, strict);
        length = (int)strlen(variant->fields);
        strict = true;
    } else {
        if (!kinds.lists) return others_come(&kinds, strict);
        length = list_length(v);
        bool comes = strict;
        for (int k = 0; k < patterns->count; k++) {
            Value *p = patterns->items[k];
            comes |= is_any(p) || (is_list(p) && accepts_length(p, length));
        }
        if (!comes) return false;
    }
    for (int i = 0; i < length; i++) {
        Patterns part = part_patterns(patterns, variant, length, i);
        if (!must_be_covered(list_index(v, variant != NULL ? i + 1 : i), &part, strict)) return false;
    }
    return true;
}

// A value of the case `shown` that must be covered, by putting such a one in
// place of each `_`. `shown` is NULL for a `_`.
static void add_value_of_case(Text *out, Value *shown, const Patterns *patterns, bool strict) {
    if (shown == NULL || is_any(shown)) {
        shown = NULL;
        Kinds kinds = kinds_of(patterns);
        if (others_come(&kinds, strict)) {
            add_text(out, "'other");
            return;
        }
        for (int k = 0; k < patterns->count && shown == NULL; k++) {
            if (!is_any(patterns->items[k])) shown = patterns->items[k];
        }
        REQUIRE(shown != NULL, "no pattern to go by");
    }
    if (is_atom(shown)) {
        UT_string *text;
        utstring_new(text);
        repr_append(shown, text);
        add_text(out, utstring_body(text));
        utstring_free(text);
        return;
    }
    const RandomVariant *variant = variant_of(shown);
    int length = variant != NULL ? (int)strlen(variant->fields) : list_length(shown) - (has_rest(shown) ? 1 : 0);
    add_text(out, "(");
    if (variant != NULL) add_text(out, variant->name);
    for (int i = 0; i < length; i++) {
        if (variant != NULL || i > 0) add_text(out, " ");
        Patterns part = part_patterns(patterns, variant, length, i);
        add_value_of_case(out, list_index(shown, variant != NULL ? i + 1 : i), &part, strict || variant != NULL);
    }
    add_text(out, ")");
}

// A random value close to what `p` matches.
static void add_value_near(Text *out, Value *p) {
    if (is_any(p) || random_below(7) == 0) {
        add_random(out, 'a', (int)random_below(4), false);
    } else if (is_atom(p)) {
        Patterns none = {.count = 0};
        add_value_of_case(out, p, &none, true);
    } else {
        add_text(out, "(");
        for (Value *rest = p; !is_nil(rest); rest = list_tail(rest)) {
            if (rest != p) add_text(out, " ");
            if (rest == p && variant_of(p) != NULL) {
                add_text(out, variant_of(p)->name);
            } else if (reader_is_spread(list_head(rest))) {
                for (uint32_t i = random_below(3); i > 0; i--) {
                    add_random(out, 'a', (int)random_below(3), false);
                    add_text(out, " ");
                }
            } else {
                add_value_near(out, list_head(rest));
            }
        }
        add_text(out, ")");
    }
}

// The expression whose value is `v`.
static void add_expression(Text *out, Value *v) {
    if (is_atom(v)) {
        Patterns none = {.count = 0};
        add_value_of_case(out, v, &none, true);
        return;
    }
    add_text(out, "(");
    add_text(out, variant_of(v) != NULL ? variant_of(v)->name : "list");
    for (v = variant_of(v) != NULL ? list_tail(v) : v; !is_nil(v); v = list_tail(v)) {
        add_text(out, " ");
        add_expression(out, list_head(v));
    }
    add_text(out, ")");
}

// Evaluate the form `src` in `global` and return its value's repr, or the
// panic's message with `*panicked` set.
static const char *run_in(GC *gc, Closure *global, const char *src, bool *panicked) {
    static char out[4096];
    size_t roots = gc_root_depth(gc);
    PanicHandler handler;
    panic_push(&handler, gc);
    *panicked = setjmp(handler.env) != 0;
    if (!*panicked) {
        Value *form = parse_text(gc, src);
        GC_ROOT(gc, form);
        Value *result = eval_top_level(gc, global, form);
        snprintf(out, sizeof out, "%s", utstring_body(repr(gc, result)));
        panic_pop(&handler);
    } else {
        snprintf(out, sizeof out, "%s", panic_message());
    }
    gc_root_restore(gc, roots);
    return out;
}

static void add_random_clause(Text *out, const char *kinds, bool is_tuple, int needs) {
    int depth = 1 + (int)random_below(3);
    if (!is_tuple) {
        size_t start = out->used;
        do {  // a `_` here would cover everything
            out->used = start;
            add_random(out, 't', depth, true);
        } while (strcmp(out->chars + start, "_") == 0);
        return;
    }
    // Mostly of one length
    int length = needs < 0 && random_below(4) == 0 ? (int)random_below(4) : (int)strlen(kinds);
    add_text(out, "(");
    for (int i = 0; i < length; i++) {
        if (i > 0) add_text(out, " ");
        if (i == needs) add_text(out, "(C)");
        else add_random(out, i < (int)strlen(kinds) ? kinds[i] : 'a', depth, true);
    }
    if (needs < 0 && random_below(8) == 0) add_text(out, length > 0 ? " *_" : "*_");
    add_text(out, ")");
}

START_TEST(test_check_agrees_with_brute_force) {
    // Each round makes random clauses for a `t`, or for a list used as a tuple. For
    // as long as the check finds a missed case, a value of that case must need
    // covering and no clause may match it; then the case, as it is written, becomes
    // a clause too. When the check is content, every value tried that must be
    // covered must match some clause.
#ifdef LYRA_GC_STRESS
    int rounds = 2, value_count = 20, max_clauses = 12;
#else
    int rounds = RANDOM_ROUNDS, value_count = 400, max_clauses = MAX_PATTERNS;
#endif
    int accepted = 0, rejected = 0, needed = 0;
    static Text clauses, src, text;
    random_state = 409;
    GC gc;
    gc_init(&gc);
    Closure *global = module_new_program(&gc);
    GC_ROOT(&gc, global);
    bool panicked;
    run_in(&gc, global, "(begin " RANDOM_TYPES ")", &panicked);
    ck_assert(!panicked);
    for (int round = 0; round < rounds; round++) {
        GC own;
        gc_init(&own);
        gc_set_auto_collect(&own, false);
        Patterns patterns = {.count = 0};
        bool is_tuple = random_below(3) != 0;
        char kinds[4] = "";
        int length = 1 + (int)random_below(3), needs = (int)random_below((uint32_t)length);
        for (int i = 0; i < length; i++) kinds[i] = i == needs ? 't' : "tunnbla"[random_below(7)];
        clauses.used = 0;
        for (int count = 1 + (int)random_below(9); count >= 0; count--) {
            text.used = 0;
            // The last names a constructor in any case, so that they are checked
            add_random_clause(&text, kinds, is_tuple, is_tuple && count == 0 ? needs : -1);
            add_pattern(&patterns, parse_text(&own, text.chars));
            add_text(&clauses, " (");
            add_text(&clauses, text.chars);
            add_text(&clauses, " 1)");
        }
        while (patterns.count < max_clauses) {
            src.used = 0;
            add_text(&src, "(lambda (v) (match v");
            add_text(&src, clauses.chars);
            add_text(&src, "))");
            char got[4096];
            snprintf(got, sizeof got, "%s", run_in(&gc, global, src.chars, &panicked));
            if (!panicked) {
                accepted++;
                src.used = 0;
                add_text(&src, "(begin (map (lambda (v) (match v");
                add_text(&src, clauses.chars);
                add_text(&src, ")) (list");
                for (int i = 0; i < value_count; i++) {
                    text.used = 0;
                    add_value_near(&text, patterns.items[random_below((uint32_t)patterns.count)]);
                    Value *v = parse_text(&own, text.chars);
                    if (!must_be_covered(v, &patterns, false)) continue;
                    needed++;
                    bool matched = false;
                    for (int k = 0; k < patterns.count && !matched; k++) matched = matches(patterns.items[k], v);
                    REQUIRE(matched, "round %d: accepted, but %s matches none of%s", round, text.chars, clauses.chars);
                    if (i % 40 != 0) continue;
                    add_text(&src, " ");
                    add_expression(&src, v);
                }
                add_text(&src, ")) 'all)");
                const char *result = run_in(&gc, global, src.chars, &panicked);
                REQUIRE(!panicked && strcmp(result, "all") == 0, "round %d: %s: %s", round, src.chars, result);
                break;
            }
            rejected++;
            const char *before = "this `match` can miss ", *after = ": add a clause for it, or";
            char *end = strstr(got, after);
            REQUIRE(strncmp(got, before, strlen(before)) == 0 && end != NULL, "round %d: %s: %s", round,
                    clauses.chars, got);
            *end = '\0';
            const char *shown = got + strlen(before);
            Value *pattern = parse_text(&own, shown);
            text.used = 0;
            add_value_of_case(&text, pattern, &patterns, false);
            Value *v = parse_text(&own, text.chars);
            REQUIRE(must_be_covered(v, &patterns, false), "round %d: %s needn't be covered in%s", round, text.chars,
                    clauses.chars);
            for (int k = 0; k < patterns.count; k++) {
                REQUIRE(!matches(patterns.items[k], v), "round %d: %s isn't missed in%s", round, shown, clauses.chars);
            }
            // `match` agrees
            src.used = 0;
            add_text(&src, "(let ((v ");
            add_expression(&src, v);
            add_text(&src, ")) (list (match v");
            add_text(&src, clauses.chars);
            add_text(&src, " (_ 'missed)) (match v (");
            add_text(&src, shown);
            add_text(&src, " 'shown) (_ 'not))))");
            const char *result = run_in(&gc, global, src.chars, &panicked);
            REQUIRE(!panicked && strcmp(result, "(missed shown)") == 0, "round %d: %s: %s", round, src.chars, result);
            add_pattern(&patterns, pattern);
            add_text(&clauses, " (");
            add_text(&clauses, shown);
            add_text(&clauses, " 1)");
        }
        gc_free_all(&own);
    }
    gc_free_all(&gc);
#ifndef LYRA_GC_STRESS
    ck_assert_int_gt(accepted, rounds * 9 / 10);
    ck_assert_int_gt(rejected, rounds);
    ck_assert_int_gt(needed, rounds * 50);
#else
    (void)accepted;
    (void)rejected;
    (void)needed;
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
    tcase_add_test(tc, test_gives_up);
    tcase_add_test(tc, test_check_agrees_with_brute_force);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(match_types_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
