// The source line a diagnostic shows and what it underlines (#443):
// diagnostic_set_excerpt, reader_form_span, which finds the end of the form a
// panic is at, and the kept source texts both are taken from. test_random_lines
// checks the first on random lines of every kind of character.

#include <check.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gc/gc.h"
#include "panic/diagnostic.h"
#include "reader/parser.h"
#include "types/char_width.h"
#include "types/srcpos.h"
#include "test_support.h"

// The excerpt for `size` bytes at `line`/`column` of `text`: the line, a line
// break, and the carets under it. "" if there is none.
static const char *excerpt_of(const char *text, size_t line, size_t column, size_t size) {
    static char shown[2 * DIAGNOSTIC_EXCERPT_MAX];
    static Diagnostic d;
    diagnostic_reset(&d, DIAGNOSTIC_PANIC);
    d.line = line;
    d.column = column;
    diagnostic_set_excerpt(&d, text, strlen(text), 1, size);
    if (d.excerpt[0] == '\0') return "";
    int n = snprintf(shown, sizeof shown, "%s\n%*s", d.excerpt, (int)d.underline_start, "");
    for (size_t i = 0; i < d.underline_width; i++) shown[n++] = '^';
    shown[n] = '\0';
    return shown;
}

#define ck_excerpt(text, line, column, size, expected) \
    ck_assert_str_eq(excerpt_of(text, line, column, size), expected)

START_TEST(test_line_and_underline)
{
    ck_excerpt("(car 5)", 1, 1, 7, "(car 5)\n^^^^^^^");
    ck_excerpt("(a)\n  (b (car 5))\n(c)", 2, 6, 7, "(b (car 5))\n   ^^^^^^^");
    // Nothing to underline, or the end of the line: one caret all the same
    ck_excerpt("(a b", 1, 1, 0, "(a b\n^");
    ck_excerpt("(a b", 1, 5, 1, "(a b\n    ^");
    // Never past the end of the line
    ck_excerpt("(a b\n c)", 1, 1, 99, "(a b\n^^^^");
}
END_TEST

START_TEST(test_line_endings)
{
    const char *const breaks[] = {"\n", "\r\n", "\r"};
    for (size_t i = 0; i < 3; i++) {
        char text[64];
        snprintf(text, sizeof text, "(a)%s%s(b 1)%s(c)", breaks[i], breaks[i], breaks[i]);
        ck_excerpt(text, 3, 1, 5, "(b 1)\n^^^^^");
    }
}
END_TEST

START_TEST(test_position_outside_the_text)
{
    ck_excerpt("(a)\n(b)", 3, 1, 1, "");
    ck_excerpt("(a)\n(b)", 1, 9, 1, "");
    ck_excerpt("(a)\n(b)", 0, 0, 1, "");
    ck_excerpt("", 2, 1, 1, "");
    // A text that starts at line 5 has no line 4
    static Diagnostic d;
    diagnostic_reset(&d, DIAGNOSTIC_PANIC);
    d.line = 4;
    d.column = 1;
    diagnostic_set_excerpt(&d, "(a)\n(b)", 7, 5, 3);
    ck_assert_str_eq(d.excerpt, "");
    d.line = 6;
    diagnostic_set_excerpt(&d, "(a)\n(b)", 7, 5, 3);
    ck_assert_str_eq(d.excerpt, "(b)");
}
END_TEST

