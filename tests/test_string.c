// Tests for the string intrinsics (src/builtins/intrinsics_string.c), plus the string
// parts of `count`, `<`/`>` ordering, `=` and hashing, and NUL bytes through
// printing, symbols, paths and panics.
//
// Multi-byte text is written as C hex escapes, split into separate literals so
// a following hex digit isn't swallowed: "\xc3\xa9" is U+00E9 (2 bytes) and
// "\xe2\x82\xac" is U+20AC (3 bytes).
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
#include "types/value.h"
#include "types/list.h"
#include "types/int.h"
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

static int64_t run_int(Interp *in, const char *src) {
    Value *v = run(in, src);
    ck_assert_msg(v->type == TYPE_INT, "expected an int from %s", src);
    return v->data.as_int;
}

static bool run_missing(Interp *in, const char *src) {
    return run(in, src) == MISSING;
}

// Compares the result's full bytes, so embedded NULs count.
static void assert_string(Interp *in, const char *src, const char *expected, size_t len) {
    Value *v = run(in, src);
    ck_assert_msg(v->type == TYPE_STRING, "expected a string from %s", src);
    UT_string *s = v->data.as_string;
    ck_assert_msg(utstring_len(s) == len, "length %zu, expected %zu, from %s", (size_t)utstring_len(s), len, src);
    ck_assert_msg(memcmp(utstring_body(s), expected, len) == 0, "wrong bytes from %s", src);
}

#define ASSERT_STR(in, src, lit) assert_string((in), (src), (lit), sizeof(lit) - 1)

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

#define ck_assert_panics(in, src, expected)                                    \
    do {                                                                       \
        bool panicked_ = eval_panics((in), (src));                             \
        ck_assert_msg(panicked_, "expected a panic from: %s", (src));          \
        ck_assert_str_eq(panic_message(), (expected));                         \
    } while (0)

// ---- count -------------------------------------------------------------------

START_TEST(test_count)
{
    Interp in; interp_init(&in);
    ck_assert_int_eq(run_int(&in, "(count \"\")"), 0);
    ck_assert_int_eq(run_int(&in, "(count \"hello\")"), 5);
    // Byte length, not code points
    ck_assert_int_eq(run_int(&in, "(count \"h\xc3\xa9llo\")"), 6);
    ck_assert_int_eq(run_int(&in, "(count \"\xe2\x82\xac\")"), 3);
    // Embedded NUL counts
    ck_assert_int_eq(run_int(&in, "(count (from-bytes '(97 0 98)))"), 3);
    ck_assert_int_eq(run_int(&in, "(count '(1 2 3))"), 3);
    ck_assert_int_eq(run_int(&in, "(count '())"), 0);
    ck_assert_int_eq(run_int(&in, "(count (dict ('a 1)))"), 1);
    ck_assert_panics(&in, "(count 5)", "count expects a dict, set, list or string, but got 5");
    interp_free(&in);
}
END_TEST

// ---- byte --------------------------------------------------------------------

START_TEST(test_byte)
{
    Interp in; interp_init(&in);
    ck_assert_int_eq(run_int(&in, "(byte \"abc\" 0)"), 97);
    ck_assert_int_eq(run_int(&in, "(byte \"abc\" 2)"), 99);
    ck_assert(run_missing(&in, "(byte \"abc\" 3)"));
    ck_assert(run_missing(&in, "(byte \"abc\" -1)"));
    ck_assert(run_missing(&in, "(byte \"\" 0)"));
    // Bytes above 127 are 128-255, never negative
    ck_assert_int_eq(run_int(&in, "(byte \"\xc3\xa9\" 0)"), 0xc3);
    ck_assert_int_eq(run_int(&in, "(byte \"\xc3\xa9\" 1)"), 0xa9);
    ck_assert_int_eq(run_int(&in, "(byte (from-bytes '(255)) 0)"), 255);
    ck_assert_int_eq(run_int(&in, "(byte (from-bytes '(97 0 98)) 1)"), 0);
    ck_assert_int_eq(run_int(&in, "(byte (from-bytes '(97 0 98)) 2)"), 98);
    ck_assert_panics(&in, "(byte 5 0)", "byte expects a string, but got 5");
    ck_assert_panics(&in, "(byte \"a\" \"0\")", "byte expects an int, but got \"0\"");
    ck_assert_panics(&in, "(byte \"a\")", "byte expects exactly 2 arguments, but got 1");
    interp_free(&in);
}
END_TEST

// ---- slice -------------------------------------------------------------------

START_TEST(test_slice)
{
    Interp in; interp_init(&in);
    ASSERT_STR(&in, "(slice \"hello\" 1 3)", "el");
    ASSERT_STR(&in, "(slice \"hello\" 0 5)", "hello");
    ASSERT_STR(&in, "(slice \"hello\" 2 2)", "");
    ASSERT_STR(&in, "(slice \"hello\" 5 5)", "");
    ASSERT_STR(&in, "(slice \"\" 0 0)", "");
    ck_assert(run_missing(&in, "(slice \"hello\" 3 2)"));
    ck_assert(run_missing(&in, "(slice \"hello\" -1 2)"));
    ck_assert(run_missing(&in, "(slice \"hello\" 0 6)"));
    ck_assert(run_missing(&in, "(slice \"hello\" 6 6)"));
    ck_assert(run_missing(&in, "(slice \"\" 0 1)"));
    // Embedded NUL survives a slice
    assert_string(&in, "(slice (from-bytes '(97 0 98 99)) 1 3)", "\0" "b", 2);
    ck_assert_panics(&in, "(slice \"a\" 0)", "slice expects exactly 3 arguments, but got 2");
    ck_assert_panics(&in, "(slice 'a 0 1)", "slice expects a string, but got a");
    interp_free(&in);
}
END_TEST

START_TEST(test_slice_utf8_boundaries)
{
    Interp in; interp_init(&in);
    // "a" U+00E9 "b" U+20AC "c": bytes a | c3 a9 | b | e2 82 ac | c  (8 bytes)
    const char *s = "\"a\xc3\xa9" "b\xe2\x82\xac" "c\"";
    char buf[128];
#define SLICE(a, b) (snprintf(buf, sizeof buf, "(slice %s %d %d)", s, (a), (b)), buf)
    ASSERT_STR(&in, SLICE(1, 3), "\xc3\xa9");          // whole 2-byte char
    ASSERT_STR(&in, SLICE(4, 7), "\xe2\x82\xac");      // whole 3-byte char
    ASSERT_STR(&in, SLICE(0, 8), "a\xc3\xa9" "b\xe2\x82\xac" "c");
    // Start or end inside a sequence
    ck_assert(run_missing(&in, SLICE(2, 3)));  // start on continuation
    ck_assert(run_missing(&in, SLICE(1, 2)));  // end on continuation
    ck_assert(run_missing(&in, SLICE(5, 7)));
    ck_assert(run_missing(&in, SLICE(4, 6)));
    ck_assert(run_missing(&in, SLICE(0, 2)));
    // An empty slice inside a sequence is still a split
    ck_assert(run_missing(&in, SLICE(2, 2)));
    // Boundary at the very end is fine
    ASSERT_STR(&in, SLICE(8, 8), "");
#undef SLICE
    interp_free(&in);
}
END_TEST

