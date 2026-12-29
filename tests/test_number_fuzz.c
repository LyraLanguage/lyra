// Number-literal fuzzing against a reference model (#175, PR #186). Digit-heavy
// tokens (prefixes, separators, signs, dots, exponents, junk, int64 and double
// edges) are glued to parens, strings, comments, quote characters and
// whitespace, run through parse_next, and compared with an independent model of
// the decided rules:
//   * 0x/0o/0b lower-case prefixes only; hex digits and e/E either case
//   * '_' only between two digits, in every digit run
//   * an exponent or a '.' makes a float, the double nearest the literal
//     (#325), ties to even, checked bit for bit against exact arithmetic
//     (exact_float.h, #367); float overflow is +-inf, underflow 0.0
//   * '-' prefix allowed on every form (-0xFF is accepted; decided, #186 Q4)
//   * an int outside int64 is an error; leading zeros on a decimal int are an
//     error (00.5 is fine)
//   * a token starting with a digit, or '-' and a digit, must be a well-formed
//     number or it is a syntax error
//   * repr prints plain decimal (exponent form below 1e-6 and from 1e21 up,
//     #325) and `read (repr v)` gives v back
// Int arithmetic (+ - *, negation, divmod, div, mod) has a model of its own, at
// the end (#398).
// What is compared: accept vs reject, the final parse status, the number of
// forms, every number in every form (in order), the error kind (read from the
// diagnostic text) and the line/column it names. Seeded; the seed and the input
// are printed on failure so it can be replayed.
//
// The model takes a number token to run to the next whitespace, '(', ')', '"', '#'
// or ';', the same delimiters as a symbol (#200, #103). So `1#c` is `1` plus a
// comment and `1;c` is `1` plus a syntax error at the `;`, but `1'a`, "1`a" and
// `1,a` are one malformed token (see number_delims()).

#include <check.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#define LY_GETPID _getpid
#define LY_OPEN _open
#define LY_CLOSE _close
#define LY_DUP _dup
#define LY_DUP2 _dup2
#define LY_LSEEK _lseek
#define LY_READ _read
#define LY_O_FLAGS (_O_RDWR | _O_CREAT | _O_TRUNC | _O_BINARY)
#else
#include <unistd.h>
#define LY_GETPID getpid
#define LY_OPEN open
#define LY_CLOSE close
#define LY_DUP dup
#define LY_DUP2 dup2
#define LY_LSEEK lseek
#define LY_READ read
#define LY_O_FLAGS (O_RDWR | O_CREAT | O_TRUNC)
#endif
#include "builtins/intrinsics.h"
#include "reader/parser.h"
#include "types/int.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/value.h"
#include "gc/gc.h"
#include "exact_float.h"
#include "test_support.h"

#ifdef LYRA_GC_STRESS
#define ITERS_DEFAULT 150
#define ITERS_HEAVY 1500
#define LONG_RUN 3000
#else
#define ITERS_DEFAULT 1500
#define ITERS_HEAVY 60000
#define LONG_RUN 30000
#endif

// ---- xorshift64* PRNG ----
static uint64_t rng_state;
static uint32_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 32);
}
static uint32_t rnd(uint32_t n) { return rng_next() % n; }

// ---- capturing the reader's diagnostics (they go to stderr) ----
static int cap_fd = -1, saved_stderr = -1;
static char cap_path[64];

static void cap_stop(void);
// A failed assertion skips cap_stop. In fork mode it exits the forked test,
// which runs this hook; in no-fork mode it jumps back to the runner, which goes
// on, so the next cap_start closes the leftover capture and this hook closes it
// if no later test captures. The hook restores stderr and removes the capture
// file (closing it first, which Windows needs before a remove).
static void cap_cleanup_at_exit(void) {
    if (cap_fd >= 0) cap_stop();
}
static void cap_start(void) {
    static bool registered = false;
    if (!registered) { atexit(cap_cleanup_at_exit); registered = true; }
    if (cap_fd >= 0) cap_stop();   // a failed assertion in the last test left it open
    fflush(stderr);
    // per process, so the default and heavy runs can go in parallel
    snprintf(cap_path, sizeof cap_path, "number_fuzz_stderr_%d.tmp", LY_GETPID());
    cap_fd = LY_OPEN(cap_path, LY_O_FLAGS, 0600);
    ck_assert_msg(cap_fd >= 0, "cannot open %s", cap_path);
    saved_stderr = LY_DUP(2);
    LY_DUP2(cap_fd, 2);
}
static void cap_stop(void) {
    fflush(stderr);
    LY_DUP2(saved_stderr, 2);
    LY_CLOSE(saved_stderr);
    LY_CLOSE(cap_fd);
    cap_fd = -1;
    remove(cap_path);
}
static long cap_pos(void) { fflush(stderr); return (long)LY_LSEEK(cap_fd, 0, SEEK_CUR); }
// Everything written since `from`
static void cap_since(long from, char *out, size_t cap) {
    fflush(stderr);
    long end = (long)LY_LSEEK(cap_fd, 0, SEEK_CUR);
    long n = end - from;
    if (n < 0) n = 0;
    if ((size_t)n >= cap) n = (long)cap - 1;
    LY_LSEEK(cap_fd, from, SEEK_SET);
    int got = LY_READ(cap_fd, out, (unsigned)n);
    out[got < 0 ? 0 : got] = 0;
    LY_LSEEK(cap_fd, end, SEEK_SET);
}

// ---- the model: one number token ----
typedef enum { K_OK, K_SHAPE, K_LEAD, K_RANGE, K_OTHER } Kind;
typedef struct {
    Kind kind;
    bool is_float;
    int64_t ival;
    uint64_t fbits;  // the double's bits
} Num;

static int digit_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 99;
}
static bool is_dig(int c, int radix) { return digit_value(c) < radix; }

// `s[0..n)` is a digit run: digits of `radix` with a single '_' between two of them
static bool is_run(const char *s, size_t n, int radix) {
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '_') {
            if (i == 0 || i + 1 == n) return false;
            if (!is_dig((unsigned char)s[i - 1], radix) || !is_dig((unsigned char)s[i + 1], radix)) return false;
        } else if (!is_dig((unsigned char)s[i], radix)) {
            return false;
        }
    }
    return true;
}

// Digits (separators dropped) as a uint64, saturating at its maximum, which is
// past every int
static uint64_t run_value(const char *s, size_t n, int radix) {
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '_') continue;
        uint64_t d = (uint64_t)digit_value((unsigned char)s[i]);
        if (v > (UINT64_MAX - d) / (uint64_t)radix) return UINT64_MAX;
        v = v * (uint64_t)radix + d;
    }
    return v;
}

static Num model_number(const char *t, size_t tn) {
    Num r = {K_SHAPE, false, 0, 0};
    bool neg = tn > 0 && t[0] == '-';
    const char *b = t + neg;
    size_t bn = tn - (size_t)neg;
    int radix = 0;
    if (bn >= 2 && b[0] == '0') radix = b[1] == 'x' ? 16 : b[1] == 'o' ? 8 : b[1] == 'b' ? 2 : 0;
    const char *ipart = b;
    size_t ilen = 0;
    if (radix) {
        ipart = b + 2;
        ilen = bn - 2;
        if (!is_run(ipart, ilen, radix)) return r;
    } else {
        size_t epos = bn;
        for (size_t i = 0; i < bn; i++) if (b[i] == 'e' || b[i] == 'E') { epos = i; break; }
        size_t dpos = epos;
        for (size_t i = 0; i < epos; i++) if (b[i] == '.') { dpos = i; break; }
        ilen = dpos;
        if (!is_run(b, ilen, 10)) return r;
        if (dpos < epos) {
            r.is_float = true;
            size_t flen = epos - dpos - 1;
            if (flen > 0 && !is_run(b + dpos + 1, flen, 10)) return r;
        }
        if (epos < bn) {
            r.is_float = true;
            const char *x = b + epos + 1;
            size_t xn = bn - epos - 1;
            if (xn > 0 && (x[0] == '+' || x[0] == '-')) { x++; xn--; }
            if (!is_run(x, xn, 10)) return r;
        }
    }
    if (r.is_float) {
        char *clean = malloc(tn + 1), *w = clean;
        for (size_t i = 0; i < tn; i++) if (t[i] != '_') *w++ = t[i];
        *w = 0;
        r.fbits = exact_literal_bits(clean);
        free(clean);
        r.kind = K_OK;
        return r;
    }
    if (!radix && ilen > 1 && ipart[0] == '0') { r.kind = K_LEAD; return r; }
    uint64_t v = run_value(ipart, ilen, radix ? radix : 10);
    if (neg ? v > 1ULL << 63 : v >= 1ULL << 63) { r.kind = K_RANGE; return r; }
    r.kind = K_OK;
    r.ival = !neg ? (int64_t)v : v == 1ULL << 63 ? INT64_MIN : -(int64_t)v;
    return r;
}

