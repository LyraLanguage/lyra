// Reading fields with a dot (#479): the reader's side in src/reader/parser.c, the
// special form `.` in src/builtins/intrinsics_field.c.
//
// Covers what every kind of text with a dot reads as, and the errors, each with
// its exact position; the positions of a field read's parts; that `p.x` and `.x`
// agree with `(get p 'x)`; the errors when one runs, which underline the field;
// that no binding form takes a name with a dot, each at the name; calls, which
// are an error until #480; macros, which can take field reads apart and build
// them, and can't be made to mean another `.`; and that a symbol with a dot in its
// name prints so that it reads back.
//
// The reader's fuzz tests have a model of the same rules, and the exact text of
// the errors is in tests/errors.
#include <check.h>
#include <stdbool.h>
#include <stdio.h>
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
#include "types/srcpos.h"
#include "types/value.h"

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

#define DEFINITIONS                                                   \
    "(type Point (Point x y) (deriving Eq Repr)) (type Box (Box f)) " \
    "(define p (Point 1 (Point 2 3))) (define points (list (Point 1 2) (Point 3 4)))"

static const char *run(Interp *in, const char *src, bool *panicked);

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);
    GC_ROOT(&in->gc, in->global);
    bool panicked;
    const char *got = run(in, DEFINITIONS, &panicked);
    ck_assert_msg(!panicked, "%s", got);
}

