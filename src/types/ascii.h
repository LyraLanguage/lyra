#pragma once
#include <stdbool.h>

// Character classes for source text: ctype.h's in the "C" locale, whatever
// locale the process is in (#386). Unlike ctype.h's, they take any int: a
// value that is not an ASCII byte, such as the lexer's LEX_EOF (-1) or a
// UTF-8 byte, is in no class. Pass a byte as an unsigned char all the same.

// Space, \t, \n, \v, \f and \r.
static inline bool ascii_is_space(int c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

static inline bool ascii_is_digit(int c) {
    return c >= '0' && c <= '9';
}

static inline bool ascii_is_letter(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline bool ascii_is_hex_digit(int c) {
    return ascii_is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Space to '~'.
static inline bool ascii_is_printable(int c) {
    return c >= ' ' && c <= '~';
}
