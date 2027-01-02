// Property tests for value printing (#187, #194), over generated values.
//
//  1. Round trip:  reading `repr v` gives back a value equal to v. Floats come back
//     bit for bit. Plain values (ints, floats including inf, booleans, strings, symbols
//     with any name, `@"..."` included, and nested lists) are compared straight after
//     `read`. Dicts and sets are documented exceptions (src/types/README.md, printing):
//     `read` doesn't evaluate, so they come back as `(dict ...)`/`(set ...)` lists, and
//     the printed text has to be evaluated to rebuild them. Inside one,
//     a list that holds another must print as `(list ...)` (#409 Q8). They are never
//     generated in a list at the top, which prints as data.
//  2. `string` agrees with `repr`: for a value that is not a string, symbol or int,
//     `(string v)` is `(repr v)`, and so is every non-string, non-symbol, non-int element
//     nested in a collection. Strings, symbols and ints keep their bare text.
//  3. `print` and `write` of mixed arguments write exactly the concatenation of the
//     arguments' `string`s (captured from a temp-file print stream).
//  4. Unreadable values stay unreadable: a function, macro, eval-env or uninterned
//     symbol anywhere inside a plain value makes its printed text a read error
//     (PARSE_ERROR), never a different value (#103).
//  5. Large and deep structures print, round-trip and convert under LYRA_GC_STRESS
//     (collect before every allocation) without touching a freed object.
//
// Seeded; every failure prints the seed, the iteration and the offending text.
// Dict and set element order is unspecified (#191), so nothing here depends on it.

#include <check.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "builtins/intrinsics.h"
#include "types/repr.h"
#include "types/value.h"
#include "types/list.h"
#include "types/int.h"
#include "types/float.h"
#include "types/string.h"
#include "types/symbol.h"
#include "types/boolean.h"
#include "types/champ.h"
#include "test_support.h"

// ---- xorshift64* PRNG ----
static uint64_t rng_state;
static uint32_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 32);
}
static uint32_t rng_below(uint32_t n) { return rng_next() % n; }

// ---- the interpreter under test ----
typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    GC_ROOT(&in->gc, in->global);
}

static void interp_free(Interp *in) { gc_free_all(&in->gc); }

// ---- generators ----
// Values are built with automatic collection off (the harness holds no roots while it
// builds); the properties are then checked with it on, which in the stress build means
// a collection before every allocation the code under test makes.

static Value *mk_string(GC *gc, const unsigned char *bytes, size_t n) {
    UT_string *s = gc_alloc_string(gc);
    utstring_bincpy(s, bytes, n);
    return make_string(gc, s);
}

static Value *gen_string(GC *gc) {
    static const unsigned char SPECIAL[] = {'\n', '\r', '\t', '\\', '"', 0, 1, 0x1f, 0x7f, ';', '#', '<', '(', ')', '\'', ' '};
    size_t n = rng_below(8) == 0 ? rng_below(200) : rng_below(20);
    unsigned char buf[256];
    for (size_t i = 0; i < n; i++) {
        switch (rng_below(6)) {
            case 0: case 1: buf[i] = (unsigned char)(0x20 + rng_below(0x5f)); break;
            case 2: buf[i] = SPECIAL[rng_below(sizeof SPECIAL)]; break;
            case 3: buf[i] = (unsigned char)(0x80 + rng_below(0x80)); break;  // any high byte, valid UTF-8 or not. Invalid UTF-8 round-trips today, but DESIGN.md:776 says
            // strings will be valid UTF-8 (#50), so a future change may need to update this
            case 4: buf[i] = (unsigned char)rng_below(256); break;
            default: buf[i] = (unsigned char)('a' + rng_below(26)); break;
        }
    }
    return mk_string(gc, buf, n);
}