// ---- find --------------------------------------------------------------------

START_TEST(test_find)
{
    Interp in; interp_init(&in);
    ck_assert_int_eq(run_int(&in, "(find \"hello world\" \"o\")"), 4);
    ck_assert_int_eq(run_int(&in, "(find \"hello world\" \"world\")"), 6);
    ck_assert_int_eq(run_int(&in, "(find \"hello\" \"hello\")"), 0);
    ck_assert(run_missing(&in, "(find \"hello\" \"help\")"));
    ck_assert(run_missing(&in, "(find \"hello\" \"hello!\")"));
    ck_assert(run_missing(&in, "(find \"\" \"a\")"));
    // Start offset
    ck_assert_int_eq(run_int(&in, "(find \"hello world\" \"o\" 5)"), 7);
    ck_assert_int_eq(run_int(&in, "(find \"hello world\" \"o\" 4)"), 4);
    ck_assert(run_missing(&in, "(find \"hello world\" \"o\" 8)"));
    ck_assert(run_missing(&in, "(find \"abc\" \"a\" 1)"));
    // Empty needle matches at the start offset, including at the very end
    ck_assert_int_eq(run_int(&in, "(find \"abc\" \"\")"), 0);
    ck_assert_int_eq(run_int(&in, "(find \"abc\" \"\" 2)"), 2);
    ck_assert_int_eq(run_int(&in, "(find \"abc\" \"\" 3)"), 3);
    ck_assert_int_eq(run_int(&in, "(find \"\" \"\")"), 0);
    // Start out of range
    ck_assert(run_missing(&in, "(find \"abc\" \"a\" 4)"));
    ck_assert(run_missing(&in, "(find \"abc\" \"\" 4)"));
    ck_assert(run_missing(&in, "(find \"abc\" \"a\" -1)"));
    // Overlapping prefixes
    ck_assert_int_eq(run_int(&in, "(find \"aaab\" \"aab\")"), 1);
    // Multi-byte: offsets are bytes
    ck_assert_int_eq(run_int(&in, "(find \"h\xc3\xa9llo\" \"llo\")"), 3);
    ck_assert_int_eq(run_int(&in, "(find \"h\xc3\xa9llo\" \"\xc3\xa9\")"), 1);
    // A start offset inside a sequence is refused
    ck_assert(run_missing(&in, "(find \"h\xc3\xa9llo\" \"l\" 2)"));
    // Embedded NULs are ordinary bytes
    ck_assert_int_eq(run_int(&in, "(find (from-bytes '(97 0 98 0 99)) (from-bytes '(0 99)))"), 3);
    ck_assert_int_eq(run_int(&in, "(find (from-bytes '(97 0 98)) (from-bytes '(0)))"), 1);
    ck_assert(run_missing(&in, "(find (from-bytes '(97 0 98)) (from-bytes '(98 0)))"));
    ck_assert_panics(&in, "(find 'a \"a\")", "find expects a string, but got a");
    ck_assert_panics(&in, "(find \"a\")", "find expects 2 or 3 arguments, but got 1");
    interp_free(&in);
}
END_TEST

// ---- starts-with / ends-with -------------------------------------------------

START_TEST(test_starts_ends_with)
{
    Interp in; interp_init(&in);
    ck_assert(run_true(&in, "(starts-with \"hello\" \"he\")"));
    ck_assert(run_true(&in, "(starts-with \"hello\" \"hello\")"));
    ck_assert(run_true(&in, "(starts-with \"hello\" \"\")"));
    ck_assert(run_true(&in, "(starts-with \"\" \"\")"));
    ck_assert(!run_true(&in, "(starts-with \"hello\" \"lo\")"));
    ck_assert(!run_true(&in, "(starts-with \"he\" \"hello\")"));
    ck_assert(!run_true(&in, "(starts-with \"\" \"a\")"));
    ck_assert(run_true(&in, "(ends-with \"hello\" \"lo\")"));
    ck_assert(run_true(&in, "(ends-with \"hello\" \"hello\")"));
    ck_assert(run_true(&in, "(ends-with \"hello\" \"\")"));
    ck_assert(run_true(&in, "(ends-with \"\" \"\")"));
    ck_assert(!run_true(&in, "(ends-with \"hello\" \"he\")"));
    ck_assert(!run_true(&in, "(ends-with \"lo\" \"hello\")"));
    ck_assert(!run_true(&in, "(ends-with \"\" \"a\")"));
    // Multi-byte
    ck_assert(run_true(&in, "(starts-with \"\xc3\xa9t\xc3\xa9\" \"\xc3\xa9\")"));
    ck_assert(run_true(&in, "(ends-with \"\xc3\xa9t\xc3\xa9\" \"t\xc3\xa9\")"));
    // Embedded NUL: "a\0b" vs "a\0c"
    ck_assert(run_true(&in, "(starts-with (from-bytes '(97 0 98)) (from-bytes '(97 0)))"));
    ck_assert(!run_true(&in, "(starts-with (from-bytes '(97 0 98)) (from-bytes '(97 0 99)))"));
    ck_assert(run_true(&in, "(ends-with (from-bytes '(97 0 98)) (from-bytes '(0 98)))"));
    ck_assert(!run_true(&in, "(ends-with (from-bytes '(97 0 98)) (from-bytes '(0 99)))"));
    ck_assert_panics(&in, "(starts-with 1 \"a\")", "starts-with expects a string, but got 1");
    ck_assert_panics(&in, "(ends-with \"a\" 1)", "ends-with expects a string, but got 1");
    interp_free(&in);
}
END_TEST

// ---- Indexes past 32 bits (#398) --------------------------------------------

// An offset or byte whose low 32 bits are in range is still out of range: it
// must not be cut to an int (or a 32-bit size_t) before the check. 2^32 cuts
// to 0, 2^32 + 1 to 1, -2^32 to 0, and 2^63 - 1 to -1.
START_TEST(test_byte_index_not_truncated)
{
    Interp in; interp_init(&in);
    ck_assert(run_missing(&in, "(byte \"abc\" 4294967296)"));
    ck_assert(run_missing(&in, "(byte \"abc\" 4294967298)"));
    ck_assert(run_missing(&in, "(byte \"abc\" -4294967296)"));
    ck_assert(run_missing(&in, "(byte \"abc\" -4294967295)"));
    ck_assert(run_missing(&in, "(byte \"abc\" 9223372036854775807)"));
    ck_assert(run_missing(&in, "(byte \"abc\" -9223372036854775808)"));
    interp_free(&in);
}
END_TEST

