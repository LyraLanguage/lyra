// The line editor (cli/line_editor.h) with scripted keys: what each key does,
// keys and characters split between reads, pasting, history and Ctrl-R, and
// what is then on the screen, by way of a small terminal that takes the
// editor's output. The real terminal is in tests/repl_prompt_test.py.
#include <check.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cli/line_editor.h"
#include "types/char_width.h"
#include "test_support.h"

#define UP "\x1b[A"
#define DOWN "\x1b[B"
#define RIGHT "\x1b[C"
#define LEFT "\x1b[D"
#define PASTE(text) "\x1b[200~" text "\x1b[201~"

// ---- the terminal ----

// Check's own assertions write to a file each time, too slow for every character
#define EXPECT(condition) \
    do { \
        if (!(condition)) ck_abort_msg("%s", #condition); \
    } while (0)

#define MAX_ROWS 400
#define MAX_COLUMNS 100

static struct {
    uint32_t cells[MAX_ROWS][MAX_COLUMNS];  // 0: nothing there; the scrolled-off rows are kept
    size_t columns, rows;
    size_t row, column;  // of the cursor; `row` counts from the first one ever
    size_t bottom;       // the last row the window has reached
    bool wrap;           // the last column is full, and the next character wraps
    bool joins;          // gives a joined sequence the width of its first character
} screen;

static void screen_init(size_t columns, size_t rows) {
    memset(&screen, 0, sizeof screen);
    screen.columns = columns;
    screen.rows = rows;
    screen.bottom = rows - 1;
}

static size_t screen_top(void) { return screen.bottom + 1 - screen.rows; }

static void screen_line_feed(void) {
    screen.row++;
    EXPECT(screen.row < MAX_ROWS);
    if (screen.row > screen.bottom) screen.bottom = screen.row;
}

static void screen_put(uint32_t c) {
    int width = char_width(c);
    if (width == CHAR_WIDTH_VARIES) width = screen.joins ? 0 : c >= 0x1F000 ? 2 : c == 0x200D || c == 0xFE0F ? 0 : 1;
    if (width == 0) return;
    if (screen.wrap || screen.column + (size_t)width > screen.columns) {
        screen_line_feed();
        screen.column = 0;
        screen.wrap = false;
    }
    screen.cells[screen.row][screen.column] = c;
    if (width == 2) screen.cells[screen.row][screen.column + 1] = 0;
    screen.column += (size_t)width;
    if (screen.column == screen.columns) {
        screen.column--;
        screen.wrap = true;
    }
}

static void screen_write(const char *bytes, size_t length) {
    for (size_t i = 0; i < length;) {
        if (bytes[i] == '\r' || bytes[i] == '\n') {
            if (bytes[i] == '\n') screen_line_feed();
            else screen.column = 0;
            screen.wrap = false;
            i++;
        } else if (bytes[i] == 0x1B) {
            EXPECT(bytes[i + 1] == '[');
            i += 2;
            if (bytes[i] == '?') i++;
            size_t n = 0;
            while (bytes[i] >= '0' && bytes[i] <= '9') n = n * 10 + (size_t)(bytes[i++] - '0');
            char what = bytes[i++];
            if (what == 'A') {
                EXPECT(screen.row >= screen_top() + n);  // the editor knows where it is
                screen.row -= n;
            } else if (what == 'C') {
                screen.column += n;
                EXPECT(screen.column < screen.columns);
            } else if (what == 'J') {
                for (size_t c = screen.column; c < screen.columns; c++) screen.cells[screen.row][c] = 0;
                for (size_t r = screen.row + 1; r <= screen.bottom; r++) memset(screen.cells[r], 0, sizeof screen.cells[r]);
            } else {
                EXPECT(what == 'l' || what == 'h');
            }
            if (what != 'l' && what != 'h') screen.wrap = false;
        } else {
            uint32_t c;
            size_t size = utf8_decode(bytes + i, length - i, &c);
            EXPECT(size > 0);
            EXPECT(!char_is_unprintable(c));  // the editor shows something else for those
            screen_put(c);
            i += size;
        }
    }
}

// The rows from `from` to the last one with text, non-ASCII characters as `?`.
static const char *screen_text(size_t from) {
    static char text[MAX_ROWS * (MAX_COLUMNS + 1)];
    size_t length = 0, end = 0;
    for (size_t r = from; r <= screen.bottom; r++) {
        size_t row_end = length;
        for (size_t c = 0; c < screen.columns; c++) {
            uint32_t cell = screen.cells[r][c];
            text[length++] = cell == 0 ? ' ' : cell < 0x80 ? (char)cell : '?';
            if (cell != 0 && cell != ' ') row_end = end = length;
        }
        length = row_end;
        text[length++] = '\n';
    }
    text[end] = '\0';
    return text;
}

// ---- the editor in it ----

static LineEditor *editor;
static EditorStatus status;

static void show(void) {
    UT_string *output = line_editor_output(editor);
    screen_write(utstring_body(output), utstring_len(output));
    utstring_clear(output);
}

static void start(const char *prompt) {
    status = line_editor_start(editor, prompt, screen.columns, screen.rows);
    show();
}

static void type_bytes(const char *bytes, size_t length) {
    status = line_editor_input(editor, bytes, length);
    show();
}

static void type(const char *keys) { type_bytes(keys, strlen(keys)); }

static const char *text(void) { return utstring_body(line_editor_text(editor)); }

static void history(const char *entry) { line_editor_add_history(editor, entry, strlen(entry)); }

static void setup(void) {
    editor = line_editor_new();
    screen_init(40, 10);
}

static void teardown(void) { line_editor_free(editor); }

// Type `keys` on a new line and see that the text is `expected`. Then again,
// one byte at a time.
#define ck_keys(keys, expected) \
    do { \
        start("> "); \
        type(keys); \
        ck_assert_str_eq(text(), expected); \
        start("> "); \
        for (const char *k = (keys); *k; k++) type_bytes(k, 1); \
        ck_assert_str_eq(text(), expected); \
    } while (0)

// ---- keys ----

START_TEST(test_move_and_delete_characters) {
    ck_keys("abc" LEFT LEFT "x", "axbc");
    ck_keys("abc" LEFT LEFT LEFT LEFT RIGHT "x", "axbc");
    ck_keys("abc\x02\x02\x06x", "abxc");
    ck_keys("abc\x7f", "ab");
    ck_keys("abc\x08", "ab");
    ck_keys("a\x7f\x7f" "b", "b");
    ck_keys("abc" LEFT LEFT "\x1b[3~", "ac");
    ck_keys("abc" LEFT LEFT "\x04", "ac");
    ck_keys("abc\x04", "abc");
}
END_TEST

START_TEST(test_move_and_delete_words) {
    ck_keys("(list-head foo_1)\x1b[1;5D!", "(list-head !foo_1)");
    ck_keys("(list-head foo)\x1b" "b\x1b" "b!", "(list-!head foo)");
    ck_keys("list head" "\x01" "\x1b[1;5C!", "list! head");
    ck_keys("list head" "\x01" "\x1b[1;3C\x1b" "f!", "list head!");
    ck_keys("(list-head foo)\x17", "(list-head ");
    ck_keys("(list-head foo)\x1b\x7f\x1b\x7f", "(list-");
    ck_keys("list head\x01\x1b" "d", " head");
    ck_keys("h\xC3\xA9llo w\x17\x17", "");  // é is a letter
}
END_TEST

START_TEST(test_start_and_end_of_line) {
    ck_keys("bc\x01" "a\x05" "d", "abcd");
    ck_keys("bc\x1b[Ha\x1b[Fd", "abcd");
    ck_keys("bc\x1bOHa\x1bOFd", "abcd");
    ck_keys("bc\x1b[1~a\x1b[4~d", "abcd");
    ck_keys("abc" LEFT "\x15", "c");
    ck_keys("abc" LEFT "\x0b", "ab");
}
END_TEST

START_TEST(test_whole_characters) {
    // é as e and an accent; a family joined from three emoji; a flag; a skin tone
    ck_keys("ae\xCC\x81\x7f", "a");
    ck_keys("a\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7" LEFT "b", "ab"
            "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7");
    ck_keys("\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7\x7f", "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA");
    ck_keys("\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD\x7f", "");
}
END_TEST

START_TEST(test_other_input_does_nothing) {
    ck_keys("a\x1b[5~\x1b[15;2~\x1b[I\x1b" "x\x0c\x14\x19" "b", "ab");
    ck_keys("a\x1b[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19Ab", "ab");
    ck_keys("a\x1b\x1b[Db", "ba");  // Esc, then an arrow
    ck_keys("a\xFF" "b\xC3" "c", "a\xEF\xBF\xBD" "b\xEF\xBF\xBD" "c");  // not UTF-8
}
END_TEST

START_TEST(test_endings) {
    start("> ");
    type("ab" LEFT "\r");
    ck_assert_int_eq(status, EDITOR_LINE);
    ck_assert_str_eq(text(), "ab");
    start("> ");
    type("\x04");
    ck_assert_int_eq(status, EDITOR_END);
    start("> ");
    type("ab" LEFT "\x03");
    ck_assert_int_eq(status, EDITOR_ABANDONED);
    ck_assert_str_eq(screen_text(0), "> ab\n> ab^C");
}
END_TEST

START_TEST(test_typed_ahead) {
    start("> ");
    type("one\rtwo\nthr");
    ck_assert_int_eq(status, EDITOR_LINE);
    ck_assert_str_eq(text(), "one");
    start("> ");
    ck_assert_int_eq(status, EDITOR_LINE);
    ck_assert_str_eq(text(), "two");
    start("> ");
    ck_assert_int_eq(status, EDITOR_READING);
    type("ee");
    ck_assert_str_eq(text(), "three");
    ck_assert_str_eq(screen_text(0), "> one\n> two\n> three");
}
END_TEST

START_TEST(test_suspend) {
    start("> ");
    type("abc" LEFT "\x1a" "x");
    ck_assert_int_eq(status, EDITOR_SUSPENDED);
    screen_write("$ fg\r\n", 6);
    status = line_editor_resume(editor, screen.columns, screen.rows);
    show();
    ck_assert_int_eq(status, EDITOR_READING);
    ck_assert_str_eq(text(), "abxc");
    ck_assert_str_eq(screen_text(0), "> abc\n$ fg\n> abxc");
}
END_TEST

// ---- pasting ----

START_TEST(test_paste) {
    ck_keys("(" PASTE("a\tb\r\n\r  c\nd") ")", "(a\tb\n\n  c\nd)");
    ck_keys(PASTE("a\x01\x04" "b"), "a\x01\x04" "b");  // no keys in it
    ck_keys(PASTE("\x1b[20\xC3\xA9\xFF"), "\x1b[20\xC3\xA9\xEF\xBF\xBD");
    ck_keys("a\tb", "a\tb");  // the Tab key, or a paste without marks
    start("> ");
    type("ab" LEFT PASTE("1\r2") "x\r");
    ck_assert_int_eq(status, EDITOR_LINE);
    ck_assert_str_eq(text(), "a1\n2xb");
    ck_assert_str_eq(screen_text(screen.row - 2), "> a1\n  2xb");
    // A NUL
    start("> ");
    type_bytes("\x1b[200~a\0b\x1b[201~", 15);
    ck_assert_uint_eq(utstring_len(line_editor_text(editor)), 3);
}
END_TEST

START_TEST(test_moving_between_lines) {
    ck_keys(PASTE("abcd\rxy\r1234") UP "!", "abcd\nxy!\n1234");
    ck_keys(PASTE("abcd\rxy\r1234") LEFT UP UP UP "!", "ab!cd\nxy\n1234");
    ck_keys(PASTE("abcd\rxy\r1234") UP UP DOWN DOWN DOWN "!", "abcd\nxy\n12!34");
    ck_keys(PASTE("ab\rcd") "\x01!\x15" UP "\x05\x0b\x04", "abcd");
}
END_TEST

// ---- history ----

START_TEST(test_history) {
    history("one");
    history("(two\n  three)");
    ck_keys(UP, "(two\n  three)");
    ck_keys("new" UP UP UP, "one");
    ck_keys("new" UP UP DOWN DOWN, "new");
    ck_keys("new" UP UP UP DOWN, "(two\n  three)");
    ck_keys("new" UP DOWN "er" DOWN, "newer");
    history("one");  // again: moves to the end
    ck_keys(UP UP UP UP, "(two\n  three)");
    start("> ");
    type(UP UP "\x03");
    ck_keys(UP, "one");  // a new line starts from the newest again
}
END_TEST

START_TEST(test_history_is_limited) {
    char entry[16];
    for (int i = 0; i < 1000; i++) {
        snprintf(entry, sizeof entry, "entry %d", i);
        history(entry);
    }
    start("> ");
    for (int i = 0; i < 1000; i++) type(UP);
    ck_assert_str_eq(text(), "entry 200");
}
END_TEST

START_TEST(test_search) {
    history("(define foo 1)");
    history("(print foo)");
    history("(define bar 2)");
    ck_keys("\x12" "foo\x1b[F", "(print foo)");
    ck_keys("\x12" "foo!" "\x7f\x05", "(print foo)");
    ck_keys("\x12" "foo\x12\x05", "(define foo 1)");
    ck_keys("\x12" "foo\x12\x12\x12\x05", "(define foo 1)");
    ck_keys("\x12" "foo\x01" "x", "x(print foo)");
    ck_keys("\x12" "fo" PASTE("o)") "\x1b[C" "x", "(print fxoo)");
    ck_keys("ab" LEFT "\x12" "foo\x07" "x", "axb");
    ck_keys("ab" LEFT "\x12" "foo\x03" "x", "axb");
    ck_keys("draft\x12" "foo" UP DOWN DOWN DOWN, "draft");
    screen_init(60, 10);
    start("> ");
    type("\x12" "foo");
    ck_assert_str_eq(screen_text(0), "(reverse-i-search)`foo': (print foo)");
    ck_assert_uint_eq(screen.column, 32);
    type("x");
    ck_assert_str_eq(screen_text(0), "(failed reverse-i-search)`foox': (print foo)");
    type("\r");
    ck_assert_int_eq(status, EDITOR_LINE);
    ck_assert_str_eq(screen_text(0), "> (print foo)");
}
END_TEST

// ---- the screen ----

START_TEST(test_widths) {
    start("> ");
    type("\xE6\xBC\xA2\xE5\xAD\x97" "e\xCC\x81" "\xF0\x9F\x98\x80" "x");  // two wide, é, an emoji
    ck_assert_uint_eq(screen.column, 2 + 4 + 1 + 2 + 1);
    type(LEFT LEFT);
    ck_assert_uint_eq(screen.column, 2 + 4 + 1);
    type("\x01\t");
    ck_assert_uint_eq(screen.column, 8);
    type("\x05" PASTE("\x01"));
    ck_assert_str_eq(screen_text(0), ">       ? ? e? x^A");
}
END_TEST

// What would move the cursor or reorder the line is never sent, also after a
// joiner (U+200D), which otherwise joins what follows it to what came before.
// The test's terminal refuses it.
START_TEST(test_unprintable_characters) {
    static const char *const unprintable[] = {"\xC2\x9B", "\xE2\x80\xAE", "\xE2\x81\xA6", "\xD8\x9C"};
    for (size_t i = 0; i < sizeof unprintable / sizeof unprintable[0]; i++) {
        char keys[64], shown[16];
        snprintf(keys, sizeof keys, "\x1b[200~a%sb\x1b[201~", unprintable[i]);
        screen_init(40, 10);
        start("> ");
        type(keys);
        ck_assert_str_eq(screen_text(0), "> a?b");
        snprintf(keys, sizeof keys, "\x1b[200~a\xE2\x80\x8D%sb\x1b[201~", unprintable[i]);
        snprintf(shown, sizeof shown, "a\xE2\x80\x8D%sb", unprintable[i]);
        screen_init(40, 10);
        start("> ");
        type(keys);
        ck_assert_str_eq(screen_text(0), "> a?b");
        ck_assert_str_eq(text(), shown);  // the text itself is as pasted
    }
}
END_TEST

START_TEST(test_widths_terminals_disagree_on) {
    for (int joins = 0; joins < 2; joins++) {
        screen_init(40, 10);
        screen.joins = joins;
        start("> ");
        type("\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD" "ab" LEFT);
        ck_assert_uint_eq(screen.cells[screen.row][screen.column], 'b');
        type("c");
        ck_assert_uint_eq(screen.cells[screen.row][screen.column], 'b');
    }
}
END_TEST

START_TEST(test_long_line) {
    screen_init(10, 6);
    start("> ");
    type("12345678");
    ck_assert_uint_eq(screen.row, 1);  // the row is full
    ck_assert_uint_eq(screen.column, 0);
    type("9");
    ck_assert_str_eq(screen_text(0), "> 12345678\n9");
    type("\x01" "0");
    ck_assert_str_eq(screen_text(0), "> 01234567\n89");
    ck_assert_uint_eq(screen.row, 0);
    type("\x05\xE6\xBC\xA2" "1234567");  // a wide one, and one that doesn't fit
    type("\x01\x0b");
    ck_assert_str_eq(screen_text(0), ">");
    type("1234567\xE6\xBC\xA2" LEFT);
    ck_assert_uint_eq(screen.row, 1);
    ck_assert_str_eq(screen_text(0), "> 1234567\n?");
}
END_TEST

START_TEST(test_taller_than_the_window) {
    screen_init(20, 4);
    start("> ");
    type(PASTE("a\rb\rc\rd\re\rf"));
    ck_assert_str_eq(screen_text(screen_top()), "  c\n  d\n  e\n  f");
    type(UP UP UP UP);
    ck_assert_str_eq(screen_text(screen_top()), "  b\n  c\n  d\n  e");
    ck_assert_uint_eq(screen.row, screen_top());
    type("\r");
    ck_assert_str_eq(screen_text(0), "> a\n  b\n  c\n  d\n  e\n  f");
}
END_TEST

START_TEST(test_resize) {
    screen_init(20, 6);
    screen_write("above\r\n", 7);
    start("> ");
    type("1234567890123");
    screen.columns = 30;
    line_editor_resize(editor, 30, 6);
    show();
    ck_assert_str_eq(screen_text(0), "above\n> 1234567890123");
    // Narrower, by a terminal that wraps the row and moves the cursor along
    screen_init(10, 6);
    screen_write("above\r\n> 1234567890123", 7 + 15);
    line_editor_resize(editor, 10, 6);
    show();
    ck_assert_str_eq(screen_text(0), "above\n> 12345678\n90123");
}
END_TEST

// Random keys in small windows: drawing the line again changes nothing on
// the screen, and neither does splitting the input.
START_TEST(test_random_keys) {
    static const char *const keys[] = {
        "a", "b-", " ", "\t", "\xC3\xA9", "\xE6\xBC\xA2", "\xF0\x9F\x98\x80", "e\xCC\x81", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD",
        "\xF0\x9F\x87\xA9", "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", LEFT, RIGHT, UP, DOWN, "\x01", "\x05", "\x17", "\x7f", "\x04", "\x0b", "\x15",
        "\x1b" "b", "\x1b" "f", "\x1b" "d", "\x12", "\x07", "\x1b", "[", "\xFF", "\xE6", "\xC2\x9B", "\xE2\x80\xAE", "\xE2\x80\x8D",
        PASTE("x\ry z\r"), PASTE("\x02\r\r"),
        "0123456789", "long words here"};
    unsigned random = 454;
    for (int round = 0; round < 300; round++) {
        size_t columns = 2 + (size_t)round % 13, rows = 1 + (size_t)round % 5;
        LineEditor *split = line_editor_new();
        screen_init(columns, rows);
        line_editor_start(split, "> ", columns, rows);
        start("> ");
        for (int i = 0; i < 40; i++) {
            random = random * 1103515245u + 12345u;
            const char *key = keys[(random >> 16) % (sizeof keys / sizeof keys[0])];
            if (columns < 8 && (unsigned char)key[0] >= 0xE0) continue;  // wider than such a window
            if (key[0] == 0x04 && utstring_len(line_editor_text(editor)) == 0) continue;
            type(key);
            for (const char *k = key; *k; k++) line_editor_input(split, k, 1);
            EXPECT(strcmp(utstring_body(line_editor_text(split)), text()) == 0);
            if (screen.row > MAX_ROWS / 2) break;
        }
        type("\x07");  // out of a search
        // Drawing it again changes nothing
        char before[2048];
        snprintf(before, sizeof before, "%s", screen_text(screen_top()));
        size_t row = screen.row, column = screen.column;
        line_editor_resize(editor, columns, rows);
        show();
        ck_assert_str_eq(screen_text(screen_top()), before);
        ck_assert_uint_eq(screen.row, row);
        ck_assert_uint_eq(screen.column, column);
        line_editor_free(split);
    }
}
END_TEST

int main(int argc, char **argv) {
    Suite *s = suite_create("LineEditor");
    TCase *keys = tcase_create("Keys");
    tcase_add_checked_fixture(keys, setup, teardown);
    tcase_add_test(keys, test_move_and_delete_characters);
    tcase_add_test(keys, test_move_and_delete_words);
    tcase_add_test(keys, test_start_and_end_of_line);
    tcase_add_test(keys, test_whole_characters);
    tcase_add_test(keys, test_other_input_does_nothing);
    tcase_add_test(keys, test_endings);
    tcase_add_test(keys, test_typed_ahead);
    tcase_add_test(keys, test_suspend);
    tcase_add_test(keys, test_paste);
    tcase_add_test(keys, test_moving_between_lines);
    suite_add_tcase(s, keys);
    TCase *past = tcase_create("History");
    tcase_add_checked_fixture(past, setup, teardown);
    tcase_add_test(past, test_history);
    tcase_add_test(past, test_history_is_limited);
    tcase_add_test(past, test_search);
    suite_add_tcase(s, past);
    TCase *drawing = tcase_create("Screen");
    tcase_add_checked_fixture(drawing, setup, teardown);
    tcase_add_test(drawing, test_widths);
    tcase_add_test(drawing, test_unprintable_characters);
    tcase_add_test(drawing, test_widths_terminals_disagree_on);
    tcase_add_test(drawing, test_long_line);
    tcase_add_test(drawing, test_taller_than_the_window);
    tcase_add_test(drawing, test_resize);
    tcase_add_test(drawing, test_random_keys);
    suite_add_tcase(s, drawing);
    SRunner *sr = srunner_create(s);
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