// Run each form of `src` and return the last value's repr, or the panic's message.
static const char *run(Interp *in, const char *src, bool *panicked) {
    static char out[2048];
    size_t roots = gc_root_depth(&in->gc);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        ParseSource ps;
        parse_source_init(&ps, src, strlen(src));
        ParseStatus status;
        Value *result = NIL, *form;
        while ((form = parse_next(&in->gc, &ps, &status, NULL)) != NULL) {
            result = eval_top_level(&in->gc, in->global, form);
        }
        ck_assert_msg(status == PARSE_EOF, "%s doesn't read", src);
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

static void assert_gives(Interp *in, const char *src, const char *expected) {
    bool panicked;
    const char *got = run(in, src, &panicked);
    ck_assert_msg(!panicked && strcmp(got, expected) == 0, "%s gave %s, expected %s", src, got, expected);
}

// `location` is panic_location()'s text after "  at <string>:".
static void assert_panics(Interp *in, const char *src, const char *message, const char *location) {
    bool panicked;
    const char *got = run(in, src, &panicked);
    ck_assert_msg(panicked, "expected a panic from %s, got %s", src, got);
    ck_assert_msg(strcmp(got, message) == 0, "%s panicked with \"%s\", expected \"%s\"", src, got, message);
    const char *at = panic_location();
    const char *prefix = "  at <string>:";
    ck_assert_msg(strncmp(at, prefix, strlen(prefix)) == 0 && strcmp(at + strlen(prefix), location) == 0,
                  "%s panicked \"%s\", expected it at %s", src, at, location);
}

// ---- the reader ----

START_TEST(test_reads_as)
{
    static const char *const cases[][2] = {
        {"a.b", "(. a b)"}, {"a.b.c", "(. a b c)"}, {".b", "(. b)"}, {"(f x).b", "(. (f x) b)"},
        {"(f).b.c", "(. (f) b c)"}, {"((f).a).b", "(. ((. (f) a)) b)"}, {"().b", "(. () b)"}, {"\"s\".b", "(. \"s\" b)"},
        {"@\"a b\".c", "(. @\"a b\" c)"}, {"@\"nil\".c", "(. @\"nil\" c)"}, {"@\"a.b\".c", "(. @\"a.b\" c)"},
        // The name is any plain symbol
        {"a.b?", "(. a b?)"}, {"a.*", "(. a *)"}, {"a.-", "(. a -)"}, {"a.<=", "(. a <=)"}, {"a.b'c", "(. a b'c)"},
        {"-.b", "(. - b)"}, {"a'.b", "(. a' b)"}, {"a.nile", "(. a nile)"}, {"missing.b", "(. missing b)"},
        {"\xc3\xa9.\xc3\xa9", "(. \xc3\xa9 \xc3\xa9)"},
        // A prefix covers all of it
        {"'a.b", "(quote (. a b))"}, {"'.b", "(quote (. b))"}, {"'(a).b", "(quote (. (a) b))"}, {"`(,a.b)", "(quasiquote ((unquote (. a b))))"},
        {",@a.b.c", "(unquote-splicing (. a b c))"}, {"*a.b", "(%spread (. a b))"}, {"*.b", "(%spread (. b))"},
        // Alone, the dot is a symbol
        {".", "."}, {"'.", "(quote .)"}, {"(a . b)", "(a . b)"}, {"(. a b)", "(. a b)"}, {"(.)", "(.)"},
        // What ends a name ends a field's
        {"(a.b)", "((. a b))"}, {"(a.b(c).d)", "((. a b) (. (c) d))"}, {"(a.b\"s\".c)", "((. a b) (. \"s\" c))"},
        {"(a.b#c\n)", "((. a b))"}, {"((a) .b)", "((a) (. b))"}, {"((a)\n.b)", "((a) (. b))"}, {"(a .b)", "(a (. b))"},
        // A number's dot is its own
        {"1.5", "1.5"}, {"1.", "1.0"}, {"(1. 5)", "(1.0 5)"}, {"-1.5", "-1.5"}, {"(1 .b)", "(1 (. b))"}, {"a1.b", "(. a1 b)"},
        {"+5", "+5"}, {"+5.b", "(. +5 b)"},
        // In a string or a comment it is nothing
        {"\"a.b\"", "\"a.b\""}, {"a# x.1\n", "a"},
    };
    GC gc;
    gc_init(&gc);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        ParseSource ps;
        parse_source_init(&ps, cases[i][0], strlen(cases[i][0]));
        ParseStatus status;
        Value *form = parse_next(&gc, &ps, &status, NULL);
        ck_assert_msg(form != NULL, "%s doesn't read", cases[i][0]);
        const char *got = utstring_body(repr(&gc, form));
        ck_assert_msg(strcmp(got, cases[i][1]) == 0, "%s reads as %s, expected %s", cases[i][0], got, cases[i][1]);
        ck_assert_msg(parse_next(&gc, &ps, &status, NULL) == NULL && status == PARSE_EOF, "more than one form in %s", cases[i][0]);
    }
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_syntax_errors)
{
    static const struct { const char *src, *kind; size_t line, column; } cases[] = {
        {"a.", "misplaced-dot", 1, 2}, {"(a.)", "misplaced-dot", 1, 3}, {"a. b", "misplaced-dot", 1, 2},
        {"a.b.", "misplaced-dot", 1, 4}, {"(f x).", "misplaced-dot", 1, 6}, {"\"s\".", "misplaced-dot", 1, 4},
        {"().", "misplaced-dot", 1, 3}, {"a.(f)", "misplaced-dot", 1, 2}, {"a.\"s\"", "misplaced-dot", 1, 2},
        {"a.#c", "misplaced-dot", 1, 2}, {"a..b", "misplaced-dot", 1, 2}, {"..", "misplaced-dot", 1, 1},
        {"...", "misplaced-dot", 1, 1}, {"..b", "misplaced-dot", 1, 1}, {"a.b..c", "misplaced-dot", 1, 4},
        {"x.1", "field-name", 1, 3}, {"(f).5", "field-name", 1, 5}, {"x.1.5", "field-name", 1, 3},
        {"x.-5", "field-name", 1, 3}, {"x.nil", "field-name", 1, 3}, {"x.true.b", "field-name", 1, 3},
        {"x.nan", "field-name", 1, 3}, {"x.,b", "field-name", 1, 3}, {"x.'b", "field-name", 1, 3},
        {"x.*b", "field-name", 1, 3}, {"x.<b", "field-name", 1, 3}, {"x.@\"b\"", "field-name", 1, 3},
        {"(a\n  x.1)", "field-name", 2, 5}, {"'x.1", "field-name", 1, 4},
        {".a.b", "nested-field-function", 1, 3}, {"'.a.b.c", "nested-field-function", 1, 4},
        {"nil.x", "literal-field", 1, 1}, {"inf.0", "literal-field", 1, 1}, {"-inf.x", "literal-field", 1, 1},
        {"'true.x", "literal-field", 1, 2},
        {".5", "malformed-number", 1, 1}, {"-.5", "malformed-number", 1, 1}, {"(+ 1 +.5)", "malformed-number", 1, 6},
        {".5x", "malformed-number", 1, 1}, {"1.x", "malformed-number", 1, 1}, {"1.5.x", "malformed-number", 1, 1},
        {"0x1F.x", "malformed-number", 1, 1},
    };
    GC gc;
    gc_init(&gc);
    static Diagnostic error;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        ParseSource ps;
        parse_source_init(&ps, cases[i].src, strlen(cases[i].src));
        ParseStatus status;
        Value *form = parse_next(&gc, &ps, &status, &error);
        ck_assert_msg(form == NULL && status == PARSE_ERROR, "%s should be a syntax error", cases[i].src);
        ck_assert_msg(strcmp(error.kind, cases[i].kind) == 0 && error.line == cases[i].line && error.column == cases[i].column,
                      "%s is a %s at %zu:%zu, expected a %s at %zu:%zu", cases[i].src, error.kind, error.line, error.column,
                      cases[i].kind, cases[i].line, cases[i].column);
    }
    gc_free_all(&gc);
}
END_TEST

