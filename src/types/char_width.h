#pragma once

// How text lines up in a terminal, for the underlines of error messages
// (panic/excerpt.c). Our own table, since the C library's wcwidth depends on
// the locale and Windows has none.

#include <stddef.h>
#include <stdint.h>

// The columns the character `c` takes up: 0 (a combining mark or joiner), 1 or
// 2 (most CJK characters and emoji). A sequence that a terminal may join into
// one picture still counts as its parts.
int char_width(uint32_t c);

// Decode the UTF-8 character at the start of `bytes` (`length` >= 1 of them)
// into `c`. Returns its size in bytes, or 0 if there is no valid one.
size_t utf8_decode(const char *bytes, size_t length, uint32_t *c);
