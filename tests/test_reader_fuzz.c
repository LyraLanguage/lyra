// Reader fuzzing against a reference model: random strings of the bytes that
// matter to string literals, `#` comments and parens, run through parse_next
// and compared with an independent, much simpler recogniser (#149 rules: a raw
// LF or CR inside a string literal is a syntax error, an unterminated literal
// is a PARSE_ERROR, never PARSE_INCOMPLETE). Seeded; the seed and the input
// are printed on failure so a failure can be replayed.

#include <check.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "reader/parser.h"
#include "types/value.h"
#include "gc/gc.h"
#include "test_support.h"

// ---- xorshift64* PRNG ----
static uint64_t rng_state;
static uint32_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 32);
}

// ---- the reference model ----
// Grammar subset: whitespace, `#` comments, parens, quote `'`, symbols made of
// letters (and any byte that isn't a delimiter), string literals and `@"..."`
// escaped symbols, whose name can't hold a NUL (#93). A `;`, or a `<` followed
// by a letter, at the start of a token is an error (#103), and so is the
// symbol token `nan` (#93). Fields after a form, `a.b`, and alone, `.b` (#479).
typedef struct { const unsigned char *s; size_t n, pos; } Ref;

static int ref_peek(Ref *r) { return r->pos < r->n ? r->s[r->pos] : -1; }
static bool ref_is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static void ref_skip(Ref *r) {
    for (;;) {
        int c = ref_peek(r);
        if (ref_is_ws(c)) r->pos++;
        // A `#` comment ends at LF or a lone CR (#179), or at NUL (which is then an error).
        else if (c == '#') { while (ref_peek(r) != -1 && ref_peek(r) != '\n' && ref_peek(r) != '\r' && ref_peek(r) != 0) r->pos++; }
        else return;
    }
}

static bool ref_is_delim(int c) {
    return c <= 0 || ref_is_ws(c) || c == '(' || c == ')' || c == '"' || c == '#' || c == ';';
}

// The literals, and `nan`: no name, so neither a field's nor what a field is read of
static bool ref_is_reserved(const unsigned char *t, size_t n) {
    static const char *const RESERVED[] = {"true", "false", "nil", "inf", "-inf", "nan"};
    for (size_t i = 0; i < sizeof RESERVED / sizeof *RESERVED; i++) {
        if (n == strlen(RESERVED[i]) && memcmp(t, RESERVED[i], n) == 0) return true;
    }
    return false;
}

// A field (#479): a dot, then a name that reads as a plain symbol and ends at the
// next dot. At the dot; false if what follows it is no such name.
static bool ref_field(Ref *r) {
    r->pos++;
    size_t start = r->pos;
    while (ref_peek(r) != '.' && !ref_is_delim(ref_peek(r))) r->pos++;
    const unsigned char *t = r->s + start;
    size_t n = r->pos - start;
    if (n == 0 || ref_is_reserved(t, n)) return false;
    if (t[0] == '\'' || t[0] == '`' || t[0] == ',') return false;
    size_t sign = t[0] == '-';
    if (n > sign && t[sign] >= '0' && t[sign] <= '9') return false;
    if (n > 1 && (t[0] == '*' || (t[0] == '<' && (t[1] | 0x20) >= 'a' && (t[1] | 0x20) <= 'z'))) return false;
    return !(n == 1 && t[0] == '@' && ref_peek(r) == '"');
}

// The fields directly after a form.
static ParseStatus ref_fields(Ref *r) {
    while (ref_peek(r) == '.') {
        if (!ref_field(r)) return PARSE_ERROR;
    }
    return PARSE_OK;
}