static void assert_at(Value *v, size_t line, size_t column) {
    SrcLoc loc = srcpos_of(v);
    ck_assert_msg(srcpos_line(loc.pos) == line && srcpos_column(loc.pos) == column, "at %zu:%zu, expected %zu:%zu",
                  (size_t)srcpos_line(loc.pos), (size_t)srcpos_column(loc.pos), line, column);
}

START_TEST(test_positions)
{
    GC gc;
    gc_init(&gc);
    // The list and its `.` are at the first dot, everything else at itself
    Value *read = parse(&gc, "\n  '(f x).bc.d");
    ck_assert_ptr_nonnull(read);
    assert_at(read, 2, 3);
    Value *form = list_index(read, 1);
    assert_at(form, 2, 9);
    assert_at(list_index(form, 0), 2, 9);
    assert_at(list_index(form, 1), 2, 4);
    assert_at(list_index(form, 2), 2, 10);
    assert_at(list_index(form, 3), 2, 13);
    form = parse(&gc, " .x");
    assert_at(form, 1, 2);
    assert_at(list_index(form, 1), 1, 3);
    gc_free_all(&gc);
}
END_TEST

// Symbols with a dot in them, which only `symbol` and `@"..."` make
START_TEST(test_symbols_with_dots)
{
    Interp in; interp_init(&in);
    assert_gives(&in, "(symbol \"a.b\")", "@\"a.b\"");
    assert_gives(&in, "(list (symbol \".b\") (symbol \"a.\") (symbol \"..\") (symbol \".\") (symbol \".5\"))",
                 "(@\".b\" @\"a.\" @\"..\" . @\".5\")");
    assert_gives(&in, "(= '@\"a.b\" (read (repr (symbol \"a.b\"))))", "true");
    assert_gives(&in, "(= 'a.b '@\"a.b\")", "false");
    assert_gives(&in, "(= (read (repr 'a.b.c)) 'a.b.c)", "true");
    // Such a name can still be bound, and read
    assert_gives(&in, "(let ((@\"a.b\" 5)) @\"a.b\")", "5");
    gc_free_all(&in.gc);
}
END_TEST

// ---- reading fields ----

