// libFuzzer target: `read` of `repr` gives back an equal value (#298).
//
// tests/test_repr_props.c checks this law on generated values; here coverage
// guidance picks them. The first input byte picks what the rest is:
//   0  source text: every form it reads (parse_next) is printed with repr and
//      read back. The text must be exactly one form, equal to the original
//      (values_equal), with the same hash, that prints the same text again.
//   1  a symbol name (NUL bytes dropped: interned names can't hold one). It
//      must read back as that symbol, and repr must print the bare name
//      exactly when reader_symbol_name_is_bare says it reads back (#93).
//   2  string contents, NUL bytes included: must read back equal.
//   3  a float's bits (sizeof(LyraFloat) bytes, NaN skipped: Lyra has none):
//      must read back bit for bit, so -0.0 stays -0.0.
//   4  an int's bits (sizeof(LyraInt) bytes): must read back equal.
// Run it with fuzz/run.sh roundtrip SECONDS (fuzz/README.md).

#include <math.h>
#include <string.h>
#include "fuzz_support.h"
#include "gc/gc.h"
#include "reader/parser.h"
#include "types/float.h"
#include "types/int.h"
#include "types/repr.h"
#include "types/string.h"
#include "types/symbol.h"
#include "types/value.h"
#include "types/value_hash.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

// Print `v`, read the text back, and check the round trip. `v` must be rooted.
static void check_round_trip(GC *gc, Value *v) {
    size_t roots = gc_root_depth(gc);
    UT_string *text = repr(gc, v);
    GC_ROOT(gc, text);
    const char *body = utstring_body(text);
    size_t len = utstring_len(text);

    ParseSource src;
    parse_source_init(&src, body, len);
    ParseStatus status;
    Value *back = parse_next(gc, &src, &status, true);
    FUZZ_CHECK(status == PARSE_OK, "repr printed `%.*s`, which reads with status %d", (int)len,
               body, (int)status);
    GC_ROOT(gc, back);
    ParseStatus rest;
    (void)parse_next(gc, &src, &rest, true);
    FUZZ_CHECK(rest == PARSE_EOF, "repr printed `%.*s`, which is more than one form", (int)len,
               body);
    FUZZ_CHECK(values_equal(v, back), "`%.*s` reads back as a different value", (int)len, body);
    FUZZ_CHECK(value_hash(v) == value_hash(back), "`%.*s` reads back equal but hashes differently",
               (int)len, body);
    UT_string *again = repr(gc, back);
    FUZZ_CHECK(utstring_len(again) == len && memcmp(utstring_body(again), body, len) == 0,
               "`%.*s` reads back and prints as `%.*s`", (int)len, body,
               (int)utstring_len(again), utstring_body(again));
    gc_root_restore(gc, roots);
}

static void forms(GC *gc, const uint8_t *data, size_t size) {
    ParseSource src;
    parse_source_init(&src, (const char *)data, size);
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(gc, &src, &status, true);
        if (status != PARSE_OK) return;
        size_t roots = gc_root_depth(gc);
        GC_ROOT(gc, form);
        check_round_trip(gc, form);
        gc_root_restore(gc, roots);
    }
}

static void symbol(GC *gc, const uint8_t *data, size_t size) {
    UT_string *name = gc_alloc_string(gc);
    for (size_t i = 0; i < size; i++) {
        if (data[i] != 0) utstring_bincpy(name, &data[i], 1);
    }
    Value *sym = make_symbol(gc, name);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, sym);
    check_round_trip(gc, sym);
    UT_string *text = repr(gc, sym);
    bool bare = reader_symbol_name_is_bare(utstring_body(name), utstring_len(name));
    bool printed_bare = utstring_len(text) == utstring_len(name) &&
                        memcmp(utstring_body(text), utstring_body(name), utstring_len(name)) == 0;
    FUZZ_CHECK(bare == printed_bare, "symbol printed as `%s`; reader_symbol_name_is_bare says %d",
               utstring_body(text), (int)bare);
    gc_root_restore(gc, roots);
}

static void string_contents(GC *gc, const uint8_t *data, size_t size) {
    UT_string *contents = gc_alloc_string(gc);
    utstring_bincpy(contents, data, size);
    Value *s = make_string(gc, contents);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, s);
    check_round_trip(gc, s);
    gc_root_restore(gc, roots);
}

static void float_bits(GC *gc, const uint8_t *data, size_t size) {
    LyraFloat f;
    if (size < sizeof f) return;
    memcpy(&f, data, sizeof f);
    if (isnan(f)) return;
    Value *v = make_float(gc, f);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, v);
    UT_string *text = repr(gc, v);
    GC_ROOT(gc, text);
    ParseSource src;
    parse_source_init(&src, utstring_body(text), utstring_len(text));
    ParseStatus status;
    Value *back = parse_next(gc, &src, &status, true);
    FUZZ_CHECK(status == PARSE_OK && back->type == TYPE_FLOAT,
               "float printed as `%s` doesn't read back as a float", utstring_body(text));
    FUZZ_CHECK(memcmp(&back->data.as_float, &f, sizeof f) == 0,
               "float %a printed as `%s` reads back as %a", (double)f, utstring_body(text),
               (double)back->data.as_float);
    gc_root_restore(gc, roots);
}

static void int_bits(GC *gc, const uint8_t *data, size_t size) {
    LyraInt n;
    if (size < sizeof n) return;
    memcpy(&n, data, sizeof n);
    Value *v = make_int(gc, n);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, v);
    check_round_trip(gc, v);
    gc_root_restore(gc, roots);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0) return 0;
    GC gc;
    gc_init(&gc);
    const uint8_t *rest = data + 1;
    size_t n = size - 1;
    switch (data[0] % 5) {
        case 0: forms(&gc, rest, n); break;
        case 1: symbol(&gc, rest, n); break;
        case 2: string_contents(&gc, rest, n); break;
        case 3: float_bits(&gc, rest, n); break;
        default: int_bits(&gc, rest, n); break;
    }
    gc_free_all(&gc);
    return 0;
}
