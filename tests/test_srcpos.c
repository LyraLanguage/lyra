// Source positions that survive macro expansion (#66): what the reader
// stamps, what quasiquote and macro expansion keep, the expansion table, and
// the location lines panics report. The CLI-level format (file names, -c,
// the REPL, imported modules) is in tests/cli_process_test.cmake.
//
// Also covered: `%source-position`, the state after a panic, the expansion
// table staying bounded, and loop macros and capped chains (#288; the heavy
// tier runs 300,000 iterations).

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
#include "builtins/intrinsics.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "panic/panic.h"
#include "panic/exec_context.h"
#include "types/value.h"
#include "types/list.h"
#include "types/boolean.h"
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

// Evaluate every form of `src` (named `name` in locations, or unnamed if
// NULL), as a file is run. Returns true if it panicked.
static bool source_panics(Interp *in, const char *name, const char *src) {
    ParseSource source;
    parse_source_init(&source, src, strlen(src));
    if (name) source.source_id = srcpos_source_id(name);
    bool parsed = true;
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        for (;;) {
            ParseStatus status;
            Value *form = parse_next(&in->gc, &source, &status, NULL);
            if (status == PARSE_EOF) break;
            if (status != PARSE_OK) {
                parsed = false;  // asserted outside the protected region
                break;
            }
            eval_top_level(&in->gc, in->global, form);
        }
        panic_pop(&handler);
        ck_assert_msg(parsed, "parse failed: %s", src);
        return false;
    }
    return true;
}

// Assert that `src` panics with `message`, at `location` (panic_location()).
#define ck_assert_panic_at(in, name, src, message, location)              \
    do {                                                                    \
        bool panicked_ = source_panics((in), (name), (src));               \
        ck_assert_msg(panicked_, "expected a panic from: %s", (src));      \
        ck_assert_str_eq(panic_message(), (message));                       \
        ck_assert_str_eq(panic_location(), (location));                     \
    } while (0)

// The value of the last form of `src`, which must not panic.
static Value *run(Interp *in, const char *src) {
    Value *result = NIL;
    ParseSource source;
    parse_source_init(&source, src, strlen(src));
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, result);
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(&in->gc, &source, &status, NULL);
        if (status == PARSE_EOF) break;
        ck_assert_msg(status == PARSE_OK, "parse failed: %s", src);
        result = eval_top_level(&in->gc, in->global, form);
    }
    gc_root_restore(&in->gc, roots);
    return result;
}

static const char *run_repr(Interp *in, const char *src) {
    return utstring_body(repr(&in->gc, run(in, src)));
}

static void ck_assert_loc(Value *v, size_t line, size_t column) {
    SrcLoc loc = srcpos_of(v);
    ck_assert_msg(loc.pos != 0, "expected a position %zu:%zu, but there is none", line, column);
    ck_assert_uint_eq(srcpos_line(loc.pos), line);
    ck_assert_uint_eq(srcpos_column(loc.pos), column);
}

// ---- The reader --------------------------------------------------------------