// ---- the model: a reader over the whole input ----
// The delimiters that end a number (or symbol) token. `#` ends it (#200, #103: a
// comment may follow any token), and so does `;`, which is then a syntax error
// (#103 Q12); `'`, backquote and `,` do not (undecided, #85).
static bool number_delims(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' ||
           c == '(' || c == ')' || c == '"' || c == '#' || c == ';';
}
static bool is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

#define MAXN 96
typedef struct {
    const unsigned char *s;
    size_t n, pos;
    // output
    Num nums[MAXN];     // numbers of forms that parsed whole, in order
    int nnum;
    int form_end[MAXN]; // nums index where each form ended
    int nforms;
    Num cur[MAXN];      // numbers of the form being read
    int ncur;
    Kind first_err;     // K_OK if none
    char err_tok[600];
    size_t err_line, err_col;
} Model;

static int m_peek(Model *m) { return m->pos < m->n ? m->s[m->pos] : -1; }
static void m_skip(Model *m) {
    for (;;) {
        int c = m_peek(m);
        if (c != -1 && is_ws(c)) m->pos++;
        else if (c == '#') { while (m_peek(m) != -1 && m_peek(m) != '\n' && m_peek(m) != '\r') m->pos++; }  // LF or CR ends it (#179)
        else return;
    }
}
static void m_linecol(Model *m, size_t pos, size_t *line, size_t *col) {
    *line = 1; *col = 1;
    for (size_t i = 0; i < pos; i++) {
        // A break is LF, a lone CR, or CRLF counted once (at its LF) (#179)
        bool cr_then_lf = m->s[i] == '\r' && i + 1 < m->n && m->s[i + 1] == '\n';
        if (m->s[i] == '\n' || (m->s[i] == '\r' && !cr_then_lf)) { (*line)++; *col = 1; } else (*col)++;
    }
}

// Form results: PARSE_OK / PARSE_EOF (nothing there, top level) / PARSE_ERROR / PARSE_INCOMPLETE
static ParseStatus m_form(Model *m, bool top) {
    m_skip(m);
    int c = m_peek(m);
    if (c == -1) return top ? PARSE_EOF : PARSE_INCOMPLETE;
    if (c == ')') { if (!m->first_err) m->first_err = K_OTHER; return PARSE_ERROR; }
    // `;` is not a comment, and `<` then a letter is a printed unreadable value (#103)
    bool angle_letter = c == '<' && m->pos + 1 < m->n &&
                        ((m->s[m->pos + 1] | 0x20) >= 'a' && (m->s[m->pos + 1] | 0x20) <= 'z');
    if (c == ';' || angle_letter) { if (!m->first_err) m->first_err = K_OTHER; return PARSE_ERROR; }
    if (c == '(') {
        m->pos++;
        for (;;) {
            m_skip(m);
            int d = m_peek(m);
            if (d == -1) return PARSE_INCOMPLETE;
            if (d == ')') { m->pos++; return PARSE_OK; }
            ParseStatus st = m_form(m, false);
            if (st != PARSE_OK) return st;
        }
    }
    if (c == '"') {
        m->pos++;
        while (m_peek(m) != -1 && m_peek(m) != '"') m->pos++;
        if (m_peek(m) == -1) { if (!m->first_err) m->first_err = K_OTHER; return PARSE_ERROR; }
        m->pos++;
        return PARSE_OK;
    }
    bool starts_number = (c >= '0' && c <= '9') ||
                         (c == '-' && m->pos + 1 < m->n && m->s[m->pos + 1] >= '0' && m->s[m->pos + 1] <= '9');
    if (starts_number) {
        size_t start = m->pos;
        while (m_peek(m) != -1 && !number_delims(m_peek(m))) m->pos++;
        Num r = model_number((const char *)m->s + start, m->pos - start);
        if (r.kind != K_OK) {
            if (!m->first_err) {
                m->first_err = r.kind;
                size_t len = m->pos - start;
                if (len >= sizeof m->err_tok) len = sizeof m->err_tok - 1;
                memcpy(m->err_tok, m->s + start, len);
                m->err_tok[len] = 0;
                m_linecol(m, start, &m->err_line, &m->err_col);
            }
            return PARSE_ERROR;
        }
        if (m->ncur < MAXN) m->cur[m->ncur++] = r;
        return PARSE_OK;
    }
    // `*` before more of a token is a spread prefix (#295), and `**` there an error
    if (c == '*' && m->pos + 1 < m->n && (m->s[m->pos + 1] == '(' || m->s[m->pos + 1] == '"')) {
        if (!m->first_err) m->first_err = K_OTHER;  // `*(` and `*"` are reserved (#295)
        return PARSE_ERROR;
    }
    if (c == '*' && m->pos + 1 < m->n && !number_delims(m->s[m->pos + 1])) {
        if (m->s[m->pos + 1] == '*') { if (!m->first_err) m->first_err = K_OTHER; return PARSE_ERROR; }
        m->pos++;
        return m_form(m, false);
    }
    if (c == '\'' || c == '`' || c == ',') {
        m->pos++;
        if (c == ',' && m_peek(m) == '@') m->pos++;
        m_skip(m);
        int d = m_peek(m);
        if (d == -1) return PARSE_INCOMPLETE;
        if (d == ')') { if (!m->first_err) m->first_err = K_OTHER; return PARSE_ERROR; }
        return m_form(m, false);
    }
    // symbol
    while (m_peek(m) != -1 && !number_delims(m_peek(m))) m->pos++;
    return PARSE_OK;
}

static ParseStatus model_run(Model *m, const unsigned char *s, size_t n) {
    memset(m, 0, sizeof *m);
    m->s = s; m->n = n;
    for (;;) {
        m->ncur = 0;
        ParseStatus st = m_form(m, true);
        if (st != PARSE_OK) return st;
        for (int i = 0; i < m->ncur && m->nnum < MAXN; i++) m->nums[m->nnum++] = m->cur[i];
        if (m->nforms < MAXN) m->form_end[m->nforms++] = m->nnum;
    }
}

// ---- reading the reader's values ----
typedef struct { Num n[MAXN]; int count; } Flat;
static void flatten(Value *v, Flat *f) {
    while (v && v->type == TYPE_CONS && v->data.as_cons) {
        flatten(v->data.as_cons->car, f);
        v = v->data.as_cons->cdr;
    }
    if (!v || f->count >= MAXN) return;
    if (v->type == TYPE_INT) {
        f->n[f->count].kind = K_OK; f->n[f->count].is_float = false; f->n[f->count].ival = v->data.as_int;
        f->count++;
    } else if (v->type == TYPE_FLOAT) {
        f->n[f->count].kind = K_OK; f->n[f->count].is_float = true;
        memcpy(&f->n[f->count].fbits, &v->data.as_float, sizeof f->n[f->count].fbits);
        f->count++;
    }
}

static void escaped(char *dst, size_t cap, const unsigned char *s, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 6 < cap; i++) {
        unsigned char c = s[i];
        if (c >= 0x20 && c < 0x7f && c != '\\' && c != '"') dst[o++] = (char)c;
        else o += (size_t)snprintf(dst + o, cap - o, "\\x%02x", c);
    }
    if (n > 0 && o + 6 >= cap) { dst[o++] = '.'; dst[o++] = '.'; dst[o++] = '.'; }
    dst[o] = 0;
}

static const char *status_name(ParseStatus s) {
    switch (s) {
        case PARSE_OK: return "OK";
        case PARSE_EOF: return "EOF";
        case PARSE_ERROR: return "ERROR";
        default: return "INCOMPLETE";
    }
}

static int tally[8];   // OK int, OK float, SHAPE, LEAD, RANGE, INCOMPLETE, round trips, inf skipped
enum { T_INT, T_FLOAT, T_SHAPE, T_LEAD, T_RANGE, T_INCOMPLETE, T_ROUNDTRIP, T_INF };

static bool same_num(const Num *a, const Num *b) {
    return a->is_float == b->is_float && (a->is_float ? a->fbits == b->fbits : a->ival == b->ival);
}
static void show_num(char *dst, size_t cap, const Num *n) {
    if (n->is_float) { double f; memcpy(&f, &n->fbits, sizeof f); snprintf(dst, cap, "float %.17g (bits %016llx)", f, (unsigned long long)n->fbits); }
    else snprintf(dst, cap, "int %" PRId64, n->ival);
}