START_TEST(test_slice_offsets_not_truncated)
{
    Interp in; interp_init(&in);
    // start alone, end alone, and both
    ck_assert(run_missing(&in, "(slice \"abc\" -4294967296 2)"));
    ck_assert(run_missing(&in, "(slice \"abc\" 4294967296 2)"));
    ck_assert(run_missing(&in, "(slice \"abc\" 0 4294967298)"));
    ck_assert(run_missing(&in, "(slice \"abc\" 0 -4294967294)"));
    ck_assert(run_missing(&in, "(slice \"abc\" 4294967296 4294967298)"));
    ck_assert(run_missing(&in, "(slice \"abc\" -4294967296 -4294967294)"));
    ck_assert(run_missing(&in, "(slice \"abc\" 0 9223372036854775807)"));
    ck_assert(run_missing(&in, "(slice \"abc\" -9223372036854775808 9223372036854775807)"));
    interp_free(&in);
}
END_TEST

START_TEST(test_find_start_not_truncated)
{
    Interp in; interp_init(&in);
    ck_assert(run_missing(&in, "(find \"abc\" \"a\" 4294967296)"));
    ck_assert(run_missing(&in, "(find \"abc\" \"c\" -4294967296)"));
    ck_assert(run_missing(&in, "(find \"abc\" \"\" 4294967297)"));
    ck_assert(run_missing(&in, "(find \"abc\" \"\" 9223372036854775807)"));
    interp_free(&in);
}
END_TEST

START_TEST(test_from_bytes_values_not_truncated)
{
    Interp in; interp_init(&in);
    ck_assert_panics(&in, "(from-bytes '(4294967361))", "from-bytes expects ints from 0 to 255, but got 4294967361");
    ck_assert_panics(&in, "(from-bytes '(-4294967231))", "from-bytes expects ints from 0 to 255, but got -4294967231");
    interp_free(&in);
}
END_TEST

// ---- parse-int ---------------------------------------------------------------

START_TEST(test_parse_int)
{
    Interp in; interp_init(&in);
    ck_assert_int_eq(run_int(&in, "(parse-int \"0\")"), 0);
    ck_assert_int_eq(run_int(&in, "(parse-int \"42\")"), 42);
    ck_assert_int_eq(run_int(&in, "(parse-int \"-42\")"), -42);
    ck_assert_int_eq(run_int(&in, "(parse-int \"+7\")"), 7);
    ck_assert_int_eq(run_int(&in, "(parse-int \"007\")"), 7);
    // Range: 64-bit, same as integer literals
    ck_assert_int_eq(run_int(&in, "(parse-int \"9223372036854775807\")"), INT64_MAX);
    ck_assert_int_eq(run_int(&in, "(parse-int \"-9223372036854775808\")"), INT64_MIN);
    ck_assert(run_missing(&in, "(parse-int \"9223372036854775808\")"));
    ck_assert_int_eq(run_int(&in, "(parse-int \"4294967296\")"), 4294967296);
    ck_assert(run_missing(&in, "(parse-int \"-9223372036854775809\")"));
    ck_assert(run_missing(&in, "(parse-int \"99999999999999999999999\")"));
    // Not a number
    ck_assert(run_missing(&in, "(parse-int \"\")"));
    ck_assert(run_missing(&in, "(parse-int \"-\")"));
    ck_assert(run_missing(&in, "(parse-int \"+\")"));
    ck_assert(run_missing(&in, "(parse-int \"abc\")"));
    ck_assert(run_missing(&in, "(parse-int \"12abc\")"));
    ck_assert(run_missing(&in, "(parse-int \"1.5\")"));
    ck_assert(run_missing(&in, "(parse-int \" 1\")"));
    ck_assert(run_missing(&in, "(parse-int \"1 \")"));
    ck_assert(run_missing(&in, "(parse-int \"0x10\")"));
    ck_assert(run_missing(&in, "(parse-int \"--1\")"));
    // An embedded NUL must not truncate the number: "12\0" is not 12
    ck_assert(run_missing(&in, "(parse-int (from-bytes '(49 50 0 51)))"));
    ck_assert(run_missing(&in, "(parse-int (from-bytes '(49 50 0)))"));
    ck_assert(run_missing(&in, "(parse-int (from-bytes '(0)))"));
    ck_assert_panics(&in, "(parse-int 5)", "parse-int expects a string, but got 5");
    interp_free(&in);
}
END_TEST

// ---- bytes / from-bytes ------------------------------------------------------

START_TEST(test_bytes_roundtrip)
{
    Interp in; interp_init(&in);
    ck_assert_str_eq(utstring_body(repr(&in.gc, run(&in, "(bytes \"abc\")"))), "(97 98 99)");
    ck_assert(is_nil(run(&in, "(bytes \"\")")));
    ck_assert_str_eq(utstring_body(repr(&in.gc, run(&in, "(bytes \"\xc3\xa9\xe2\x82\xac\")"))),
                     "(195 169 226 130 172)");
    ck_assert_str_eq(utstring_body(repr(&in.gc, run(&in, "(bytes (from-bytes '(97 0 255 128)))"))),
                     "(97 0 255 128)");
    ASSERT_STR(&in, "(from-bytes '(104 105))", "hi");
    ASSERT_STR(&in, "(from-bytes '())", "");
    ASSERT_STR(&in, "(from-bytes '(195 169))", "\xc3\xa9");
    assert_string(&in, "(from-bytes '(97 0 98))", "a\0b", 3);
    assert_string(&in, "(from-bytes '(0))", "\0", 1);
    ck_assert(run_true(&in, "(= (from-bytes (bytes \"h\xc3\xa9llo\")) \"h\xc3\xa9llo\")"));
    // Every byte value round-trips
    ck_assert(run_true(&in, "(= (bytes (from-bytes (bytes (from-bytes '(0 1 127 128 254 255))))) '(0 1 127 128 254 255))"));
    interp_free(&in);
}
END_TEST

START_TEST(test_from_bytes_errors)
{
    Interp in; interp_init(&in);
    ck_assert_panics(&in, "(from-bytes '(256))", "from-bytes expects ints from 0 to 255, but got 256");
    ck_assert_panics(&in, "(from-bytes '(97 -1))", "from-bytes expects ints from 0 to 255, but got -1");
    ck_assert_panics(&in, "(from-bytes '(\"a\"))", "from-bytes expects a list of ints, but it contains \"a\"");
    ck_assert_panics(&in, "(from-bytes '(1.5))", "from-bytes expects a list of ints, but it contains 1.5");
    ck_assert_panics(&in, "(from-bytes 5)", "from-bytes expects a list, but got 5");
    ck_assert_panics(&in, "(bytes 5)", "bytes expects a string, but got 5");
    interp_free(&in);
}
END_TEST

// ---- join --------------------------------------------------------------------