START_TEST(test_reader_stamps_every_value)
{
    GC gc;
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);
    Value *form = parse(&gc, "(a\n  (b 12) \"s\" 'q)");
    ck_assert_loc(form, 1, 1);                               // the '('
    ck_assert_loc(list_index(form, 0), 1, 2);                // a
    Value *inner = list_index(form, 1);
    ck_assert_loc(inner, 2, 3);
    ck_assert_loc(list_index(inner, 1), 2, 6);               // 12
    ck_assert_loc(list_tail(inner), 2, 6);                   // a tail: its first element
    ck_assert_loc(list_index(form, 2), 2, 10);               // "s"
    Value *quoted = list_index(form, 3);                     // (quote q)
    ck_assert_loc(quoted, 2, 14);
    ck_assert_loc(list_index(quoted, 0), 2, 14);
    ck_assert_loc(list_index(quoted, 1), 2, 15);
    ck_assert_uint_eq(srcpos_of(form).expansion, 0);
    ck_assert_uint_eq(srcpos_of(form).source, 0);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_reader_positions_can_be_off_and_named)
{
    GC gc;
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);
    const char *text = "(a b)\n(c)";
    ParseSource src;
    parse_source_init(&src, text, strlen(text));
    src.positions = false;
    Value *form = parse_next(&gc, &src, NULL, NULL);
    ck_assert_uint_eq(form->pos, 0);
    ck_assert_uint_eq(list_head(form)->pos, 0);

    uint16_t id = srcpos_source_id("dir/named.lyra");
    ck_assert_uint_ne(id, 0);
    ck_assert_uint_eq(srcpos_source_id("dir/named.lyra"), id);  // same name, same id
    ck_assert_str_eq(srcpos_source_name(id), "dir/named.lyra");
    src.positions = true;
    src.source_id = id;
    form = parse_next(&gc, &src, NULL, NULL);
    ck_assert_loc(form, 2, 1);  // lines count across forms
    ck_assert_uint_eq(srcpos_of(form).source, id);
    ck_assert_uint_eq(srcpos_of(list_head(form)).source, id);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_position_packing)
{
    ck_assert_uint_eq(srcpos_line(srcpos_make(7, 9)), 7);
    ck_assert_uint_eq(srcpos_column(srcpos_make(7, 9)), 9);
    // A column past the limit is clamped, a line past it gets no position
    ck_assert_uint_eq(srcpos_column(srcpos_make(1, 100000)), SRCPOS_MAX_COLUMN);
    ck_assert_uint_eq(srcpos_line(srcpos_make(SRCPOS_MAX_LINE, 1)), SRCPOS_MAX_LINE);
    ck_assert_uint_eq(srcpos_make(SRCPOS_MAX_LINE + 1, 1), 0);
    ck_assert_uint_eq(srcpos_make(0, 1), 0);

    char buf[64];
    SrcLoc unnamed = {srcpos_make(3, 12), 0, 0};
    srcpos_format_where(buf, sizeof buf, unnamed);
    ck_assert_str_eq(buf, "<string>:3:12");
    SrcLoc named = {srcpos_make(3, 12), 0, srcpos_source_id("f.lyra")};
    srcpos_format_where(buf, sizeof buf, named);
    ck_assert_str_eq(buf, "f.lyra:3:12");
    srcpos_format_where(buf, 8, named);  // truncated, still terminated
    ck_assert_str_eq(buf, "f.lyra:");
}
END_TEST

START_TEST(test_statics_never_get_a_position)
{
    SrcLoc loc = {srcpos_make(1, 1), 5, 1};
    srcpos_set(NIL, loc);
    srcpos_set(TRUE, loc);
    srcpos_set(MISSING, loc);
    ck_assert_uint_eq(NIL->pos, 0);
    ck_assert_uint_eq(TRUE->pos, 0);
    ck_assert_uint_eq(MISSING->pos, 0);
}
END_TEST

// ---- %source-position, read, = and repr ---------------------------------------

START_TEST(test_source_position_intrinsic)
{
    Interp in; interp_init(&in);
    // read: positions relative to the string
    ck_assert_str_eq(run_repr(&in, "(%source-position (read \"\\n  (x y)\"))"), "(2 3)");
    ck_assert_str_eq(run_repr(&in, "(%source-position (car (cdr (read \"(x\\n y)\"))))"), "(2 2)");
    // Atoms written in code have one too, and quoted data keeps it
    ck_assert_str_eq(run_repr(&in, "(%source-position 'sym)"), "(1 20)");
    ck_assert_str_eq(run_repr(&in, "\n  (%source-position 42)"), "(2 21)");
    // Values made at run time have none
    ck_assert_str_eq(run_repr(&in, "(%source-position (list 1 2))"), "()");
    ck_assert_str_eq(run_repr(&in, "(%source-position (+ 1 2))"), "()");
    ck_assert_str_eq(run_repr(&in, "(%source-position nil)"), "()");
    ck_assert(source_panics(&in, NULL, "(%source-position)"));
    ck_assert_str_eq(panic_message(), "%source-position expects exactly 1 argument, but got 0");
    interp_free(&in);
}
END_TEST