START_TEST(test_read_field)
{
    Interp in; interp_init(&in);
    assert_gives(&in, "p.x", "1");
    assert_gives(&in, "p.y", "(Point 2 3)");
    assert_gives(&in, "p.y.x", "2");
    assert_gives(&in, "(. p y x)", "2");
    assert_gives(&in, "(. (. p y) x)", "2");
    assert_gives(&in, "(= p.x (get p 'x))", "true");
    assert_gives(&in, "(Point 7 8).y", "8");
    assert_gives(&in, "(let ((q p)) (+ q.x q.y.x))", "3");
    assert_gives(&in, "((lambda (q) q.y.y) p)", "3");
    assert_gives(&in, "(if (= p.x 1) p.y.x 0)", "2");
    assert_gives(&in, "(let ((b (Box points))) (list *b.f 5))", "((Point 1 2) (Point 3 4) 5)");
    assert_gives(&in, "`(,p.x ,@(list p.y.x))", "(1 2)");
    assert_gives(&in, "(match 2 (,p.x \"one\") (,p.y.x \"two\"))", "\"two\"");
    assert_gives(&in, "(match '(. a b) ('a.b 1) (_ 2))", "1");
    // A field called as a name that is something else
    assert_gives(&in, "(type Odd (Odd if car missing)) (let ((o (Odd 1 2 3))) (list o.if o.car o.missing))", "(1 2 3)");
    assert_gives(&in, "(let ((x 'y)) p.x)", "1");  // never evaluated
    gc_free_all(&in.gc);
}
END_TEST

START_TEST(test_reader_function)
{
    Interp in; interp_init(&in);
    assert_gives(&in, "(map .x points)", "(1 3)");
    assert_gives(&in, "(.x p)", "1");
    assert_gives(&in, "((. x) p)", "1");
    assert_gives(&in, "(apply .x (list p))", "1");
    assert_gives(&in, "(.x (.y p))", "2");
    assert_gives(&in, "(let ((f .y)) (map f points))", "(2 4)");
    assert_gives(&in, "(list (is-function .x) .x)", "(true <function>)");
    assert_gives(&in, "(let ((b (Box car))) ((.f b) '(1 2)))", "1");
    assert_gives(&in, "(match .x (f (f p)))", "1");
    assert_panics(&in, "(.x)", "`.x` expects exactly 1 argument, but got 0", "1:1");
    assert_panics(&in, "(.x p p)", "`.x` expects exactly 1 argument, but got 2", "1:1");
    // Reported at the field, also from a function of the prelude
    assert_panics(&in, "(map .z points)", "`Point` has no field `z` (it has `x`, `y`)", "1:7");
    assert_panics(&in, "(list 1\n (.x 5))", "`.x` expects a value of a type defined with `type`, but got 5", "2:4");
    // The caller's own position is back afterwards
    assert_panics(&in, "(let ((f .x))\n  (+ (f p) (car 5)))", "car expects a list, but got 5", "2:12");
    gc_free_all(&in.gc);
}
END_TEST

#define NOT_ONE(text) " expects a value of a type defined with `type`, but got " text

START_TEST(test_missing_fields)
{
    Interp in; interp_init(&in);
    assert_panics(&in, "p.z", "`Point` has no field `z` (it has `x`, `y`)", "1:3");
    assert_panics(&in, "(+ 1 p.y.z)", "`Point` has no field `z` (it has `x`, `y`)", "1:10");
    assert_panics(&in, "(type Light (Red)) (Red).x", "`Red` has no field `x` (it has no fields)", "1:26");
    assert_panics(&in, "p.@x", "`Point` has no field `@x` (it has `x`, `y`)", "1:3");
    // Not a value that has fields. A dict has keys, which `get` reads
    assert_panics(&in, "p.x.y", "`.y`" NOT_ONE("1"), "1:5");
    assert_gives(&in, "'(1 2).x", "(. (1 2) x)");  // quoted, with its field
    assert_panics(&in, "().x", "`.x`" NOT_ONE("()"), "1:4");
    assert_panics(&in, "\"s\".x", "`.x`" NOT_ONE("\"s\""), "1:5");
    assert_panics(&in, "(dict ('x 1)).x", "`.x`" NOT_ONE("(dict ('x 1))"), "1:15");
    ck_assert_str_eq(panic_diagnostic()->hint, "to read a key of a dict, write `(get dict 'x)`");
    assert_panics(&in, "car.x", "`.x`" NOT_ONE("<intrinsic>"), "1:5");
    // The value itself
    assert_panics(&in, "(list 1 zz.x)", "undefined variable: `zz`", "1:9");
    assert_panics(&in, "(car 5).x", "car expects a list, but got 5", "1:1");
    gc_free_all(&in.gc);
}
END_TEST