START_TEST(test_join)
{
    Interp in; interp_init(&in);
    ASSERT_STR(&in, "(join '(\"a\" \"b\" \"c\") \", \")", "a, b, c");
    ASSERT_STR(&in, "(join '(\"a\" \"b\" \"c\") \"\")", "abc");
    ASSERT_STR(&in, "(join '(\"only\") \",\")", "only");
    ASSERT_STR(&in, "(join '() \",\")", "");
    ASSERT_STR(&in, "(join '(\"\") \",\")", "");
    ASSERT_STR(&in, "(join '(\"\" \"\") \",\")", ",");
    ASSERT_STR(&in, "(join '(\"\xc3\xa9\" \"\xe2\x82\xac\") \"\xc3\xa9\")", "\xc3\xa9\xc3\xa9\xe2\x82\xac");
    // NULs in pieces and in the separator
    assert_string(&in, "(join (cons (from-bytes '(97 0)) (cons (from-bytes '(0 98)) nil)) (from-bytes '(0)))", "a\0\0\0" "b", 5);
    ck_assert_panics(&in, "(join '(\"a\" 1) \",\")", "join expects a string, but got 1");
    ck_assert_panics(&in, "(join '(\"a\") 1)", "join expects a string, but got 1");
    ck_assert_panics(&in, "(join \"a\" \",\")", "join expects a list, but got \"a\"");
    ck_assert_panics(&in, "(join '(\"a\"))", "join expects exactly 2 arguments, but got 1");
    interp_free(&in);
}
END_TEST

START_TEST(test_join_large)
{
    Interp in; interp_init(&in);
    // 16 pieces joined into a 256-byte string, then one 16-byte piece per byte of it
    run(&in, "(define piece \"0123456789abcdef\")");
    run(&in, "(define big (join (map (lambda (b) piece) (bytes piece)) \"\"))");
    run(&in, "(define parts (map (lambda (b) piece) (bytes big)))");
    ck_assert_int_eq(run_int(&in, "(count parts)"), 256);
    ck_assert_int_eq(run_int(&in, "(count (join parts \",\"))"), 256 * 16 + 255);
    interp_free(&in);
}
END_TEST

// ---- ordering and equality ---------------------------------------------------

START_TEST(test_string_ordering)
{
    Interp in; interp_init(&in);
    ck_assert(run_true(&in, "(< \"a\" \"b\")"));
    ck_assert(!run_true(&in, "(< \"b\" \"a\")"));
    ck_assert(!run_true(&in, "(< \"a\" \"a\")"));
    ck_assert(run_true(&in, "(<= \"a\" \"a\")"));
    ck_assert(run_true(&in, "(<= \"a\" \"b\")"));
    ck_assert(!run_true(&in, "(<= \"b\" \"a\")"));
    ck_assert(run_true(&in, "(> \"b\" \"a\")"));
    ck_assert(!run_true(&in, "(> \"a\" \"a\")"));
    ck_assert(run_true(&in, "(>= \"a\" \"a\")"));
    ck_assert(!run_true(&in, "(>= \"a\" \"b\")"));
    // Prefix sorts first; empty sorts before everything
    ck_assert(run_true(&in, "(< \"ab\" \"abc\")"));
    ck_assert(run_true(&in, "(< \"\" \"a\")"));
    ck_assert(!run_true(&in, "(< \"\" \"\")"));
    ck_assert(run_true(&in, "(<= \"\" \"\")"));
    // Uppercase sorts before lowercase (ASCII order)
    ck_assert(run_true(&in, "(< \"Z\" \"a\")"));
    // Bytes compare as unsigned: 0xc3 > 0x7f
    ck_assert(run_true(&in, "(< \"z\" \"\xc3\xa9\")"));
    ck_assert(run_true(&in, "(< \"\xc3\xa9\" \"\xe2\x82\xac\")"));
    // Embedded NUL is an ordinary smallest byte
    ck_assert(run_true(&in, "(< (from-bytes '(97 0 98)) (from-bytes '(97 0 99)))"));
    ck_assert(run_true(&in, "(< (from-bytes '(97 0)) (from-bytes '(97 1)))"));
    ck_assert(run_true(&in, "(< \"a\" (from-bytes '(97 0)))"));
    ck_assert(!run_true(&in, "(< (from-bytes '(97 0)) \"a\")"));
    // Numbers still work; mixing is still an error
    ck_assert(run_true(&in, "(< 1 2)"));
    ck_assert(eval_panics(&in, "(< \"a\" 1)"));
    interp_free(&in);
}
END_TEST

START_TEST(test_string_equality_with_nul)
{
    Interp in; interp_init(&in);
    ck_assert(run_true(&in, "(= (from-bytes '(97 0 98)) (from-bytes '(97 0 98)))"));
    ck_assert(!run_true(&in, "(= (from-bytes '(97 0 98)) (from-bytes '(97 0 99)))"));
    ck_assert(!run_true(&in, "(= (from-bytes '(97 0)) \"a\")"));
    ck_assert(!run_true(&in, "(= (from-bytes '(0)) \"\")"));
    // Hashing sees the whole string too: these are distinct dict keys
    ck_assert_int_eq(run_int(&in,
        "(count (dict ((from-bytes '(97 0 98)) 1) ((from-bytes '(97 0 99)) 2) (\"a\" 3)))"), 3);
    ck_assert_int_eq(run_int(&in, "(get (dict ((from-bytes '(97 0 98)) 7)) (from-bytes '(97 0 98)))"), 7);
    interp_free(&in);
}
END_TEST

// ---- repr ------------------------------------------------------------------

// Evaluates `(repr <expr>)` and compares the resulting string.
static void assert_repr(Interp *in, const char *expr, const char *expected) {
    char src[256];
    snprintf(src, sizeof src, "(repr %s)", expr);
    assert_string(in, src, expected, strlen(expected));
}

START_TEST(test_repr_values)
{
    Interp in; interp_init(&in);
    assert_repr(&in, "42", "42");
    assert_repr(&in, "-7", "-7");
    assert_repr(&in, "3.0", "3.0");
    assert_repr(&in, "3.5", "3.5");
    assert_repr(&in, "\"hi\"", "\"hi\"");
    assert_repr(&in, "\"\"", "\"\"");
    // Escapes: the Lyra source `"a\nb\t\"q\\"` prints back as the same text
    assert_repr(&in, "\"a\\nb\\t\\\"q\\\\\"", "\"a\\nb\\t\\\"q\\\\\"");
    assert_repr(&in, "'foo", "foo");
    assert_repr(&in, "'(1 2 3)", "(1 2 3)");
    assert_repr(&in, "'(1 (2 (3 \"x\")) foo)", "(1 (2 (3 \"x\")) foo)");
    assert_repr(&in, "(dict ('a 1))", "(dict ('a 1))");
    assert_repr(&in, "(dict)", "(dict)");
    assert_repr(&in, "(set 'a)", "(set 'a)");
    assert_repr(&in, "(set)", "(set)");
    assert_repr(&in, "(bytes \"abc\")", "(97 98 99)");
    assert_repr(&in, "true", "true");
    assert_repr(&in, "false", "false");
    assert_repr(&in, "nil", "()");
    assert_repr(&in, "'()", "()");
    assert_repr(&in, "missing", "<unique missing>");  // an uninterned symbol
    // repr of a string result is itself a string that repr's again
    assert_repr(&in, "(repr \"x\")", "\"\\\"x\\\"\"");
    interp_free(&in);
}
END_TEST