START_TEST(test_positions_are_not_part_of_a_value)
{
    Interp in; interp_init(&in);
    ck_assert(run(&in, "(= (read \"\\n\\n (a (b) 1)\") '(a (b) 1))") == TRUE);
    ck_assert(run(&in, "(= (repr (read \"  (a\\n b)\")) \"(a b)\")") == TRUE);
    // As dict keys (so hashing): one entry
    ck_assert_str_eq(run_repr(&in, "(count (dict ((read \"(k)\") 1) ('(k) 2)))"), "1");
    interp_free(&in);
}
END_TEST

START_TEST(test_quasiquote_output_has_template_positions)
{
    Interp in; interp_init(&in);
    // Outside a macro: lists get the template's position, atoms are shared
    ck_assert_str_eq(run_repr(&in, "(define x 1)\n  (%source-position `(a ,x))"), "(2 22)");
    ck_assert_str_eq(run_repr(&in, "(%source-position (cdr `(a ,x)))"), "(1 25)");  // every cell: the template's
    ck_assert_str_eq(run_repr(&in, "(%source-position (car `(a b)))"), "(1 26)");   // `a` itself
    // Spliced elements keep their own (here, none)
    ck_assert_str_eq(run_repr(&in, "(%source-position (car `(,@(list (list 1)))))"), "()");
    // Inside a macro: the expansion's lists point at the template
    run(&in, "(define-macro quoted-template (lambda ()\n  `(quote\n    (p q))))");
    ck_assert_str_eq(run_repr(&in, "(%source-position (quoted-template))"), "(3 5)");
    interp_free(&in);
}
END_TEST

// ---- Panic locations -----------------------------------------------------------

START_TEST(test_panic_location_plain)
{
    Interp in; interp_init(&in);
    ck_assert_panic_at(&in, NULL, "(print 1)\n  (car 5)", "car expects a list, but got 5",
                       "  at <string>:2:3");
    // The innermost form: an argument, not the call around it
    ck_assert_panic_at(&in, NULL, "(+ 1\n   (car 5))", "car expects a list, but got 5",
                       "  at <string>:2:4");
    // After an argument evaluated fine, the call is blamed again
    ck_assert_panic_at(&in, NULL, "(+ (car '(1))\n   \"a\")", "+ expects numbers, but got \"a\"",
                       "  at <string>:1:1");
    // An undefined variable is reported at the symbol itself
    ck_assert_panic_at(&in, NULL, "(list 1\n      nope)", "undefined variable: `nope`",
                       "  at <string>:2:7");
    ck_assert_panic_at(&in, "file.lyra", "\n(car 5)", "car expects a list, but got 5",
                       "  at file.lyra:2:1");
    // Explicit panics too
    ck_assert_panic_at(&in, NULL, " (panic \"boom\")", "boom", "  at <string>:1:2");
    interp_free(&in);
}
END_TEST

START_TEST(test_panic_location_in_function_bodies)
{
    Interp in; interp_init(&in);
    // A user function's body: where the failing form is, not the call
    ck_assert_panic_at(&in, NULL, "(fn f (x)\n  (car x))\n(f 5)", "car expects a list, but got 5",
                       "  at <string>:2:3");
    // A prelude function has no positions: the user's call is blamed
    ck_assert_panic_at(&in, NULL, "(define xs (list 1 2))\n(map xs car)", "car expects a list, but got 1",
                       "  at <string>:2:1");
    // Tail calls into unpositioned code keep the caller's position
    ck_assert_panic_at(&in, NULL, "(define g (%eval (list 'lambda '(x) (list 'car 'x)) (%make-eval-env)))\n  (g 5)",
                       "car expects a list, but got 5", "  at <string>:2:3");
    // Arity errors are the call's
    ck_assert_panic_at(&in, NULL, "(fn h (a b) a)\n(h\n 1)", "wrong number of arguments: expected 2, but got 1",
                       "  at <string>:2:1");
    interp_free(&in);
}
END_TEST