// A value read from a number: repr is plain decimal and reads back identically
static void check_round_trip(GC *gc, Value *v, const Num *want, const char *ctx) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, v);
    UT_string *text = repr(gc, v);
    GC_ROOT(gc, text);
    const char *t = utstring_body(text);
    size_t tl = utstring_len(text);
    char shown[200];
    escaped(shown, sizeof shown, (const unsigned char *)t, tl);

    // plain decimal: -?digits, or -?digits.digits for floats, or exponent form
    // for very large and small floats; inf and -inf print as the reader's literals
    bool inf = (strcmp(t, "inf") == 0 || strcmp(t, "-inf") == 0);
    if (inf) {
        ck_assert_msg(want->is_float, "%s: repr of an int is %s", ctx, shown);
        tally[T_INF]++;
        gc_root_restore(gc, roots);
        return;
    }
    size_t i = 0;
    if (t[i] == '-') i++;
    size_t d0 = i;
    while (i < tl && t[i] >= '0' && t[i] <= '9') i++;
    ck_assert_msg(i > d0, "%s: repr is not plain decimal: %s", ctx, shown);
    if (want->is_float) {
        // From 1e-6 up to below 1e21, positional with a '.'; outside it,
        // exponent form d[.ddd]e<exp> (#325 Q1), like JavaScript's.
        double mag; memcpy(&mag, &want->fbits, sizeof mag);
        mag = mag < 0 ? -mag : mag;
        bool expo = mag != 0.0 && (mag >= 1e21 || mag < 1e-6);
        if (expo) {
            ck_assert_msg(i == d0 + 1 && t[d0] != '0', "%s: exponent-form repr should have one leading digit, not 0: %s", ctx, shown);
            if (i < tl && t[i] == '.') {
                i++;
                size_t f0 = i;
                while (i < tl && t[i] >= '0' && t[i] <= '9') i++;
                ck_assert_msg(i > f0 && t[i - 1] != '0', "%s: exponent-form fraction is empty or ends in 0: %s", ctx, shown);
            }
            ck_assert_msg(i < tl && t[i] == 'e', "%s: repr of %g should use exponent form: %s", ctx, mag, shown);
            i++;
            if (i < tl && t[i] == '-') i++;
            size_t x0 = i;
            while (i < tl && t[i] >= '0' && t[i] <= '9') i++;
            ck_assert_msg(i > x0 && t[x0] != '0', "%s: malformed exponent in repr: %s", ctx, shown);
        } else {
            ck_assert_msg(i < tl && t[i] == '.', "%s: repr of a float lacks '.': %s", ctx, shown);
            i++;
            size_t f0 = i;
            while (i < tl && t[i] >= '0' && t[i] <= '9') i++;
            ck_assert_msg(i > f0, "%s: repr of a float has no fraction digits: %s", ctx, shown);
        }
    }
    ck_assert_msg(i == tl, "%s: repr is not plain decimal: %s", ctx, shown);

    ParseSource src;
    parse_source_init(&src, t, tl);
    ParseStatus st;
    Value *back = parse_next(gc, &src, &st, true);
    ck_assert_msg(back != NULL, "%s: repr %s does not read back", ctx, shown);
    GC_ROOT(gc, back);
    Flat f = {{{0}}, 0};
    flatten(back, &f);
    ck_assert_msg(f.count == 1 && same_num(&f.n[0], want), "%s: repr %s reads back as a different value", ctx, shown);
    ParseStatus st2;
    ck_assert_msg(parse_next(gc, &src, &st2, true) == NULL && st2 == PARSE_EOF, "%s: repr %s is more than one form", ctx, shown);
    tally[T_ROUNDTRIP]++;
    gc_root_restore(gc, roots);
}

// One input, everything compared. `ctx` names the seed/iteration for failures.
static void check_input(GC *gc, const unsigned char *buf, size_t n, const char *ctx) {
    char shown[1400];
    escaped(shown, sizeof shown, buf, n);
    if (getenv("NF_TRACE")) { fprintf(stdout, "%s: \"%s\"\n", ctx, shown); fflush(stdout); }

    Model m;
    ParseStatus want = model_run(&m, buf, n);

    ParseSource src;
    parse_source_init(&src, (const char *)buf, n);
    long before = cap_pos();
    int forms = 0;
    ParseStatus got;
    size_t last_pos = 0;
    for (;;) {
        Value *v = parse_next(gc, &src, &got, false);
        ck_assert_msg((v != NULL) == (got == PARSE_OK), "%s: value/status mismatch on \"%s\"", ctx, shown);
        ck_assert_msg(src.pos <= n, "%s: pos past the end on \"%s\"", ctx, shown);
        if (got != PARSE_OK) break;
        ck_assert_msg(src.pos > last_pos, "%s: no progress on \"%s\"", ctx, shown);
        last_pos = src.pos;
        // this form's numbers against the model's
        ck_assert_msg(forms < m.nforms, "%s: reader returned form %d, model has only %d, on \"%s\"", ctx, forms + 1, m.nforms, shown);
        int lo = forms == 0 ? 0 : m.form_end[forms - 1], hi = m.form_end[forms];
        size_t roots = gc_root_depth(gc);
        GC_ROOT(gc, v);
        Flat f = {{{0}}, 0};
        flatten(v, &f);
        ck_assert_msg(f.count == hi - lo, "%s: form %d holds %d numbers, model says %d, on \"%s\"", ctx, forms + 1, f.count, hi - lo, shown);
        for (int i = 0; i < f.count; i++) {
            if (!same_num(&f.n[i], &m.nums[lo + i])) {
                char a[80], b[80];
                show_num(a, sizeof a, &f.n[i]);
                show_num(b, sizeof b, &m.nums[lo + i]);
                ck_assert_msg(0, "%s: number %d of form %d is %s, model says %s, on \"%s\"", ctx, i + 1, forms + 1, a, b, shown);
            }
            tally[f.n[i].is_float ? T_FLOAT : T_INT]++;
        }
        // Round trip, one value at a time (find the value again by walking)
        // Reading the numbers back out of the tree: re-walk to get the Value*s
        {
            Value *stack[MAXN]; int sp = 0, seen = 0;
            stack[sp++] = v;
            while (sp > 0) {
                Value *x = stack[--sp];
                while (x && x->type == TYPE_CONS && x->data.as_cons) {
                    // push car, continue along the cdr; order does not matter for the round trip
                    if (sp < MAXN) stack[sp++] = x->data.as_cons->car;
                    x = x->data.as_cons->cdr;
                }
                if (x && (x->type == TYPE_INT || x->type == TYPE_FLOAT)) {
                    Num w; memset(&w, 0, sizeof w);
                    w.kind = K_OK;
                    if (x->type == TYPE_INT) w.ival = x->data.as_int;
                    else { w.is_float = true; memcpy(&w.fbits, &x->data.as_float, sizeof w.fbits); }
                    check_round_trip(gc, x, &w, ctx);
                    seen++;
                }
            }
            ck_assert_int_eq(seen, f.count);
        }
        gc_root_restore(gc, roots);
        forms++;
    }
    char msg[4096];
    cap_since(before, msg, sizeof msg);

    ck_assert_msg(got == want && forms == m.nforms,
                  "%s: reader says %d forms then %s, model says %d then %s, on \"%s\"\n  diagnostics: %s",
                  ctx, forms, status_name(got), m.nforms, status_name(want), shown, msg);

    // Error kind, from the diagnostic text
    const char *shape = strstr(msg, "malformed number literal");
    const char *lead = strstr(msg, "leading zeros");
    const char *range = strstr(msg, "out of range");
    char where[64] = "";
    if (m.first_err == K_SHAPE || m.first_err == K_LEAD || m.first_err == K_RANGE) {
        snprintf(where, sizeof where, "(line %zu, column %zu)", m.err_line, m.err_col);
    }
    switch (m.first_err) {
        case K_SHAPE:
            ck_assert_msg(shape && !lead && !range, "%s: expected a malformed-number error on \"%s\", got: %s", ctx, shown, msg);
            tally[T_SHAPE]++;
            break;
        case K_LEAD:
            ck_assert_msg(shape && lead && !range, "%s: expected a leading-zeros error on \"%s\", got: %s", ctx, shown, msg);
            tally[T_LEAD]++;
            break;
        case K_RANGE:
            ck_assert_msg(range && !shape && !lead, "%s: expected an out-of-range error on \"%s\", got: %s", ctx, shown, msg);
            tally[T_RANGE]++;
            break;
        default:
            ck_assert_msg(!shape && !lead && !range, "%s: no number error expected on \"%s\", got: %s", ctx, shown, msg);
            break;
    }
    if (where[0]) {
        ck_assert_msg(strstr(msg, where) != NULL, "%s: diagnostic should say %s on \"%s\", got: %s", ctx, where, shown, msg);
        // An out-of-range token is echoed up to its first 40 digits (#289),
        // worked out here independently of the reader.
        char echo[sizeof m.err_tok];
        snprintf(echo, sizeof echo, "%s", m.err_tok);
        if (m.first_err == K_RANGE) {
            const char *t = m.err_tok;
            size_t e = 0, nd = 0;
            if (t[e] == '-') e++;
            if (t[e] == '0' && strchr("xob", t[e + 1])) e += 2;
            for (; t[e] && nd < 40; e++) if (t[e] != '_') nd++;
            if (t[e]) snprintf(echo, sizeof echo, "%.*s...", (int)e, t);
        }
        if (m.first_err != K_RANGE && strlen(m.err_tok) > 40) {
            size_t e = 40;
            while (e > 1 && ((unsigned char)m.err_tok[e] & 0xC0) == 0x80) e--;
            snprintf(echo, sizeof echo, "%.*s...", (int)e, m.err_tok);
        }
        ck_assert_msg(strstr(msg, echo) != NULL, "%s: diagnostic should quote the token '%s' on \"%s\", got: %s", ctx, echo, shown, msg);
    }
    if (want == PARSE_INCOMPLETE) tally[T_INCOMPLETE]++;
}