// The form written out, where the reader's checks don't help
START_TEST(test_malformed_forms)
{
    Interp in; interp_init(&in);
    assert_panics(&in, "(.)", "`.` expects a value and the name of a field, but got 0 arguments", "1:1");
    assert_panics(&in, "(. p \"x\")", "`.` expects the name of a field, a symbol, but got \"x\"", "1:6");
    assert_panics(&in, "(. p x 'y)", "`.` expects the name of a field, a symbol, but got (quote y)", "1:8");
    assert_panics(&in, "(. 5)", "`.` expects the name of a field, a symbol, but got 5", "1:4");
    // When the code is expanded, even if it never runs
    assert_panics(&in, "(if false (. p 5) 1)", "`.` expects the name of a field, a symbol, but got 5", "1:16");
    assert_panics(&in, "(list 1 . 2)", "`.` has no value of its own", "1:9");
    gc_free_all(&in.gc);
}
END_TEST

// `(x.f a)` will call `f` (#480), so it mustn't mean anything else until then
START_TEST(test_calls)
{
    Interp in; interp_init(&in);
    assert_gives(&in, "(define box (Box car)) (.f box)", "<intrinsic>");
    assert_panics(&in, "(box.f '(1))", "a call can't start with a field read, such as `value.f`", "1:1");
    assert_panics(&in, "(list (box.f))", "a call can't start with a field read, such as `value.f`", "1:7");
    assert_panics(&in, "(if false (p.y.x 1) 1)", "a call can't start with a field read, such as `value.x`", "1:11");
    assert_panics(&in, "((Box car).f '(1))", "a call can't start with a field read, such as `value.f`", "1:1");
    assert_gives(&in, "((.f box) '(1))", "1");
    assert_gives(&in, "'(p.x 1)", "((. p x) 1)");  // data
    gc_free_all(&in.gc);
}
END_TEST

// ---- binding ----

START_TEST(test_names_being_defined)
{
    static const struct { const char *src, *at; } cases[] = {
        {"(define a.b 1)", "1:10"}, {"(define .b 1)", "1:9"}, {"(define-macro a.b (lambda () 1))", "1:16"},
        {"(define-macro .b (lambda () 1))", "1:15"}, {"(fn a.b (x) x)", "1:6"},
        {"(lambda (a.b) 1)", "1:11"}, {"(lambda (.b) 1)", "1:10"}, {"(lambda a.b 1)", "1:10"}, {"(lambda (x *a.b) 1)", "1:14"},
        {"(lambda ((x a.b)) 1)", "1:14"}, {"(fn f (a.b) 1)", "1:9"},
        {"(let ((a.b 1)) 1)", "1:9"}, {"(let ((.b 1)) 1)", "1:8"}, {"(let (((x a.b) '(1 2))) 1)", "1:12"},
        {"(match 1 (a.b 1))", "1:12"}, {"(match '(1) ((a.b) 1))", "1:16"}, {"(match p ((Point a.b y) 1))", "1:19"},
        {"(match '(1) ((*a.b) 1))", "1:17"}, {"(type A.b (C))", "1:8"}, {"(type T a.b)", "1:10"}, {"(type T (a.b x))", "1:11"},
        {"(type T (C a.b))", "1:13"}, {"(type T (C .b))", "1:12"}, {"(type T (C (a.b Int)))", "1:14"},
        {"(export a.b)", "1:10"}, {"(import \"m.lyra\" (a.b))", "1:20"},
        {"(if false (lambda (a.b) 1) 1)", "1:21"},
    };
    Interp in; interp_init(&in);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        assert_panics(&in, cases[i].src, "a name can't have a dot in it where it is defined", cases[i].at);
    }
    assert_panics(&in, "(type T (C .))", "a field can't be called `.`: that is the form that reads a field", "1:12");
    // Where a list of some other kind belongs, it isn't taken apart as one
    assert_panics(&in, "(let a.b 1)", "let expects a list of bindings, but got (. a b)", "1:7");
    assert_panics(&in, "(let (.b) 1)", "let expects each binding to be `(name value)`, but got (. b)", "1:7");
    assert_panics(&in, "(match 1 .b)", "match expects each clause to be `(pattern body ...)`, but got (. b)", "1:10");
    assert_panics(&in, "(match 1 a.b)", "match expects each clause to be `(pattern body ...)`, but got (. a b)", "1:11");
    assert_panics(&in, "(dict .b)", "dict expects `(key value)` pairs, but got (. b)", "1:1");
    assert_panics(&in, "(import \"m.lyra\" a.b)", "import expects a list of names to import, but got (. a b)", "1:1");
    gc_free_all(&in.gc);
}
END_TEST