START_TEST(test_repr_unreadable)
{
    Interp in; interp_init(&in);
    assert_repr(&in, "(lambda (x) x)", "<function>");
    assert_repr(&in, "+", "<intrinsic>");
    assert_repr(&in, "if", "<intrinsic-macro>");
    run(&in, "(define-macro m (lambda (x) x))");
    assert_repr(&in, "m", "<macro>");
    assert_repr(&in, "(cons (lambda () 1) (cons + nil))", "(<function> <intrinsic>)");
    assert_repr(&in, "(%make-eval-env)", "<eval-env>");
    // `missing` is the one uninterned symbol without a serial
    assert_repr(&in, "missing", "<unique missing>");
    // None of them reads back: `read` fails (and returns missing) on each
    const char *unreadable[] = {"(lambda (x) x)", "+", "if", "m", "(%make-eval-env)", "(unique 'g)",
                                "(gensym)", "(list 1 (lambda () 1))"};
    for (size_t i = 0; i < sizeof unreadable / sizeof *unreadable; i++) {
        char src[256];
        snprintf(src, sizeof src, "(= (read (repr %s)) missing)", unreadable[i]);
        ck_assert_msg(run_true(&in, src), "%s read back", unreadable[i]);
    }
    interp_free(&in);
}
END_TEST

// An uninterned symbol prints as `<unique NAME SERIAL>` (#103 Q11): its name,
// then the serial that makes it distinct, so two with the same name differ on
// screen. The serial depends on how many uninterned symbols the process has
// made, so the tests check its shape, not its value.
START_TEST(test_repr_uninterned)
{
    Interp in; interp_init(&in);
    run(&in, "(define a (unique 'x))");
    run(&in, "(define b (unique 'x))");
    Value *ra = run(&in, "(repr a)");
    char a_text[64];
    snprintf(a_text, sizeof a_text, "%s", utstring_body(ra->data.as_string));
    Value *rb = run(&in, "(repr b)");
    char b_text[64];  // copies: later evaluation may collect the strings
    snprintf(b_text, sizeof b_text, "%s", utstring_body(rb->data.as_string));
    unsigned sa = 0, sb = 0;
    char end = 0;
    ck_assert_msg(sscanf(a_text, "<unique x %u%c", &sa, &end) == 2 && end == '>', "%s", a_text);
    ck_assert_msg(sscanf(b_text, "<unique x %u%c", &sb, &end) == 2 && end == '>', "%s", b_text);
    ck_assert_uint_ne(sa, sb);
    // The same symbol prints the same each time, also inside a list
    char want[sizeof a_text * 2 + sizeof b_text + 8];
    snprintf(want, sizeof want, "(%s %s %s)", a_text, b_text, a_text);
    assert_repr(&in, "(list a b a)", want);
    // gensym's names count separately from the serial
    Value *rg = run(&in, "(repr (gensym))");
    ck_assert_msg(strncmp(utstring_body(rg->data.as_string), "<unique G__", 11) == 0, "%s",
                  utstring_body(rg->data.as_string));
    // `string` of a top-level symbol is still its bare name
    ASSERT_STR(&in, "(string a)", "x");
    // An empty name prints no extra space: `<unique 5>`
    Value *re = run(&in, "(repr (unique \"\"))");
    const char *e_text = utstring_body(re->data.as_string);
    unsigned se = 0;
    ck_assert_msg(sscanf(e_text, "<unique %u%c", &se, &end) == 2 && end == '>' && e_text[8] != ' ', "%s", e_text);
    interp_free(&in);
}
END_TEST

START_TEST(test_repr_errors)
{
    Interp in; interp_init(&in);
    ck_assert(eval_panics(&in, "(repr)"));
    ck_assert(eval_panics(&in, "(repr 1 2)"));
    interp_free(&in);
}
END_TEST

// ---- repr / read round trip ---------------------------------------------------

// Whether `(= (read (repr x)) x)` holds for the Lyra expression `x`.
static bool roundtrips(Interp *in, const char *expr) {
    char src[256];
    snprintf(src, sizeof src, "(= (read (repr %s)) %s)", expr, expr);
    return run_true(in, src);
}

START_TEST(test_repr_read_roundtrip)
{
    Interp in; interp_init(&in);
    const char *exprs[] = {
        "42", "-7", "0", "3.0", "3.5", "0.25", "\"hi\"", "\"\"",
        "\"a\\nb\\t\\\"q\\\\\\r\"", "(from-bytes '(97 0 98))",
        "'foo", "'(1 2 3)", "'(1 (2 (3 \"x\")) foo)", "'(a 'b (c 2.5))", "nil", "'()",
        "(bytes \"abc\")",
    };
    for (size_t i = 0; i < sizeof exprs / sizeof *exprs; i++) {
        ck_assert_msg(roundtrips(&in, exprs[i]), "round trip failed for %s", exprs[i]);
    }
    // `read` doesn't evaluate, so dicts and sets (printed in constructor form)
    // come back as the constructor call; evaluating it rebuilds an equal value.
    ck_assert(run_true(&in, "(= (%eval-string (repr (dict ('a 1) ('b '(2 3))))) (dict ('a 1) ('b '(2 3))))"));
    ck_assert(run_true(&in, "(= (%eval-string (repr (set 'a 2 \"s\"))) (set 'a 2 \"s\"))"));
    ck_assert(run_true(&in, "(= (%eval-string (repr (dict))) (dict))"));
    interp_free(&in);
}
END_TEST

