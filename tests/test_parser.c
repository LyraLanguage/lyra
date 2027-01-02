// Lexing and parsing (src/reader/): literals and their bounds, `true`, `nil`,
// `inf` and the `nan` error, `@"..."` escaped symbols, `#` comments, the `;`
// and `<letter` errors, NUL bytes, positions across forms, line endings,
// unbalanced-paren diagnostics, nesting depth and a decimal-comma locale.
#include <check.h>
#include <float.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "reader/parser.h"
#include "types/value.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/boolean.h"
#include "types/symbol.h"
#include "types/srcpos.h"
#include "gc/gc.h"
#include "panic/exec_context.h"
#include "test_support.h"

START_TEST(test_parse_integer)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "42");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_negative_integer)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "-17");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, -17);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_float)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "3.14");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_FLOAT);
    ck_assert(result->data.as_float == 3.14);  // exactly the double 3.14 (#325)
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_string)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "\"hello world\"");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_STRING);
    ck_assert_str_eq(utstring_body(result->data.as_string), "hello world");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_string_with_escapes)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "\"hello\\nworld\\t!\"");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_STRING);
    ck_assert_str_eq(utstring_body(result->data.as_string), "hello\nworld\t!");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_all_known_escapes)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "\"\\n\\t\\r\\\\\\\"\\0x\"");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_STRING);
    ck_assert_uint_eq(utstring_len(result->data.as_string), 7);
    ck_assert(memcmp(utstring_body(result->data.as_string), "\n\t\r\\\"\0x", 7) == 0);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_unknown_escape_is_error)
{
    GC gc;
    gc_init(&gc);
    ck_assert_ptr_null(parse(&gc, "\"\\q\""));
    ck_assert_ptr_null(parse(&gc, "\"ok \\x41\""));
    ck_assert_ptr_null(parse(&gc, "(print \"a\\qb\")"));
    ck_assert_ptr_null(parse(&gc, "'(1 \"\\e\")"));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_symbol)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "foo");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "foo");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_operator_symbol)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "+");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(result->data.as_symbol), "+");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_empty_list)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "()");
    ck_assert_ptr_nonnull(result);
    ck_assert(is_nil(result));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_simple_list)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "(1 2 3)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_CONS);
    ck_assert_int_eq(list_length(result), 3);

    ck_assert_int_eq(list_index(result, 0)->type, TYPE_INT);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 1)->data.as_int, 2);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 3);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_nested_list)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "(1 (2 3) 4)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);

    ck_assert_int_eq(list_index(result, 0)->type, TYPE_INT);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);

    Value *nested = list_index(result, 1);
    ck_assert_int_eq(nested->type, TYPE_CONS);
    ck_assert_int_eq(list_length(nested), 2);
    ck_assert_int_eq(list_index(nested, 0)->data.as_int, 2);
    ck_assert_int_eq(list_index(nested, 1)->data.as_int, 3);

    ck_assert_int_eq(list_index(result, 2)->data.as_int, 4);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_function_call)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "(+ 1 2)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);

    Value *op = list_index(result, 0);
    ck_assert_int_eq(op->type, TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(op->data.as_symbol), "+");

    ck_assert_int_eq(list_index(result, 1)->data.as_int, 1);
    ck_assert_int_eq(list_index(result, 2)->data.as_int, 2);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_with_comments)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "# comment\n42");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(result->type, TYPE_INT);
    ck_assert_int_eq(result->data.as_int, 42);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_list_with_whitespace)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "(  1   2   3  )");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 3);
    ck_assert_int_eq(list_index(result, 0)->data.as_int, 1);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_mixed_types)
{
    GC gc;
    gc_init(&gc);
    Value *result = parse(&gc, "(foo 42 \"bar\" 3.14)");
    ck_assert_ptr_nonnull(result);
    ck_assert_int_eq(list_length(result), 4);

    ck_assert_int_eq(list_index(result, 0)->type, TYPE_SYMBOL);
    ck_assert_int_eq(list_index(result, 1)->type, TYPE_INT);
    ck_assert_int_eq(list_index(result, 2)->type, TYPE_STRING);
    ck_assert_int_eq(list_index(result, 3)->type, TYPE_FLOAT);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_int_bounds)
{
    GC gc;
    gc_init(&gc);
    Value *v = parse(&gc, "9223372036854775807");
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->data.as_int, INT64_MAX);
    v = parse(&gc, "-9223372036854775808");
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->data.as_int, INT64_MIN);
    v = parse(&gc, "4294967296");
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->data.as_int, 4294967296);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_int_out_of_range)
{
    GC gc;
    gc_init(&gc);
    ck_assert_ptr_null(parse(&gc, "9223372036854775808"));
    ck_assert_ptr_null(parse(&gc, "-9223372036854775809"));
    ck_assert_ptr_null(parse(&gc, "99999999999999999999999999"));
    ck_assert_ptr_null(parse(&gc, "-99999999999999999999999999"));
    ck_assert_ptr_null(parse(&gc, "(+ 1 9223372036854775808)"));
    ck_assert_ptr_null(parse(&gc, "'9223372036854775808"));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_radix_integers)
{
    GC gc;
    gc_init(&gc);
    struct { const char *src; int64_t want; } ok[] = {
        {"0xFF", 255}, {"0xff", 255}, {"0xFf", 255}, {"0o17", 15}, {"0b1010", 10},
        {"0x0", 0}, {"0b0", 0}, {"0o0", 0}, {"-0xFF", -255}, {"-0b1", -1}, {"-0o17", -15},
        {"0x7FFFFFFFFFFFFFFF", INT64_MAX}, {"-0x8000000000000000", INT64_MIN}, {"0xFFFFFFFF", 4294967295}, {"0x000000000000FF", 255},
        {"0b111111111111111111111111111111111111111111111111111111111111111", INT64_MAX},
        {"0o777777777777777777777", INT64_MAX},
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        Value *v = parse(&gc, ok[i].src);
        ck_assert_msg(v != NULL && v->type == TYPE_INT, "%s", ok[i].src);
        ck_assert_msg(v->data.as_int == ok[i].want, "%s", ok[i].src);
    }
    ck_assert_ptr_nonnull(parse(&gc, "(0x10 -0x10)"));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_radix_out_of_range)
{
    GC gc;
    gc_init(&gc);
    const char *bad[] = {"0x8000000000000000", "0xFFFFFFFFFFFFFFFF", "-0x8000000000000001", "0x10000000000000000",
                         "0xFFFFFFFFFFFFFFFFFFFF", "0o1000000000000000000000",
                         "0b1000000000000000000000000000000000000000000000000000000000000000"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        ck_assert_msg(parse(&gc, bad[i]) == NULL, "%s", bad[i]);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_float_exponent)
{
    GC gc;
    gc_init(&gc);
    // Floats are IEEE 754 doubles (#325): each literal reads as the nearest
    // double, including the largest finite one and the subnormals.
    struct { const char *src; double want; } ok[] = {
        {"1e10", 1e10}, {"1E10", 1e10}, {"2.5E-3", 2.5e-3}, {"2.5e+3", 2500.0},
        {"1e3", 1000.0}, {"-1e3", -1000.0}, {"1.e3", 1000.0}, {"0e0", 0.0},
        {"1e-50", 1e-50}, {"3.4028235e38", 3.4028235e38}, {"1e39", 1e39},
        {"0.1", 0.1}, {"0.30000000000000004", 0.30000000000000004}, {"1.2345678901234567", 1.2345678901234567},
        {"1e308", 1e308}, {"1.7976931348623157e308", DBL_MAX}, {"-1.7976931348623157e308", -DBL_MAX},
        {"2.2250738585072014e-308", DBL_MIN}, {"1e-310", 1e-310}, {"5e-324", 4.9406564584124654e-324},
        {"1e-400", 0.0}, {"2e-324", 0.0},
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        Value *v = parse(&gc, ok[i].src);
        ck_assert_msg(v != NULL && v->type == TYPE_FLOAT, "%s", ok[i].src);
        ck_assert_msg(v->data.as_float == ok[i].want, "%s", ok[i].src);
    }
    // Hex digits include e: 0x1e is an integer, not a float.
    Value *v = parse(&gc, "0x1e");
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->type, TYPE_INT);
    ck_assert_int_eq(v->data.as_int, 30);
    // Float overflow reads as inf, not an error (Ysanne, #186); underflow as 0.0.
    // The boundary is the double range: 1e308 is finite, 1e309 is inf, and so
    // is anything that rounds past DBL_MAX.
    v = parse(&gc, "1e309");
    ck_assert_ptr_nonnull(v);
    ck_assert(isinf(v->data.as_float) && v->data.as_float > 0);
    v = parse(&gc, "-1e309");
    ck_assert_ptr_nonnull(v);
    ck_assert(isinf(v->data.as_float) && v->data.as_float < 0);
    v = parse(&gc, "1.7976931348623159e308");
    ck_assert_ptr_nonnull(v);
    ck_assert(isinf(v->data.as_float) && v->data.as_float > 0);
    v = parse(&gc, "1.7976931348623158e308");  // rounds down to DBL_MAX
    ck_assert_ptr_nonnull(v);
    ck_assert(v->data.as_float == DBL_MAX);
    v = parse(&gc, "-1e-400");  // underflow keeps the sign
    ck_assert_ptr_nonnull(v);
    ck_assert(v->data.as_float == 0.0 && signbit(v->data.as_float));
    v = parse(&gc, "-1e999");
    ck_assert_ptr_nonnull(v);
    ck_assert(isinf(v->data.as_float) && v->data.as_float < 0);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_digit_separators)
{
    GC gc;
    gc_init(&gc);
    struct { const char *src; int64_t want; } ints[] = {
        {"1_000", 1000}, {"1_0_0", 100}, {"-1_000", -1000}, {"0xFF_FF", 65535},
        {"0b1010_1010", 170}, {"0o7_7", 63}, {"0x1_0", 16}, {"9_223_372_036_854_775_807", INT64_MAX},
    };
    for (size_t i = 0; i < sizeof ints / sizeof ints[0]; i++) {
        Value *v = parse(&gc, ints[i].src);
        ck_assert_msg(v != NULL && v->type == TYPE_INT, "%s", ints[i].src);
        ck_assert_msg(v->data.as_int == ints[i].want, "%s", ints[i].src);
    }
    struct { const char *src; double want; } floats[] = {
        {"1_000.5", 1000.5}, {"1.5_5", 1.55}, {"1e1_0", 1e10}, {"1_0e-1_0", 1e-9},
        {"1_0.2_5e+0_1", 102.5},
    };
    for (size_t i = 0; i < sizeof floats / sizeof floats[0]; i++) {
        Value *v = parse(&gc, floats[i].src);
        ck_assert_msg(v != NULL && v->type == TYPE_FLOAT, "%s", floats[i].src);
        ck_assert_msg(v->data.as_float == floats[i].want, "%s", floats[i].src);
    }
    // '_' only between two digits of the literal's radix.
    const char *bad[] = {
        "1_", "1__0", "0x_FF", "0_x1", "0xFF_", "0x1__0", "0b_1", "0b1_", "0b1_2",
        "0o_7", "1_.5", "1._5", "1.5_", "1_e5", "1e_5", "1e5_", "1e+_5", "1e-5_", "0_b1", "1_000_",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        ck_assert_msg(parse(&gc, bad[i]) == NULL, "%s", bad[i]);
    // A leading underscore is a symbol, as before; only digit-led tokens are numbers.
    ck_assert_ptr_nonnull(parse(&gc, "(_1 a_1 x_ _)"));
    // Out of range still applies after the separators are dropped.
    ck_assert_ptr_null(parse(&gc, "9_223_372_036_854_775_808"));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_leading_zeros)
{
    GC gc;
    gc_init(&gc);
    // Decimal integers may not start with a zero unless they are exactly 0.
    const char *bad[] = {"017", "00", "01", "-017", "0_0", "0_1", "007"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        ck_assert_msg(parse(&gc, bad[i]) == NULL, "%s", bad[i]);
    const char *ok[] = {"0", "-0", "0.5", "00.5", "0e3", "0.0", "0x0", "0x00", "0b01", "0o017", "10"};
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
        ck_assert_msg(parse(&gc, ok[i]) != NULL, "%s", ok[i]);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_malformed_numbers_are_errors)
{
    GC gc;
    gc_init(&gc);
    const char *bad[] = {
        "0x", "0o", "0b", "-0x", "0b2", "0o8", "0xG", "0xfg", "0X1F", "0B1", "0O7",
        "1e", "1e+", "1e-", "1e5x", "1E", "12abc", "0x_1", "1.2.3", "1e2.5",
        "0x1.8", "0b1e1", "1+", "1-", "-1x", "(a 0x)", "'0b2", "(1e)", "0x1p3",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        ck_assert_msg(parse(&gc, bad[i]) == NULL, "%s", bad[i]);
    // Delimiters still end the token, and symbols that merely contain digits stay symbols.
    ck_assert_ptr_nonnull(parse(&gc, "(0xFF)"));
    ck_assert_ptr_nonnull(parse(&gc, "(a1e5 x0x1 e5 -x - -)"));
    ck_assert_ptr_nonnull(parse(&gc, "(1 2)"));
    gc_free_all(&gc);
}
END_TEST

// ---- Length-carrying input (#75) ----
// Sources below are (bytes, length) with embedded NULs, so they're written as
// arrays and measured with sizeof, never strlen.
#define BYTES(lit) (lit), (sizeof(lit) - 1)

static Diagnostic diag;  // what next_status last failed with

// The status of parsing the next form. A failure must come with a diagnostic.
static ParseStatus next_status(GC *gc, ParseSource *src) {
    ParseStatus status;
    parse_next(gc, src, &status, &diag);
    if (status != PARSE_OK && status != PARSE_EOF) {
        ck_assert_msg(diag.kind != NULL && diag.message_length > 0 && diag.line >= 1 && diag.column >= 1,
                      "status %d without a diagnostic", (int)status);
    }
    return status;
}

// `#` ends a symbol or number token and starts a comment (#200, #103).
static void check_hash_form(const char *src_text, ValueType type, const char *sym, long long ival) {
    GC gc;
    gc_init(&gc);
    ParseSource src;
    parse_source_init(&src, src_text, strlen(src_text));
    ParseStatus st;
    Value *v = parse_next(&gc, &src, &st, NULL);
    ck_assert_msg(v != NULL && st == PARSE_OK, "%s", src_text);
    ck_assert_msg(v->type == type, "%s", src_text);
    if (type == TYPE_SYMBOL) ck_assert_str_eq(utstring_body(v->data.as_symbol), sym);
    if (type == TYPE_INT) ck_assert_int_eq(v->data.as_int, ival);
    if (type == TYPE_FLOAT) ck_assert(v->data.as_float == 1.5);
    ck_assert_msg(next_status(&gc, &src) == PARSE_EOF, "%s", src_text);
    gc_free_all(&gc);
}

START_TEST(test_parse_hash_ends_token)
{
    check_hash_form("1#c\n", TYPE_INT, NULL, 1);
    check_hash_form("a#b", TYPE_SYMBOL, "a", 0);
    check_hash_form("-1#x", TYPE_INT, NULL, -1);
    check_hash_form("1.5#x", TYPE_FLOAT, NULL, 0);
    check_hash_form("0xFF#x", TYPE_INT, NULL, 255);
    check_hash_form("1#", TYPE_INT, NULL, 1);
    check_hash_form("a#", TYPE_SYMBOL, "a", 0);
    check_hash_form("'a#b", TYPE_CONS, NULL, 0);
    GC gc;
    gc_init(&gc);
    // `1;c` newline `2`: the comment ends at the newline
    ParseSource src;
    parse_source_init(&src, BYTES("1#c\n2"));
    // Read each form before parsing the next: nothing roots it (GC stress)
    Value *a = parse_next(&gc, &src, NULL, NULL);
    ck_assert_ptr_nonnull(a);
    ck_assert_int_eq(a->data.as_int, 1);
    Value *b = parse_next(&gc, &src, NULL, NULL);
    ck_assert_ptr_nonnull(b);
    ck_assert_int_eq(b->data.as_int, 2);
    ck_assert_ptr_nonnull(parse(&gc, "(+ 1#one\n 2)"));
    // after a number, quote, backquote and comma stay errors
    ck_assert_ptr_null(parse(&gc, "1'a"));
    ck_assert_ptr_null(parse(&gc, "1`a"));
    ck_assert_ptr_null(parse(&gc, "1,a"));
    // a symbol still contains a quote
    Value *q = parse(&gc, "a'b");
    ck_assert_ptr_nonnull(q);
    ck_assert_int_eq(q->type, TYPE_SYMBOL);
    gc_free_all(&gc);
}
END_TEST

// The forms of `text`, printed with repr and joined by spaces, or "ERROR" if
// any form fails to parse. Uses one ParseSource, as file mode does.
static const char *forms_text(GC *gc, const char *text, char *out, size_t cap) {
    ParseSource src;
    parse_source_init(&src, text, strlen(text));
    out[0] = '\0';
    size_t n = 0;
    for (;;) {
        ParseStatus st;
        Value *v = parse_next(gc, &src, &st, NULL);
        if (!v) {
            if (st != PARSE_EOF) snprintf(out, cap, "ERROR");
            return out;
        }
        UT_string *r = repr(gc, v);
        n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? " " : "", utstring_body(r));
    }
}

// `#` comments in every position: a whole line, after a form, straight after
// a number or symbol, inside a list, before a closing paren, a quote prefix
// and its expression, and at the end of the input without a line break (#103).
START_TEST(test_hash_comments_everywhere)
{
    GC gc;
    gc_init(&gc);
    char out[256];
    ck_assert_str_eq(forms_text(&gc, "# whole line\n1", out, sizeof out), "1");
    ck_assert_str_eq(forms_text(&gc, "1 # after a form\n2", out, sizeof out), "1 2");
    ck_assert_str_eq(forms_text(&gc, "42# straight after a number\n", out, sizeof out), "42");
    ck_assert_str_eq(forms_text(&gc, "(a # inside\n b # again\n)", out, sizeof out), "(a b)");
    ck_assert_str_eq(forms_text(&gc, "(1 2 # before the paren\n)", out, sizeof out), "(1 2)");
    ck_assert_str_eq(forms_text(&gc, "' # between quote and form\nx", out, sizeof out), "(quote x)");
    ck_assert_str_eq(forms_text(&gc, "(f x)# no line break at the end", out, sizeof out), "(f x)");
    ck_assert_str_eq(forms_text(&gc, "## a doc comment is a comment for now (#252)\n7", out, sizeof out), "7");
    ck_assert_str_eq(forms_text(&gc, "#|\n1\n|#", out, sizeof out), "1 |");  // no block comments (#103 Q5)
    // `#` ends `a` and comments out the rest of the line, ` c)` included
    ck_assert_str_eq(forms_text(&gc, "(a#b c\n)", out, sizeof out), "(a)");
    ck_assert_str_eq(forms_text(&gc, "(a#b c)", out, sizeof out), "ERROR");
    gc_free_all(&gc);
}
END_TEST

// A `#` inside a string is an ordinary character, and a comment's content
// doesn't matter: quotes, parens and `;` in it are ignored.
START_TEST(test_hash_in_string_and_comment_content)
{
    GC gc;
    gc_init(&gc);
    char out[256];
    ck_assert_str_eq(forms_text(&gc, "\"a#b\" # \"unclosed ( ; anything\n", out, sizeof out), "\"a#b\"");
    ck_assert_str_eq(forms_text(&gc, "\"# not a comment\"", out, sizeof out), "\"# not a comment\"");
    gc_free_all(&gc);
}
END_TEST

// `;` is not a comment, and not a symbol character either: it is a syntax
// error wherever it appears outside a string or comment (#103 Q12).
START_TEST(test_semicolon_is_an_error)
{
    GC gc;
    gc_init(&gc);
    char out[256];
    const char *errors[] = {"; old comment\n1", "1 ; trailing", "(a ; inside\n b)", "a;b", "1;", "';x", ";"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        ck_assert_msg(strcmp(forms_text(&gc, errors[i], out, sizeof out), "ERROR") == 0, "%s", errors[i]);
        ParseSource src;
        parse_source_init(&src, errors[i], strlen(errors[i]));
        ParseStatus st = PARSE_OK;
        while (parse_next(&gc, &src, &st, NULL) != NULL) {}
        ck_assert_msg(st == PARSE_ERROR, "%s: an error, not incomplete", errors[i]);
    }
    ck_assert_str_eq(forms_text(&gc, "\"a;b\"", out, sizeof out), "\"a;b\"");  // fine in a string
    ck_assert_str_eq(forms_text(&gc, "1 # a ; in a comment\n", out, sizeof out), "1");
    gc_free_all(&gc);
}
END_TEST

// `<` followed by a letter starts no token: it is the printed form of an
// unreadable value (#103 Q10). `<` with anything else is still a symbol.
START_TEST(test_angle_letter_is_an_error)
{
    GC gc;
    gc_init(&gc);
    char out[256];
    const char *errors[] = {"<function>", "<intrinsic-macro>", "<eval-env>", "<unique G__0 3>",
                            "<unique missing>", "(list <macro> 1)", "'<f", "<a", "<Z>"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        ck_assert_msg(strcmp(forms_text(&gc, errors[i], out, sizeof out), "ERROR") == 0, "%s", errors[i]);
        ParseSource src;
        parse_source_init(&src, errors[i], strlen(errors[i]));
        ParseStatus st = PARSE_OK;
        while (parse_next(&gc, &src, &st, NULL) != NULL) {}
        ck_assert_msg(st == PARSE_ERROR, "%s: an error, not incomplete", errors[i]);
    }
    ck_assert_str_eq(forms_text(&gc, "(< <= << <- <<= <1 <_ <>)", out, sizeof out), "(< <= << <- <<= <1 <_ <>)");
    ck_assert_str_eq(forms_text(&gc, "(a<b x<y>)", out, sizeof out), "(a<b x<y>)");  // only at a token's start
    ck_assert_str_eq(forms_text(&gc, "\"<function>\"", out, sizeof out), "\"<function>\"");
    gc_free_all(&gc);
}
END_TEST

// `depth` copies of `open`, then `atom`, then `depth` copies of `close`
// (either may be NUL to omit it). Caller frees.
static char *nested_source(char open, const char *atom, char close, int depth) {
    size_t atom_len = strlen(atom);
    char *buf = malloc((size_t)depth * 2 + atom_len + 1);
    ck_assert_ptr_nonnull(buf);
    char *p = buf;
    if (open) { memset(p, open, (size_t)depth); p += depth; }
    memcpy(p, atom, atom_len); p += atom_len;
    if (close) { memset(p, close, (size_t)depth); p += depth; }
    *p = '\0';
    return buf;
}

// Nesting deeper than the C stack allows is PARSE_TOO_DEEP (the stack guard,
// stack_guard.h), not a crash, and not PARSE_ERROR or PARSE_INCOMPLETE. The
// parser recurses once per '(' and per quote shorthand, so both are covered. The depth comes from the real stack
// (test_support.h). A fixed depth has to clear the biggest stack any
// platform gives: one quote level costs the parser only a small frame, so
// 100k levels fit in Linux's 8 MiB stack and parsed fine there.
START_TEST(test_parse_nesting_too_deep_is_error)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;
    int deep = depth_to_exhaust_stack();

    char *parens = nested_source('(', "1", ')', deep);
    parse_source_init(&src, parens, strlen(parens));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_TOO_DEEP);
    ck_assert(parse_text_too_deep(&src));
    ck_assert_int_eq((int)diag.line, 1);

    // The line reported is the one the parser was on, not always the first
    char *below = malloc(strlen(parens) + 4);
    ck_assert_ptr_nonnull(below);
    memcpy(below, "\n\n\n", 3);
    strcpy(below + 3, parens);
    parse_source_init(&src, below, strlen(below));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_TOO_DEEP);
    ck_assert_int_eq((int)diag.line, 4);
    free(below);
    free(parens);

    char *unclosed = nested_source('(', "", 0, deep);
    parse_source_init(&src, unclosed, strlen(unclosed));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_TOO_DEEP);
    free(unclosed);

    char *quotes = nested_source('\'', "x", 0, deep);
    parse_source_init(&src, quotes, strlen(quotes));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_TOO_DEEP);
    free(quotes);

    // Moderate nesting still parses, and so does anything after a failure
    char *ok = nested_source('(', "1", ')', 200);
    Value *v = parse(&gc, ok);
    free(ok);
    ck_assert_ptr_nonnull(v);
    int depth = 0;
    while (v->type == TYPE_CONS) { v = list_head(v); depth++; }
    ck_assert_int_eq(depth, 200);
    ck_assert_int_eq(v->data.as_int, 1);
    gc_free_all(&gc);
}
END_TEST

