// Tests for `read` and `read-many` (src/builtins/intrinsics_read.c): round
// trips with `repr`, failures as `missing`, NUL bytes and nesting depth.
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
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "types/value.h"
#include "types/list.h"
#include "types/string.h"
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

static bool eval_panics(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        eval_top_level(&in->gc, in->global, parsed);
        panic_pop(&handler);
        return false;
    }
    return true;
}

#define ASSERT_TRUE(in, src) ck_assert_msg(run_true((in), (src)), "expected true: %s", (src))
#define ASSERT_MISSING(in, src) ck_assert_msg(run((in), (src)) == MISSING, "expected missing: %s", (src))

START_TEST(test_read_atoms_and_lists)
{
    Interp in; interp_init(&in);
    ASSERT_TRUE(&in, "(= (read \"42\") 42)");
    ASSERT_TRUE(&in, "(= (read \"-7\") -7)");
    ASSERT_TRUE(&in, "(= (read \"3.5\") 3.5)");
    ASSERT_TRUE(&in, "(= (read \"foo\") 'foo)");
    ASSERT_TRUE(&in, "(= (read \"\\\"hi\\\"\") \"hi\")");
    ASSERT_TRUE(&in, "(= (read \"(1 (2 3) foo)\") '(1 (2 3) foo))");
    ASSERT_TRUE(&in, "(= (read \"()\") nil)");
    ASSERT_TRUE(&in, "(= (read \"'x\") '(quote x))");
    ASSERT_TRUE(&in, "(= (read \"`(a ,b ,@c)\") '(quasiquote (a (unquote b) (unquote-splicing c))))");
    interp_free(&in);
}
END_TEST

START_TEST(test_read_does_not_evaluate)
{
    Interp in; interp_init(&in);
    ASSERT_TRUE(&in, "(= (read \"(panic \\\"boom\\\")\") '(panic \"boom\"))");
    ASSERT_TRUE(&in, "(= (read \"(define zzz 1)\") '(define zzz 1))");
    interp_free(&in);
}
END_TEST

// Evaluates `expr`, prints the result with repr, reads that text back through
// the `read` intrinsic and checks the two values are equal. (`repr` is
// also a Lyra intrinsic; the round trip is driven from C so the test can hold
// the original value.)
static void assert_roundtrip(Interp *in, const char *expr) {
    // GC stress mode collects on every allocation, so root what we hold.
    size_t roots = gc_root_depth(&in->gc);
    Value *v = run(in, expr);
    GC_ROOT(&in->gc, v);
    Value *printed = make_string(&in->gc, gc_alloc_string(&in->gc));
    GC_ROOT(&in->gc, printed);
    UT_string *text = repr(&in->gc, v);  // utstring_concat is a macro: evaluate its arguments once
    utstring_concat(printed->data.as_string, text);
    Value *args = NIL;
    GC_ROOT(&in->gc, args);
    list_push(&in->gc, printed, &args);
    Value *back = intrinsic_read(&in->gc, in->global, args);
    ck_assert_msg(values_equal(v, back), "round trip failed for %s (printed %s)", expr,
                  utstring_body(printed->data.as_string));
    gc_root_restore(&in->gc, roots);
}

START_TEST(test_read_roundtrip_repr)
{
    Interp in; interp_init(&in);
    assert_roundtrip(&in, "'(1 2.5 \"s\" (sym) (quote q))");
    assert_roundtrip(&in, "\"a\\0b\\n\\\"q\\\"\\\\\\t\\r\\01\"");
    assert_roundtrip(&in, "'abc");
    assert_roundtrip(&in, "-123");
    assert_roundtrip(&in, "9223372036854775807");
    assert_roundtrip(&in, "-9223372036854775808");
    assert_roundtrip(&in, "0.25");
    assert_roundtrip(&in, "''x");
    assert_roundtrip(&in, "'(quasiquote (a (unquote b) (unquote-splicing c)))");
    assert_roundtrip(&in, "nil");
    interp_free(&in);
}
END_TEST

START_TEST(test_read_comments)
{
    Interp in; interp_init(&in);
    ASSERT_TRUE(&in, "(= (read \"# leading\\n(1 # inner\\n 2)\") '(1 2))");
    interp_free(&in);
}
END_TEST

START_TEST(test_read_failures_are_missing)
{
    Interp in; interp_init(&in);
    ASSERT_MISSING(&in, "(read \"(1 2\")");
    ASSERT_MISSING(&in, "(read \")\")");
    ASSERT_MISSING(&in, "(read \"\\\"bad \\\\q escape\\\"\")");
    ASSERT_MISSING(&in, "(read \"99999999999999999999\")");
    ASSERT_MISSING(&in, "(read \"'\")");
    ASSERT_MISSING(&in, "(read \"\\\"abc\")");
    ASSERT_MISSING(&in, "(read \"(a \\\"abc)\")");
    ASSERT_MISSING(&in, "(read \"\\\"abc\\\\\")");
    ASSERT_MISSING(&in, "(read-many \"1 \\\"abc\")");
    ASSERT_MISSING(&in, "(read-many \"(1) (2\")");
    ASSERT_MISSING(&in, "(read-many \"1 )\")");
    // The interpreter is still usable afterwards.
    ASSERT_TRUE(&in, "(= (read \"1\") 1)");
    interp_free(&in);
}
END_TEST