START_TEST(test_panic_location_in_macro_expansions)
{
    Interp in; interp_init(&in);
    run(&in,
        "(define-macro add-one (lambda (x)\n"     // 1
        "  # adds one\n"                          // 2
        "  `(+ ,x one)))\n"                       // 3
        "(define-macro twice-add-one (lambda (x)\n"
        "  `(begin\n"                             // 5
        "     (add-one ,x)\n"                     // 6
        "     (add-one ,x))))\n"
        "(define-macro second-of (lambda (form)\n"
        "  (car (cdr form))))\n"                  // 9
        "(define-macro call-built (lambda ()\n"
        "  (list 'undefined-fn 1)))\n"
        "(define-macro wrap (lambda (x)\n"
        "  `(begin ,x)))\n"
        "(define-macro also-wrap (lambda (x)\n"
        "  `(wrap ,x)))\n");                      // 15

    // The template's position, then the call
    ck_assert_panic_at(&in, NULL, "\n(add-one 5)", "undefined variable: `one`",
                       "  at <string>:3:10\n"
                       "  in expansion of `add-one` at <string>:2:1");
    // Nested: every expansion, innermost first
    ck_assert_panic_at(&in, NULL, "(twice-add-one 5)", "undefined variable: `one`",
                       "  at <string>:3:10\n"
                       "  in expansion of `add-one` at <string>:6:6\n"
                       "  in expansion of `twice-add-one` at <string>:1:1");
    // The transformer itself fails
    ck_assert_panic_at(&in, NULL, "\n\n(second-of 5)", "cdr expects a list, but got 5",
                       "  at <string>:9:8\n"
                       "  while expanding `second-of` at <string>:3:1");
    // An expansion built with `list` has no positions: the call site
    ck_assert_panic_at(&in, NULL, "  (call-built)", "undefined variable used as function/macro: `undefined-fn`",
                       "  at <string>:1:3\n"
                       "  in expansion of `call-built` at <string>:1:3");
    // An error in the caller's own argument keeps the argument's position
    ck_assert_panic_at(&in, NULL, "(wrap\n  (car 5))", "car expects a list, but got 5",
                       "  at <string>:2:3");
    ck_assert_panic_at(&in, NULL, "(also-wrap\n  (car 5))", "car expects a list, but got 5",
                       "  at <string>:2:3");
    // `let` is a special form: no expansion between the user and the error
    ck_assert_panic_at(&in, NULL, "(let ((x 1))\n  (car x))", "car expects a list, but got 1",
                       "  at <string>:2:3");
    // A prelude macro (no positions) falls back to the user's call
    ck_assert_panic_at(&in, NULL, "\n (fn)", "wrong number of arguments: expected at least 2, but got 0",
                       "  at <string>:2:2\n"
                       "  while expanding `fn` at <string>:2:2");
    // The expanded code reports the same location the second time
    run(&in, "(fn call-it () (add-one 1))");
    ck_assert_panic_at(&in, NULL, "(call-it)", "undefined variable: `one`",
                       "  at <string>:3:10\n"
                       "  in expansion of `add-one` at <string>:1:16");
    ck_assert_panic_at(&in, NULL, "(call-it)", "undefined variable: `one`",
                       "  at <string>:3:10\n"
                       "  in expansion of `add-one` at <string>:1:16");
    interp_free(&in);
}
END_TEST