// The punctuation in REST (`: . ~ ^ $ & %`) and `//` are unsettled under #85; a change to the
// symbol rules may need to update this alphabet.
// Mostly symbols that print bare: a letter, then letters, digits and the usual punctuation;
// and the operator names. Sometimes a name that only the escaped form `@"..."` can write
// (#93): a reserved word, the empty name, or any bytes but NUL.
static Value *gen_symbol(GC *gc) {
    static const char *OPS[] = {"+", "-", "*", "/", "<", "<=", "<<", "<-", ">=", "->", "=", "x"};
    static const char *ODD[] = {"true", "false", "nil", "inf", "-inf", "nan", "", "1x", "-1", "'a",
                                "`a", ",a", ".", ".a", "a.", "..", "<ab", "a b", "a\"b", "a#b", "a;b", "(", ")", "@", "@\"",
                                "\\", "\n", "\t", "\r", "a\xc3\xa9"};
    static const char REST[] = "abcdefghijklmnopqrstuvwxyz0123456789-_+*/<>=!?%&$.:~^";
    char name[16];
    uint32_t pick = rng_below(12);
    if (pick == 0) {
        UT_string *s = gc_alloc_string(gc);
        utstring_printf(s, "%s", ODD[rng_below(sizeof ODD / sizeof *ODD)]);
        return make_symbol(gc, s);
    }
    if (pick == 1) {
        size_t n = rng_below(8);
        for (size_t i = 0; i < n; i++) name[i] = (char)(1 + rng_below(255));  // any byte but NUL
        name[n] = 0;
    } else if (pick == 2) {
        strcpy(name, OPS[rng_below(sizeof OPS / sizeof *OPS)]);
    } else {
        size_t n = 1 + rng_below(8);
        name[0] = (char)('a' + rng_below(26));
        for (size_t i = 1; i < n; i++) name[i] = REST[rng_below(sizeof REST - 1)];
        name[n] = 0;
    }
    UT_string *s = gc_alloc_string(gc);
    utstring_printf(s, "%s", name);
    return make_symbol(gc, s);
}

// Floats are doubles (#325).
static uint64_t rng_next64(void) { return ((uint64_t)rng_next() << 32) | rng_next(); }

static double gen_float_value(void) {
    switch (rng_below(8)) {
        case 0: return (double)((int)rng_below(2001) - 1000) / 10.0;
        case 1: return (double)((int)rng_below(2001) - 1000);
        case 2: { static const double S[] = {0.0, -0.0, DBL_MAX, -DBL_MAX, DBL_MIN, -DBL_MIN, 4.9406564584124654e-324,
                                             0.1, 1.0 / 3.0, 0.30000000000000004, 9007199254740993.0, 16777217.0,
                                             1e300, 1e-300, 3.141592653589793, INFINITY, -INFINITY};
                  return S[rng_below(sizeof S / sizeof *S)]; }
        default: {
            for (;;) {  // any bit pattern that is a number
                uint64_t bits = rng_next64();
                double f;
                memcpy(&f, &bits, sizeof f);
                if (!isnan(f) && !isinf(f)) return f;
            }
        }
    }
}

static Value *gen_int(GC *gc) {
    switch (rng_below(6)) {
        case 0: return make_int(gc, INT64_MIN);
        case 1: return make_int(gc, INT64_MAX);
        case 2: return make_int(gc, (int)rng_below(21) - 10);
        case 3: return make_int(gc, (int32_t)rng_next());
        default: return make_int(gc, (int64_t)rng_next64());
    }
}

// A value `read` alone gives back: no dicts or sets anywhere inside.
// Floats can be dict keys and set members too, since they are never NaN (#218).
static Value *gen_plain(GC *gc, int depth) {
    switch (rng_below(depth > 0 ? 6 : 4)) {
        case 0: return rng_below(4) == 0 ? (rng_below(2) ? TRUE : FALSE) : gen_int(gc);
        case 1: return make_float(gc, gen_float_value());
        case 2: return gen_string(gc);
        case 3: return gen_symbol(gc);
        default: {
            int n = (int)rng_below(6);  // sometimes empty: nil
            Value *list = NIL;
            Value *items[6];
            for (int i = 0; i < n; i++) items[i] = gen_plain(gc, depth - 1);
            for (int i = n - 1; i >= 0; i--) list_push(gc, items[i], &list);
            return list;
        }
    }
}

static Value *gen_key(GC *gc, int depth) {
    return gen_plain(gc, depth);
}