// ---- the generator ----
static const char *const BOUNDARY[] = {
    "0", "-0", "1", "-1", "9", "-9223372036854775807", "-9223372036854775808", "-9223372036854775809", "9_223_372_036_854_775_807",
    "0x7fffffffffffffff", "0x8000000000000000", "-0x8000000000000000", "-0x8000000000000001",
    "0o777777777777777777777", "0o1000000000000000000000", "-0o1000000000000000000000",
    "0b111111111111111111111111111111111111111111111111111111111111111", "0b1000000000000000000000000000000000000000000000000000000000000000", "-0b1000000000000000000000000000000000000000000000000000000000000000",
    "2147483647", "2147483648", "-2147483647", "-2147483648", "-2147483649",
    "4294967295", "4294967296", "9223372036854775807", "9223372036854775808", "18446744073709551615",
    "18446744073709551616", "99999999999999999999999",
    "0x7fffffff", "0x80000000", "-0x80000000", "-0x80000001", "0xffffffff", "0x100000000", "0xFFFFFFFFFFFFFFFF",
    "0x10000000000000000", "0x0", "0x00", "0xdeadBEEF", "0o17777777777", "0o20000000000", "-0o20000000000", "0o0", "0o017",
    "0b1111111111111111111111111111111", "0b10000000000000000000000000000000", "-0b10000000000000000000000000000000", "0b0", "0b01",
    "0.0", "-0.0", "0.5", "00.5", "1.", "1.0", "1.e3", "1e3", "1E3", "1e+3", "1e-3", "0e0", "00e1", "-1.5e-3",
    "3.4028235e38", "3.4028236e38", "3.4028234664e38", "3.40282357e38", "-3.4028236e38", "1e38", "1e39", "-1e39", "1e400",
    "1e99999999999", "1e-99999999999", "1e-38", "1.17549435e-38", "1.4e-45", "1e-45", "7e-46", "8e-46", "1e-46", "1e-50", "-1e-50",
    "1e308", "1e309", "-1e309", "1.7976931348623157e308", "1.7976931348623158e308", "1.7976931348623159e308",
    "2.2250738585072014e-308", "2.225073858507201e-308", "1e-320", "4.9406564584124654e-324", "5e-324", "2e-324",
    "2.4703282292062327e-324", "2.4703282292062328e-324", "1e-324", "1e-400", "-1e-400",
    "9007199254740992.0", "9007199254740993.0", "9007199254740993.0000000001", "0.30000000000000004", "1.2345678901234567",
    "46481183511433.17578125", "25517976927739.361328125", "4503599627370497.5", "-4503599627370496.5",
    "16777216.0", "16777217.0", "16777217.0000000001", "16777217", "0.1", "0.3", "123456789.0", "1_000", "1_0_0", "0_0", "00", "01", "017", "08",
    "1_000.000_1e1_0", "0x_1", "0x1_", "0x1__2", "1_", "1__0", "1_.5", "1._5", "1e_5", "1e5_", "0_x1", "0X1F", "0B1", "0O7", "0x", "0b", "0o",
    "0b2", "0o8", "0xg", "12abc", "1+", "1e", "1e+", "1.5.2", "1..2", "1-2", "0x1.8", "0x1p3", "1f", "1L", "1u8", "-", "-a", "--1", "-.5",
    "1.5e", "1.e", "1e5e5", "0e", "-0x", "-0b1", "-0xFF", "-0o7",
};
#define NBOUNDARY (sizeof BOUNDARY / sizeof BOUNDARY[0])

static const char ALPHA[] = "0123456789_.eE+-xXobOBabcdefABCDEFgpL";

static size_t put_digits(char *out, int radix, int count, bool seps) {
    static const char lo[] = "0123456789abcdef", up[] = "0123456789ABCDEF";
    const char *tab = rnd(2) ? lo : up;
    size_t n = 0;
    for (int i = 0; i < count; i++) {
        if (seps && i > 0 && rnd(5) == 0) out[n++] = '_';
        out[n++] = tab[rnd((uint32_t)radix)];
    }
    return n;
}

static size_t gen_token(char *out, size_t cap) {
    size_t n = 0;
    char tmp[200];
    uint32_t mode = rnd(10);
    if (mode < 3) {                               // ints in any radix
        if (rnd(4) == 0) tmp[n++] = '-';
        uint32_t k = rnd(4);
        int radix = 10;
        if (k == 1) { tmp[n++] = '0'; tmp[n++] = 'x'; radix = 16; }
        if (k == 2) { tmp[n++] = '0'; tmp[n++] = 'o'; radix = 8; }
        if (k == 3) { tmp[n++] = '0'; tmp[n++] = 'b'; radix = 2; }
        int len = 1 + (int)rnd(radix == 2 ? 66 : radix == 16 ? 18 : radix == 8 ? 24 : 21);
        if (rnd(6) == 0) len = 1 + (int)rnd(3);
        n += put_digits(tmp + n, radix, len, true);
    } else if (mode < 5) {                        // floats
        if (rnd(4) == 0) tmp[n++] = '-';
        if (rnd(5) == 0) tmp[n++] = '0';
        n += put_digits(tmp + n, 10, 1 + (int)rnd(9), true);
        if (rnd(3)) { tmp[n++] = '.'; if (rnd(6)) n += put_digits(tmp + n, 10, 1 + (int)rnd(10), true); }
        if (rnd(2)) {
            tmp[n++] = rnd(2) ? 'e' : 'E';
            uint32_t sg = rnd(3);
            if (sg == 1) tmp[n++] = '+';
            if (sg == 2) tmp[n++] = '-';
            n += put_digits(tmp + n, 10, 1 + (int)rnd(rnd(8) ? 2 : 4), true);
        }
    } else {                                      // a table entry
        const char *b = BOUNDARY[rnd((uint32_t)NBOUNDARY)];
        n = strlen(b);
        memcpy(tmp, b, n);
    }
    // mutations: the way inputs go wrong
    uint32_t muts = (mode >= 7) ? 1 + rnd(2) : (rnd(6) == 0 ? 1 : 0);
    for (uint32_t m = 0; m < muts && n < 150; m++) {
        char c = ALPHA[rnd(sizeof ALPHA - 1)];
        size_t at = n ? rnd((uint32_t)n) : 0;
        switch (rnd(6)) {
            case 0: memmove(tmp + at + 1, tmp + at, n - at); tmp[at] = c; n++; break;           // insert
            case 1: if (n > 1) { memmove(tmp + at, tmp + at + 1, n - at - 1); n--; } break;    // delete
            case 2: if (n) tmp[at] = c; break;                                                  // replace
            case 3: if (n) { memmove(tmp + at + 1, tmp + at, n - at); n++; } break;             // duplicate
            case 4: tmp[n++] = c; break;                                                        // append
            default: {                                                                           // junk suffix
                static const char *const J[] = {"abc", "x", "e", "_", ".", "-", "+", "f", "L", "u8", "e5x", "_0", ".0", "e+1"};
                const char *j = J[rnd(sizeof J / sizeof *J)];
                size_t jl = strlen(j);
                memcpy(tmp + n, j, jl);
                n += jl;
            }
        }
    }
    if (n > cap) n = cap;
    memcpy(out, tmp, n);
    return n;
}

static const char *const FILLERS[] = {
    " ", " ", " ", "\n", "\r\n", "\t", "\r", "(", "(", ")", ")", "'", "`", ",", ",@", "\"s\"", "#c\n", "#c", ";", "<f>", "<", "a", "-", "foo", "_1", "x1",
    "\"1\"", "'(", "(1 ", "\n  ", "\v", "\f",
};
#define NFILL (sizeof FILLERS / sizeof FILLERS[0])

static size_t gen_input(unsigned char *out, size_t cap) {
    size_t n = 0, parts = 1 + rnd(5);
    for (size_t i = 0; i < parts; i++) {
        char piece[256];
        size_t pl;
        if (rnd(10) < 6) pl = gen_token(piece, sizeof piece);
        else { const char *f = FILLERS[rnd((uint32_t)NFILL)]; pl = strlen(f); memcpy(piece, f, pl); }
        if (n + pl + 2 > cap) break;
        memcpy(out + n, piece, pl);
        n += pl;
        if (rnd(10) < 4) out[n++] = ' ';
    }
    return n;
}

static void fuzz_numbers(uint64_t seed, int iterations) {
    rng_state = seed ? seed : 1;
    GC gc;
    gc_init(&gc);
    cap_start();
    unsigned char buf[512];
    for (int it = 0; it < iterations; it++) {
        if (it % 500 == 499) { gc_free_all(&gc); gc_init(&gc); }
        uint64_t iter_state = rng_state;
        size_t n = gen_input(buf, sizeof buf);
        char ctx[96];
        snprintf(ctx, sizeof ctx, "seed %llu iter %d (rng state %llu)", (unsigned long long)seed, it, (unsigned long long)iter_state);
        check_input(&gc, buf, n, ctx);
    }
    cap_stop();
    gc_free_all(&gc);
}