// The underline counts what a terminal shows, not bytes.
START_TEST(test_display_columns)
{
    // A tab is shown as one space, and indentation is dropped
    ck_excerpt("\t (f\t(car 5))", 1, 6, 7, "(f (car 5))\n   ^^^^^^^");
    // Two bytes, one column
    ck_excerpt("(f \"\xC3\xA9\" x)", 1, 9, 1, "(f \"\xC3\xA9\" x)\n       ^");
    // Three bytes, two columns, before the spot and in it
    ck_excerpt("(f \"\xE6\x97\xA5\" x)", 1, 10, 1, "(f \"\xE6\x97\xA5\" x)\n        ^");
    ck_excerpt("(\xE6\x97\xA5\xE6\x9C\xAC)", 1, 2, 6, "(\xE6\x97\xA5\xE6\x9C\xAC)\n ^^^^");
    // A combining accent takes no column
    ck_excerpt("(e\xCC\x81 x)", 1, 6, 1, "(e\xCC\x81 x)\n   ^");
    // An emoji: four bytes, two columns
    ck_excerpt("(\xF0\x9F\x98\x80 x)", 1, 7, 1, "(\xF0\x9F\x98\x80 x)\n    ^");
}
END_TEST

// Where terminals disagree on the width of what comes before the end of the
// spot, the line is shown and nothing is underlined.
START_TEST(test_widths_that_vary)
{
    static const char *const sequences[] = {
        "\xE2\x9A\xA0\xEF\xB8\x8F",                                          // a warning sign, emoji style
        "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD",                                  // a thumb with a skin tone
        "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9",                      // two people joined
        "1\xEF\xB8\x8F\xE2\x83\xA3", "1\xE2\x83\xA3",                       // keycaps
        "\xF0\x9F\x87\xB3\xF0\x9F\x87\xB1",                                  // a flag
        "\xF0\x9F\x8F\xB4\xF3\xA0\x81\xA7\xF3\xA0\x81\xBF",                  // a flag made with tags
        "\xE0\xA4\x95\xE0\xA4\xBF", "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7",  // Devanagari syllables
        "\xEF\xBD\xB6\xEF\xBE\x9E",                                          // half-width katakana GA
        "\xE1\x84\x80\xED\x9E\xB0",                                          // an old Hangul syllable
    };
    for (size_t i = 0; i < sizeof sequences / sizeof sequences[0]; i++) {
        char text[64], expected[80];
        size_t n = strlen(sequences[i]);
        snprintf(text, sizeof text, "(f \"%s\" x)", sequences[i]);
        for (size_t spot = 4; spot <= n + 7; spot += n + 3) {  // the string, then x
            static Diagnostic d;
            diagnostic_reset(&d, DIAGNOSTIC_PANIC);
            d.line = 1;
            d.column = spot;
            diagnostic_set_excerpt(&d, text, strlen(text), 1, spot == 4 ? n + 2 : 1);
            ck_assert_str_eq(d.excerpt, text);
            ck_assert_msg(d.underline_width == 0, "sequence %zu, column %zu", i, spot);
        }
        // After the spot it doesn't matter
        snprintf(expected, sizeof expected, "%s\n ^", text);
        ck_excerpt(text, 1, 2, 1, expected);
    }
}
END_TEST

// What would move the cursor or reorder the line is shown as U+FFFD.
START_TEST(test_unprintable_characters)
{
    ck_excerpt("(\x1B[2J x)", 1, 7, 1, "(\xEF\xBF\xBD[2J x)\n      ^");
    ck_excerpt("(\xFF x)", 1, 4, 1, "(\xEF\xBF\xBD x)\n   ^");              // not UTF-8
    ck_excerpt("(\xC0\x80 x)", 1, 5, 1, "(\xEF\xBF\xBD\xEF\xBF\xBD x)\n    ^");  // overlong
    ck_excerpt("(\xE2\x80\xAE x)", 1, 6, 1, "(\xEF\xBF\xBD x)\n   ^");       // right-to-left override
    ck_excerpt("(\xE6\x97", 1, 1, 1, "(\xEF\xBF\xBD\xEF\xBF\xBD\n^");        // cut off
    static Diagnostic d;
    diagnostic_reset(&d, DIAGNOSTIC_PANIC);
    d.line = 1;
    d.column = 2;
    diagnostic_set_excerpt(&d, "(\0)", 3, 1, 1);
    ck_assert_str_eq(d.excerpt, "(\xEF\xBF\xBD)");
}
END_TEST