// Parse one form from the model. Returns a ParseStatus; PARSE_EOF only if no
// form starts here.
static ParseStatus ref_form(Ref *r, bool top) {
    ref_skip(r);
    int c = ref_peek(r);
    if (c == -1) return top ? PARSE_EOF : PARSE_INCOMPLETE;
    if (c == 0 || c == ')') return PARSE_ERROR;
    if (c == ';') return PARSE_ERROR;  // not a comment (#103 Q12)
    // `<` then a letter is a printed unreadable value (#103 Q10)
    if (c == '<' && r->pos + 1 < r->n && ((r->s[r->pos + 1] | 0x20) >= 'a' && (r->s[r->pos + 1] | 0x20) <= 'z'))
        return PARSE_ERROR;
    if (c == '(') {
        r->pos++;
        for (;;) {
            ref_skip(r);
            int d = ref_peek(r);
            if (d == -1) return PARSE_INCOMPLETE;
            if (d == ')') { r->pos++; return ref_fields(r); }
            ParseStatus st = ref_form(r, false);
            if (st != PARSE_OK) return st;
        }
    }
    if (c == '\'') {
        r->pos++;
        ref_skip(r);
        int d = ref_peek(r);
        if (d == -1) return PARSE_INCOMPLETE;
        if (d == ')') return PARSE_ERROR;
        return ref_form(r, false);
    }
    // `*` before more of a token is a spread prefix (#295), and `**` there an error
    if (c == '*' && r->pos + 1 < r->n) {
        int d = r->s[r->pos + 1];
        if (d == '(' || d == '"') return PARSE_ERROR;  // `*(` and `*"` are reserved (Q6, Q8)
        if (!ref_is_delim(d)) {
            if (d == '*') return PARSE_ERROR;
            r->pos++;
            return ref_form(r, false);
        }
    }
    bool escaped_symbol = c == '@' && r->pos + 1 < r->n && r->s[r->pos + 1] == '"';
    if (escaped_symbol) {
        r->pos++;
        c = '"';
    }
    if (c == '"') {
        r->pos++;
        bool has_nul = false;
        for (;;) {
            int d = ref_peek(r);
            if (d == -1) return PARSE_ERROR;          // unterminated: an error, not incomplete
            if (d == '"') { r->pos++; return escaped_symbol && has_nul ? PARSE_ERROR : ref_fields(r); }
            if (d == '\n' || d == '\r') return PARSE_ERROR;
            if (d == 0) has_nul = true;
            r->pos++;
            if (d == '\\') {
                int e = ref_peek(r);
                if (e == -1) return PARSE_ERROR;
                if (e == '\n' || e == '\r') return PARSE_ERROR;
                r->pos++;
                if (!strchr("ntr\\\"0", e) || e == 0) return PARSE_ERROR;
                if (e == '0') has_nul = true;
            }
        }
    }
    if (c == '.') {
        if (ref_is_delim(r->pos + 1 < r->n ? r->s[r->pos + 1] : -1)) { r->pos++; return PARSE_OK; }  // the symbol `.`
        // One field, a function: `.a.b` is an error
        return ref_field(r) && ref_peek(r) != '.' ? PARSE_OK : PARSE_ERROR;
    }
    // symbol: `#` and `;` end it (#200, #103), and so does a dot (#479)
    size_t start = r->pos;
    while (ref_peek(r) != '.' && !ref_is_delim(ref_peek(r))) r->pos++;
    size_t n = r->pos - start;
    if (n == 3 && memcmp(r->s + start, "nan", 3) == 0) return PARSE_ERROR;  // no NaN (#93)
    if (ref_peek(r) == '.' && ref_is_reserved(r->s + start, n)) return PARSE_ERROR;  // a literal has no fields
    return ref_fields(r);
}

// ---- generator ----
// Weighted fragments chosen to hit every string/comment boundary.
static const char *const FRAGMENTS[] = {
    "(", ")", "\"", "\"", "\\", "\\n", "\\\"", "\\0", "\\q", "\n", "\r", "\r\n",
    "\x01", "#", ";", "'", " ", "a", "b", "ab", "\"x\"", "\"a\\nb\"", "\xc3\xa9", "\xff", "\x80",
    "\t", "(a ", "\"ab", "#c\n", "#", "<f>", "<=", "<",
    "@", "@\"", "@\"a b\"", "nan", "na", "n", "true", "nil",
    "*", "**", "*a", "a*", "*(", "*\"", ".", ".", ".a", "a.b", "-",
};
#define NFRAG (sizeof FRAGMENTS / sizeof FRAGMENTS[0])

// Fragment index 12 is a lone byte 0x01 standing in for NUL (see gen), since
// the table is made of C strings.
static size_t gen(unsigned char *out, size_t cap) {
    size_t n = 0, pieces = rng_next() % 14;
    for (size_t i = 0; i < pieces; i++) {
        if (rng_next() % 40 == 0) {            // a raw NUL byte
            if (n + 1 <= cap) out[n++] = 0;
            continue;
        }
        const char *f = FRAGMENTS[rng_next() % NFRAG];
        size_t len = strlen(f);
        if (len == 1 && f[0] == 1) { f = "\0"; }
        if (n + len > cap) break;
        memcpy(out + n, f, len);
        n += len;
    }
    return n;
}

static const char *status_name(ParseStatus s) {
    switch (s) {
        case PARSE_OK: return "OK";
        case PARSE_EOF: return "EOF";
        case PARSE_ERROR: return "ERROR";
        default: return "INCOMPLETE";
    }
}

static void escaped(char *dst, size_t cap, const unsigned char *s, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 5 < cap; i++) {
        unsigned char c = s[i];
        if (c >= 0x20 && c < 0x7f && c != '\\' && c != '"') dst[o++] = (char)c;
        else o += (size_t)snprintf(dst + o, cap - o, "\\x%02x", c);
    }
    dst[o] = 0;
}

static int tally[4];  // how often each final status was seen (PARSE_OK..PARSE_INCOMPLETE)

