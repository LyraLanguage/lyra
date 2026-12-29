// The exact decimal value halfway between two neighbouring doubles, and with
// it a reference for reading a decimal literal: the test's answer to
// types/decimal.c, by another method. That divides big integers in binary;
// this writes the halfway points out in decimal, which is always finite, and
// compares digits. Header-only, like test_support.h.
#pragma once

#include <check.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A positive double as its bits: they order as the doubles do.
#define DOUBLE_INF_BITS 0x7ff0000000000000ull

static double double_of_bits(uint64_t bits) {
    double f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static uint64_t bits_of_double(double f) {
    uint64_t bits;
    memcpy(&bits, &f, sizeof bits);
    return bits;
}

// 0.<digit> * 10^point, with no zero first or last. The longest halfway point
// has 768 digits.
typedef struct {
    int len;
    long long point;
    char digit[800];
} ExactDecimal;

// The number halfway between the positive double with bits `b` and the next
// one up. For the largest double, the next is where 2^1024 would be.
static void exact_halfway(uint64_t b, ExactDecimal *out) {
    uint64_t m = b & 0xfffffffffffffull;
    int e = (int)(b >> 52);
    if (e) { m |= 1ull << 52; e--; }
    // The double is m * 2^(e - 1074), so halfway is (2m + 1) * 2^twos.
    int twos = e - 1075;
    uint32_t limb[96];  // base 10^9, least significant first
    int n = 0;
    for (uint64_t v = 2 * m + 1; v; v /= 1000000000) limb[n++] = (uint32_t)(v % 1000000000);
    // 2^-k = 5^k * 10^-k, so multiply by twos or fives and place the point.
    int left = twos < 0 ? -twos : twos, step = twos < 0 ? 12 : 29;
    uint32_t base = twos < 0 ? 5 : 2;
    while (left > 0) {
        uint32_t factor = 1;
        for (int i = 0; i < step && left > 0; i++, left--) factor *= base;
        uint64_t carry = 0;
        for (int i = 0; i < n; i++) {
            carry += (uint64_t)limb[i] * factor;
            limb[i] = (uint32_t)(carry % 1000000000);
            carry /= 1000000000;
        }
        if (carry) limb[n++] = (uint32_t)carry;
    }
    int len = snprintf(out->digit, sizeof out->digit, "%u", (unsigned)limb[n - 1]);
    for (int i = n - 2; i >= 0; i--) {
        len += snprintf(out->digit + len, sizeof out->digit - (size_t)len, "%09u", (unsigned)limb[i]);
    }
    ck_assert_int_lt(len, (int)sizeof out->digit);
    out->point = len + (twos < 0 ? twos : 0);
    while (out->digit[len - 1] == '0') len--;
    out->len = len;
}

// Compare the literal's magnitude (a well-formed float literal without '_',
// any length) with `d`: negative, 0 or positive.
static int compare_literal(const char *text, const ExactDecimal *d) {
    if (*text == '-') text++;
    size_t mantissa = strcspn(text, "eE");
    long long point = 0, e = 0;
    size_t first = mantissa;  // the first nonzero digit
    bool after_point = false;
    for (size_t i = 0; i < mantissa; i++) {
        if (text[i] == '.') { after_point = true; continue; }
        if (first == mantissa && text[i] != '0') first = i;
        if (first < mantissa && !after_point) point++;
        if (first == mantissa && after_point) point--;
    }
    if (first == mantissa) return -1;  // zero
    if (text[mantissa]) {
        const char *x = text + mantissa + 1;
        bool minus = *x == '-';
        if (*x == '-' || *x == '+') x++;
        for (; *x; x++) if (e < 1000000000000) e = e * 10 + (*x - '0');
        if (minus) e = -e;
    }
    point += e;
    if (point != d->point) return point < d->point ? -1 : 1;
    int k = 0;
    for (size_t i = first; i < mantissa; i++) {
        if (text[i] == '.') continue;
        char other = k < d->len ? d->digit[k] : '0';
        if (text[i] != other) return text[i] < other ? -1 : 1;
        k++;
    }
    return k < d->len ? -1 : 0;  // d's last digit isn't zero
}

// Whether the literal is nearer the double above `b` than `b`, or halfway
// between them with `b` odd: whether it rounds past `b`.
static bool rounds_past(const char *text, uint64_t b) {
    ExactDecimal halfway;
    exact_halfway(b, &halfway);
    int c = compare_literal(text, &halfway);
    return c > 0 || (c == 0 && (b & 1));
}

// The bits of the double the literal should read as. The C library's strtod
// only says where to start looking; the exact comparisons decide, so its
// errors (#367) don't matter.
static uint64_t exact_literal_bits(const char *text) {
    uint64_t sign = *text == '-' ? 1ull << 63 : 0;
    uint64_t b = bits_of_double(strtod(text, NULL)) & ~(1ull << 63);
    int steps = 0;
    while (b < DOUBLE_INF_BITS && rounds_past(text, b)) { b++; steps++; }
    while (b > 0 && !rounds_past(text, b - 1)) { b--; steps++; }
    ck_assert_msg(steps < 5, "strtod is %d doubles off on %.60s", steps, text);
    return sign | b;
}