// A line of `before` a's, the spot `(car 5)`, and `after` b's.
static const char *long_line(size_t before, size_t after) {
    static char line[20000];
    memset(line, 'a', before);
    memcpy(line + before, "(car 5)", 7);
    memset(line + before + 7, 'b', after);
    line[before + 7 + after] = '\0';
    return line;
}

START_TEST(test_long_lines_are_cut_around_the_spot)
{
    const struct { size_t before, after; bool cut_left, cut_right; } cases[] = {
        {0, 93, false, false}, {93, 0, false, false}, {0, 94, false, true},  {94, 0, true, false},
        {5000, 5000, true, true}, {5000, 3, true, false}, {3, 5000, false, true}, {50, 50, true, true},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        static Diagnostic d;
        diagnostic_reset(&d, DIAGNOSTIC_PANIC);
        d.line = 1;
        d.column = cases[i].before + 1;
        const char *line = long_line(cases[i].before, cases[i].after);
        diagnostic_set_excerpt(&d, line, strlen(line), 1, 7);
        size_t length = strlen(d.excerpt);
        ck_assert_msg(length <= 100, "case %zu: %zu columns: %s", i, length, d.excerpt);
        ck_assert_int_eq(strncmp(d.excerpt, "...", 3) == 0, cases[i].cut_left);
        ck_assert_int_eq(strcmp(d.excerpt + length - 3, "...") == 0, cases[i].cut_right);
        ck_assert_uint_eq(d.underline_width, 7);
        ck_assert_msg(strncmp(d.excerpt + d.underline_start, "(car 5)", 7) == 0, "case %zu: %zu in %s", i,
                      d.underline_start, d.excerpt);
    }
    // A spot longer than what fits is underlined up to the cut
    static Diagnostic d;
    diagnostic_reset(&d, DIAGNOSTIC_PANIC);
    d.line = 1;
    d.column = 1;
    diagnostic_set_excerpt(&d, long_line(5000, 0), 5007, 1, 5007);
    ck_assert_uint_eq(d.underline_start, 0);
    ck_assert_uint_eq(d.underline_width + 3, strlen(d.excerpt));
}
END_TEST

// Cutting a line of wide characters keeps whole characters, with the carets
// still under the spot; a line of nothing but marks doesn't overrun the buffer.
START_TEST(test_long_lines_of_other_widths)
{
    static char line[8000];
    size_t n = 0;
    for (int i = 0; i < 1000; i++, n += 3) memcpy(line + n, "\xE6\x97\xA5", 3);
    for (size_t spot = 0; spot < 1000; spot += 7) {
        static Diagnostic d;
        diagnostic_reset(&d, DIAGNOSTIC_PANIC);
        d.line = 1;
        d.column = 3 * spot + 1;
        diagnostic_set_excerpt(&d, line, n, 1, 3);
        size_t dots = d.excerpt[0] == '.' ? 3 : 0;
        ck_assert_uint_eq(d.underline_width, 2);
        ck_assert_uint_eq((d.underline_start - dots) % 2, 0);
        ck_assert_uint_lt(d.underline_start, 100);
        for (size_t i = dots; d.excerpt[i] != '\0' && d.excerpt[i] != '.'; i += 3) {
            ck_assert_int_eq(memcmp(d.excerpt + i, "\xE6\x97\xA5", 3), 0);
        }
    }
    line[0] = 'e';
    n = 1;
    for (int i = 0; i < 2000; i++, n += 2) memcpy(line + n, "\xCC\x81", 2);
    static Diagnostic d;
    diagnostic_reset(&d, DIAGNOSTIC_PANIC);
    d.line = d.column = 1;
    diagnostic_set_excerpt(&d, line, n, 1, 1);
    ck_assert_uint_lt(strlen(d.excerpt), sizeof d.excerpt);
    ck_assert_uint_eq(d.underline_width, 1);
}
END_TEST