// With the stack already used up by the caller, even a flat form is
// PARSE_TOO_DEEP: the status says the stack ran out, not that the text is
// bad, so a caller reading code it knows is good can panic with the
// stack-overflow message instead of calling it unparseable (#316). The guard
// is made to trip at once by raising its limit above this frame.
START_TEST(test_parse_out_of_stack_is_too_deep)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;
    const char *texts[] = {"(+ 1 2)", "'x", "7"};
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) {
        uintptr_t saved = exec_context_current()->stack_guard_limit;
        char probe;
        exec_context_current()->stack_guard_limit = STACK_POSITION(probe) + 4096;
        parse_source_init(&src, texts[i], strlen(texts[i]));
        ParseStatus status = next_status(&gc, &src);
        exec_context_current()->stack_guard_limit = saved;
        ck_assert_msg(status == PARSE_TOO_DEEP, "%s: status %d", texts[i], (int)status);
        // Out of stack at once is the caller's doing, not the text's
        ck_assert_msg(!parse_text_too_deep(&src), "%s: depth %zu", texts[i], src.too_deep_depth);
    }

    // With the stack back, the same text reads
    const char *text = "(+ 1 2) 'x 7";
    parse_source_init(&src, text, strlen(text));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_EOF);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_nul_outside_string_is_error)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;

    // A NUL isn't the end of input: the form before it parses, then the NUL
    // is an error (not PARSE_EOF, which is what truncation would give).
    parse_source_init(&src, BYTES("1 \0 2"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);

    parse_source_init(&src, BYTES("\0"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);

    // Inside a list, after a quote, and ending a symbol
    parse_source_init(&src, BYTES("(1 \0 2)"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    parse_source_init(&src, BYTES("'\0"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    parse_source_init(&src, BYTES("(ab\0cd)"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    parse_source_init(&src, BYTES("ab\0"));
    Value *sym = parse_next(&gc, &src, NULL, NULL);
    ck_assert_ptr_nonnull(sym);
    ck_assert_int_eq(sym->type, TYPE_SYMBOL);
    ck_assert_uint_eq(utstring_len(sym->data.as_symbol), 2);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);

    // In a comment too: a comment is outside a string literal
    parse_source_init(&src, BYTES("# x\0y\n1"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);

    // The convenience entry points agree
    ck_assert_ptr_null(parse_bytes(&gc, BYTES("\0 1")));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_nul_inside_string_is_a_byte)
{
    GC gc;
    gc_init(&gc);
    Value *v = parse_bytes(&gc, BYTES("\"a\0b\""));
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->type, TYPE_STRING);
    ck_assert_uint_eq(utstring_len(v->data.as_string), 3);
    ck_assert(memcmp(utstring_body(v->data.as_string), "a\0b", 3) == 0);

    // A raw NUL and a \0 escape give the same string
    GC_ROOT(&gc, v);  // held across the next parse's allocations
    Value *escaped = parse(&gc, "\"a\\0b\"");
    ck_assert(values_equal(v, escaped));

    // A backslash followed by a raw NUL is an unknown escape
    ck_assert_ptr_null(parse_bytes(&gc, BYTES("\"\\\0\"")));
    // An unterminated literal containing a NUL is still unterminated
    ck_assert_ptr_null(parse_bytes(&gc, BYTES("\"a\0")));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_respects_length)
{
    GC gc;
    gc_init(&gc);
    // The buffer needn't be NUL-terminated: only `length` bytes are read.
    Value *v = parse_bytes(&gc, "12345", 2);
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->data.as_int, 12);
    ck_assert_ptr_null(parse_bytes(&gc, "\"ab\"", 3));   // closing quote is past the end
    ck_assert_ptr_null(parse_bytes(&gc, "(a b)", 4));    // so is the )
    v = parse_bytes(&gc, "-5", 1);                       // the - lookahead stops at the end
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(v->type, TYPE_SYMBOL);
    ck_assert_ptr_null(parse_bytes(&gc, "", 0));
    ParseSource src;
    parse_source_init(&src, "  # only a comment", 18);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_EOF);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_next_walks_forms)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;
    // A trailing comment after the last form is end of input, not an error
    parse_source_init(&src, BYTES("1 (a\n b) # done\n# more\n"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_uint_eq(src.line, 2);  // positions carry across forms
    ck_assert_int_eq(next_status(&gc, &src), PARSE_EOF);
    ck_assert_uint_eq(src.pos, src.length);
    ck_assert_uint_eq(src.line, 4);

    // A NUL on a later line is reported there (the position isn't reset per form)
    parse_source_init(&src, BYTES("1\n2\n  \0"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    ck_assert_uint_eq(src.line, 3);
    ck_assert_uint_eq(src.column, 3);
    gc_free_all(&gc);
}
END_TEST

// ---- Line endings (#179) ----
// A lone CR is a line break everywhere: it ends a `;` comment and advances
// the line, as it already did inside string literals (#149). CRLF is one break.

// Parse every form of `text` (all ints), writing 'i<n> ' per form and then
// '[status]' for the status that stopped the walk. Each form is used before
// the next parse_next call, since a GC may run in between.
static void forms_of(GC *gc, const char *text, size_t len, char *out, size_t cap, ParseSource *src) {
    parse_source_init(src, text, len);
    out[0] = '\0';
    for (;;) {
        ParseStatus st;
        Value *v = parse_next(gc, src, &st, NULL);
        size_t n = strlen(out);
        if (st != PARSE_OK) {
            snprintf(out + n, cap - n, "[%d]", (int)st);
            return;
        }
        if (v->type == TYPE_INT) snprintf(out + n, cap - n, "i%lld ", (long long)v->data.as_int);
        else snprintf(out + n, cap - n, "? ");
    }
}

START_TEST(test_lone_cr_ends_comment)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;
    char out[128];
    // The #179 reproducer: code after a comment in a CR-only file
    forms_of(&gc, BYTES("1 # c\r2\r3"), out, sizeof out, &src);
    ck_assert_str_eq(out, "i1 i2 i3 [1]");
    ck_assert_uint_eq(src.line, 3);
    // LF, CR and CRLF give the same forms and the same final line
    const char *variants[] = {"1 # c\n2\n3\n", "1 # c\r2\r3\r", "1 # c\r\n2\r\n3\r\n"};
    for (int i = 0; i < 3; i++) {
        forms_of(&gc, variants[i], strlen(variants[i]), out, sizeof out, &src);
        ck_assert_str_eq(out, "i1 i2 i3 [1]");
        ck_assert_uint_eq(src.line, 4);
        ck_assert_uint_eq(src.column, 1);
    }
    // A comment ended by a CR at the very end of input, and one with no ending
    forms_of(&gc, BYTES("1 # c\r"), out, sizeof out, &src);
    ck_assert_str_eq(out, "i1 [1]");
    ck_assert_uint_eq(src.line, 2);
    forms_of(&gc, BYTES("1 #c"), out, sizeof out, &src);
    ck_assert_str_eq(out, "i1 [1]");
    // A bare CR at end of input, and CR-only comment lines
    forms_of(&gc, BYTES("1\r"), out, sizeof out, &src);
    ck_assert_uint_eq(src.line, 2);
    forms_of(&gc, BYTES("#\r#\r#\r7"), out, sizeof out, &src);
    ck_assert_str_eq(out, "i7 [1]");
    ck_assert_uint_eq(src.line, 4);
    // Mixed endings: LF, CR, CRLF, CR CR, LF CR
    forms_of(&gc, BYTES("1 #a\n2 #b\r3 #c\r\n4 #d\r\r5 #e\n\r6"), out, sizeof out, &src);
    ck_assert_str_eq(out, "i1 i2 i3 i4 i5 i6 [1]");
    ck_assert_uint_eq(src.line, 8);  // 7 breaks: LF, CR, CRLF, CR, CR, LF, CR
    // `1;c\r2`: a number, a comment ended by CR, a number
    forms_of(&gc, BYTES("1#c\r2"), out, sizeof out, &src);
    ck_assert_str_eq(out, "i1 i2 [1]");
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_line_endings_positions)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;
    // The same error position under each ending (CRLF counted once, so line 3)
    const char *variants[] = {"1\n2\n  \0", "1\r2\r  \0", "1\r\n2\r\n  \0"};
    size_t lens[] = {7, 7, 9};
    for (int i = 0; i < 3; i++) {
        parse_source_init(&src, variants[i], lens[i]);
        ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
        ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
        ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
        ck_assert_uint_eq(src.line, 3);
        ck_assert_uint_eq(src.column, 3);
    }
    // The line after a CR-ended comment
    parse_source_init(&src, BYTES("# hi\r\0"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    ck_assert_uint_eq(src.line, 2);
    ck_assert_uint_eq(src.column, 1);
    // A CR and a CRLF inside a list
    parse_source_init(&src, BYTES("(a # c\rb\r\nc)"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_uint_eq(src.line, 3);
    // The unclosed-paren rescan on CR-only input
    ParseStatus st;
    parse_source_init(&src, BYTES("(fn f\r(x\r"));
    parse_next(&gc, &src, &st, &diag);
    ck_assert_int_eq(st, PARSE_INCOMPLETE);
    ck_assert_uint_eq(diag.line, 1);
    ck_assert_uint_eq(diag.column, 1);
    gc_free_all(&gc);
}
END_TEST

// ---- Unbalanced parens (#101) ----
// The message texts are checked by tests/errors; these check the statuses.

// PARSE_INCOMPLETE is "more text could finish this"; the REPL waits on it
// and reports every PARSE_ERROR at once (#105).
START_TEST(test_parse_incomplete_vs_error)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;
    const char *incomplete[] = {"(", "(a (b", "'", "(a '"};
    for (size_t i = 0; i < sizeof incomplete / sizeof *incomplete; i++) {
        parse_source_init(&src, incomplete[i], strlen(incomplete[i]));
        ck_assert_int_eq(next_status(&gc, &src), PARSE_INCOMPLETE);
    }
    const char *errors[] = {")", "(a))", "(a \"\\q\")", "(a \"str", "\"abc\\", "\"a\nb\"", "\"a\rb\"", "\"a\r\nb\"", "(a ')", "99999999999999999999"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        parse_source_init(&src, errors[i], strlen(errors[i]));
        ParseStatus st;
        do { st = next_status(&gc, &src); } while (st == PARSE_OK);
        ck_assert_int_eq(st, PARSE_ERROR);
    }
    // A NUL is an error even inside an open list
    parse_source_init(&src, BYTES("(a \0"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);

    ck_assert_int_eq(parse_open_depth("", 0), 0);
    ck_assert_int_eq(parse_open_depth(BYTES("(a (b) # (((\n \"(\" (c")), 2);
    ck_assert_int_eq(parse_open_depth(BYTES("(a))")), 0);
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_unbalanced_statuses)
{
    GC gc;
    gc_init(&gc);
    ParseSource src;

    // An extra ) after a complete form: the form parses, the ) is an error
    parse_source_init(&src, BYTES("(+ 1 2))"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    parse_source_init(&src, BYTES(")"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);

    // A quote prefix with nothing after it, before ) or at the end
    parse_source_init(&src, BYTES("(a ')"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    parse_source_init(&src, BYTES("(a `"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_INCOMPLETE);
    parse_source_init(&src, BYTES(",@"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_INCOMPLETE);

    // Column-1 forms inside a form that does close stay valid: the
    // indentation hint only refines an error, it never makes one
    Value *v = parse(&gc, "(list\n(a)\n(b))");
    ck_assert_ptr_nonnull(v);
    ck_assert_int_eq(list_length(v), 3);

    // The same calls with diagnostics on, through each report path
    ck_assert_ptr_null(parse(&gc, "(+ 1 2"));
    ck_assert_ptr_null(parse(&gc, "(f (x)\n  (g x)\n(h)\n"));      // column-1 hint
    ck_assert_ptr_null(parse(&gc, ")"));
    ck_assert_ptr_null(parse(&gc, "(a ')"));
    ck_assert_ptr_null(parse(&gc, "(\"a very long string literal that goes on and on\""));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_unclosed_deep_nesting)
{
    GC gc;
    gc_init(&gc);
    // Deeper than the diagnostic's initial stack, so it has to grow
    char src[201];
    memset(src, '(', 200);
    src[200] = '\0';
    ck_assert_ptr_null(parse(&gc, src));
    src[199] = 'x';
    ck_assert_ptr_null(parse(&gc, src));
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_parse_non_ascii_bytes)
{
    GC gc;
    gc_init(&gc);
    // Bytes >= 0x80 (UTF-8) go to the ctype functions as unsigned char
    Value *v = parse(&gc, "(\xc3\xa9t\xc3\xa9 \"\xe2\x9c\x93\")");
    ck_assert_ptr_nonnull(v);
    Value *sym = list_head(v);
    ck_assert_int_eq(sym->type, TYPE_SYMBOL);
    ck_assert_uint_eq(utstring_len(sym->data.as_symbol), 5);
    gc_free_all(&gc);
}
END_TEST

// `true`, `false`, `nil`, `inf` and `-inf` read as values, not symbols (#93).
START_TEST(test_parse_reserved_literals)
{
    GC gc;
    gc_init(&gc);
    ck_assert_ptr_eq(parse(&gc, "true"), TRUE);
    ck_assert_ptr_eq(parse(&gc, "false"), FALSE);
    ck_assert_ptr_eq(parse(&gc, "nil"), NIL);
    Value *v = parse(&gc, "inf");
    ck_assert(v != NULL && v->type == TYPE_FLOAT && isinf(v->data.as_float) && v->data.as_float > 0);
    v = parse(&gc, "-inf");
    ck_assert(v != NULL && v->type == TYPE_FLOAT && isinf(v->data.as_float) && v->data.as_float < 0);
    // Inside lists and quotes too: '(nil) holds the empty list, not a symbol
    char out[256];
    ck_assert_str_eq(forms_text(&gc, "(true false nil inf -inf)", out, sizeof out), "(true false () inf -inf)");
    ck_assert_str_eq(forms_text(&gc, "'nil", out, sizeof out), "(quote ())");
    v = parse(&gc, "(nil)");
    ck_assert(v != NULL && list_head(v) == NIL);
    v = parse(&gc, "'true");
    ck_assert(v != NULL && list_index(v, 1) == TRUE);
    // The float is positioned like a number
    ParseSource src;
    parse_source_init(&src, BYTES("\n  inf"));
    v = parse_next(&gc, &src, NULL, NULL);
    ck_assert_ptr_nonnull(v);
    ck_assert_uint_eq(srcpos_line(srcpos_of(v).pos), 2);
    ck_assert_uint_eq(srcpos_column(srcpos_of(v).pos), 3);
    // Only the exact words: everything else stays a symbol
    const char *symbols[] = {"True", "TRUE", "truex", "xtrue", "nil?", "-nil", "-true", "infinity",
                             "+inf", "-nan", "nan2", "inf.0", "Inf", "NaN", "@nil", "nil-list"};
    for (size_t i = 0; i < sizeof symbols / sizeof *symbols; i++) {
        v = parse(&gc, symbols[i]);
        ck_assert_msg(v != NULL && v->type == TYPE_SYMBOL, "%s", symbols[i]);
        ck_assert_str_eq(utstring_body(v->data.as_symbol), symbols[i]);
    }
    ck_assert_str_eq(forms_text(&gc, "\"true nil nan\"", out, sizeof out), "\"true nil nan\"");
    ck_assert_str_eq(forms_text(&gc, "true#c\nnil", out, sizeof out), "true ()");
    gc_free_all(&gc);
}
END_TEST

// `nan` is reserved: a syntax error, since floats are never NaN (#93, #255).
START_TEST(test_parse_nan_is_an_error)
{
    GC gc;
    gc_init(&gc);
    char out[256];
    const char *errors[] = {"nan", "(list 1 nan)", "'nan", "(nan)", "nan#c", "`(,nan)"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        ck_assert_msg(strcmp(forms_text(&gc, errors[i], out, sizeof out), "ERROR") == 0, "%s", errors[i]);
        ParseSource src;
        parse_source_init(&src, errors[i], strlen(errors[i]));
        ParseStatus st = PARSE_OK;
        while (parse_next(&gc, &src, &st, NULL) != NULL) {}
        ck_assert_msg(st == PARSE_ERROR, "%s: an error, not incomplete", errors[i]);
    }
    // Inside an unclosed list it is still the error, not "incomplete"
    ParseSource src;
    parse_source_init(&src, BYTES("(a nan"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_ERROR);
    gc_free_all(&gc);
}
END_TEST

// `@"..."` is the symbol with any name, using the string escapes (#93).
START_TEST(test_parse_escaped_symbol)
{
    GC gc;
    gc_init(&gc);
    Value *v = parse(&gc, "@\"a b\"");
    ck_assert(v != NULL && v->type == TYPE_SYMBOL);
    ck_assert_uint_eq(utstring_len(v->data.as_symbol), 3);
    ck_assert_str_eq(utstring_body(v->data.as_symbol), "a b");
    v = parse(&gc, "@\"true\"");  // a symbol, not the boolean
    ck_assert(v != NULL && v->type == TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(v->data.as_symbol), "true");
    v = parse(&gc, "@\"nan\"");  // and no NaN error
    ck_assert(v != NULL && v->type == TYPE_SYMBOL);
    v = parse(&gc, "@\"\"");
    ck_assert(v != NULL && v->type == TYPE_SYMBOL);
    ck_assert_uint_eq(utstring_len(v->data.as_symbol), 0);
    v = parse(&gc, "@\"q\\n\\t\\r\\\"\\\\\"");
    ck_assert(v != NULL && v->type == TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(v->data.as_symbol), "q\n\t\r\"\\");
    v = parse(&gc, "@\"foo\"");  // the same symbol as the bare name
    ck_assert(v != NULL && symbol_is(v, "foo"));

    char out[256];
    ck_assert_str_eq(forms_text(&gc, "(f @\"x y\" @\"z\")", out, sizeof out), "(f @\"x y\" z)");
    ck_assert_str_eq(forms_text(&gc, "'@\"a b\"", out, sizeof out), "(quote @\"a b\")");
    ck_assert_str_eq(forms_text(&gc, "@\"x\"y", out, sizeof out), "x y");  // like a string, it ends itself
    // Only `@"` starts one: `@x` and `@` are ordinary symbols, and `,@` still splices
    ck_assert_str_eq(forms_text(&gc, "(@x @ a@b)", out, sizeof out), "(@x @ a@b)");
    ck_assert_str_eq(forms_text(&gc, "a@\"b\"", out, sizeof out), "a@ \"b\"");
    ck_assert_str_eq(forms_text(&gc, "`(a ,@b ,@\"s\" , @\"t\")", out, sizeof out),
                     "(quasiquote (a (unquote-splicing b) (unquote-splicing \"s\") (unquote t)))");
    ck_assert_str_eq(forms_text(&gc, ",@x", out, sizeof out), "(unquote-splicing x)");
    // Errors: the string's own, and a NUL, which no interned name can hold
    const char *errors[] = {"@\"abc", "@\"a\\qb\"", "@\"a\nb\"", "@\"a\\0b\"", "(@\"\\0\")"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        ParseSource src;
        parse_source_init(&src, errors[i], strlen(errors[i]));
        ParseStatus st = PARSE_OK;
        while (parse_next(&gc, &src, &st, NULL) != NULL) {}
        ck_assert_msg(st == PARSE_ERROR, "%s: an error", errors[i]);
    }
    // Positioned at the `@`
    ParseSource src;
    parse_source_init(&src, BYTES("(a\n  @\"b c\")"));
    v = parse_next(&gc, &src, NULL, NULL);
    ck_assert_ptr_nonnull(v);
    Value *cell = list_tail(v);
    ck_assert_uint_eq(srcpos_line(srcpos_of(list_head(cell)).pos), 2);
    ck_assert_uint_eq(srcpos_column(srcpos_of(list_head(cell)).pos), 3);
    gc_free_all(&gc);
}
END_TEST

// `*x` reads as (%spread x), like a quote prefix, but only at the start of a
// token and before more of it (#295): `*` alone and `a*b` are symbols.
START_TEST(test_parse_spread)
{
    GC gc;
    gc_init(&gc);
    char out[256];
    ck_assert_str_eq(forms_text(&gc, "*xs", out, sizeof out), "(%spread xs)");
    ck_assert_str_eq(forms_text(&gc, "(f *xs 1 *ys)", out, sizeof out), "(f (%spread xs) 1 (%spread ys))");
    ck_assert_str_eq(forms_text(&gc, "(lambda (a *rest) rest)", out, sizeof out),
                     "(lambda (a (%spread rest)) rest)");
    // `*` alone, inside a token, or before a delimiter: the symbol `*`
    ck_assert_str_eq(forms_text(&gc, "(* 2 3)", out, sizeof out), "(* 2 3)");
    ck_assert_str_eq(forms_text(&gc, "(a*b list*xs a* *)", out, sizeof out), "(a*b list*xs a* *)");
    ck_assert_str_eq(forms_text(&gc, "(*)", out, sizeof out), "(*)");
    ck_assert_str_eq(forms_text(&gc, "* \"s\"", out, sizeof out), "* \"s\"");
    ck_assert_str_eq(forms_text(&gc, "*#c\n1", out, sizeof out), "* 1");
    // Earmuffs are a spread too (Q2' (a)): only the first star counts
    ck_assert_str_eq(forms_text(&gc, "*foo*", out, sizeof out), "(%spread foo*)");
    // The rest of the token is read as a form of its own
    ck_assert_str_eq(forms_text(&gc, "*true", out, sizeof out), "(%spread true)");
    ck_assert_str_eq(forms_text(&gc, "*nil", out, sizeof out), "(%spread ())");
    ck_assert_str_eq(forms_text(&gc, "*1", out, sizeof out), "(%spread 1)");
    ck_assert_str_eq(forms_text(&gc, "*@\"a b\"", out, sizeof out), "(%spread @\"a b\")");
    ck_assert_str_eq(forms_text(&gc, "`(f *,x)", out, sizeof out),
                     "(quasiquote (f (%spread (unquote x))))");
    ck_assert_str_eq(forms_text(&gc, "'*x", out, sizeof out), "(quote (%spread x))");
    // A symbol whose name starts with `*` prints escaped, so it reads back
    ck_assert_str_eq(forms_text(&gc, "@\"*x\"", out, sizeof out), "@\"*x\"");
    // `**` is reserved (Q3 (a)), whatever follows it; so are the old reader
    // errors after the star
    const char *errors[] = {"**", "**opts", "(lambda (a **opts) a)", "(f **xs)", "***x", "*nan", "*<f>",
                            "*;", "(*a **)", "*(f x)", "(g *(rest xs))", "*\"s\"", "(f *\"a\" 1)", "'*\"s\"", "(g *())", "(f *(", "'*(a)"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; i++) {
        ck_assert_msg(strcmp(forms_text(&gc, errors[i], out, sizeof out), "ERROR") == 0, "%s", errors[i]);
        ParseSource src;
        parse_source_init(&src, errors[i], strlen(errors[i]));
        ParseStatus st = PARSE_OK;
        while (parse_next(&gc, &src, &st, NULL) != NULL) {}
        ck_assert_msg(st == PARSE_ERROR, "%s: an error, not incomplete", errors[i]);
    }
    // `*(` is reserved (Q6 (c)), but `*` alone, `*` before a space or `)`, and a
    // `*` inside a token are still the symbol, and `(* (+ 1 2) 4)` still multiplies
    ck_assert_str_eq(forms_text(&gc, "(* (+ 1 2) 4)", out, sizeof out), "(* (+ 1 2) 4)");
    ck_assert_str_eq(forms_text(&gc, "*", out, sizeof out), "*");
    ck_assert_str_eq(forms_text(&gc, "(f * x)", out, sizeof out), "(f * x)");
    ck_assert_str_eq(forms_text(&gc, "(f *)", out, sizeof out), "(f *)");
    ck_assert_str_eq(forms_text(&gc, "a*(b)", out, sizeof out), "a* (b)");
    // `*` then `;` is the symbol `*` then the `;` error, so it is an error too
    ParseSource src;
    parse_source_init(&src, BYTES("*"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_OK);
    parse_source_init(&src, BYTES("(f *x"));
    ck_assert_int_eq(next_status(&gc, &src), PARSE_INCOMPLETE);

    // Positions: the form and its head at the star, the operand at itself
    parse_source_init(&src, BYTES("(f\n  *xs)"));
    Value *v = parse_next(&gc, &src, NULL, NULL);
    ck_assert_ptr_nonnull(v);
    Value *spread = list_index(v, 1);
    ck_assert(reader_is_spread(spread));
    ck_assert_uint_eq(srcpos_line(srcpos_of(spread).pos), 2);
    ck_assert_uint_eq(srcpos_column(srcpos_of(spread).pos), 3);
    ck_assert_uint_eq(srcpos_column(srcpos_of(list_head(spread)).pos), 3);
    ck_assert_uint_eq(srcpos_column(srcpos_of(list_index(spread, 1)).pos), 4);

    // reader_is_spread: only a list headed by the interned `%spread`
    ck_assert(reader_is_spread(parse(&gc, "(%spread x)")));
    ck_assert(reader_is_spread(parse(&gc, "(%spread)")));  // malformed, but a spread form
    ck_assert(!reader_is_spread(parse(&gc, "(%spreadx x)")));
    ck_assert(!reader_is_spread(parse(&gc, "(%sprea x)")));
    ck_assert(!reader_is_spread(parse(&gc, "%spread")));
    ck_assert(!reader_is_spread(parse(&gc, "()")));
    ck_assert(!reader_is_spread(parse(&gc, "((%spread x))")));
    gc_free_all(&gc);
}
END_TEST

// repr's bare-or-escaped test agrees with the reader (#93).
START_TEST(test_symbol_name_is_bare)
{
    const char *bare[] = {"a", "foo-bar", "+", "-", "<", "<=", "<1", "a'b", "a,b", "@", "@x", "a@b", "-nan",
                          "nan2", "True", "a<b", "\xc3\xa9t\xc3\xa9", "_", "*", "a*b", "a*", "%spread"};
    for (size_t i = 0; i < sizeof bare / sizeof *bare; i++) {
        ck_assert_msg(reader_symbol_name_is_bare(bare[i], strlen(bare[i])), "%s should print bare", bare[i]);
    }
    const char *escaped[] = {"", "true", "false", "nil", "inf", "-inf", "nan", "1", "1x", "-1", "-1x", "'a",
                             "`a", ",a", ",@a", "<a", "<Z>", "a b", "a\tb", "a\nb", "a\rb", "(", ")", "a(", "\"",
                             "a#b", "#", "a;b", ";", "*rest", "**", "**a", "*a*", "*1"};
    for (size_t i = 0; i < sizeof escaped / sizeof *escaped; i++) {
        ck_assert_msg(!reader_symbol_name_is_bare(escaped[i], strlen(escaped[i])), "%s should be escaped",
                      escaped[i]);
    }
    ck_assert(reader_is_reserved_word(BYTES("nan")));
    ck_assert(!reader_is_reserved_word(BYTES("nanx")));
    ck_assert(!reader_is_reserved_word(BYTES("tru")));
}
END_TEST

// ---- The C locale never matters (#386) ----

// Set a locale that writes 3,14. The name differs by platform, and a Linux
// machine may have none installed.
static bool set_decimal_comma_locale(void) {
    static const char *const NAMES[] = {
        "German_Germany.1252", "de_DE.ISO-8859-1", "de_DE.UTF-8", "de_DE", "fr_FR.UTF-8",
    };
    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        if (setlocale(LC_ALL, NAMES[i]) && strcmp(localeconv()->decimal_point, ",") == 0) return true;
    }
    return false;
}

static void restore_locale(void) {
    setlocale(LC_ALL, "C");
}

START_TEST(test_reader_and_repr_ignore_the_locale)
{
    if (!set_decimal_comma_locale()) {
        printf("test_reader_and_repr_ignore_the_locale: skipped, no decimal-comma locale here\n");
        return;
    }
    GC gc;
    gc_init(&gc);
    Value *v = parse(&gc, "3.14");
    ck_assert(v != NULL && v->type == TYPE_FLOAT && v->data.as_float == 3.14);
    ck_assert_str_eq(utstring_body(repr(&gc, v)), "3.14");
    v = parse(&gc, "-2.5e-7");
    ck_assert(v != NULL);
    ck_assert_str_eq(utstring_body(repr(&gc, v)), "-2.5e-7");

    // UTF-8 "xày": its last byte of "à", 0xA0, is a space in code page 1252.
    v = parse(&gc, "x\xC3\xA0y");
    ck_assert(v != NULL && v->type == TYPE_SYMBOL);
    ck_assert_str_eq(utstring_body(v->data.as_symbol), "x\xC3\xA0y");
    // Above ASCII, no byte ends a symbol, and none is a letter after `<`.
    for (int c = 0x80; c < 0x100; c++) {
        char inside[] = {'a', (char)c, 'b'}, angle[] = {'<', (char)c};
        ck_assert_msg(reader_symbol_name_is_bare(inside, 3), "byte %02x ends a symbol", c);
        ck_assert_msg(reader_symbol_name_is_bare(angle, 2), "byte %02x is a letter", c);
    }
    gc_free_all(&gc);
}
END_TEST

Suite *parser_suite(void)
{
    Suite *s;
    TCase *tc_core;

    s = suite_create("Parser");
    tc_core = tcase_create("Core");

    tcase_add_test(tc_core, test_parse_integer);
    tcase_add_test(tc_core, test_parse_negative_integer);
    tcase_add_test(tc_core, test_parse_float);
    tcase_add_test(tc_core, test_parse_string);
    tcase_add_test(tc_core, test_parse_string_with_escapes);
    tcase_add_test(tc_core, test_parse_all_known_escapes);
    tcase_add_test(tc_core, test_parse_unknown_escape_is_error);
    tcase_add_test(tc_core, test_parse_symbol);
    tcase_add_test(tc_core, test_parse_operator_symbol);
    tcase_add_test(tc_core, test_parse_empty_list);
    tcase_add_test(tc_core, test_parse_simple_list);
    tcase_add_test(tc_core, test_parse_nested_list);
    tcase_add_test(tc_core, test_parse_function_call);
    tcase_add_test(tc_core, test_parse_with_comments);
    tcase_add_test(tc_core, test_parse_list_with_whitespace);
    tcase_add_test(tc_core, test_parse_mixed_types);
    tcase_add_test(tc_core, test_parse_int_bounds);
    tcase_add_test(tc_core, test_parse_int_out_of_range);
    tcase_add_test(tc_core, test_parse_nul_outside_string_is_error);
    tcase_add_test(tc_core, test_parse_nesting_too_deep_is_error);
    tcase_add_test(tc_core, test_parse_out_of_stack_is_too_deep);
    tcase_add_test(tc_core, test_parse_radix_integers);
    tcase_add_test(tc_core, test_parse_radix_out_of_range);
    tcase_add_test(tc_core, test_parse_float_exponent);
    tcase_add_test(tc_core, test_parse_digit_separators);
    tcase_add_test(tc_core, test_parse_leading_zeros);
    tcase_add_test(tc_core, test_parse_malformed_numbers_are_errors);
    tcase_add_test(tc_core, test_parse_hash_ends_token);
    tcase_add_test(tc_core, test_hash_comments_everywhere);
    tcase_add_test(tc_core, test_hash_in_string_and_comment_content);
    tcase_add_test(tc_core, test_semicolon_is_an_error);
    tcase_add_test(tc_core, test_angle_letter_is_an_error);
    tcase_add_test(tc_core, test_parse_nul_inside_string_is_a_byte);
    tcase_add_test(tc_core, test_parse_respects_length);
    tcase_add_test(tc_core, test_parse_next_walks_forms);
    tcase_add_test(tc_core, test_lone_cr_ends_comment);
    tcase_add_test(tc_core, test_line_endings_positions);
    tcase_add_test(tc_core, test_parse_incomplete_vs_error);
    tcase_add_test(tc_core, test_parse_unbalanced_statuses);
    tcase_add_test(tc_core, test_parse_unclosed_deep_nesting);
    tcase_add_test(tc_core, test_parse_non_ascii_bytes);
    tcase_add_test(tc_core, test_parse_reserved_literals);
    tcase_add_test(tc_core, test_parse_nan_is_an_error);
    tcase_add_test(tc_core, test_parse_escaped_symbol);
    tcase_add_test(tc_core, test_symbol_name_is_bare);
    tcase_add_test(tc_core, test_parse_spread);

    suite_add_tcase(s, tc_core);

    TCase *tc_locale = tcase_create("Locale");
    tcase_add_checked_fixture(tc_locale, NULL, restore_locale);
    tcase_add_test(tc_locale, test_reader_and_repr_ignore_the_locale);
    suite_add_tcase(s, tc_locale);

    return s;
}

int main(int argc, char **argv)
{
    int number_failed;
    Suite *s;
    SRunner *sr;

    s = parser_suite();
    sr = srunner_create(s);

    number_failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);

    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