// A value whose printed text must be evaluated to rebuild it: dicts and sets, which
// may nest, directly or in lists (and, at the top, true/false, which also read back as
// themselves). Their other parts are plain values.
static Value *gen_evaluable(GC *gc, int depth);

// What a dict or set can hold: an evaluable value, or a list of such parts and plain ones.
static Value *gen_part(GC *gc, int depth) {
    if (rng_below(2)) return gen_evaluable(gc, depth);
    Value *list = NIL;
    for (uint32_t n = rng_below(4); n > 0; n--) {
        Value *item = depth > 0 && rng_below(2) ? gen_part(gc, depth - 1)
                    : rng_below(2) ? gen_evaluable(gc, depth) : gen_plain(gc, 1);
        list_push(gc, item, &list);
    }
    return list;
}

static Value *gen_evaluable(GC *gc, int depth) {
    uint32_t pick = rng_below(depth > 0 ? 5 : 2);
    if (pick == 0) return rng_below(2) ? TRUE : FALSE;
    if (pick == 1 || pick == 2) {  // set
        ChampNode *root = champ_empty(CHAMP_SET_STRIDE);
        int n = (int)rng_below(7);
        for (int i = 0; i < n; i++) {
            Value *k;
            if (rng_below(4) == 0 && depth > 0) {  // a dict or set as a member, or in it
                k = gen_part(gc, depth - 1);
            } else {
                k = gen_key(gc, 1);
            }
            root = champ_insert(gc, root, k, NULL, champ_hash(k));
        }
        return make_set(gc, root);
    }
    ChampNode *root = champ_empty(CHAMP_DICT_STRIDE);
    int n = (int)rng_below(7);
    for (int i = 0; i < n; i++) {
        Value *k = gen_key(gc, 1);
        Value *v = rng_below(3) == 0 ? gen_part(gc, depth - 1) : gen_plain(gc, 2);
        root = champ_insert(gc, root, k, v, champ_hash(k));
    }
    return make_dict(gc, root);
}

// ---- comparing ----

// Equality for plain values, with floats compared bit for bit (values_equal calls 0.0 and
// -0.0 equal).
static bool same_plain(Value *a, Value *b) {
    // Walk list spines in a loop: a 20000-element list must not take 20000 C frames
    while (a->type == TYPE_CONS && b->type == TYPE_CONS) {
        if (is_nil(a) || is_nil(b)) return is_nil(a) && is_nil(b);
        if (!same_plain(list_head(a), list_head(b))) return false;
        a = list_tail(a);
        b = list_tail(b);
    }
    if (a->type != b->type) return false;
    if (a->type == TYPE_FLOAT) return memcmp(&a->data.as_float, &b->data.as_float, sizeof a->data.as_float) == 0;
    return values_equal(a, b);
}

static void escaped(char *dst, size_t cap, const char *s, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 6 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\\') { dst[o++] = '\\'; dst[o++] = '\\'; }
        else if (c >= 0x20 && c < 0x7f) dst[o++] = (char)c;
        else o += (size_t)snprintf(dst + o, cap - o, "\\x%02x", c);
    }
    dst[o] = 0;
}

#define SEEDMSG "seed %llu iter %d"
#define SEEDARGS ((unsigned long long)seed), it

// ---- property 1: the round trip ----
static uint64_t tally_plain, tally_evaluable;

