// The source line of a diagnostic and what to underline in it (#443).

#include "panic/diagnostic.h"
#include "types/char_width.h"
#include <string.h>

// A line longer than this many columns is cut around the spot, with "..."
// where text is missing.
#define LINE_COLUMNS 100
// The columns "..." takes up.
#define CUT_COLUMNS 3

_Static_assert(DIAGNOSTIC_EXCERPT_MAX >= 4 * LINE_COLUMNS + 2 * CUT_COLUMNS + 1, "a line of one-column characters fits");

static bool is_line_break(const char *text, size_t length, size_t i) {
    return text[i] == '\n' || (text[i] == '\r' && !(i + 1 < length && text[i + 1] == '\n'));
}

// The line numbered `line` of `text`, whose first is `first_line`: where it
// starts and how long it is without its line break. false if there is none.
static bool find_line(const char *text, size_t length, size_t first_line, size_t line, size_t *start, size_t *size) {
    if (line < first_line) return false;
    size_t i = 0;
    for (size_t at = first_line; at < line; at++) {
        while (i < length && !is_line_break(text, length, i)) i++;
        if (i == length) return false;
        i++;
    }
    *start = i;
    while (i < length && text[i] != '\n' && text[i] != '\r') i++;
    *size = i - *start;
    return true;
}

bool source_find(const char *text, size_t length, size_t first_line, size_t line, size_t column, size_t *offset) {
    size_t start, size;
    if (!find_line(text, length, first_line, line, &start, &size)) return false;
    if (column == 0 || column - 1 > size) return false;
    *offset = start + column - 1;
    return true;
}

// One character of the line as it is shown.
typedef struct Glyph {
    const char *bytes;  // what to print
    size_t size;        // how many bytes that is
    size_t source;      // how many bytes of the line it stands for
    int width;          // columns
    bool varies;        // not in every terminal (char_width.h), and `width` is a guess
} Glyph;

// Characters that would move the cursor, or reorder the rest of the line (the
// bidirectional controls), as U+FFFD.
static bool is_unprintable(uint32_t c) {
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0x061C || c == 0x200E || c == 0x200F ||
           (c >= 0x2028 && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

static Glyph next_glyph(const char *bytes, size_t length) {
    uint32_t c;
    size_t size = utf8_decode(bytes, length, &c);
    if (size == 0) return (Glyph){"\xEF\xBF\xBD", 3, 1, 1, false};  // not UTF-8
    if (c == '\t') return (Glyph){" ", 1, 1, 1, false};
    if (is_unprintable(c)) return (Glyph){"\xEF\xBF\xBD", 3, size, 1, false};
    int width = char_width(c);
    bool varies = width == CHAR_WIDTH_VARIES;
    return (Glyph){bytes, size, size, varies ? 1 : width, varies};
}

void diagnostic_set_excerpt(Diagnostic *d, const char *text, size_t length, size_t first_line, size_t underline) {
    d->excerpt[0] = '\0';
    size_t start, size;
    if (!find_line(text, length, first_line, d->line, &start, &size)) return;
    if (d->column == 0 || d->column - 1 > size) return;
    const char *line = text + start;
    size_t spot = d->column - 1;
    size_t spot_end = underline < size - spot ? spot + underline : size;

    // Without its indentation
    size_t indent = 0;
    while (indent < spot && (line[indent] == ' ' || line[indent] == '\t')) indent++;

    // The columns where the spot starts and ends, and where the line does
    size_t from = 0, to = 0, columns = 0;
    bool known = true;  // whether every terminal has them in the same place
    for (size_t i = indent; i < size;) {
        if (i <= spot) from = columns;
        Glyph g = next_glyph(line + i, size - i);
        columns += (size_t)g.width;
        i += g.source;
        if (i <= spot_end) {
            to = columns;
            if (g.varies) known = false;
        }
    }
    if (spot == size) from = columns;
    if (to <= from) to = from + 1;

    // The columns to show: all, or a window with the spot in the middle, or at
    // its left if it is long
    size_t left = 0, right = columns;
    if (columns > LINE_COLUMNS) {
        size_t room = LINE_COLUMNS - 2 * CUT_COLUMNS;
        size_t wanted = to - from < room / 2 ? to - from : room / 2;
        size_t before = (room - wanted) / 2;
        left = from > before ? from - before : 0;
        if (left <= CUT_COLUMNS) left = 0;
        right = left + room;
        if (right + CUT_COLUMNS >= columns) right = columns;
    }

    char *out = d->excerpt;
    size_t used = 0;
    size_t shown_left = columns;  // the column the first character shown starts at
    size_t shown_right = 0;
    size_t dots = left > 0 ? CUT_COLUMNS : 0;
    memcpy(out, "...", dots);
    used += dots;
    bool cut = false;
    for (size_t i = indent, column = 0; i < size;) {
        Glyph g = next_glyph(line + i, size - i);
        size_t end = column + (size_t)g.width;
        // A mark whose own character was cut off goes with it
        bool inside = column >= left && (g.width > 0 || shown_left < column || column == 0);
        if (inside) {
            if (end > right || used + g.size + CUT_COLUMNS + 1 > sizeof d->excerpt) {
                cut = true;
                break;
            }
            if (shown_left == columns) shown_left = column;
            memcpy(out + used, g.bytes, g.size);
            used += g.size;
            shown_right = end;
        }
        column = end;
        i += g.source;
    }
    if (cut) {
        memcpy(out + used, "...", CUT_COLUMNS);
        used += CUT_COLUMNS;
        if (from >= shown_right) {  // too many marks to get to the spot
            out[0] = '\0';
            return;
        }
        if (to > shown_right) to = shown_right;
    }
    out[used] = '\0';
    d->underline_start = dots + from - (left > 0 ? shown_left : 0);
    d->underline_width = known ? to - from : 0;
}