START_TEST(test_char_width)
{
    ck_assert_int_eq(char_width('a'), 1);
    ck_assert_int_eq(char_width(0xE9), 1);
    ck_assert_int_eq(char_width(0x301), 0);
    ck_assert_int_eq(char_width(0x200D), CHAR_WIDTH_VARIES);
    ck_assert_int_eq(char_width(0x200B), 0);
    ck_assert_int_eq(char_width(0x65E5), 2);
    ck_assert_int_eq(char_width(0x1F600), 2);
    ck_assert_int_eq(char_width(0x10FFFF), 1);
}
END_TEST

// ---- The end of a form ----

START_TEST(test_form_span)
{
    const struct { const char *text; size_t first_line_size, end_line, end_column; } cases[] = {
        {"(car 5) x", 7, 1, 8},
        {"abc def", 3, 1, 4},
        {"'(a b) c", 6, 1, 7},
        {",@xs)", 4, 1, 5},
        {"*xs)", 3, 1, 4},
        {"\"a ) \\\" b\" c", 10, 1, 11},
        {"@\"a b\" c", 6, 1, 7},
        // The rest of the first line isn't underlined past its last token
        {"(f x  # a ) comment\n  y) z", 4, 2, 5},
        {"(f\n\n", 0, 0, 0},   // not closed
        {" x", 0, 0, 0},       // no form starts here
        {")", 0, 0, 0},
        {"\"a\nb\"", 0, 0, 0},
        {"", 0, 0, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        FormSpan span;
        bool found = reader_form_span(cases[i].text, strlen(cases[i].text), 0, 1, 1, &span);
        ck_assert_msg(found == (cases[i].end_line != 0), "found: %d in %s", found, cases[i].text);
        if (!found) continue;
        ck_assert_uint_eq(span.first_line_size, cases[i].first_line_size);
        ck_assert_uint_eq(span.end_line, cases[i].end_line);
        ck_assert_uint_eq(span.end_column, cases[i].end_column);
    }
}
END_TEST

static uint64_t rng_state = 443;
static uint32_t rng_below(uint32_t n) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 32) % n;
}

// Whatever the parser reads as a form, reader_form_span finds the same end of.
static void check_form_spans(int texts) {
    static const char *const pieces[] = {
        "(", "(", "(", ")", ")", ")", " ", " ", "\n", "\r\n", "\r", "\t", "'", "`", ",", ",@", "*", "* ", "a", "-",
        "12", "1.5", "\"s\"", "\"a b\\\"c)\"", "\"\\\\\"", "@\"x y\"", "@x", "# c )\n", "a#b\n", "<", "\xC3\xA9", "nil",
    };
    GC gc;
    gc_init(&gc);
    int forms = 0;
    for (int i = 0; i < texts; i++) {
        char text[256];
        size_t length = 0;
        for (uint32_t n = 1 + rng_below(24); n > 0; n--) {
            const char *piece = pieces[rng_below(sizeof pieces / sizeof pieces[0])];
            memcpy(text + length, piece, strlen(piece));
            length += strlen(piece);
        }
        ParseSource src;
        parse_source_init(&src, text, length);
        for (;;) {
            ParseStatus status;
            Value *form = parse_next(&gc, &src, &status, NULL);
            if (status != PARSE_OK) break;
            if (form->pos == 0) continue;  // nil and friends have no position
            size_t line = srcpos_line(form->pos), column = srcpos_column(form->pos), start;
            ck_assert(source_find(text, length, 1, line, column, &start));
            FormSpan span;
            ck_assert_msg(reader_form_span(text, length, start, line, column, &span), "no form at %zu:%zu of\n%.*s", line,
                          column, (int)length, text);
            ck_assert_msg(span.end_line == src.line && span.end_column == src.column, "%zu:%zu, not %zu:%zu, in\n%.*s",
                          span.end_line, span.end_column, src.line, src.column, (int)length, text);
            forms++;
        }
        if (i % 1000 == 0) gc_collect(&gc, NULL);
    }
    ck_assert_int_gt(forms, texts / 4);
    gc_free_all(&gc);
}