static void check_tally_reaches_everything(void) {
#ifdef LYRA_GC_STRESS
    return;   // the stress build runs far fewer iterations
#endif
    // The generator must reach every outcome, or the comparison proves nothing
    ck_assert_int_gt(tally[T_INT], 100);
    ck_assert_int_gt(tally[T_FLOAT], 100);
    ck_assert_int_gt(tally[T_SHAPE], 100);
    ck_assert_int_gt(tally[T_LEAD], 5);
    ck_assert_int_gt(tally[T_RANGE], 10);
    ck_assert_int_gt(tally[T_INCOMPLETE], 10);
    ck_assert_int_gt(tally[T_ROUNDTRIP], 100);
    ck_assert_int_gt(tally[T_INF], 1);
}

START_TEST(test_numbers_match_model)
{
    memset(tally, 0, sizeof tally);
    fuzz_numbers(0x175186ULL, ITERS_DEFAULT);
    check_tally_reaches_everything();
}
END_TEST

START_TEST(test_numbers_match_model_long)
{
    for (uint64_t seed = 1; seed <= 12; seed++) fuzz_numbers(seed * 15485863ULL, ITERS_HEAVY);
}
END_TEST

// ---- hand-written expectations (independent of the model; they also check it) ----
typedef struct { const char *text; Kind kind; bool is_float; int64_t ival; uint64_t fbits; } Row;
#define INT_(t, v) {t, K_OK, false, v, 0}
#define FLT_(t, b) {t, K_OK, true, 0, b}
#define BAD_(t, k) {t, k, false, 0, 0}

static const Row TABLE[] = {
    INT_("0", 0), INT_("-0", 0), INT_("7", 7), INT_("-7", -7), INT_("2147483647", 2147483647), INT_("-2147483648", -2147483648LL),
    INT_("2147483648", 2147483648LL), INT_("-2147483649", -2147483649LL), INT_("4294967296", 4294967296LL),   // past 32 bits
    INT_("9223372036854775807", INT64_MAX), INT_("-9223372036854775807", -INT64_MAX), INT_("-9223372036854775808", INT64_MIN),
    BAD_("9223372036854775808", K_RANGE), BAD_("-9223372036854775809", K_RANGE), BAD_("18446744073709551615", K_RANGE),
    BAD_("99999999999999999999999", K_RANGE), BAD_("18446744073709551616", K_RANGE),
    INT_("0x7fffffff", 2147483647), INT_("0x7FFFFFFF", 2147483647), INT_("0x7FfFffFf", 2147483647), INT_("0xffffffff", 4294967295LL),
    INT_("0x7fffffffffffffff", INT64_MAX), BAD_("0x8000000000000000", K_RANGE), BAD_("0xffffffffffffffff", K_RANGE),
    INT_("-0x8000000000000000", INT64_MIN), BAD_("-0x8000000000000001", K_RANGE), BAD_("0x10000000000000000", K_RANGE),
    INT_("0xFF", 255), INT_("-0xFF", -255), INT_("0x00", 0), INT_("0x0", 0), INT_("0x7ead_beef", 0x7eadbeef),
    INT_("0o17", 15), INT_("0o017", 15), INT_("0o777777777777777777777", INT64_MAX), BAD_("0o1000000000000000000000", K_RANGE), INT_("-0o1000000000000000000000", INT64_MIN),
    INT_("0b101", 5), INT_("0b0", 0), INT_("0b01", 1), 
    INT_("0b111111111111111111111111111111111111111111111111111111111111111", INT64_MAX),
    BAD_("0b1000000000000000000000000000000000000000000000000000000000000000", K_RANGE),
    INT_("-0b1000000000000000000000000000000000000000000000000000000000000000", INT64_MIN),
    INT_("1_000", 1000), INT_("1_0_0", 100), INT_("-1_000", -1000), INT_("0xf_f", 255), INT_("0b1_0", 2), INT_("0o1_7", 15),
    BAD_("00", K_LEAD), BAD_("-00", K_LEAD), BAD_("017", K_LEAD), BAD_("-017", K_LEAD), BAD_("08", K_LEAD), BAD_("0_0", K_LEAD), BAD_("0_1", K_LEAD),
    BAD_("0X1F", K_SHAPE), BAD_("0B1", K_SHAPE), BAD_("0O7", K_SHAPE), BAD_("0x", K_SHAPE), BAD_("0b", K_SHAPE), BAD_("0o", K_SHAPE),
    BAD_("-0x", K_SHAPE), BAD_("0b2", K_SHAPE), BAD_("0o8", K_SHAPE), BAD_("0xg", K_SHAPE), BAD_("0x_1", K_SHAPE), BAD_("0x1_", K_SHAPE),
    BAD_("0x1__2", K_SHAPE), BAD_("0_x1", K_SHAPE), BAD_("0b_1", K_SHAPE), BAD_("0o1_", K_SHAPE),
    BAD_("1_", K_SHAPE), BAD_("1__0", K_SHAPE), BAD_("1_.5", K_SHAPE), BAD_("1._5", K_SHAPE), BAD_("1.5_", K_SHAPE), BAD_("1e_5", K_SHAPE),
    BAD_("1e5_", K_SHAPE), BAD_("1_e5", K_SHAPE), BAD_("1e+_5", K_SHAPE), BAD_("-1_", K_SHAPE),
    BAD_("12abc", K_SHAPE), BAD_("1+", K_SHAPE), BAD_("1-2", K_SHAPE), BAD_("1e", K_SHAPE), BAD_("1e+", K_SHAPE), BAD_("1.5.2", K_SHAPE),
    BAD_("1..2", K_SHAPE), BAD_("1.e", K_SHAPE), BAD_("0x1.8", K_SHAPE), BAD_("0x1p3", K_SHAPE), BAD_("0b1e5", K_SHAPE), BAD_("1f", K_SHAPE),
    BAD_("1e5e5", K_SHAPE), BAD_("1e5.5", K_SHAPE), BAD_("1'a", K_SHAPE), BAD_("1,a", K_SHAPE),
    FLT_("0.0", 0x0000000000000000ull), FLT_("-0.0", 0x8000000000000000ull), FLT_("1.0", 0x3ff0000000000000ull),
    FLT_("1.", 0x3ff0000000000000ull), FLT_("0.5", 0x3fe0000000000000ull), FLT_("00.5", 0x3fe0000000000000ull),
    FLT_("0e3", 0x0000000000000000ull), FLT_("00e3", 0x0000000000000000ull), FLT_("1e3", 0x408f400000000000ull),
    FLT_("1E3", 0x408f400000000000ull), FLT_("1e+3", 0x408f400000000000ull), FLT_("1.e3", 0x408f400000000000ull),
    FLT_("1_0.5", 0x4025000000000000ull), FLT_("1e1_0", 0x4202a05f20000000ull), FLT_("-1.5", 0xbff8000000000000ull),
    FLT_("1e-3", 0x3f50624dd2f1a9fcull), FLT_("0.1", 0x3fb999999999999aull), FLT_("3.4028235e38", 0x47efffffe54daff8ull),
    FLT_("3.4028236e38", 0x47effffff514a7bcull), FLT_("1e39", 0x48078287f49c4a1dull), FLT_("-1e39", 0xc8078287f49c4a1dull),
    FLT_("1e308", 0x7fe1ccf385ebc8a0ull), FLT_("1.7976931348623157e308", 0x7fefffffffffffffull), FLT_("1.7976931348623158e308", 0x7fefffffffffffffull),
    FLT_("1.7976931348623159e308", 0x7ff0000000000000ull), FLT_("-1.7976931348623159e308", 0xfff0000000000000ull), FLT_("1e309", 0x7ff0000000000000ull),
    FLT_("-1e309", 0xfff0000000000000ull), FLT_("1e400", 0x7ff0000000000000ull), FLT_("1e99999999999", 0x7ff0000000000000ull),
    FLT_("1e-99999999999", 0x0000000000000000ull), FLT_("1e-50", 0x358dee7a4ad4b81full), FLT_("-1e-50", 0xb58dee7a4ad4b81full),
    FLT_("2.2250738585072014e-308", 0x0010000000000000ull), FLT_("2.225073858507201e-308", 0x000fffffffffffffull), FLT_("1e-320", 0x00000000000007e8ull),
    FLT_("4.9406564584124654e-324", 0x0000000000000001ull), FLT_("5e-324", 0x0000000000000001ull), FLT_("2.4703282292062327e-324", 0x0000000000000000ull),
    FLT_("2.4703282292062328e-324", 0x0000000000000001ull), FLT_("1e-400", 0x0000000000000000ull), FLT_("-1e-400", 0x8000000000000000ull),
    FLT_("16777217.0", 0x4170000010000000ull), FLT_("16777217.0000000001", 0x4170000010000000ull), FLT_("9007199254740992.0", 0x4340000000000000ull),
    // 2^53 + 1 is a tie between two doubles and rounds to even; a digit past it breaks the tie.
    // The reader must round once, correctly, from the decimal text.
    FLT_("9007199254740993.0", 0x4340000000000000ull), FLT_("9007199254740993.0000000001", 0x4340000000000001ull), FLT_("-9007199254740993.0000000001", 0xc340000000000001ull),
    FLT_("9007199254740995.0", 0x4340000000000002ull),
    // Exact ties that Windows' strtod rounds to the odd neighbour (#367)
    FLT_("46481183511433.17578125", 0x42c5231f3749c496ull), FLT_("25517976927739.361328125", 0x42b7355df33dfb5cull),
};
#define NROWS (sizeof TABLE / sizeof TABLE[0])

