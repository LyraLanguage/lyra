#include "types/decimal.h"
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>

// How it works: the value is digits * 10^e, an exact ratio of two integers.
// Scale the ratio by a power of two so that its quotient has 63 or 64 bits,
// divide exactly, and round that quotient once to a double's 53 bits, knowing
// whether the division left a remainder. The integers can be thousands of bits
// long, but there is one path for every input and no table to trust. Short
// literals take a shortcut whose one floating-point operation rounds correctly.
//
// Build this with strict floating point, the default: under MSVC's /fp:fast,
// literals that should overflow to inf have come back finite.

// ---- Big integers: just enough for the division ----

// Significant digits kept. The points where rounding changes direction are the
// doubles and the midpoints between them, and none has more than 768
// significant digits, so past this many digits all that matters is whether
// any is nonzero.
#define MAX_DIGITS 780

// The largest integer is the numerator: MAX_DIGITS digits plus one standing
// for the rest, 10^781 < 2^2595. The denominator is at most 5^1104 < 2^2564
// (the least exponent, for MAX_DIGITS + 1 digits of a value near 10^-324).
// Lining the numerator up with 64 bits of quotient adds two words and
// normalizing one more: 85.
#define BIG_WORDS 88

typedef struct {
    int len;                    // words in use; the top one is nonzero
    uint32_t word[BIG_WORDS];   // least significant first
} Big;

// b = b * factor + add
static void big_mul_add(Big *b, uint32_t factor, uint32_t add) {
    uint64_t carry = add;
    for (int i = 0; i < b->len; i++) {
        carry += (uint64_t)b->word[i] * factor;
        b->word[i] = (uint32_t)carry;
        carry >>= 32;
    }
    if (carry) b->word[b->len++] = (uint32_t)carry;
}

static void big_mul_pow5(Big *b, int n) {
    for (; n >= 13; n -= 13) big_mul_add(b, 1220703125u, 0);  // 5^13, the most that fits a word
    uint32_t rest = 1;
    while (n-- > 0) rest *= 5;
    if (rest > 1) big_mul_add(b, rest, 0);
}

static int top_word_bits(const Big *b) {
    int n = 0;
    for (uint32_t w = b->word[b->len - 1]; w; w >>= 1) n++;
    return n;
}

static int big_bits(const Big *b) {
    return 32 * (b->len - 1) + top_word_bits(b);
}

static void big_shift_left(Big *b, int bits) {
    int words = bits / 32;
    if (words > 0) {
        memmove(b->word + words, b->word, (size_t)b->len * sizeof b->word[0]);
        memset(b->word, 0, (size_t)words * sizeof b->word[0]);
        b->len += words;
    }
    if (bits % 32) big_mul_add(b, 1u << (bits % 32), 0);
}

// window -= d * q, where window has one more word than d and stays >= 0
static void subtract_multiple(uint32_t *window, const Big *d, uint32_t q) {
    uint64_t borrow = 0;
    for (int i = 0; i < d->len; i++) {
        uint64_t sub = (uint64_t)d->word[i] * q + borrow;
        borrow = (sub >> 32) + (window[i] < (uint32_t)sub);
        window[i] -= (uint32_t)sub;
    }
    window[d->len] -= (uint32_t)borrow;
}

static bool window_at_least(const uint32_t *window, const Big *d) {
    if (window[d->len]) return true;
    for (int i = d->len - 1; i >= 0; i--) {
        if (window[i] != d->word[i]) return window[i] > d->word[i];
    }
    return true;
}

// floor(n / d), which must be below 2^64. Sets *inexact if there is a
// remainder. Uses up n and shifts d.
static uint64_t big_divide(Big *n, Big *d, bool *inexact) {
    // Shift both so that d's top bit is set, which keeps the estimates close.
    int shift = 32 - top_word_bits(d);
    big_shift_left(n, shift);
    big_shift_left(d, shift);
    while (n->len < d->len + 2) n->word[n->len++] = 0;

    // Long division in base 2^32, for a quotient of two digits.
    uint64_t quotient = 0;
    for (int i = 1; i >= 0; i--) {
        uint32_t *window = n->word + i;
        // Rounding d's top word up makes the digit too small or right, never
        // too big. It is short by a few at most, made up by the loop below.
        uint64_t top = ((uint64_t)window[d->len] << 32) | window[d->len - 1];
        uint32_t digit = (uint32_t)(top / ((uint64_t)d->word[d->len - 1] + 1));
        subtract_multiple(window, d, digit);
        while (window_at_least(window, d)) {
            subtract_multiple(window, d, 1);
            digit++;
        }
        quotient = (quotient << 32) | digit;
    }
    *inexact = false;
    for (int i = 0; i < d->len; i++) if (n->word[i]) *inexact = true;
    return quotient;
}

// ---- Rounding ----

#define MIN_EXPONENT (-1074)  // the smallest subnormal is 2^-1074
#define MAX_EXPONENT 971      // the largest double's last bit is worth 2^971

