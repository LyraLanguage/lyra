#pragma once
#include <stddef.h>
#include <stdint.h>

// Decimal to binary64, correctly rounded: the double nearest the exact
// decimal value, and on an exact tie the one whose last bit is even (IEEE 754
// roundTiesToEven). Past the largest double it is inf, and below half the
// smallest subnormal 0.0. It replaces the C library's strtod, which on
// Windows misrounds some ties (#367) and everywhere follows the C locale
// (#386). It depends on nothing else in Lyra.

// The double nearest the literal text[0..len):
//   ['-'] digit+ ['.' digit*] [('e'|'E') ['+'|'-'] digit+]
// The caller has checked the shape and removed any `_` separators. Text of
// any length is read exactly. "-0.0" is negative zero.
double decimal_text_to_double(const char *text, size_t len);

// The double nearest m * 10^exponent.
double decimal_to_double(uint64_t m, int exponent);