START_TEST(test_table_of_literals)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    for (size_t i = 0; i < NROWS; i++) {
        const Row *r = &TABLE[i];
        // the model agrees with the table
        Num mn = model_number(r->text, strlen(r->text));
        ck_assert_msg(mn.kind == r->kind && (r->kind != K_OK || (mn.is_float == r->is_float &&
                      (r->is_float ? mn.fbits == r->fbits : mn.ival == r->ival))),
                      "model disagrees with the table on %s", r->text);
        // and so does the reader, alone, in a list, and with a quote
        const char *wraps[][2] = {{"", ""}, {"(", ")"}, {"'", ""}, {"(a ", " b)"}, {"", "\n"}, {"", "\r\n"}};
        for (size_t w = 0; w < sizeof wraps / sizeof *wraps; w++) {
            char in[256];
            int n = snprintf(in, sizeof in, "%s%s%s", wraps[w][0], r->text, wraps[w][1]);
            char ctx[300];
            snprintf(ctx, sizeof ctx, "table row \"%s\" wrapped as \"%s\"", r->text, in);
            check_input(&gc, (const unsigned char *)in, (size_t)n, ctx);
            // direct expectation on the unwrapped one
            if (w == 0) {
                ParseSource src;
                parse_source_init(&src, in, (size_t)n);
                ParseStatus st;
                Value *v = parse_next(&gc, &src, &st, true);
                if (r->kind == K_OK) {
                    ck_assert_msg(v != NULL, "%s should read", r->text);
                    if (r->is_float) {
                        ck_assert_msg(v->type == TYPE_FLOAT, "%s should be a float", r->text);
                        uint64_t bits; memcpy(&bits, &v->data.as_float, sizeof bits);
                        ck_assert_msg(bits == r->fbits, "%s: bits %016llx, expected %016llx", r->text, (unsigned long long)bits, (unsigned long long)r->fbits);
                    } else {
                        ck_assert_msg(v->type == TYPE_INT && v->data.as_int == r->ival, "%s should be the int %" PRId64, r->text, r->ival);
                    }
                } else {
                    ck_assert_msg(v == NULL && st == PARSE_ERROR, "%s should be a syntax error (status %s)", r->text, status_name(st));
                }
            }
        }
    }
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

// Every byte after, before and between digits: only the delimiters end a number
START_TEST(test_every_byte_next_to_a_number)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    const char *shapes[] = {"1%c2", "-1%c2", "0x1%c0x2", "1.5%c2", "1e5%c2", "%c1", "%c-1", "1%c", "-1%c", "0x%c", "1_%c1", "(1%c2)"};
    for (size_t s = 0; s < sizeof shapes / sizeof *shapes; s++) {
        for (int b = 1; b < 256; b++) {     // NUL is covered by the reader fuzz and by test_nul_after_number
            unsigned char in[32];
            int n = snprintf((char *)in, sizeof in, shapes[s], b, b);
            char ctx[80];
            snprintf(ctx, sizeof ctx, "shape %zu byte 0x%02x", s, b);
            check_input(&gc, in, (size_t)n, ctx);
        }
    }
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

START_TEST(test_nul_after_number)
{
    GC gc;
    gc_init(&gc);
    const char in[] = "12\0 3";
    ParseSource src;
    parse_source_init(&src, in, 5);
    ParseStatus st;
    Value *v = parse_next(&gc, &src, &st, true);
    ck_assert(v != NULL && v->type == TYPE_INT && v->data.as_int == 12);
    ck_assert(parse_next(&gc, &src, &st, true) == NULL && st == PARSE_ERROR);   // the NUL is a syntax error
    const char in2[] = "0x\0";
    parse_source_init(&src, in2, 3);
    ck_assert(parse_next(&gc, &src, &st, true) == NULL && st == PARSE_ERROR);
    gc_free_all(&gc);
}
END_TEST

// End of input in the middle of a token, at every prefix
START_TEST(test_every_prefix_of_a_number)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    const char *words[] = {"-0x1F_ab", "1_000.5e+10", "0b101", "-12.5E-3", "0o17_7", "(a 1.e3 -0b1)", "'0xZ", "(-12", "0x8000000000000000", "00.5"};
    for (size_t w = 0; w < sizeof words / sizeof *words; w++) {
        size_t len = strlen(words[w]);
        for (size_t k = 0; k <= len; k++) {
            char ctx[80];
            snprintf(ctx, sizeof ctx, "prefix %zu of \"%s\"", k, words[w]);
            check_input(&gc, (const unsigned char *)words[w], k, ctx);
        }
    }
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

// Line and column in the diagnostics, across LF, CRLF and a lone CR
START_TEST(test_error_position_across_line_endings)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    const char *ins[] = {"1\n2\n  0x", "1\r\n2\r\n  0x", "1\r2\r  0x", "(a\r\n (b 017\r\n))", "#c\r\n\r\n   99999999999999999999", "\n\n\n-1e"};
    for (size_t i = 0; i < sizeof ins / sizeof *ins; i++) {
        char ctx[80];
        snprintf(ctx, sizeof ctx, "position input %zu", i);
        check_input(&gc, (const unsigned char *)ins[i], strlen(ins[i]), ctx);
    }
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

// ---- very long digit runs: right answers, and no quadratic blow-up ----
static char *repeat(const char *prefix, char c, size_t count, const char *suffix) {
    size_t pl = strlen(prefix), sl = strlen(suffix);
    char *s = malloc(pl + count + sl + 1);
    memcpy(s, prefix, pl);
    memset(s + pl, c, count);
    memcpy(s + pl + count, suffix, sl + 1);
    return s;
}

static void long_digit_runs(size_t N)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    struct { char *text; Kind kind; bool is_float; int64_t ival; uint64_t fbits; } cases[] = {
        {repeat("1", '0', N, ""), K_RANGE, false, 0, 0},
        {repeat("-1", '0', N, ""), K_RANGE, false, 0, 0},
        {repeat("", '0', N, ""), K_LEAD, false, 0, 0},
        {repeat("-", '0', N, ""), K_LEAD, false, 0, 0},
        {repeat("", '9', N, ""), K_RANGE, false, 0, 0},
        {repeat("0x", '0', N, ""), K_OK, false, 0, 0},
        {repeat("0x", '0', N, "7f"), K_OK, false, 127, 0},
        {repeat("0b", '0', N, "1"), K_OK, false, 1, 0},
        {repeat("0o", '0', N, ""), K_OK, false, 0, 0},
        {repeat("0x", 'f', N, ""), K_RANGE, false, 0, 0},
        {repeat("0b", '1', N, ""), K_RANGE, false, 0, 0},
        {repeat("1", '_', N, "1"), K_SHAPE, false, 0, 0},
        {repeat("1", 'x', N, ""), K_SHAPE, false, 0, 0},
        {repeat("0x", '_', N, "1"), K_SHAPE, false, 0, 0},
        {repeat("0.", '0', N, "1"), K_OK, true, 0, 0x0000000000000000ull},
        {repeat("0.", '0', N, ""), K_OK, true, 0, 0x0000000000000000ull},
        {repeat("1", '0', N, ".5"), K_OK, true, 0, 0x7ff0000000000000ull},
        {repeat("-1", '0', N, ".5"), K_OK, true, 0, 0xfff0000000000000ull},
        {repeat("0.", '9', N, ""), K_OK, true, 0, 0x3ff0000000000000ull},
        {repeat("1e", '9', N, ""), K_OK, true, 0, 0x7ff0000000000000ull},
        {repeat("1e-", '9', N, ""), K_OK, true, 0, 0x0000000000000000ull},
        {repeat("1e", '0', N, "1"), K_OK, true, 0, 0x4024000000000000ull},
        {repeat("1.", '0', N, "e0"), K_OK, true, 0, 0x3ff0000000000000ull},
        {repeat("1.5e", '_', N, "1"), K_SHAPE, false, 0, 0},
    };
    clock_t t0 = clock();
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const char *text = cases[i].text;
        size_t tl = strlen(text);
        char ctx[120];
        snprintf(ctx, sizeof ctx, "long case %zu (%.12s... %zu bytes)", i, text, tl);
        Num mn = model_number(text, tl);
        ck_assert_msg(mn.kind == cases[i].kind, "%s: model says kind %d, expected %d", ctx, mn.kind, cases[i].kind);

        ParseSource src;
        parse_source_init(&src, text, tl);
        ParseStatus st;
        long before = cap_pos();
        Value *v = parse_next(&gc, &src, &st, false);
        char *msg = malloc(tl + 2000);   // the diagnostic quotes the whole token
        cap_since(before, msg, tl + 2000);
        if (cases[i].kind == K_OK) {
            ck_assert_msg(v != NULL && st == PARSE_OK, "%s should read, got %s", ctx, status_name(st));
            if (cases[i].is_float) {
                ck_assert_msg(v->type == TYPE_FLOAT, "%s should be a float", ctx);
                uint64_t bits; memcpy(&bits, &v->data.as_float, sizeof bits);
                ck_assert_msg(bits == cases[i].fbits, "%s: bits %016llx, expected %016llx", ctx, (unsigned long long)bits, (unsigned long long)cases[i].fbits);
            } else {
                ck_assert_msg(v->type == TYPE_INT && v->data.as_int == cases[i].ival, "%s: wrong int", ctx);
            }
            if (v->type == TYPE_FLOAT) check_round_trip(&gc, v, &mn, ctx);
        } else {
            ck_assert_msg(v == NULL && st == PARSE_ERROR, "%s should be a syntax error, got %s", ctx, status_name(st));
            const char *needle = cases[i].kind == K_RANGE ? "out of range" : cases[i].kind == K_LEAD ? "leading zeros" : "malformed number literal";
            ck_assert_msg(strstr(msg, needle) != NULL, "%s: expected '%s' in the diagnostic, got: %.200s", ctx, needle, msg);
        }
        free(msg);
        free(cases[i].text);
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    ck_assert_msg(secs < 3.0 + (double)N / 10000.0, "long digit runs took %.1f s (N=%zu): super-linear?", secs, N);
    cap_stop();
    gc_free_all(&gc);
}