// Lyra floats are 64-bit doubles (#325). repr prints the shortest text that reads back to the
// same float, positionally from 1e-6 up to below 1e21 and in exponent form outside (#325), and a whole
// number keeps its ".0" so it reads back as a float, not an int.
START_TEST(test_repr_float_roundtrip)
{
    Interp in; interp_init(&in);
    const char *exprs[] = {
        "0.1", "(+ 0.1 0.2)", "3.14159265", "1.0", "-1.0", "100.0", "0.0", "-0.0",
        "1000000000.0", "123456789.0", "340282300000000000000000000000000000000.0",
        "0.00000000000000000000000000000000000001", "0.000001", "16777216.0",
        "-2.5", "0.3", "(/ 1.0 3.0)", "(float 7)",
        // Beyond single precision: 17 significant digits, the extremes of
        // the double range, and subnormals down to the smallest one.
        "0.30000000000000004", "1.2345678901234567", "9007199254740993.0",
        "1.7976931348623157e308", "-1.7976931348623157e308", "2.2250738585072014e-308",
        "2.225073858507201e-308", "4.9406564584124654e-324", "5e-324", "1e308", "1e-300",
        "(float 2147483647)", "(float -2147483648)", "(/ 2.0 3.0)",
    };
    for (size_t i = 0; i < sizeof exprs / sizeof *exprs; i++) {
        ck_assert_msg(roundtrips(&in, exprs[i]), "round trip failed for %s", exprs[i]);
        char src[256];
        snprintf(src, sizeof src, "(is-float (read (repr %s)))", exprs[i]);
        ck_assert_msg(run_true(&in, src), "not read back as a float: %s", exprs[i]);
    }
    // Shortest digits, and the exact text for the cases the task named.
    assert_repr(&in, "0.1", "0.1");
    assert_repr(&in, "(+ 0.1 0.2)", "0.30000000000000004");
    assert_repr(&in, "0.3", "0.3");
    assert_repr(&in, "3.14159265", "3.14159265");
    assert_repr(&in, "3.141592653589793238", "3.141592653589793");
    assert_repr(&in, "1.2345678901234567", "1.2345678901234567");
    assert_repr(&in, "(/ 1.0 3.0)", "0.3333333333333333");
    assert_repr(&in, "123456789.0", "123456789.0");
    // 2^53 + 1 is not a double: it reads as 2^53.
    assert_repr(&in, "9007199254740993.0", "9007199254740992.0");
    assert_repr(&in, "(float 2147483647)", "2147483647.0");
    assert_repr(&in, "(float 16777217)", "16777217.0");
    assert_repr(&in, "1.0", "1.0");
    assert_repr(&in, "-0.0", "-0.0");
    assert_repr(&in, "1000000000.0", "1000000000.0");
    assert_repr(&in, "0.000001", "0.000001");
    // Exponent and radix literals print as plain decimal within the positional range (#175).
    assert_repr(&in, "1e10", "10000000000.0");
    assert_repr(&in, "2.5E-3", "0.0025");
    assert_repr(&in, "0xFF", "255");
    assert_repr(&in, "-0b1010", "-10");
    assert_repr(&in, "0o17", "15");
    assert_repr(&in, "(+ 0x10 1)", "17");
    // Shortest even at a power of two, where the nearest 16-digit decimal
    // misses but its neighbour reads back: 2^-24 needs 16 digits, not 17.
    assert_repr(&in, "0.000000059604644775390625", "5.960464477539063e-8");
    assert_repr(&in, "(/ 1.0 16777216.0)", "5.960464477539063e-8");
    // Positional from 1e-6 up to below 1e21, exponent form outside, as in
    // JavaScript (#325 Q1): one leading digit, no "+", no ".0" (the exponent
    // keeps it a float), and the sign in front.
    assert_repr(&in, "1e21", "1e21");
    assert_repr(&in, "-1e21", "-1e21");
    assert_repr(&in, "1.5e21", "1.5e21");
    assert_repr(&in, "999999999999999900000.0", "999999999999999900000.0");
    assert_repr(&in, "-999999999999999900000.0", "-999999999999999900000.0");
    assert_repr(&in, "100000000000000000000.0", "100000000000000000000.0");
    assert_repr(&in, "1e22", "1e22");
    assert_repr(&in, "123e20", "1.23e22");
    assert_repr(&in, "0.000001", "0.000001");
    assert_repr(&in, "-0.000001", "-0.000001");
    assert_repr(&in, "0.0000015", "0.0000015");
    assert_repr(&in, "0.00000099", "9.9e-7");
    // The doubles either side of each boundary
    assert_repr(&in, "0.0000009999999999999997", "9.999999999999997e-7");
    assert_repr(&in, "0.0000010000000000000002", "0.0000010000000000000002");
    assert_repr(&in, "999999999999999900000.0", "999999999999999900000.0");
    assert_repr(&in, "1.0000000000000001e21", "1.0000000000000001e21");
    assert_repr(&in, "1e-7", "1e-7");
    assert_repr(&in, "-1.5e-7", "-1.5e-7");
    assert_repr(&in, "1e308", "1e308");
    assert_repr(&in, "1.7976931348623157e308", "1.7976931348623157e308");
    assert_repr(&in, "-1.7976931348623157e308", "-1.7976931348623157e308");
    assert_repr(&in, "2.2250738585072014e-308", "2.2250738585072014e-308");
    assert_repr(&in, "5e-324", "5e-324");
    assert_repr(&in, "-5e-324", "-5e-324");
    assert_repr(&in, "-0.0", "-0.0");
    assert_repr(&in, "(* 1e200 1e200)", "inf");
    // Each reads back as the same float, on both sides of both boundaries
    const char *edges[] = {
        "1e21", "-1e21", "999999999999999900000.0", "1.0000000000000001e21", "0.000001", "0.0000009999999999999997",
        "0.0000010000000000000002", "-1e-7", "5e-324", "-5e-324", "1.7976931348623157e308", "1e-300",
    };
    for (size_t i = 0; i < sizeof edges / sizeof *edges; i++) {
        ck_assert_msg(roundtrips(&in, edges[i]), "round trip failed for %s", edges[i]);
        char src[256];
        snprintf(src, sizeof src, "(is-float (read (repr %s)))", edges[i]);
        ck_assert_msg(run_true(&in, src), "not read back as a float: %s", edges[i]);
    }
    interp_free(&in);
}
END_TEST

// Known limit, pinned so a change is noticed (#128): `missing` prints as
// `<unique missing>`, which doesn't read (so `read` returns `missing`, its
// failure value, and the check below holds only by accident).
START_TEST(test_repr_read_roundtrip_limits)
{
    Interp in; interp_init(&in);
    ck_assert(run_true(&in, "(= (read-many (repr missing)) missing)"));
    interp_free(&in);
}
END_TEST

// The reader's literals (#93) and symbols with any name round-trip: `true`
// and the others read as values, and a symbol whose name the reader can't
// produce bare prints as `@"..."`.
START_TEST(test_repr_read_roundtrip_literals_and_escaped_symbols)
{
    Interp in; interp_init(&in);
    const char *exprs[] = {
        "true", "false", "nil", "inf", "-inf", "'(true false nil inf -inf)", "(list true '(false))",
        "(symbol \"true\")", "(symbol \"false\")", "(symbol \"nil\")", "(symbol \"inf\")",
        "(symbol \"-inf\")", "(symbol \"nan\")", "(symbol \"\")", "(symbol \"a b\")",
        "(symbol \"a\\nb\")", "(symbol \"q\\\"r\")", "(symbol \"back\\\\slash\")",
        "(symbol \"1x\")", "(symbol \"-1\")", "(symbol \"'a\")", "(symbol \"<ab\")",
        "(symbol \"a;b\")", "(symbol \"a#b\")", "(symbol \"(\")", "(symbol \"@\\\"\")",
        "(list (symbol \"x y\") 'z)", "'@x", "'@", "'-", "'a@b",
    };
    for (size_t i = 0; i < sizeof exprs / sizeof *exprs; i++) {
        ck_assert_msg(roundtrips(&in, exprs[i]), "round trip failed for %s", exprs[i]);
    }
    // The escaped form names the same symbol as the bare one where both exist
    ck_assert(run_true(&in, "(= '@\"foo\" 'foo)"));
    ck_assert(run_true(&in, "(= (symbol \"true\") '@\"true\")"));
    ck_assert(run_true(&in, "(not (= '@\"true\" true))"));
    ck_assert(run_true(&in, "(is-symbol '@\"nil\")"));
    // What prints bare and what prints escaped
    assert_repr(&in, "(symbol \"foo\")", "foo");
    assert_repr(&in, "'@\"foo\"", "foo");
    assert_repr(&in, "(symbol \"true\")", "@\"true\"");
    assert_repr(&in, "(symbol \"nan\")", "@\"nan\"");
    assert_repr(&in, "(symbol \"\")", "@\"\"");
    assert_repr(&in, "(symbol \"a b\")", "@\"a b\"");
    assert_repr(&in, "(symbol \"a\\tb\")", "@\"a\\tb\"");
    assert_repr(&in, "(symbol \"1x\")", "@\"1x\"");
    assert_repr(&in, "(symbol \"-nan\")", "-nan");
    assert_repr(&in, "(symbol \"@x\")", "@x");
    assert_repr(&in, "(list nil true -inf)", "(() true -inf)");
    // `string` and `print` keep a symbol's bare name at the top level
    ck_assert(run_true(&in, "(= (string (symbol \"a b\")) \"a b\")"));
    ck_assert(run_true(&in, "(= (string (list (symbol \"a b\"))) \"(@\\\"a b\\\")\")"));
    interp_free(&in);
}
END_TEST