START_TEST(test_form_span_agrees_with_the_parser)
{
    check_form_spans(2000);
}
END_TEST

START_TEST(test_form_span_agrees_with_the_parser_heavy)
{
    check_form_spans(200000);
}
END_TEST

// ---- Random lines ----

// One character of a line, and how it must be shown.
typedef struct Piece {
    const char *bytes, *shown;
    size_t width;
    bool varies;  // no underline once the line has one before the end of the spot
} Piece;

#define REPLACEMENT "\xEF\xBF\xBD"
// No dots, so that any in an excerpt say that the line was cut.
static const Piece PIECES[] = {
    {"a", "a", 1, false},
    {" ", " ", 1, false},
    {"\t", " ", 1, false},
    {"\xC3\xA9", "\xC3\xA9", 1, false},
    {"e\xCC\x81", "e\xCC\x81", 1, false},                  // with a combining accent
    {"\xE6\x97\xA5", "\xE6\x97\xA5", 2, false},
    {"\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80", 2, false},  // an emoji
    {"\x1B", REPLACEMENT, 1, false},
    {"\x7F", REPLACEMENT, 1, false},
    {"\xC2\x85", REPLACEMENT, 1, false},                   // a control character of two bytes
    {"\xE2\x80\xAE", REPLACEMENT, 1, false},               // right-to-left override
    {"\xE2\x80\xA8", REPLACEMENT, 1, false},               // a line separator, which ends no line in Lyra
    {"\xFF", REPLACEMENT, 1, false},                        // not UTF-8
    {"\xC3", REPLACEMENT, 1, false},                        // cut off
    {"\xF0\x9F\x87\xB3", "\xF0\x9F\x87\xB3", 1, true},   // half a flag
};
#define PIECE_COUNT (sizeof PIECES / sizeof PIECES[0])
#define MAX_PIECES 400