// The call-site fallback must not stamp shared values in place: the first
// call's position would stick to them and be reported for every later one
// (#266 review).
START_TEST(test_fallback_does_not_stamp_shared_values)
{
    Interp in; interp_init(&in);
    // A macro returning a list held in a global (built at run time, so
    // without a position), called at two places
    run(&in, "(define code (list 'car 5))\n(define-macro from-global (lambda () code))");
    ck_assert_panic_at(&in, NULL, "(from-global)", "car expects a list, but got 5",
                       "  at <string>:1:1\n"
                       "  in expansion of `from-global` at <string>:1:1");
    ck_assert_panic_at(&in, NULL, "\n\n  (from-global)", "car expects a list, but got 5",
                       "  at <string>:3:3\n"
                       "  in expansion of `from-global` at <string>:3:3");
    ck_assert_str_eq(run_repr(&in, "(%source-position code)"), "()");

    // `fn`'s template symbols (the prelude has no positions) are shared by
    // every expansion: each expansion's `lambda` has its own call's position
    run(&in, "(define e1 (expand-macro '(fn x () 1)))");
    run(&in, "\n\n(define e2 (expand-macro '(fn y () 2)))");
    ck_assert_str_eq(run_repr(&in, "(%source-position (car (car (car (cdr (cdr e1))))))"), "(1 27)");
    ck_assert_str_eq(run_repr(&in, "(%source-position (car (car (car (cdr (cdr e2))))))"), "(3 27)");
    ck_assert_str_eq(run_repr(&in, "(car (car (car (cdr (cdr e2)))))"), "lambda");
    // The user's own parts keep theirs
    ck_assert_str_eq(run_repr(&in, "(%source-position (car (cdr e2)))"), "(3 31)");
    interp_free(&in);
}
END_TEST

START_TEST(test_long_expansion_chains_are_cut)
{
    Interp in; interp_init(&in);
    // Each expansion expands to the next call, 40 deep, and the last to an
    // undefined symbol written in the template
    run(&in, "(define-macro deep (lambda (n)\n"
             "  (if (= n 0) `undefined-thing `(deep ,(- n 1)))))");
    ck_assert(source_panics(&in, NULL, "(deep 40)"));
    ck_assert_str_eq(panic_message(), "undefined variable: `undefined-thing`");
    const char *loc = panic_location();
    const char *start = "  at <string>:2:16\n  in expansion of `deep` at <string>:2:33\n";
    ck_assert_msg(strncmp(loc, start, strlen(start)) == 0, "unexpected location: %s", loc);
    ck_assert_msg(strstr(loc, "\n  ... and 9 more expansions") != NULL, "chain not cut: %s", loc);
    ck_assert_msg(strstr(loc, "<string>:1:1") == NULL, "outermost call shown: %s", loc);
    interp_free(&in);
}
END_TEST

// The count is right even when long names leave no room for 32 lines.
START_TEST(test_long_names_are_counted)
{
    Interp in; interp_init(&in);
    const char *name = "a-macro-with-a-name-that-is-sixty-letters-long-from-end-to-end";
    char src[512];
    snprintf(src, sizeof src, "(define-macro %s (lambda (n)\n"
             "  (if (= n 0) `undefined-thing `(%s ,(- n 1)))))", name, name);
    run(&in, src);
    snprintf(src, sizeof src, "(%s 40)", name);
    ck_assert(source_panics(&in, NULL, src));
    const char *loc = panic_location();
    int listed = 0;
    for (const char *p = loc; (p = strstr(p, "in expansion of")) != NULL; p++) listed++;
    ck_assert_int_lt(listed, 32);
    char count[64];
    snprintf(count, sizeof count, "\n  ... and %d more expansions", 41 - listed);
    ck_assert_msg(strstr(loc, count) != NULL, "%d listed: %s", listed, loc);
    interp_free(&in);
}
END_TEST

START_TEST(test_location_state_is_restored)
{
    Interp in; interp_init(&in);
    // A panic inside a transformer leaves no "while expanding" behind
    run(&in, "(define-macro bad (lambda () (car 5)))");
    ck_assert(source_panics(&in, NULL, "(bad)"));
    ck_assert_uint_eq(srcpos_expanding, 0);
    ck_assert_uint_eq(srcpos_current.pos, 0);
    // Code without positions then panics with no location at all
    Value *form = NIL;
    GC_ROOT(&in.gc, form);
    const char *text = "(car 5)";
    ParseSource src;
    parse_source_init(&src, text, strlen(text));
    src.positions = false;
    form = parse_next(&in.gc, &src, NULL, NULL);
    PanicHandler handler;
    panic_push(&handler, &in.gc);
    volatile bool panicked = false;
    if (setjmp(handler.env) == 0) {
        eval_top_level(&in.gc, in.global, form);
        panic_pop(&handler);
    } else {
        panicked = true;
    }
    ck_assert(panicked);
    ck_assert_str_eq(panic_location(), "");
    // A successful evaluation restores the position too
    run(&in, "(+ 1 2)");
    ck_assert_uint_eq(srcpos_current.pos, 0);
    interp_free(&in);
}
END_TEST