// ---- NUL safety in string, write, repr, the reader and symbol ------------------

START_TEST(test_string_converts_each_argument)
{
    Interp in; interp_init(&in);
    assert_string(&in, "(string)", "", 0);
    assert_string(&in, "(string \"abc\")", "abc", 3);
    assert_string(&in, "(string 'foo)", "foo", 3);
    assert_string(&in, "(string 42)", "42", 2);
    assert_string(&in, "(string \"a\" \"b\" \"c\")", "abc", 3);
    assert_string(&in, "(string \"n=\" 42 \" sym=\" 'x)", "n=42 sym=x", 10);
    assert_string(&in, "(string 1.5 \"|\" -7)", "1.5|-7", 6);
    assert_string(&in, "(string 'a 'b)", "ab", 2);
    interp_free(&in);
}
END_TEST

// `string` accepts every type (#173). Everything but a string, symbol or int
// prints as `repr` does, so a string nested inside a collection is quoted.
START_TEST(test_string_every_type)
{
    Interp in; interp_init(&in);
    // floats: shortest round-trip text, never %f padding
    ASSERT_STR(&in, "(string 0.1)", "0.1");
    ASSERT_STR(&in, "(string 3.0)", "3.0");
    ASSERT_STR(&in, "(string -0.0)", "-0.0");
    ASSERT_STR(&in, "(string (/ 1.0 3.0))", "0.3333333333333333");
    ASSERT_STR(&in, "(string (/ 1.0 100000000.0))", "1e-8");
    ASSERT_STR(&in, "(string 123456789.0)", "123456789.0");
    // inf is spelled the same on every platform (floats are never NaN, #218)
    ASSERT_STR(&in, "(string (* 1e200 1e200))", "inf");
    ASSERT_STR(&in, "(string (- (* 1e200 1e200)))", "-inf");
    // booleans, nil, missing
    ASSERT_STR(&in, "(string true false)", "truefalse");
    ASSERT_STR(&in, "(string nil)", "()");
    ASSERT_STR(&in, "(string missing)", "missing");
    // collections print as repr: nested strings are quoted
    ASSERT_STR(&in, "(string '(1 \"a\" b))", "(1 \"a\" b)");
    ASSERT_STR(&in, "(string '(1 (2 (3))))", "(1 (2 (3)))");
    ASSERT_STR(&in, "(string '(\"a\\nb\"))", "(\"a\\nb\")");
    ASSERT_STR(&in, "(string (dict ('a \"x\")))", "(dict ('a \"x\"))");
    ASSERT_STR(&in, "(string (dict))", "(dict)");
    ASSERT_STR(&in, "(string (set 'a))", "(set 'a)");
    // an uninterned symbol inside a list prints as repr does; alone it is its name
    ASSERT_STR(&in, "(string (list missing))", "(<unique missing>)");
    ASSERT_STR(&in, "(string (unique \"g\"))", "g");
    // unreadable values use repr's spelling (see #103)
    ASSERT_STR(&in, "(string car)", "<intrinsic>");
    ASSERT_STR(&in, "(string (lambda (x) x))", "<function>");
    ASSERT_STR(&in, "(string if)", "<intrinsic-macro>");
    ASSERT_STR(&in, "(string (%make-eval-env))", "<eval-env>");
    // mixed
    ASSERT_STR(&in, "(string \"a\" 1 '(1) \"b\")", "a1(1)b");
    interp_free(&in);
}
END_TEST

// print and write convert non-string arguments with `string` (#173)
START_TEST(test_print_converts_every_type)
{
    FILE *tmp = tmpfile();
    ck_assert_ptr_nonnull(tmp);
    intrinsic_set_print_stream(tmp);
    Interp in; interp_init(&in);
    run(&in, "(print 3)");
    run(&in, "(print 1.5 \" \" true \" \" nil)");
    run(&in, "(print '(1 \"a\"))");
    run(&in, "(print 'sym)");
    run(&in, "(print (dict ('a 1)))");
    run(&in, "(print missing)");
    run(&in, "(print car)");
    run(&in, "(write 42 \"|\")");
    run(&in, "(print \"plain \\\" string\")");
    intrinsic_set_print_stream(NULL);
    rewind(tmp);
    char buf[256] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);
    ck_assert_str_eq(buf,
        "3\n"
        "1.5 true ()\n"
        "(1 \"a\")\n"
        "sym\n"
        "(dict ('a 1))\n"
        "missing\n"
        "<intrinsic>\n"
        "42|"
        "plain \" string\n");
    interp_free(&in);
}
END_TEST

START_TEST(test_nul_in_concat_and_conversion)
{
    Interp in; interp_init(&in);
    assert_string(&in, "(string \"a\" (from-bytes '(0)) \"b\")", "a\0b", 3);
    assert_string(&in, "(string (from-bytes '(97 0 98)))", "a\0b", 3);
    assert_string(&in, "(string (from-bytes '(0 0)) (from-bytes '(0)))", "\0\0\0", 3);
    interp_free(&in);
}
END_TEST

START_TEST(test_nul_in_write)
{
    Interp in; interp_init(&in);
    FILE *f = tmpfile();
    ck_assert_ptr_nonnull(f);
    intrinsic_set_print_stream(f);
    run(&in, "(write \"a\" (from-bytes '(0 98)) \"c\")");
    run(&in, "(print (from-bytes '(0)))");
    intrinsic_set_print_stream(NULL);
    rewind(f);
    char buf[32];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    ck_assert_uint_eq(n, 6);
    ck_assert(memcmp(buf, "a\0bc\0\n", 6) == 0);
    interp_free(&in);
}
END_TEST