START_TEST(test_very_long_digit_runs)
{
    long_digit_runs(LONG_RUN);
}
END_TEST

START_TEST(test_very_long_digit_runs_huge)
{
    long_digit_runs(LONG_RUN * 30);
}
END_TEST

// Many numbers in one list: all read, and none collected from under the list (the stress build runs this too)
START_TEST(test_many_numbers_in_one_list)
{
    GC gc;
    gc_init(&gc);
    int count =
#ifdef LYRA_GC_STRESS
        300;
#else
        20000;
#endif
    size_t cap = (size_t)count * 24 + 8;
    char *text = malloc(cap);
    size_t n = 0;
    text[n++] = '(';
    rng_state = 0x5CA1AB1EULL;
    for (int i = 0; i < count; i++) {
        int v = (int)rng_next() >> (rnd(32));
        // hex when non-negative, with separators, else decimal
        if (v >= 0 && rnd(2)) n += (size_t)snprintf(text + n, cap - n, "0x%x_%x ", (unsigned)v >> 16, (unsigned)v & 0xffff);
        else n += (size_t)snprintf(text + n, cap - n, "%d ", v);
    }
    text[n++] = ')';
    ParseSource src;
    parse_source_init(&src, text, n);
    ParseStatus st;
    Value *v = parse_next(&gc, &src, &st, true);
    ck_assert_msg(v != NULL, "a list of %d numbers should read (status %s)", count, status_name(st));
    int seen = 0;
    for (Value *p = v; p && p->type == TYPE_CONS && p->data.as_cons; p = p->data.as_cons->cdr) {
        ck_assert(p->data.as_cons->car->type == TYPE_INT);
        seen++;
    }
    ck_assert_int_eq(seen, count);
    free(text);
    gc_free_all(&gc);
}
END_TEST

// An out-of-range literal's diagnostic echoes at most its sign, prefix and
// first 40 digits, then "...": it must not print a multi-megabyte token (#289).
static void check_range_echo(GC *gc, const char *text, const char *want_echo, long max_msg)
{
    ParseSource src;
    parse_source_init(&src, text, strlen(text));
    ParseStatus st;
    long before = cap_pos();
    Value *v = parse_next(gc, &src, &st, false);
    long written = cap_pos() - before;
    char msg[1024];
    cap_since(before, msg, sizeof msg);
    ck_assert_msg(v == NULL && st == PARSE_ERROR, "%.12s... should be an error", text);
    char needle[256];
    snprintf(needle, sizeof needle, "integer literal %s is out of range", want_echo);
    ck_assert_msg(strstr(msg, needle) != NULL, "expected '%s' in: %.300s", needle, msg);
    ck_assert_msg(written <= max_msg, "diagnostic is %ld bytes for a %zu-byte literal", written, strlen(text));
}

START_TEST(test_out_of_range_echo_is_bounded)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    char d40[41], d41[42], want[64];
    memset(d40, '9', 40); d40[40] = 0;
    memset(d41, '9', 41); d41[41] = 0;
    check_range_echo(&gc, "18446744073709551616", "18446744073709551616", 400);  // short: whole
    check_range_echo(&gc, "-9223372036854775809", "-9223372036854775809", 400);
    check_range_echo(&gc, "0xFFFFFFFFFFFFFFFF", "0xFFFFFFFFFFFFFFFF", 400);
    check_range_echo(&gc, d40, d40, 400);                            // exactly 40: whole
    snprintf(want, sizeof want, "%s...", d40);
    check_range_echo(&gc, d41, want, 400);                           // 41: cut
    char *big = repeat("", '9', 5000000, "");
    check_range_echo(&gc, big, want, 400);
    free(big);
    char *neg = repeat("-", '9', 5000000, "");
    snprintf(want, sizeof want, "-%s...", d40);
    check_range_echo(&gc, neg, want, 400);
    free(neg);
    char h40[64], h41[sizeof h40 + 1];
    snprintf(h40, sizeof h40, "0x%s", "f" "fffffffffffffffffffffffffffffffffffffff");
    ck_assert_int_eq((int)strlen(h40), 42);
    check_range_echo(&gc, h40, h40, 400);                            // 40 hex digits: whole
    snprintf(h41, sizeof h41, "%sf", h40);
    snprintf(want, sizeof want, "%.42s...", h41);
    check_range_echo(&gc, h41, want, 400);
    big = repeat("0x", 'f', 5000000, "");
    check_range_echo(&gc, big, want, 400);
    free(big);
    char *bin = repeat("0b", '1', 5000000, "");
    check_range_echo(&gc, bin, "0b1111111111111111111111111111111111111111...", 400);
    free(bin);
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

// A malformed token is echoed as its first 40 bytes then "...", however long.
START_TEST(test_malformed_echo_is_bounded)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    char *cases[] = {repeat("1", 'x', 5000000, ""), repeat("0x", 'g', 5000000, ""), repeat("1", 'x', 10, "")};
    const char *want[] = {"'1xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx...'",
                          "'0xgggggggggggggggggggggggggggggggggggggg...'",
                          "'1xxxxxxxxxx'"};
    for (int i = 0; i < 3; i++) {
        ParseSource src;
        parse_source_init(&src, cases[i], strlen(cases[i]));
        ParseStatus st;
        long before = cap_pos();
        Value *v = parse_next(&gc, &src, &st, false);
        long written = cap_pos() - before;
        char msg[1024];
        cap_since(before, msg, sizeof msg);
        ck_assert_msg(v == NULL && st == PARSE_ERROR, "case %d should be an error", i);
        ck_assert_msg(strstr(msg, "malformed number literal") != NULL, "case %d: %.300s", i, msg);
        ck_assert_msg(strstr(msg, want[i]) != NULL, "case %d: expected %s in: %.300s", i, want[i], msg);
        ck_assert_msg(written <= 600, "diagnostic is %ld bytes", written);
        free(cases[i]);
    }
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