// ---- macros ----

START_TEST(test_macros)
{
    Interp in; interp_init(&in);
    // A macro gets a field read as the list it is, and can take it apart
    assert_gives(&in, "(define-macro parts (lambda (form) (list 'quote form))) (parts a.b.c)", "(. a b c)");
    assert_gives(&in, "(define-macro last-field (lambda (form) (list 'quote (car (cdr (cdr form)))))) (last-field a.b)", "b");
    // In a template, with a value and a field from the use
    assert_gives(&in, "(define-macro x-of (lambda (e) `(. ,e x))) (list (x-of p) (x-of p.y) (x-of (Point 8 9)))", "(1 2 8)");
    assert_gives(&in, "(define-macro field (lambda (e f) `(. ,e ,f))) (list (field p x) (field p.y y))", "(1 3)");
    assert_gives(&in, "(define-macro getter (lambda (f) (list '. f))) (map (getter y) points)", "(2 4)");
    assert_gives(&in, "(define-macro twice (lambda (e) `(let ((q ,e)) (+ q.x q.x)))) (twice p.y)", "4");
    // No scope gives `.`, or what it stands for, another meaning
    assert_gives(&in, "(let ((get 5) (x 6)) p.x)", "1");
    assert_panics(&in, "(let ((. 5)) p.x)", "`.` is a special form and can't be bound", "1:8");
    // `,e.x` reads a field of the code `e` stands for
    assert_panics(&in, "(define-macro wrong (lambda (e) `(+ 1 ,e.x))) (wrong p)",
                  "`.x` expects a value of a type defined with `type`, but got p",
                  "1:42\n  while expanding `wrong` at <string>:1:47");
    ck_assert_str_eq(panic_diagnostic()->hint,
                     "to read the field when the code runs, write `(. ,form x)` in the template");
    // Errors are at the template's name, or the use if the macro built the form. At
    // a name the use wrote, they need the source's text: tests/errors/types.lyra
    assert_panics(&in, "(x-of 5)", "`.x` expects a value of a type defined with `type`, but got 5",
                  "1:39\n  in expansion of `x-of` at <string>:1:1");
    assert_panics(&in, "(define-macro built (lambda (e) (list '. e 'qq)))\n(built p)",
                  "`Point` has no field `qq` (it has `x`, `y`)", "2:1\n  in expansion of `built` at <string>:2:1");
    gc_free_all(&in.gc);
}
END_TEST

static Suite *field_suite(void) {
    Suite *s = suite_create("Fields");
    TCase *tc = tcase_create("Core");
    tcase_add_test(tc, test_reads_as);
    tcase_add_test(tc, test_syntax_errors);
    tcase_add_test(tc, test_positions);
    tcase_add_test(tc, test_symbols_with_dots);
    tcase_add_test(tc, test_read_field);
    tcase_add_test(tc, test_reader_function);
    tcase_add_test(tc, test_missing_fields);
    tcase_add_test(tc, test_malformed_forms);
    tcase_add_test(tc, test_calls);
    tcase_add_test(tc, test_names_being_defined);
    tcase_add_test(tc, test_macros);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(field_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
