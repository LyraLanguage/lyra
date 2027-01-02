// libFuzzer target: number literals against a reference model (#298).
//
// The input is source text; its first form is read with parse_next. When the
// text starts a number token (a digit, or '-' and a digit), the token runs to
// the first delimiter (end of input, NUL, whitespace, ( ) " # ;) and must
// follow the decided grammar (src/reader/README.md, "Numbers"; #175, #186):
//   ['-'] ( 0x hex+ | 0o oct+ | 0b bin+ | dec+ ['.' dec*] [(e|E) ['+'|'-'] dec+] )
// with '_' only between two digits of one run, no leading zero on a decimal
// int, an int in int64 range (never wrapped), and a float bit for bit what
// strtof or strtod reads, whichever matches Lyra's float type (glibc's round
// correctly; this only runs on Linux). The model below is written from that
// text, not from the parser, so the two can disagree. Any other input is only read (no crash).
// tests/test_number_fuzz.c has a fuller hand-rolled model; this one lets
// coverage guidance choose the tokens. Run it with fuzz/run.sh number SECONDS.

#include <ctype.h>
#include <string.h>
#include "fuzz_support.h"
#include "gc/gc.h"
#include "reader/parser.h"
#include "types/value.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

// The model's range check is INT64_MIN..INT64_MAX (#227). If
// Lyra's int changes width, the grammar's range changed too: update the model.
_Static_assert(sizeof(LyraInt) == 8, "fuzz_number's model assumes a 64-bit Lyra int");

enum { M_ERROR, M_INT, M_FLOAT };

static bool is_delim(uint8_t c) {
    return c == 0 || c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r' ||
           c == '(' || c == ')' || c == '"' || c == '#' || c == ';';
}

static int digit_value(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 99;
}

// A digit run in `radix` at t[*i]: digits, with each '_' between two digits.
// Advances *i past it; returns its length in digits (0: no run here, or a
// misplaced '_', which nothing else in the grammar accepts, so the caller
// rejects the token either way). Adds the digits to *mag, saturating.
static size_t run(const uint8_t *t, size_t n, size_t *i, int radix, uint64_t *mag) {
    size_t digits = 0;
    while (*i < n) {
        uint8_t c = t[*i];
        if (digit_value(c) < radix) {
            unsigned d = (unsigned)digit_value(c);
            *mag = *mag > (UINT64_MAX - d) / (unsigned)radix ? UINT64_MAX : *mag * (unsigned)radix + d;
            digits++;
            (*i)++;
        } else if (c == '_' && digits > 0 && *i + 1 < n && digit_value(t[*i + 1]) < radix) {
            (*i)++;
        } else {
            break;
        }
    }
    return digits;
}

// The model's verdict on token t[0..n): M_ERROR, M_INT (*iv) or M_FLOAT (*fv).
static int model(const uint8_t *t, size_t n, int64_t *iv, LyraFloat *fv) {
    size_t i = 0;
    bool neg = t[0] == '-';
    if (neg) i++;
    uint64_t mag = 0;
    int radix = 0;
    if (n - i >= 2 && t[i] == '0') radix = t[i + 1] == 'x' ? 16 : t[i + 1] == 'o' ? 8 : t[i + 1] == 'b' ? 2 : 0;
    bool is_float = false;
    if (radix) {
        i += 2;
        if (run(t, n, &i, radix, &mag) == 0 || i != n) return M_ERROR;
    } else {
        size_t int_start = i;
        if (run(t, n, &i, 10, &mag) == 0) return M_ERROR;
        size_t int_len = i - int_start;  // separators included, as the README's rule reads
        uint64_t ignored = 0;
        if (i < n && t[i] == '.') {
            is_float = true;
            i++;
            run(t, n, &i, 10, &ignored);  // may be empty: `1.` is a float
        }
        if (i < n && (t[i] == 'e' || t[i] == 'E')) {
            is_float = true;
            i++;
            if (i < n && (t[i] == '+' || t[i] == '-')) i++;
            if (run(t, n, &i, 10, &ignored) == 0) return M_ERROR;
        }
        if (i != n) return M_ERROR;
        if (!is_float && int_len > 1 && t[int_start] == '0') return M_ERROR;  // leading zero
    }
    if (is_float) {
        char clean[4096];
        size_t c = 0;
        for (size_t k = 0; k < n && c + 1 < sizeof clean; k++) {
            if (t[k] != '_') clean[c++] = (char)t[k];
        }
        clean[c] = '\0';
        *fv = lyra_strtofloat(clean, NULL);
        return M_FLOAT;
    }
    if (mag > (1ULL << 63) - !neg) return M_ERROR;
    *iv = !neg ? (int64_t)mag : mag == 1ULL << 63 ? INT64_MIN : -(int64_t)mag;
    return M_INT;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 4000) return 0;  // the model's float buffer
    GC gc;
    gc_init(&gc);
    ParseSource src;
    parse_source_init(&src, (const char *)data, size);
    ParseStatus status;
    Value *v = parse_next(&gc, &src, &status, NULL);

    bool number = size > 0 && (isdigit(data[0]) ||
                               (data[0] == '-' && size > 1 && isdigit(data[1])));
    if (number) {
        size_t n = 0;
        while (n < size && !is_delim(data[n])) n++;
        int64_t iv = 0;
        LyraFloat fv = 0;
        int want = model(data, n, &iv, &fv);
        const char *t = (const char *)data;
        if (want == M_ERROR) {
            FUZZ_CHECK(status == PARSE_ERROR, "`%.*s` should be a syntax error, got status %d",
                       (int)n, t, (int)status);
        } else {
            FUZZ_CHECK(status == PARSE_OK, "`%.*s` should read, got status %d", (int)n, t,
                       (int)status);
            if (want == M_INT) {
                FUZZ_CHECK(v->type == TYPE_INT && v->data.as_int == iv,
                           "`%.*s` should read as the int %" PRId64, (int)n, t, iv);
            } else {
                FUZZ_CHECK(v->type == TYPE_FLOAT && memcmp(&v->data.as_float, &fv, sizeof fv) == 0,
                           "`%.*s` should read as the float %a", (int)n, t, (double)fv);
            }
        }
    }
    // `.5`, `-.5` and `+.5` are malformed numbers (#479)
    size_t dot = size > 0 && (data[0] == '-' || data[0] == '+') ? 1 : 0;
    if (size > dot + 1 && data[dot] == '.' && isdigit(data[dot + 1])) {
        FUZZ_CHECK(status == PARSE_ERROR, "a number without a digit before its dot should be a syntax error, got status %d",
                   (int)status);
    }
    gc_free_all(&gc);
    return 0;
}