static void check_round_trip(Interp *in, uint64_t seed, int it, Value *v, bool evaluable) {
    GC *gc = &in->gc;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, v);
    UT_string *text = repr(gc, v);
    GC_ROOT(gc, text);
    char shown[1200];
    escaped(shown, sizeof shown, utstring_body(text), utstring_len(text));

    ParseSource src;
    parse_source_init(&src, utstring_body(text), utstring_len(text));
    ParseStatus st;
    Value *back = parse_next(gc, &src, &st, NULL);
    ck_assert_msg(back != NULL, SEEDMSG ": the printed text does not read: %s", SEEDARGS, shown);
    GC_ROOT(gc, back);
    ParseStatus st2;
    ck_assert_msg(parse_next(gc, &src, &st2, NULL) == NULL && st2 == PARSE_EOF,
                  SEEDMSG ": the printed text is more than one form: %s", SEEDARGS, shown);
    if (evaluable) {
        back = eval_top_level(gc, in->global, back);
        ck_assert_msg(back != NULL, SEEDMSG ": the printed text does not evaluate: %s", SEEDARGS, shown);
        ck_assert_msg(values_equal(back, v), SEEDMSG ": evaluating the printed text gives a different value: %s",
                      SEEDARGS, shown);
        tally_evaluable++;
    } else {
        ck_assert_msg(same_plain(back, v), SEEDMSG ": read of the printed text gives a different value: %s",
                      SEEDARGS, shown);
        UT_string *again = repr(gc, back);
        ck_assert_msg(utstring_len(again) == utstring_len(text) &&
                      memcmp(utstring_body(again), utstring_body(text), utstring_len(text)) == 0,
                      SEEDMSG ": repr of the read-back value differs: %s", SEEDARGS, shown);
        tally_plain++;
    }
    gc_root_restore(gc, roots);
}

// ---- property 2: string agrees with repr ----

// What `(string v)` should give for a single v.
static void expected_string_form(Value *v, UT_string *out, UT_string *scratch) {
    if (v->type == TYPE_STRING) utstring_concat(out, v->data.as_string);
    else if (v->type == TYPE_SYMBOL) utstring_printf(out, "%s", utstring_body(v->data.as_symbol));
    else if (v->type == TYPE_INT) utstring_printf(out, "%" PRId64, v->data.as_int);
    else { (void)scratch; repr_append(v, out); }
}

static Value *call_string(GC *gc, Value *v) {
    size_t roots = gc_root_depth(gc);
    Value *args = NIL;
    GC_ROOT(gc, v);
    GC_ROOT(gc, args);  // the interpreter holds a call's argument list while the callee runs
    list_push(gc, v, &args);
    Value *result = intrinsic_string(gc, NULL, args);
    gc_root_restore(gc, roots);
    return result;
}

static void check_string_agrees(GC *gc, uint64_t seed, int it, Value *v) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, v);
    Value *got = call_string(gc, v);
    GC_ROOT(gc, got);
    UT_string *want = gc_alloc_string(gc);
    GC_ROOT(gc, want);
    expected_string_form(v, want, NULL);
    ck_assert_msg(got->type == TYPE_STRING, SEEDMSG ": string returned a non-string", SEEDARGS);
    char shown[1200];
    UT_string *r = repr(gc, v);
    GC_ROOT(gc, r);
    escaped(shown, sizeof shown, utstring_body(r), utstring_len(r));
    ck_assert_msg(utstring_len(got->data.as_string) == utstring_len(want) &&
                  memcmp(utstring_body(got->data.as_string), utstring_body(want), utstring_len(want)) == 0,
                  SEEDMSG ": (string v) differs from the expected form of: %s", SEEDARGS, shown);
    // Not a string, symbol or int: exactly repr's text, byte for byte
    if (v->type != TYPE_STRING && v->type != TYPE_SYMBOL && v->type != TYPE_INT) {
        ck_assert_msg(utstring_len(got->data.as_string) == utstring_len(r) &&
                      memcmp(utstring_body(got->data.as_string), utstring_body(r), utstring_len(r)) == 0,
                      SEEDMSG ": (string v) differs from (repr v): %s", SEEDARGS, shown);
    }
    gc_root_restore(gc, roots);
}

// ---- property 3: print and write match string ----

// Appends the bytes written to `f` since offset `from` to `got`, and returns the new end.
static long read_new_output(FILE *f, long from, char **bytes, size_t *n) {
    fflush(f);
    fseek(f, 0, SEEK_END);
    long end = ftell(f);
    *n = (size_t)(end - from);
    *bytes = malloc(*n + 1);
    fseek(f, from, SEEK_SET);
    size_t got = fread(*bytes, 1, *n, f);
    ck_assert_uint_eq(got, *n);
    fseek(f, 0, SEEK_END);
    return end;
}