// ---- Where code comes from: %eval, %eval-string --------------------------------

START_TEST(test_eval_keeps_positions)
{
    Interp in; interp_init(&in);
    // %eval's copy of the form keeps its positions
    ck_assert_panic_at(&in, NULL, "(define env (%make-eval-env))\n(%eval (read \"\\n\\n   (car 5)\") env)",
                       "car expects a list, but got 5", "  at <string>:3:4");
    // %eval-string's code, named
    ck_assert_panic_at(&in, NULL, "(%eval-string \"(print 1)\\n (car 5)\" \"mod/x.lyra\")",
                       "car expects a list, but got 5", "  at mod/x.lyra:2:2");
    ck_assert(source_panics(&in, NULL, "(%eval-string \"1\" 2)"));
    ck_assert_str_eq(panic_message(), "%eval-string expects a string source name, but got 2");
    interp_free(&in);
}
END_TEST

START_TEST(test_expansion_table_is_bounded)
{
    Interp in; interp_init(&in);
    run(&in, "(define-macro m (lambda (x) `(+ ,x 1)))\n"
             "(define env (%make-eval-env))\n"
             "(%eval '(define-macro m (lambda (x) `(+ ,x 1))) env)\n"
             "(define form '(m 2))\n"
             "(fn loop-eval (n) (if (= n 0) nil (begin (%eval form env) (loop-eval (- n 1)))))\n"
             "(fn loop-read (n) (if (= n 0) nil (begin (%eval (read \"(m 3)\") env) (loop-read (- n 1)))))\n"
             "(loop-eval 1)\n"
             "(loop-read 1)\n");
    // Each %eval expands the form again: the same call site
    // finds the same record
    size_t before = srcpos_expansion_count();
    run(&in, "(loop-eval 200)");
    run(&in, "(loop-read 200)");
    ck_assert_uint_eq(srcpos_expansion_count(), before);
    // A new call site is a new record. (Not at line 1, column 1: that is
    // where `(m 3)` is in its string, and unnamed sources share positions,
    // so it would find that record, which says the same thing.)
    run(&in, "\n(m 4)");
    ck_assert_uint_eq(srcpos_expansion_count(), before + 1);
    interp_free(&in);
}
END_TEST

// A macro that expands into another call of itself (a loop macro) opens
// each expansion inside the previous one. Each would be a new record,
// growing the table by one per iteration for the life of the process (#288);
// the chain cap makes the records repeat. Returns how many records `n`
// iterations added, run from a new call site (after `line` newlines). The
// loop stops at expansion time: every call is expanded before the code runs
// (#167), so one whose loop stops only at run time never stops expanding
// (test_runtime_loop_macro_never_stops_expanding).
static size_t loop_macro_records(Interp *in, long n, int line) {
    // The counter is carried in the expansion: `define` can't rebind it (#121)
    run(in, "(define-macro my-loop (lambda (i n)\n"
            "  (if (< i n) `(my-loop ,(+ i 1) ,n) i)))");
    char src[200];
    memset(src, '\n', (size_t)line);
    snprintf(src + line, sizeof src - (size_t)line, "(my-loop 0 %ld)", n);
    size_t before = srcpos_expansion_count();
    char expected[32];
    snprintf(expected, sizeof expected, "%ld", n);
    ck_assert_str_eq(run_repr(in, src), expected);
    return srcpos_expansion_count() - before;
}

#ifdef LYRA_GC_STRESS
#define LOOP_ITERATIONS (SRCPOS_EXPANSION_DEPTH_MAX + 50)
#else
#define LOOP_ITERATIONS (SRCPOS_EXPANSION_DEPTH_MAX * 8)
#endif