START_TEST(test_unterminated_string_is_syntax_error)
{
    Interp in; interp_init(&in);
    // Every parsing path rejects it: parse/parse_next (REPL, -c, files),
    // %eval-string, and read.
    ck_assert_ptr_null(parse(&in.gc, "\"abc"));
    ck_assert_ptr_null(parse(&in.gc, "(f \"abc)"));
    ck_assert_ptr_null(parse(&in.gc, "\"abc\\"));
    // The file/-c loop parses form by form: the first is fine, the second isn't.
    ParseSource src;
    ParseStatus status;
    parse_source_init(&src, "1 \"abc", 6);
    ck_assert_ptr_nonnull(parse_next(&in.gc, &src, &status, false));
    ck_assert_ptr_null(parse_next(&in.gc, &src, &status, false));
    ck_assert_int_eq(status, PARSE_ERROR);  // a literal can't span lines, so more text can't close it
    ck_assert_ptr_nonnull(parse(&in.gc, "\"abc\""));
    ck_assert(eval_panics(&in, "(%eval-string \"\\\"abc\")"));
    ck_assert(eval_panics(&in, "(%eval-string \"1 \\\"abc\")"));
    ASSERT_MISSING(&in, "(read \"\\\"abc\")");
    interp_free(&in);
}
END_TEST

START_TEST(test_read_many)
{
    Interp in; interp_init(&in);
    ASSERT_TRUE(&in, "(= (read-many \"1 (a b) \\\"s\\\" 'q\") '(1 (a b) \"s\" (quote q)))");
    ASSERT_TRUE(&in, "(= (read-many \"\") nil)");
    ASSERT_TRUE(&in, "(= (read-many \"  \\n\\t \") nil)");
    ASSERT_TRUE(&in, "(= (read-many \"# only a comment\\n\") nil)");
    ASSERT_TRUE(&in, "(= (read-many \"(a) # c\\n(b) # trailing\") '((a) (b)))");
    interp_free(&in);
}
END_TEST

START_TEST(test_read_uninterned_syntax)
{
    // An uninterned symbol prints as `<unique G__0 3>`, which is a read error
    // (#103): `read` fails, returning `missing`, rather than make a symbol
    // that only looks like the one printed.
    Interp in; interp_init(&in);
    ASSERT_TRUE(&in, "(= (read \"<unique G__0 3>\") missing)");
    ASSERT_TRUE(&in, "(= (read \"(a <unique G__0 3>)\") missing)");
    // The old `#:name` spelling is now a comment, so nothing is read
    ASSERT_TRUE(&in, "(= (read \"#:G__0\") missing)");
    ASSERT_TRUE(&in, "(= (read-many \"#:G__0\") nil)");
    Value *g = run(&in, "(gensym)");
    GC_ROOT(&in.gc, g);
    Value *printed = make_string(&in.gc, gc_alloc_string(&in.gc));
    GC_ROOT(&in.gc, printed);
    UT_string *text = repr(&in.gc, g);
    utstring_concat(printed->data.as_string, text);
    Value *args = NIL;
    GC_ROOT(&in.gc, args);
    list_push(&in.gc, printed, &args);
    Value *back = intrinsic_read(&in.gc, in.global, args);
    ck_assert(!values_equal(g, back));
    ck_assert(back == MISSING);
    interp_free(&in);
}
END_TEST

START_TEST(test_read_arg_errors)
{
    Interp in; interp_init(&in);
    ck_assert(eval_panics(&in, "(read 1)"));
    ck_assert(eval_panics(&in, "(read)"));
    ck_assert(eval_panics(&in, "(read \"a\" \"b\")"));
    ck_assert(eval_panics(&in, "(read-many 'x)"));
    interp_free(&in);
}
END_TEST

START_TEST(test_read_survives_gc)
{
    Interp in; interp_init(&in);
    run(&in, "(define forms (read-many \"(a b c) (d e f) \\\"str\\\"\"))");
    gc_collect(&in.gc, in.global);
    ASSERT_TRUE(&in, "(= forms '((a b c) (d e f) \"str\"))");
    interp_free(&in);
}
END_TEST

// The Lyra sources below use the \0 escape, so the *string* handed to read /
// %eval-string contains a raw NUL byte (#75).
START_TEST(test_read_nul_bytes)
{
    Interp in; interp_init(&in);
    // Outside a string literal: a syntax error, not the end of the input
    ASSERT_MISSING(&in, "(read \"\\0\")");
    ASSERT_MISSING(&in, "(read \"(1 \\0 2)\")");
    ASSERT_MISSING(&in, "(read-many \"1 \\0 2\")");
    ASSERT_MISSING(&in, "(read-many \"1 # c\\0\")");
    // Inside a string literal: an ordinary byte
    ASSERT_TRUE(&in, "(= (read \"\\\"a\\0b\\\"\") \"a\\0b\")");
    ASSERT_TRUE(&in, "(= (count (read \"\\\"a\\0b\\\"\")) 3)");
    ASSERT_TRUE(&in, "(= (read-many \"1 \\\"\\0\\\" 2\") '(1 \"\\0\" 2))");
    interp_free(&in);
}
END_TEST