// The 40-byte cut of a malformed token never splits a UTF-8 sequence: it backs
// up to the sequence's start. A multi-byte character starts at byte `start`
// of "1xxx...", so the cut at byte 40 lands inside it, at its end, or at its
// start.
static bool valid_utf8(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        size_t len = s[i] < 0x80 ? 1 : (s[i] >> 5) == 6 ? 2 : (s[i] >> 4) == 14 ? 3 : (s[i] >> 3) == 30 ? 4 : 0;
        if (!len || i + len > n) return false;
        for (size_t k = 1; k < len; k++) if ((s[i + k] & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

START_TEST(test_malformed_echo_never_splits_utf8)
{
    GC gc;
    gc_init(&gc);
    cap_start();
    const char *seqs[] = {"\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80"};
    for (int si = 0; si < 3; si++) {
        size_t L = strlen(seqs[si]);
        // start: inside the cut (start + L > 40 > start), ending exactly at 40, starting at 40
        for (size_t start = 40 - L; start <= 40; start++) {
            char tok[200];
            size_t n = 0;
            tok[n++] = '1';
            while (n < start) tok[n++] = 'x';
            memcpy(tok + n, seqs[si], L); n += L;
            memset(tok + n, 'x', 10); n += 10;
            tok[n] = 0;
            size_t cut = (start + L <= 40 || start >= 40) ? 40 : start;
            char want[256];
            snprintf(want, sizeof want, "'%.*s...'", (int)cut, tok);
            ParseSource src;
            parse_source_init(&src, tok, n);
            ParseStatus st;
            long before = cap_pos();
            Value *v = parse_next(&gc, &src, &st, false);
            char msg[1024];
            cap_since(before, msg, sizeof msg);
            ck_assert_msg(v == NULL && st == PARSE_ERROR, "seq %d start %zu should be an error", si, start);
            const char *q = strchr(msg, '\'');
            const char *q2 = q ? strstr(q, "...'") : NULL;
            ck_assert_msg(q2 != NULL, "seq %d start %zu: no echo in: %.300s", si, start, msg);
            ck_assert_msg(valid_utf8((const unsigned char *)q + 1, (size_t)(q2 - q - 1)),
                          "seq %d start %zu: echo is not valid UTF-8: %.300s", si, start, msg);
            ck_assert_msg(strstr(msg, want) != NULL, "seq %d start %zu: expected %s in: %.300s", si, start, want, msg);
        }
    }
    cap_stop();
    gc_free_all(&gc);
}
END_TEST

// ---- int arithmetic against a model (#398) ----
// The model must not share the interpreter's method, so it uses none of C's
// 64-bit * / %: a product is a shift-and-add, and a quotient a shift-and-
// subtract on magnitudes, turned into a floored one by the sign rules.

static uint64_t model_mul(uint64_t a, uint64_t b) {
    uint64_t product = 0;
    for (; b; b >>= 1, a <<= 1) if (b & 1) product += a;
    return product;
}

static uint64_t magnitude(int64_t n) { return n < 0 ? 0 - (uint64_t)n : (uint64_t)n; }

// a / b rounded toward negative infinity (wrapped to 64 bits) and its remainder
static void model_divide(int64_t a, int64_t b, uint64_t *quot, uint64_t *rem) {
    uint64_t ua = magnitude(a), ub = magnitude(b), q = 0, r = 0;
    for (int bit = 63; bit >= 0; bit--) {
        r = (r << 1) | ((ua >> bit) & 1);   // r < ub <= 2^63 before the shift, so it fits
        q <<= 1;
        if (r >= ub) { r -= ub; q |= 1; }
    }
    if ((a < 0) == (b < 0)) { *quot = q; }
    else if (r == 0) { *quot = 0 - q; }
    else { *quot = 0 - (q + 1); r = ub - r; }   // round down: one further from zero
    *rem = b < 0 ? 0 - r : r;                   // the divisor's sign
}

// Ints of every size, near the powers of two where a narrower type wraps
static int64_t gen_operand(void) {
    static const int EDGES[] = {0, 8, 16, 31, 32, 33, 53, 62, 63, 64};
    uint64_t bits = ((uint64_t)rng_next() << 32) | rng_next();
    switch (rnd(4)) {
        case 0: return (int64_t)bits;
        case 1: bits >>= rnd(64); return (int64_t)(rnd(2) ? bits : 0 - bits);
        case 2: return (int64_t)rnd(21) - 10;
        default: {
            int e = EDGES[rnd(sizeof EDGES / sizeof *EDGES)];
            uint64_t n = (e == 64 ? 0 : 1ULL << e) + rnd(5) - 2;
            return (int64_t)(rnd(2) ? n : 0 - n);
        }
    }
}

typedef Value *(*IntrinsicFn)(GC *gc, Closure *closure, Value *args);

static Value *call2(GC *gc, IntrinsicFn fn, int64_t a, int64_t b) {
    size_t roots = gc_root_depth(gc);
    Value *args = NIL;
    GC_ROOT(gc, args);
    Value *y = make_int(gc, b);
    args = list_append(gc, y, args);
    Value *x = make_int(gc, a);
    args = list_append(gc, x, args);
    Value *result = fn(gc, NULL, args);
    gc_root_restore(gc, roots);
    return result;
}

static void check_int_op(GC *gc, const char *name, IntrinsicFn fn, int64_t a, int64_t b, uint64_t want) {
    Value *v = call2(gc, fn, a, b);
    ck_assert_msg(v->type == TYPE_INT && v->data.as_int == (int64_t)want,
                  "(%s %" PRId64 " %" PRId64 ") is %" PRId64 ", the model says %" PRId64, name, a, b,
                  v->type == TYPE_INT ? v->data.as_int : 0, (int64_t)want);
}

static void check_arithmetic(GC *gc, int64_t a, int64_t b) {
    check_int_op(gc, "+", intrinsic_add, a, b, (uint64_t)a + (uint64_t)b);
    check_int_op(gc, "-", intrinsic_sub, a, b, (uint64_t)a - (uint64_t)b);
    check_int_op(gc, "*", intrinsic_mul, a, b, model_mul((uint64_t)a, (uint64_t)b));
    if (b == 0) return;   // panics; tests/test_eval.c
    uint64_t q, r;
    model_divide(a, b, &q, &r);
    check_int_op(gc, "div", intrinsic_floor_div, a, b, q);
    check_int_op(gc, "mod", intrinsic_floor_mod, a, b, r);
    Value *both = call2(gc, intrinsic_divmod, a, b);
    ck_assert_msg(list_length(both) == 2 && list_index(both, 0)->data.as_int == (int64_t)q &&
                  list_index(both, 1)->data.as_int == (int64_t)r,
                  "(divmod %" PRId64 " %" PRId64 ") should be (%" PRId64 " %" PRId64 ")", a, b, (int64_t)q, (int64_t)r);
}

static void fuzz_arithmetic(uint64_t seed, int iterations) {
    rng_state = seed;
    GC gc;
    gc_init(&gc);
    for (int i = 0; i < iterations; i++) {
        int64_t a = gen_operand(), b = gen_operand();
        check_arithmetic(&gc, a, b);
        // A dividend at and next to a multiple of b, where rounding down matters
        if (b != 0) check_arithmetic(&gc, (int64_t)(model_mul((uint64_t)b, (uint64_t)a >> rnd(64)) + rnd(3) - 1), b);
    }
    gc_free_all(&gc);
}

START_TEST(test_int_arithmetic_matches_model)
{
    // Every pair of edges, INT64_MIN with -1 included
    static const int64_t EDGES[] = {0, 1, -1, 2, -2, 7, -7, INT32_MAX, INT32_MIN, 4294967295LL, 4294967296LL, -4294967296LL,
                                    4294967297LL, 9007199254740993LL, INT64_MAX, INT64_MAX - 1, INT64_MIN, INT64_MIN + 1};
    GC gc;
    gc_init(&gc);
    for (size_t i = 0; i < sizeof EDGES / sizeof *EDGES; i++)
        for (size_t j = 0; j < sizeof EDGES / sizeof *EDGES; j++) check_arithmetic(&gc, EDGES[i], EDGES[j]);
    gc_free_all(&gc);
    fuzz_arithmetic(0x398ULL, ITERS_DEFAULT);
}
END_TEST

START_TEST(test_int_arithmetic_matches_model_long)
{
    for (uint64_t seed = 1; seed <= 4; seed++) fuzz_arithmetic(seed * 15485863ULL, ITERS_HEAVY);
}
END_TEST

static Suite *number_suite(void)
{
    Suite *s = suite_create("NumberFuzz");
    TCase *tc = tcase_create("Model");
    tcase_set_timeout(tc, 60);
    tcase_add_test(tc, test_numbers_match_model);
    tcase_add_test(tc, test_table_of_literals);
    tcase_add_test(tc, test_every_byte_next_to_a_number);
    tcase_add_test(tc, test_nul_after_number);
    tcase_add_test(tc, test_every_prefix_of_a_number);
    tcase_add_test(tc, test_error_position_across_line_endings);
    tcase_add_test(tc, test_very_long_digit_runs);
    tcase_add_test(tc, test_many_numbers_in_one_list);
    tcase_add_test(tc, test_out_of_range_echo_is_bounded);
    tcase_add_test(tc, test_malformed_echo_is_bounded);
    tcase_add_test(tc, test_malformed_echo_never_splits_utf8);
    tcase_add_test(tc, test_int_arithmetic_matches_model);
    suite_add_tcase(s, tc);

    TCase *tc_heavy = tcase_create("ModelHeavy");
    tcase_set_tags(tc_heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(tc_heavy, 900);
    tcase_add_test(tc_heavy, test_numbers_match_model_long);
    tcase_add_test(tc_heavy, test_very_long_digit_runs_huge);
    tcase_add_test(tc_heavy, test_int_arithmetic_matches_model_long);
    suite_add_tcase(s, tc_heavy);
    return s;
}

int main(int argc, char **argv)
{
    SRunner *sr = srunner_create(number_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
