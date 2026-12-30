#pragma once

// How text lines up in a terminal, for the underlines of error messages
// (panic/excerpt.c) and the line editor (cli/line_editor.c). Our own table, since the C library's wcwidth depends on
// the locale and Windows has none.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// char_width's answer when terminals don't agree. Some add up the code points
// and some measure the character they make together: an emoji with a variation
// selector, a skin tone or a joiner, a keycap, a flag, or a syllable of an Indic
// or a similar script.
#define CHAR_WIDTH_VARIES (-1)

// The columns the character `c` takes up: 0 (a combining mark), 1, 2 (most CJK
// characters and emoji), or CHAR_WIDTH_VARIES for one that may join or change
// the characters next to it.
int char_width(uint32_t c);

// Whether `c` would move the cursor or reorder the rest of the line (the
// bidirectional controls), so that something else has to be shown for it.
bool char_is_unprintable(uint32_t c);

// Decode the UTF-8 character at the start of `bytes` (`length` >= 1 of them)
// into `c`. Returns its size in bytes, or 0 if there is no valid one.
size_t utf8_decode(const char *bytes, size_t length, uint32_t *c);