// The excerpt of a random line shows a run of its characters that holds the spot,
// all of them if they fit, each as its Piece says, with the carets under the spot.
static void check_random_lines(uint64_t seed, int rounds) {
    rng_state = seed;
    int cut_lines = 0, underlined = 0;
    for (int round = 0; round < rounds; round++) {
        static char text[4 * MAX_PIECES + 64];
        static const char *const breaks[] = {"\n", "\r\n", "\r"};
        const Piece *line[MAX_PIECES + 1];
        size_t n = 0, line_number = 1, column = 1, spot_bytes = 0;
        for (uint32_t before = rng_below(4); before > 0; before--, line_number++) {
            // Drawn one by one: C doesn't say in which order arguments are evaluated
            const char *form = rng_below(2) ? " " : "(a)";
            n += (size_t)snprintf(text + n, 16, "%s%s", form, breaks[rng_below(3)]);
        }
        // The indentation isn't shown
        for (uint32_t spaces = rng_below(4); spaces > 0; spaces--, column++) text[n++] = rng_below(2) ? ' ' : '\t';
        size_t count = 1 + rng_below(rng_below(2) ? 30 : MAX_PIECES), spot = rng_below((uint32_t)count + 1);
        size_t spot_end = spot + rng_below(rng_below(2) ? 5 : 200);
        if (spot_end > count) spot_end = count;
        // Most lines have only a few kinds of characters, and few have one whose width varies
        uint32_t first_kind = rng_below(PIECE_COUNT), kinds = 1 + rng_below(PIECE_COUNT);
        size_t columns = 0, from = 0, to = 0;
        bool varies = false;
        for (size_t i = 0; i < count; i++) {
            line[i] = &PIECES[(first_kind + rng_below(kinds)) % PIECE_COUNT];
            if (i == 0 || (line[i]->varies && rng_below(20) > 0)) line[i] = &PIECES[0];  // the first ends the indentation
            size_t size = strlen(line[i]->bytes);
            memcpy(text + n, line[i]->bytes, size);
            n += size;
            if (i < spot) column += size, from += line[i]->width;
            if (i >= spot && i < spot_end) spot_bytes += size;
            if (i < spot_end) to = columns + line[i]->width, varies = varies || line[i]->varies;
            columns += line[i]->width;
        }
        if (to <= from) to = from + 1;
        if (rng_below(2)) n += (size_t)snprintf(text + n, 16, "%s(b)", breaks[rng_below(3)]);

        static Diagnostic d;
        diagnostic_reset(&d, DIAGNOSTIC_PANIC);
        d.line = line_number;
        d.column = column;
        diagnostic_set_excerpt(&d, text, n, 1, spot_bytes);

#define CHECK(condition)                                                                                         \
    ck_assert_msg(condition, "seed %llu, round %d: not " #condition ": %zu carets at %zu of \"%s\", for column %zu", \
                  (unsigned long long)seed, round, d.underline_width, d.underline_start, d.excerpt, column)
        const char *shown = d.excerpt;
        bool cut_left = strncmp(shown, "...", 3) == 0;
        if (cut_left) shown += 3;
        size_t length = strlen(shown);
        bool cut_right = length >= 3 && strcmp(shown + length - 3, "...") == 0;
        if (cut_right) length -= 3;
        CHECK((cut_left || cut_right) == (columns > 100));

        // Which character it starts with, by the carets or by what is shown
        bool found = false;
        size_t left = 0;  // the column of the line it starts at
        for (size_t first = 0; first <= spot && !found; left += first < count ? line[first]->width : 0, first++) {
            if (!cut_left && first > 0) break;
            size_t used = 0, i = first, right = left;
            while (i < count && used < length) {
                size_t size = strlen(line[i]->shown);
                if (size > length - used || memcmp(shown + used, line[i]->shown, size) != 0) break;
                used += size;
                right += line[i++]->width;
            }
            if (used != length || cut_right != (i < count) || i < spot || (i == spot && i < count)) continue;
            size_t dots = cut_left ? 3 : 0;
            // As much as fits in 100 columns, but for a wide character at each cut. The
            // spot is kept in the middle, so near the end of the line half of that will do.
            size_t total = right - left + dots + (cut_right ? 3 : 0);
            if (total > 100 || total < (cut_right ? 95 : cut_left ? 48 : 0)) continue;
            size_t carets = (to < right || !cut_right ? to : right) - from;
            found = varies ? d.underline_width == 0
                           : d.underline_start == dots + from - left && d.underline_width == carets;
        }
        CHECK(found);
#undef CHECK
        cut_lines += cut_left;
        underlined += !varies;
    }
    ck_assert_int_gt(cut_lines, rounds / 20);  // otherwise this proves little
    ck_assert_int_gt(underlined, rounds / 4);
}

START_TEST(test_random_lines)
{
    check_random_lines(489, 2000);
}
END_TEST

START_TEST(test_random_lines_heavy)
{
    for (uint64_t seed = 1; seed <= 5; seed++) check_random_lines(seed * 104729, 50000);
}
END_TEST

// ---- Kept texts ----