static void check_print_matches(GC *gc, FILE *f, long *offset, uint64_t seed, int it, Value *args) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, args);
    // Each argument's own `string`, concatenated, is the reference
    UT_string *want = gc_alloc_string(gc);
    GC_ROOT(gc, want);
    for (Value *p = args; !is_nil(p); p = list_tail(p)) {
        Value *s = call_string(gc, list_head(p));
        utstring_concat(want, s->data.as_string);
    }
    bool newline = rng_below(2);
    if (newline) utstring_bincpy(want, "\n", 1);
    if (newline) intrinsic_print(gc, NULL, args); else intrinsic_write(gc, NULL, args);
    char *bytes;
    size_t n;
    *offset = read_new_output(f, *offset, &bytes, &n);
    char shown[1200];
    escaped(shown, sizeof shown, bytes, n);
    ck_assert_msg(n == utstring_len(want) && memcmp(bytes, utstring_body(want), n) == 0,
                  SEEDMSG ": %s wrote something other than the concatenated strings: %s", SEEDARGS,
                  newline ? "print" : "write", shown);
    free(bytes);
    gc_root_restore(gc, roots);
}

// ---- property 4: unreadable values stay unreadable ----
// A function, macro, eval-env or uninterned symbol prints in `<...>` form
// (#103), and `<` then a letter is a read error. So any plain value with one
// inside it, at any depth, must print as text that fails to read with
// PARSE_ERROR: never a different value, never a comment that swallows the
// rest, never "incomplete".

// The unreadable values, made once per run and kept rooted by the caller.
static Value *make_unreadables(Interp *in) {
    Value *code = parse(&in->gc,
        "(begin (define-macro props-m (lambda (x) x)) "
        "(list (lambda (x) x) car if props-m (%make-eval-env) (unique 'x) (gensym) missing (unique \"a b\")))");
    ck_assert_ptr_nonnull(code);
    return eval_top_level(&in->gc, in->global, code);
}

// `v` with `u` put in at a random place: as the value itself, or as an
// element of a list somewhere inside it (wrapping `v` in a list if needed).
static Value *with_unreadable(GC *gc, Value *v, Value *u) {
    if (rng_below(4) == 0) return u;
    Value *list = NIL;
    if (v->type == TYPE_CONS && !is_nil(v) && rng_below(2)) {
        // Rebuild v's spine with u put in at a random position, recursing into an element sometimes
        int n = list_length(v), at = (int)rng_below((uint32_t)n + 1);
        Value *items[64];
        int k = 0;
        for (Value *p = v; !is_nil(p) && k < 63; p = list_tail(p)) items[k++] = list_head(p);
        if (at >= k) list_push(gc, u, &list);  // at the end
        for (int i = k - 1; i >= 0; i--) {
            Value *item = items[i];
            if (i == at && item->type == TYPE_CONS && rng_below(2)) {
                list_push(gc, with_unreadable(gc, item, u), &list);  // deeper instead
            } else {
                list_push(gc, item, &list);
                if (i == at) list_push(gc, u, &list);  // just before element `at`
            }
        }
        return list;
    }
    // (u v) or (v u)
    bool u_first = rng_below(2);
    list_push(gc, u_first ? v : u, &list);
    list_push(gc, u_first ? u : v, &list);
    return list;
}

static uint64_t tally_unreadable;

static void check_unreadable(GC *gc, uint64_t seed, int it, Value *v) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, v);
    UT_string *text = repr(gc, v);
    GC_ROOT(gc, text);
    char shown[1200];
    escaped(shown, sizeof shown, utstring_body(text), utstring_len(text));
    ParseSource src;
    parse_source_init(&src, utstring_body(text), utstring_len(text));
    ParseStatus st;
    Value *back = parse_next(gc, &src, &st, NULL);
    ck_assert_msg(back == NULL && st == PARSE_ERROR,
                  SEEDMSG ": text with an unreadable value read with status %d: %s", SEEDARGS, (int)st, shown);
    tally_unreadable++;
    gc_root_restore(gc, roots);
}

// ---- the driver ----