// A full chain holds SRCPOS_EXPANSION_DEPTH_MAX records, and its trimmed
// copies as many again.
#define LOOP_RECORDS_MAX (2 * SRCPOS_EXPANSION_DEPTH_MAX)

START_TEST(test_self_reexpanding_macro_is_bounded)
{
    Interp in; interp_init(&in);
    size_t once = loop_macro_records(&in, LOOP_ITERATIONS, 1);
    size_t twice = loop_macro_records(&in, 2 * LOOP_ITERATIONS, 2);
    ck_assert_uint_le(once, LOOP_RECORDS_MAX);
    // Twice as many iterations add no more records than the first run did
    // (fewer: the trimmed chains no longer depend on the outermost call, so
    // the second run finds the first's)
    ck_assert_uint_le(twice, once);

    // The degenerate loop, bounded by a counter so it ends
    run(&in, "(define-macro count-down (lambda (n) (if (= n 0) nil `(count-down ,(- n 1)))))");
    size_t before = srcpos_expansion_count();
    char loop[64];
    snprintf(loop, sizeof loop, "\n\n\n(count-down %d)", LOOP_ITERATIONS);
    run(&in, loop);
    ck_assert_uint_le(srcpos_expansion_count() - before, LOOP_RECORDS_MAX);
    interp_free(&in);
}
END_TEST

// A loop macro whose loop stops only at run time, in the branch of an `if`
// the expansion contains, worked when macros were expanded on first run.
// Now every call is expanded before the code runs (#167), so its expansion
// never ends: the stack guard stops it, with the expansion chain.
START_TEST(test_runtime_loop_macro_never_stops_expanding)
{
    Interp in; interp_init(&in);
    run(&in, "(define-macro run-loop (lambda (i n)\n"
             "  `(if (< ,i ,n) (begin ,i (run-loop ,(+ i 1) ,n)) ,i)))");
    // A 64 KiB stack budget reaches the guard quickly: using up the real
    // stack (8 MiB on Linux) takes over an hour under GC stress, where every
    // allocation marks the heap the expansion keeps growing. (The guard
    // trips below stack_guard_limit, so raising the limit to just under this
    // frame shrinks the stack it allows.)
    uintptr_t saved_limit = exec_context_current()->stack_guard_limit;
    char probe;
    exec_context_current()->stack_guard_limit = STACK_POSITION(probe) - 64 * 1024;
    bool panicked = source_panics(&in, NULL, "(fn f () (run-loop 0 3))");
    exec_context_current()->stack_guard_limit = saved_limit;
    ck_assert(panicked);
    ck_assert_str_eq(panic_message(), "stack overflow: recursion too deep");
    ck_assert_msg(strstr(panic_location(), "while expanding `run-loop`") != NULL, "%s", panic_location());
    interp_free(&in);
}
END_TEST

// The #288 reproduction: 300,000 iterations, which before the cap added
// 300,000 records (about 35 MB).
START_TEST(test_long_loop_macro_is_bounded)
{
    Interp in; interp_init(&in);
#ifdef LYRA_GC_STRESS
    long n = 3000;
#else
    long n = 300000;
#endif
    ck_assert_uint_le(loop_macro_records(&in, n, 1), LOOP_RECORDS_MAX);
    interp_free(&in);
}
END_TEST

// The location of the panic from `(ping n)`, ping and pong calling each other
// n + 1 expansions deep: the innermost 32 expansions are exact however long
// the chain, and the count says "at least" once the chain was cut.
static void check_ping_pong_location(Interp *in, int n, const char *last_line) {
    char src[32];
    snprintf(src, sizeof src, "(ping %d)", n);
    ck_assert(source_panics(in, NULL, src));
    ck_assert_str_eq(panic_message(), "undefined variable: `undefined-thing`");
    char expected[4096];
    size_t len = (size_t)snprintf(expected, sizeof expected, "  at <string>:%d:16", n % 2 == 0 ? 2 : 4);
    // The innermost expansion is ping's if n is even, called from pong's
    // template (line 4), whose expansion was called from ping's (line 2)
    for (int k = 0; k < 32; k++) {
        bool ping = (n - k) % 2 == 0;
        len += (size_t)snprintf(expected + len, sizeof expected - len,
                                "\n  in expansion of `%s` at <string>:%d:33",
                                ping ? "ping" : "pong", ping ? 4 : 2);
    }
    snprintf(expected + len, sizeof expected - len, "\n  %s", last_line);
    ck_assert_str_eq(panic_location(), expected);
}