START_TEST(test_source_texts)
{
    size_t length, first_line;
    uint16_t bare = srcpos_source_id("a.lyra");
    ck_assert_uint_eq(srcpos_source_id("a.lyra"), bare);
    ck_assert_ptr_null(srcpos_source_text(bare, &length, &first_line));

    char text[] = "(one)";
    uint16_t one = srcpos_add_source("a.lyra", text, 5, 1);
    ck_assert_uint_ne(one, bare);
    ck_assert_uint_eq(srcpos_add_source("a.lyra", text, 5, 1), one);
    // The same file later, with another text: what was read before keeps its own
    memcpy(text, "(two)", 5);
    uint16_t two = srcpos_add_source("a.lyra", text, 5, 7);
    ck_assert_uint_ne(two, one);
    ck_assert_int_eq(memcmp(srcpos_source_text(one, &length, &first_line), "(one)", 5), 0);
    ck_assert_uint_eq(first_line, 1);
    ck_assert_int_eq(memcmp(srcpos_source_text(two, &length, &first_line), "(two)", 5), 0);
    ck_assert_uint_eq(length, 5);
    ck_assert_uint_eq(first_line, 7);
    ck_assert_str_eq(srcpos_source_name(one), "a.lyra");
    ck_assert_str_eq(srcpos_source_name(two), "a.lyra");
    ck_assert_ptr_null(srcpos_source_text(0, &length, &first_line));
}
END_TEST

// Runs last in its own TCase: it fills the table for the whole process. A name
// that is new then still gets an id; its positions just have no line to show.
START_TEST(test_full_source_table)
{
    uint16_t bare = srcpos_source_id("full.lyra");
    char text[16];
    uint16_t last = 0;
    for (int i = 0; i <= UINT16_MAX; i++) {
        int n = snprintf(text, sizeof text, "%d", i);
        last = srcpos_add_source("full.lyra", text, (size_t)n, 1);
        ck_assert_uint_ne(last, 0);
        if (last == bare) break;
    }
    ck_assert_uint_eq(last, bare);
    uint16_t late = srcpos_add_source("late.lyra", "x", 1, 1);
    size_t length, first_line;
    ck_assert_str_eq(srcpos_source_name(late), "late.lyra");
    ck_assert_ptr_null(srcpos_source_text(late, &length, &first_line));
    // Until there are too many names as well
    for (int i = 0; late != 0 && i <= UINT16_MAX; i++) {
        snprintf(text, sizeof text, "%d.lyra", i);
        late = srcpos_source_id(text);
    }
    ck_assert_uint_eq(late, 0);
    ck_assert_str_eq(srcpos_source_name(bare), "full.lyra");
}
END_TEST

static Suite *excerpt_suite(void) {
    Suite *s = suite_create("Excerpt");
    TCase *tc = tcase_create("Excerpt");
    tcase_add_test(tc, test_line_and_underline);
    tcase_add_test(tc, test_line_endings);
    tcase_add_test(tc, test_position_outside_the_text);
    tcase_add_test(tc, test_display_columns);
    tcase_add_test(tc, test_widths_that_vary);
    tcase_add_test(tc, test_unprintable_characters);
    tcase_add_test(tc, test_long_lines_are_cut_around_the_spot);
    tcase_add_test(tc, test_long_lines_of_other_widths);
    tcase_add_test(tc, test_char_width);
    tcase_add_test(tc, test_random_lines);
    suite_add_tcase(s, tc);

    TCase *tc_heavy = tcase_create("ExcerptHeavy");
    tcase_set_tags(tc_heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(tc_heavy, 900);
    tcase_add_test(tc_heavy, test_random_lines_heavy);
    suite_add_tcase(s, tc_heavy);

    TCase *tc_span = tcase_create("FormSpan");
    tcase_add_test(tc_span, test_form_span);
    tcase_add_test(tc_span, test_form_span_agrees_with_the_parser);
    suite_add_tcase(s, tc_span);

    TCase *tc_span_heavy = tcase_create("FormSpanHeavy");
    tcase_set_tags(tc_span_heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(tc_span_heavy, 900);
    tcase_add_test(tc_span_heavy, test_form_span_agrees_with_the_parser_heavy);
    suite_add_tcase(s, tc_span_heavy);

    TCase *tc_texts = tcase_create("SourceTexts");
    tcase_add_test(tc_texts, test_source_texts);
    tcase_add_test(tc_texts, test_full_source_table);
    suite_add_tcase(s, tc_texts);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(excerpt_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