static void run_properties(uint64_t seed, int iterations) {
    rng_state = seed ? seed : 1;
    Interp in;
    interp_init(&in);
    GC *gc = &in.gc;
    FILE *f = tmpfile();
    ck_assert_ptr_nonnull(f);
    intrinsic_set_print_stream(f);
    long offset = 0;
    Value *unreadables = make_unreadables(&in);
    ck_assert_ptr_nonnull(unreadables);
    GC_ROOT(gc, unreadables);
    int n_unreadables = list_length(unreadables);

    for (int it = 0; it < iterations; it++) {
        // Build this iteration's values with collection off, hold them in one rooted list.
        gc_set_auto_collect(gc, false);
        size_t roots = gc_root_depth(gc);
        Value *plain = gen_plain(gc, 3);
        Value *evaluable = gen_evaluable(gc, 2);
        Value *mixed = NIL;
        int nargs = (int)rng_below(5);
        for (int i = 0; i < nargs; i++) {
            Value *a = rng_below(3) == 0 ? gen_evaluable(gc, 1) : gen_plain(gc, 2);
            list_push(gc, a, &mixed);
        }
        Value *nested = NIL;  // a collection holding strings, symbols, ints and floats: elements print as repr
        list_push(gc, gen_plain(gc, 2), &nested);
        list_push(gc, gen_string(gc), &nested);
        list_push(gc, gen_symbol(gc), &nested);
        Value *with_u = with_unreadable(gc, gen_plain(gc, 3),
                                        list_index(unreadables, (int)rng_below((uint32_t)n_unreadables)));
        GC_ROOT(gc, with_u);
        GC_ROOT(gc, plain);
        GC_ROOT(gc, evaluable);
        GC_ROOT(gc, mixed);
        GC_ROOT(gc, nested);
        gc_set_auto_collect(gc, true);

        check_round_trip(&in, seed, it, plain, false);
        check_round_trip(&in, seed, it, evaluable, true);
        check_string_agrees(gc, seed, it, plain);
        check_string_agrees(gc, seed, it, evaluable);
        check_string_agrees(gc, seed, it, nested);
        check_print_matches(gc, f, &offset, seed, it, mixed);
        check_unreadable(gc, seed, it, with_u);
        gc_root_restore(gc, roots);
    }
    intrinsic_set_print_stream(NULL);
    fclose(f);
    interp_free(&in);
}

#ifdef LYRA_GC_STRESS
#define ITERS_DEFAULT 12
#define ITERS_HEAVY 60
#else
#define ITERS_DEFAULT 200
#define ITERS_HEAVY 3000
#endif

START_TEST(test_value_printing_properties)
{
    run_properties(0x5EED0001ULL, ITERS_DEFAULT);
    // The generator must reach both kinds of round trip, or the checks prove nothing
    ck_assert_uint_gt(tally_plain, 0);
    ck_assert_uint_gt(tally_evaluable, 0);
    ck_assert_uint_gt(tally_unreadable, 0);
}
END_TEST

START_TEST(test_value_printing_properties_long)
{
    for (uint64_t seed = 1; seed <= 8; seed++) run_properties(seed * 104729, ITERS_HEAVY);
}
END_TEST

// Every float bit pattern class: round trips bit for bit through repr and read.
START_TEST(test_float_round_trip_bits)
{
    Interp in;
    interp_init(&in);
    GC *gc = &in.gc;
    rng_state = 0xF10A7ULL;
    uint32_t n = 6000;
#ifdef LYRA_GC_STRESS
    n = 300;
#endif
    for (uint32_t i = 0; i < n; i++) {
        uint64_t bits;
        // every sign and exponent field of a double exercised (4096 of them,
        // all but the stress build's), plus random mantissas; then any bits
        if (i < 4096) bits = ((uint64_t)i << 52) | (rng_next64() & 0xfffffffffffffull);
        else bits = rng_next64();
        double f;
        memcpy(&f, &bits, sizeof f);
        if (isnan(f)) continue;
        gc_set_auto_collect(gc, false);
        Value *v = make_float(gc, f);
        GC_ROOT(gc, v);
        gc_set_auto_collect(gc, true);
        check_round_trip(&in, 0xF10A7ULL, (int)i, v, false);  // the seed above, and the index into its sequence
        gc_root_restore(gc, gc_root_depth(gc) - 1);
    }
    interp_free(&in);
}
END_TEST