START_TEST(test_capped_chains_keep_the_innermost_lines)
{
    Interp in; interp_init(&in);
    run(&in, "(define-macro ping (lambda (n)\n"
             "  (if (= n 0) `undefined-thing `(pong ,(- n 1)))))\n"
             "(define-macro pong (lambda (n)\n"
             "  (if (= n 0) `undefined-thing `(ping ,(- n 1)))))");
    ck_assert_int_eq(SRCPOS_EXPANSION_DEPTH_MAX, 256);  // the counts below
    // A full chain is still exact
    check_ping_pong_location(&in, 255, "... and 224 more expansions");
    // One more and the outermost record is dropped
    check_ping_pong_location(&in, 256, "... and at least 225 more expansions");
    check_ping_pong_location(&in, 300, "... and at least 225 more expansions");
    check_ping_pong_location(&in, 301, "... and at least 225 more expansions");
    interp_free(&in);
}
END_TEST

START_TEST(test_positions_survive_collections)
{
    Interp in; interp_init(&in);
    // Read, expand and collect repeatedly; positions must still be right
    run(&in, "(define-macro add-one (lambda (x)\n  `(+ ,x one)))\n"
             "(fn build (n acc) (if (= n 0) acc (build (- n 1) (cons (read \"\\n (a b)\") acc))))\n"
             "(define forms (build 50 nil))");
    gc_collect(&in.gc, in.global);
    ck_assert_str_eq(run_repr(&in, "(%source-position (car (cdr forms)))"), "(2 2)");
    gc_collect(&in.gc, in.global);
    ck_assert_panic_at(&in, NULL, "(add-one 1)", "undefined variable: `one`",
                       "  at <string>:2:10\n  in expansion of `add-one` at <string>:1:1");
    interp_free(&in);
}
END_TEST

static Suite *srcpos_suite(void) {
    Suite *s = suite_create("SourcePositions");
    TCase *tc = tcase_create("SourcePositions");
    tcase_set_timeout(tc, 300);
    tcase_add_test(tc, test_reader_stamps_every_value);
    tcase_add_test(tc, test_reader_positions_can_be_off_and_named);
    tcase_add_test(tc, test_position_packing);
    tcase_add_test(tc, test_statics_never_get_a_position);
    tcase_add_test(tc, test_source_position_intrinsic);
    tcase_add_test(tc, test_positions_are_not_part_of_a_value);
    tcase_add_test(tc, test_quasiquote_output_has_template_positions);
    tcase_add_test(tc, test_panic_location_plain);
    tcase_add_test(tc, test_panic_location_in_function_bodies);
    tcase_add_test(tc, test_panic_location_in_macro_expansions);
    tcase_add_test(tc, test_fallback_does_not_stamp_shared_values);
    tcase_add_test(tc, test_long_expansion_chains_are_cut);
    tcase_add_test(tc, test_long_names_are_counted);
    tcase_add_test(tc, test_location_state_is_restored);
    tcase_add_test(tc, test_eval_keeps_positions);
    tcase_add_test(tc, test_expansion_table_is_bounded);
    tcase_add_test(tc, test_positions_survive_collections);
    tcase_add_test(tc, test_runtime_loop_macro_never_stops_expanding);
    tcase_add_test(tc, test_self_reexpanding_macro_is_bounded);
    tcase_add_test(tc, test_capped_chains_keep_the_innermost_lines);
    suite_add_tcase(s, tc);

    TCase *tc_heavy = tcase_create("SourcePositionsHeavy");
    tcase_set_tags(tc_heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(tc_heavy, 900);
    tcase_add_test(tc_heavy, test_long_loop_macro_is_bounded);
    suite_add_tcase(s, tc_heavy);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(srcpos_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