START_TEST(test_eval_string_nul_bytes)
{
    Interp in; interp_init(&in);
    ck_assert(eval_panics(&in, "(%eval-string \"\\0\")"));
    ck_assert(eval_panics(&in, "(%eval-string \"1 \\0 2\")"));
    ASSERT_TRUE(&in, "(= (%eval-string \"\\\"x\\0y\\\"\") \"x\\0y\")");
    // A trailing comment after the last form is fine (it used to be a parse error)
    ASSERT_TRUE(&in, "(= (%eval-string \"(+ 1 2) # done\") 3)");
    ASSERT_TRUE(&in, "(= (%eval-string \"# only a comment\") nil)");
    interp_free(&in);
}
END_TEST

// `(<head> "((( ... 1 ... )))")`, the string `depth` levels deep, as Lyra
// source. Caller frees.
static char *deep_string_call(const char *head, int depth) {
    size_t head_len = strlen(head);
    char *buf = malloc(head_len + (size_t)depth * 2 + 16);
    ck_assert_ptr_nonnull(buf);
    char *p = buf;
    *p++ = '(';
    memcpy(p, head, head_len); p += head_len;
    *p++ = ' '; *p++ = '"';
    memset(p, '(', (size_t)depth); p += depth;
    *p++ = '1';
    memset(p, ')', (size_t)depth); p += depth;
    *p++ = '"'; *p++ = ')'; *p = '\0';
    return buf;
}

// Source nested deeper than the C stack allows fails without a crash on
// every path that parses at run time: `read`/`read-many` give `missing`, and
// `%eval-string` panics naming the nesting depth, since the text is far
// deeper than any caller's own recursion could explain (#316). The
// depth comes from the real stack (test_support.h), as in test_parser.c.
START_TEST(test_nesting_too_deep_is_parse_failure)
{
    Interp in; interp_init(&in);
    int deep = depth_to_exhaust_stack();
    char *src = deep_string_call("read", deep);
    ck_assert(run(&in, src) == MISSING);
    free(src);

    src = deep_string_call("read-many", deep);
    ck_assert(run(&in, src) == MISSING);
    free(src);

    src = deep_string_call("%eval-string", deep);
    bool panicked = eval_panics(&in, src);
    free(src);
    ck_assert(panicked);
    const char *prefix = "%eval-string: parse error: nesting too deep (depth ";
    ck_assert_msg(strncmp(panic_message(), prefix, strlen(prefix)) == 0, "panicked with \"%s\"", panic_message());

    // The interpreter is still usable afterwards
    ASSERT_TRUE(&in, "(= (read \"((1))\") '((1)))");
    interp_free(&in);
}
END_TEST

#define NUL_TEST_FILE "lyra_read_nul_test.tmp"

START_TEST(test_load_file_keeps_nul_bytes)
{
    Interp in; interp_init(&in);
    // load-file feeds the module loader; it used to truncate at a NUL
    run(&in, "(write-file \"" NUL_TEST_FILE "\" \"(+ 1 2)\\0(+ 3 4)\")");
    ASSERT_TRUE(&in, "(= (count (load-file \"" NUL_TEST_FILE "\")) 15)");
    ck_assert(eval_panics(&in, "(%eval-string (load-file \"" NUL_TEST_FILE "\"))"));
    remove(NUL_TEST_FILE);
    interp_free(&in);
}
END_TEST

static Suite *read_suite(void) {
    Suite *s = suite_create("Read");
    TCase *tc = tcase_create("Read");
    tcase_set_timeout(tc, 300);
    tcase_add_test(tc, test_read_atoms_and_lists);
    tcase_add_test(tc, test_read_does_not_evaluate);
    tcase_add_test(tc, test_read_roundtrip_repr);
    tcase_add_test(tc, test_read_comments);
    tcase_add_test(tc, test_read_failures_are_missing);
    tcase_add_test(tc, test_unterminated_string_is_syntax_error);
    tcase_add_test(tc, test_read_many);
    tcase_add_test(tc, test_read_uninterned_syntax);
    tcase_add_test(tc, test_read_arg_errors);
    tcase_add_test(tc, test_read_survives_gc);
    tcase_add_test(tc, test_read_nul_bytes);
    tcase_add_test(tc, test_eval_string_nul_bytes);
    tcase_add_test(tc, test_nesting_too_deep_is_parse_failure);
    tcase_add_test(tc, test_load_file_keeps_nul_bytes);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(read_suite());
    int number_failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return number_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