static void fuzz_reader(uint64_t seed, int iterations) {
    rng_state = seed ? seed : 1;
    GC gc;
    gc_init(&gc);
    unsigned char buf[256];
    for (int it = 0; it < iterations; it++) {
        if (it % 500 == 499) { gc_free_all(&gc); gc_init(&gc); }
        uint64_t iter_state = rng_state;
        size_t n = gen(buf, sizeof buf);
        char shown[1100];
        escaped(shown, sizeof shown, buf, n);

        // Model: count forms, then the final status.
        Ref r = {buf, n, 0};
        int want_forms = 0;
        ParseStatus want;
        while ((want = ref_form(&r, true)) == PARSE_OK) want_forms++;

        // Reader
        static Diagnostic diag;
        ParseSource src;
        parse_source_init(&src, (const char *)buf, n);
        int got_forms = 0;
        ParseStatus got;
        size_t last_pos = 0;
        for (;;) {
            Value *v = parse_next(&gc, &src, &got, &diag);
            if (got != PARSE_OK && got != PARSE_EOF) {
                ck_assert_msg(diag.line >= 1 && diag.line <= src.line && diag.column >= 1 && diag.message_length > 0,
                              "seed %llu iter %d: status %d without a diagnostic on \"%s\"",
                              (unsigned long long)seed, it, (int)got, shown);
            }
            ck_assert_msg((v != NULL) == (got == PARSE_OK),
                          "seed %llu iter %d: value/status mismatch on \"%s\"",
                          (unsigned long long)seed, it, shown);
            ck_assert_msg(src.pos <= n, "seed %llu iter %d: pos past the end on \"%s\"",
                          (unsigned long long)seed, it, shown);
            if (got != PARSE_OK) break;
            ck_assert_msg(src.pos > last_pos, "seed %llu iter %d: no progress on \"%s\"",
                          (unsigned long long)seed, it, shown);
            last_pos = src.pos;
            got_forms++;
        }
        tally[got]++;
        ck_assert_msg(got == want && got_forms == want_forms,
                      "seed %llu iter %d (rng state %llu): reader says %d forms then %s, model says %d then %s, on \"%s\"",
                      (unsigned long long)seed, it, (unsigned long long)iter_state,
                      got_forms, status_name(got), want_forms, status_name(want), shown);
    }
    gc_free_all(&gc);
}

START_TEST(test_reader_matches_model)
{
    fuzz_reader(0x1F3A5C7ULL, 4000);
    // The generator must actually reach every outcome, or the comparison proves nothing
    ck_assert_int_gt(tally[PARSE_EOF], 50);
    ck_assert_int_gt(tally[PARSE_ERROR], 200);
    ck_assert_int_gt(tally[PARSE_INCOMPLETE], 50);
}
END_TEST

START_TEST(test_reader_matches_model_long)
{
    for (uint64_t seed = 1; seed <= 10; seed++) fuzz_reader(seed * 7919, 30000);
}
END_TEST

// Every byte value after each prefix never crashes and keeps pos in range; after an open
// string (`"`, `"\`) the result is never INCOMPLETE (no model comparison here).
START_TEST(test_every_byte_in_every_string_position)
{
    GC gc;
    gc_init(&gc);
    const char *prefixes[] = {"", "\"", "\"\\", "(", "'", "#", "a", ";", "<"};
    for (size_t p = 0; p < sizeof prefixes / sizeof *prefixes; p++) {
        for (int b = 0; b < 256; b++) {
            unsigned char buf[8];
            size_t n = strlen(prefixes[p]);
            memcpy(buf, prefixes[p], n);
            buf[n++] = (unsigned char)b;
            ParseSource src;
            parse_source_init(&src, (const char *)buf, n);
            ParseStatus got;
            parse_next(&gc, &src, &got, NULL);
            ck_assert_int_le(src.pos, n);
            if (p == 1 || p == 2) {
                // An unterminated string is never INCOMPLETE
                ck_assert_msg(got != PARSE_INCOMPLETE, "prefix %zu byte 0x%02x gave INCOMPLETE", p, b);
            }
        }
    }
    gc_free_all(&gc);
}
END_TEST

static Suite *fuzz_suite(void)
{
    Suite *s = suite_create("ReaderFuzz");
    TCase *tc = tcase_create("Model");
    tcase_add_test(tc, test_reader_matches_model);
    tcase_add_test(tc, test_every_byte_in_every_string_position);
    suite_add_tcase(s, tc);

    TCase *tc_heavy = tcase_create("ModelHeavy");
    tcase_set_tags(tc_heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(tc_heavy, 600);
    tcase_add_test(tc_heavy, test_reader_matches_model_long);
    suite_add_tcase(s, tc_heavy);
    return s;
}

int main(int argc, char **argv)
{
    SRunner *sr = srunner_create(fuzz_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