// Large and deep: a long list, a deeply nested list, a wide dict and set, strings of every byte.
// Under the stress build every allocation collects, so sizes are smaller there.
START_TEST(test_large_and_deep_values)
{
#ifdef LYRA_GC_STRESS
    int width = 300, depth = 100, strlen_ = 600;
#else
    int width = 4000, depth = 300, strlen_ = 100000;
#endif
    Interp in;
    interp_init(&in);
    GC *gc = &in.gc;
    rng_state = 0xB16ULL;
    gc_set_auto_collect(gc, false);
    size_t roots = gc_root_depth(gc);

    Value *wide = NIL;
    for (int i = 0; i < width; i++) list_push(gc, i % 3 == 0 ? make_int(gc, i) : i % 3 == 1 ? gen_string(gc) : gen_symbol(gc), &wide);
    Value *deep = NIL;
    for (int i = 0; i < depth; i++) {
        Value *inner = deep;
        deep = NIL;
        list_push(gc, make_int(gc, i), &deep);
        list_push(gc, inner, &deep);
        // (inner i), then nest again
    }
    unsigned char *allbytes = malloc((size_t)strlen_);
    for (int i = 0; i < strlen_; i++) allbytes[i] = (unsigned char)(i * 131 + (i >> 8));
    Value *big = mk_string(gc, allbytes, (size_t)strlen_);
    free(allbytes);
    ChampNode *dr = champ_empty(CHAMP_DICT_STRIDE);
    ChampNode *sr = champ_empty(CHAMP_SET_STRIDE);
    for (int i = 0; i < width / 4; i++) {
        Value *k = i % 2 ? make_int(gc, i) : gen_string(gc);
        dr = champ_insert(gc, dr, k, gen_plain(gc, 2), champ_hash(k));
        Value *m = gen_key(gc, 1);
        sr = champ_insert(gc, sr, m, NULL, champ_hash(m));
    }
    Value *dict = make_dict(gc, dr);
    Value *set = make_set(gc, sr);
    GC_ROOT(gc, wide); GC_ROOT(gc, deep); GC_ROOT(gc, big); GC_ROOT(gc, dict); GC_ROOT(gc, set);
    gc_set_auto_collect(gc, true);

    check_round_trip(&in, 0, 1, wide, false);
    check_round_trip(&in, 0, 2, deep, false);
    check_round_trip(&in, 0, 3, big, false);
    check_round_trip(&in, 0, 4, dict, true);
    check_round_trip(&in, 0, 5, set, true);
    check_string_agrees(gc, 0, 1, wide);
    check_string_agrees(gc, 0, 2, deep);
    check_string_agrees(gc, 0, 3, big);
    check_string_agrees(gc, 0, 4, dict);
    check_string_agrees(gc, 0, 5, set);

    FILE *f = tmpfile();
    ck_assert_ptr_nonnull(f);
    intrinsic_set_print_stream(f);
    long offset = 0;
    Value *args = NIL;
    GC_ROOT(gc, args);
    gc_set_auto_collect(gc, false);
    list_push(gc, set, &args);
    list_push(gc, big, &args);
    list_push(gc, deep, &args);
    list_push(gc, wide, &args);
    list_push(gc, dict, &args);
    gc_set_auto_collect(gc, true);
    check_print_matches(gc, f, &offset, 0, 6, args);
    intrinsic_set_print_stream(NULL);
    fclose(f);
    gc_root_restore(gc, roots);
    interp_free(&in);
}
END_TEST

static Suite *props_suite(void)
{
    Suite *s = suite_create("ReprProperties");
    TCase *tc = tcase_create("Properties");
    tcase_set_timeout(tc, 120);
    tcase_add_test(tc, test_value_printing_properties);
    tcase_add_test(tc, test_float_round_trip_bits);
    tcase_add_test(tc, test_large_and_deep_values);
    suite_add_tcase(s, tc);

    TCase *tc_heavy = tcase_create("PropertiesHeavy");
    tcase_set_tags(tc_heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(tc_heavy, 1200);
    tcase_add_test(tc_heavy, test_value_printing_properties_long);
    suite_add_tcase(s, tc_heavy);
    return s;
}

int main(int argc, char **argv)
{
    SRunner *sr = srunner_create(props_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