// The double nearest (q + f) * 2^e, where q >= 2^62 and f is 0, or strictly
// between 0 and 1 if `inexact`.
static double round_to_double(uint64_t q, bool inexact, int e) {
    // 2^unit is what the result's last bit is worth: 53 bits below the top of
    // q, but no less than a subnormal's.
    int unit = e + ((q >> 63) ? 11 : 10);
    if (unit < MIN_EXPONENT) unit = MIN_EXPONENT;
    if (unit > MAX_EXPONENT) return HUGE_VAL;
    int drop = unit - e;                    // low bits of q to round off, >= 10
    if (drop > 64) return 0.0;              // below half the smallest subnormal
    uint64_t half = (uint64_t)1 << (drop - 1);
    uint64_t rest = drop == 64 ? q : q & ((half << 1) - 1);
    uint64_t kept = drop == 64 ? 0 : q >> drop;
    if (rest > half || (rest == half && (inexact || (kept & 1)))) kept++;

    // A normal number has kept >= 2^52, and that bit, which the format leaves
    // out, adds one to the exponent field. So the sum is right for subnormals
    // too, and a carry out of the fraction goes to the next exponent, or from
    // the largest double to inf.
    uint64_t bits = ((uint64_t)(unit - MIN_EXPONENT) << 52) + kept;
    double result;
    memcpy(&result, &bits, sizeof result);
    return result;
}

// The double nearest n * 10^exponent. Uses up n, which is not 0.
static double big_to_double(Big *n, int exponent) {
    // 10^exponent = 5^exponent * 2^exponent: only the fives need big integers.
    Big d;
    d.len = 1;
    d.word[0] = 1;
    if (exponent >= 0) big_mul_pow5(n, exponent);
    else big_mul_pow5(&d, -exponent);

    // n / d is within a factor of two of 2^(difference in bits), so this makes
    // the quotient 63 or 64 bits long.
    int shift = 63 - (big_bits(n) - big_bits(&d));
    if (shift >= 0) big_shift_left(n, shift);
    else big_shift_left(&d, -shift);
    bool inexact;
    uint64_t q = big_divide(n, &d, &inexact);
    return round_to_double(q, inexact, exponent - shift);
}

// ---- Entry points ----

// Decimal exponents outside which the answer is known. For a value written as
// 0.ddd * 10^point with a nonzero first d:
#define MAX_POINT 309     // beyond, it is at least 10^309, more than any double
#define MIN_POINT (-323)  // below, it is under 10^-324, less than half the smallest

// Whether m * 10^exponent can be computed in one operation on doubles that are
// exact, so that it rounds once, correctly. Only where C computes in double:
// x87 code would round twice.
static bool exact_in_doubles(uint64_t m, int exponent, double *result) {
#if FLT_EVAL_METHOD == 0
    static const double POWERS[] = {  // the powers of ten that are exact doubles
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
    };
    if (m > (uint64_t)1 << 53 || exponent < -22 || exponent > 22) return false;
    *result = exponent < 0 ? (double)m / POWERS[-exponent] : (double)m * POWERS[exponent];
    return true;
#else
    (void)m, (void)exponent, (void)result;
    return false;
#endif
}

double decimal_to_double(uint64_t m, int exponent) {
    if (m == 0) return 0.0;
    double result;
    if (exact_in_doubles(m, exponent, &result)) return result;
    int digits = 0;
    for (uint64_t rest = m; rest; rest /= 10) digits++;
    if (exponent > MAX_POINT - digits) return HUGE_VAL;
    if (exponent < MIN_POINT - digits) return 0.0;
    Big n;
    n.len = (m >> 32) ? 2 : 1;
    n.word[0] = (uint32_t)m;
    n.word[1] = (uint32_t)(m >> 32);
    return big_to_double(&n, exponent);
}

double decimal_text_to_double(const char *text, size_t len) {
    const char *p = text, *end = text + len;
    bool negative = p < end && *p == '-';
    if (negative) p++;

    // The value is the digits kept, as an integer, times 10^exponent.
    unsigned char digits[MAX_DIGITS];
    int kept = 0;
    bool more = false;  // whether a nonzero digit was dropped
    int64_t exponent = 0;
    bool after_point = false;
    for (; p < end && *p != 'e' && *p != 'E'; p++) {
        if (*p == '.') {
            after_point = true;
            continue;
        }
        if (after_point) exponent--;
        if (kept == 0 && *p == '0') continue;  // a leading zero
        if (kept < MAX_DIGITS) {
            digits[kept++] = (unsigned char)(*p - '0');
        } else {
            exponent++;
            if (*p != '0') more = true;
        }
    }
    if (p < end) {
        p++;
        bool minus = p < end && *p == '-';
        if (p < end && (*p == '-' || *p == '+')) p++;
        int64_t e = 0;
        // Stop growing past 10^17: no text has enough digits to make up for it.
        for (; p < end; p++) if (e < 100000000000000000) e = e * 10 + (*p - '0');
        exponent += minus ? -e : e;
    }
    // Zeros at the end only make the integer longer.
    while (!more && kept > 0 && digits[kept - 1] == 0) {
        kept--;
        exponent++;
    }

    double result;
    if (kept == 0) {
        result = 0.0;
    } else if (kept + exponent > MAX_POINT) {
        result = HUGE_VAL;
    } else if (kept + exponent < MIN_POINT) {
        result = 0.0;
    } else if (kept <= 19 && !more) {  // fits 64 bits
        uint64_t m = 0;
        for (int i = 0; i < kept; i++) m = m * 10 + digits[i];
        result = decimal_to_double(m, (int)exponent);
    } else {
        Big n;
        n.len = 0;
        int i = 0;
        for (; i + 9 <= kept; i += 9) {
            uint32_t nine = 0;
            for (int j = 0; j < 9; j++) nine = nine * 10 + digits[i + j];
            big_mul_add(&n, 1000000000, nine);
        }
        for (; i < kept; i++) big_mul_add(&n, 10, digits[i]);
        if (more) {  // one more digit stands for all those dropped
            big_mul_add(&n, 10, 1);
            exponent--;
        }
        result = big_to_double(&n, (int)exponent);
    }
    return negative ? -result : result;
}