START_TEST(test_nul_repr_roundtrip)
{
    Interp in; interp_init(&in);
    Value *s = run(&in, "(from-bytes '(97 0 98 34 92 10 9 13 0 49))");
    GC_ROOT(&in.gc, s);  // s and its repr are held while the repr is read back
    UT_string *text = repr(&in.gc, s);
    GC_ROOT(&in.gc, text);
    ck_assert_str_eq(utstring_body(text), "\"a\\0b\\\"\\\\\\n\\t\\r\\01\"");
    Value *back = eval_top_level(&in.gc, in.global, parse(&in.gc, utstring_body(text)));
    ck_assert(values_equal(s, back));
    // Non-ASCII bytes pass through unchanged
    s = run(&in, "\"h\xc3\xa9\"");
    text = repr(&in.gc, s);
    ck_assert(values_equal(s, eval_top_level(&in.gc, in.global, parse(&in.gc, utstring_body(text)))));
    // The reader accepts \0 in source
    ck_assert_int_eq(run_int(&in, "(count \"a\\0b\")"), 3);
    ck_assert_int_eq(run_int(&in, "(byte \"a\\0b\" 1)"), 0);
    // Unknown escapes are parse errors
    ck_assert_ptr_null(parse(&in.gc, "\"\\q\""));
    // A raw line break in a literal is a parse error (#149); the escapes still work
    ck_assert_ptr_null(parse(&in.gc, "\"a\nb\""));
    ck_assert_ptr_null(parse(&in.gc, "\"a\r\nb\""));
    ck_assert_ptr_null(parse(&in.gc, "\"a\rb\""));
    ck_assert_ptr_null(parse(&in.gc, "\"a\\\nb\""));  // backslash-newline too: the line-break error, not "unknown escape"
    ck_assert_int_eq(run_int(&in, "(count \"a\\nb\")"), 3);
    ck_assert_int_eq(run_int(&in, "(byte \"a\\r\\nb\" 1)"), 13);
    ck_assert_int_eq(run_int(&in, "(count \"a\" )\n"), 1);  // a newline outside a literal is fine
    interp_free(&in);
}
END_TEST

START_TEST(test_symbol_rejects_nul)
{
    Interp in; interp_init(&in);
    ck_assert_panics(&in, "(symbol (from-bytes '(97 0 98)))", "symbol: a symbol name can't contain a NUL byte");
    ck_assert(run_true(&in, "(= (symbol \"ab\") 'ab)"));
    interp_free(&in);
}
END_TEST

// Symbol names never contain NUL (#75): unique rejects one like symbol does,
// instead of truncating the name.
START_TEST(test_unique_rejects_nul)
{
    Interp in; interp_init(&in);
    ck_assert_panics(&in, "(unique \"a\\0b\")", "unique: a symbol name can't contain a NUL byte");
    ck_assert(run_true(&in, "(= (string (unique \"ab\")) \"ab\")"));
    // A symbol name is fine, uninterned included (its print name is used)
    ck_assert(run_true(&in, "(= (string (unique (unique 'x))) \"x\")"));
    interp_free(&in);
}
END_TEST

// A path containing NUL panics in every path-taking intrinsic (#75): the OS
// can't represent it, and truncating could name a different file.
START_TEST(test_paths_reject_nul)
{
    Interp in; interp_init(&in);
    ck_assert_panics(&in, "(read-file \"a\\0b\")", "read-file: a path can't contain a NUL byte");
    ck_assert_panics(&in, "(write-file \"a\\0b\" \"x\")", "write-file: a path can't contain a NUL byte");
    ck_assert_panics(&in, "(load-file \"a\\0b\")", "load-file: a path can't contain a NUL byte");
    ck_assert_panics(&in, "(list-directory \".\\0\")", "list-directory: a path can't contain a NUL byte");
    ck_assert_panics(&in, "(import \"no\\0such\" (x))", "import: a path can't contain a NUL byte");
    // A missing file without a NUL still fails the ordinary way
    ck_assert(run(&in, "(read-file \"no-such-file.tmp\")") == NIL);
    interp_free(&in);
}
END_TEST

// panic keeps every byte of its message, NULs included (#75)
START_TEST(test_panic_message_keeps_nul)
{
    Interp in; interp_init(&in);
    ck_assert(eval_panics(&in, "(panic \"a\\0b\" \"c\")"));
    ck_assert_uint_eq(panic_message_length(), 4);
    ck_assert(memcmp(panic_message(), "a\0bc", 4) == 0);
    ck_assert(eval_panics(&in, "(panic-with-status 3 \"x\\0\")"));
    ck_assert_uint_eq(panic_message_length(), 2);
    ck_assert(memcmp(panic_message(), "x\0", 2) == 0);
    ck_assert_int_eq(panic_exit_status(), 3);
    // Formatted panics still record their length
    ck_assert(eval_panics(&in, "(symbol 1)"));
    ck_assert_uint_eq(panic_message_length(), strlen(panic_message()));
    interp_free(&in);
}
END_TEST

// ---- GC ----------------------------------------------------------------------

START_TEST(test_strings_survive_gc)
{
    Interp in; interp_init(&in);
    run(&in, "(define s (join (cons \"ab\" (cons (from-bytes '(0)) (cons \"cd\" nil))) \"-\"))");
    for (int i = 0; i < 5; i++) gc_collect(&in.gc, in.global);
    assert_string(&in, "s", "ab-\0-cd", 7);
    interp_free(&in);
}
END_TEST

// ---- Suite -------------------------------------------------------------------

static Suite *string_suite(void) {
    Suite *s = suite_create("Strings");
    TCase *tc = tcase_create("Intrinsics");
    tcase_set_timeout(tc, 300);
    tcase_add_test(tc, test_count);
    tcase_add_test(tc, test_byte);
    tcase_add_test(tc, test_slice);
    tcase_add_test(tc, test_slice_utf8_boundaries);
    tcase_add_test(tc, test_find);
    tcase_add_test(tc, test_starts_ends_with);
    tcase_add_test(tc, test_byte_index_not_truncated);
    tcase_add_test(tc, test_slice_offsets_not_truncated);
    tcase_add_test(tc, test_find_start_not_truncated);
    tcase_add_test(tc, test_from_bytes_values_not_truncated);
    tcase_add_test(tc, test_parse_int);
    tcase_add_test(tc, test_bytes_roundtrip);
    tcase_add_test(tc, test_from_bytes_errors);
    tcase_add_test(tc, test_join);
    tcase_add_test(tc, test_join_large);
    tcase_add_test(tc, test_string_ordering);
    tcase_add_test(tc, test_string_equality_with_nul);
    tcase_add_test(tc, test_string_converts_each_argument);
    tcase_add_test(tc, test_string_every_type);
    tcase_add_test(tc, test_print_converts_every_type);
    tcase_add_test(tc, test_nul_in_concat_and_conversion);
    tcase_add_test(tc, test_nul_in_write);
    tcase_add_test(tc, test_nul_repr_roundtrip);
    tcase_add_test(tc, test_repr_values);
    tcase_add_test(tc, test_repr_unreadable);
    tcase_add_test(tc, test_repr_uninterned);
    tcase_add_test(tc, test_repr_errors);
    tcase_add_test(tc, test_repr_read_roundtrip);
    tcase_add_test(tc, test_repr_float_roundtrip);
    tcase_add_test(tc, test_repr_read_roundtrip_limits);
    tcase_add_test(tc, test_repr_read_roundtrip_literals_and_escaped_symbols);
    tcase_add_test(tc, test_symbol_rejects_nul);
    tcase_add_test(tc, test_unique_rejects_nul);
    tcase_add_test(tc, test_paths_reject_nul);
    tcase_add_test(tc, test_panic_message_keeps_nul);
    tcase_add_test(tc, test_strings_survive_gc);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(string_suite());
    int number_failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return number_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
