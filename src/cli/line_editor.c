#include "cli/line_editor.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <utarray.h>
#include "types/char_width.h"

#define HISTORY_MAX 800
#define TAB_COLUMNS 8

// ---- keys ----

// A key: a byte below 0x20 or 0x7F (Ctrl and a letter, Enter, Backspace), or
// one of these.
enum {
    KEY_NONE = 0x100,  // not a key we know, or not all of it yet
    KEY_TEXT,          // a character: `bytes`
    KEY_PASTE,         // a whole paste, in `paste`
    KEY_LEFT,
    KEY_RIGHT,
    KEY_UP,
    KEY_DOWN,
    KEY_HOME,
    KEY_END,
    KEY_DELETE,
    KEY_WORD_LEFT,
    KEY_WORD_RIGHT,
    KEY_DELETE_WORD_LEFT,
    KEY_DELETE_WORD_RIGHT
};

#define CTRL(letter) ((letter) - '@')
#define ESCAPE 0x1B
#define BACKSPACE 0x7F
#define PASTE_END "\x1b[201~"
#define REPLACEMENT "\xEF\xBF\xBD"  // U+FFFD

typedef enum KeyState {
    KEYS_PLAIN,
    KEYS_ESCAPE,    // after ESC, which is also how terminals send Alt
    KEYS_SEQUENCE,  // after ESC [ or ESC O
    KEYS_PASTE      // after ESC [200~
} KeyState;

// What has arrived of a key so far. Bytes come one at a time, so it makes no
// difference how the terminal's output was split into reads.
typedef struct KeyReader {
    KeyState state;
    char bytes[32];  // of a character, or of a sequence after its ESC [
    size_t length;
    size_t wanted;  // how many bytes the character has; 0 if none has begun
    UT_string *paste;
} KeyReader;

// ---- the editor ----

typedef struct HistoryEntry {
    char *text;
    size_t length;
} HistoryEntry;

struct LineEditor {
    UT_string *input;  // from `input_used` on, not looked at yet
    size_t input_used;
    KeyReader keys;

    UT_string *text;
    size_t cursor;  // offset into `text`, between two characters

    HistoryEntry history[HISTORY_MAX];  // the oldest first
    size_t history_count;
    size_t history_at;  // the entry shown, or history_count for a new line
    UT_string *draft;   // the new line, while an entry is shown

    bool searching;
    bool search_failed;  // no entry has `query`; an earlier match is still shown
    UT_string *query;
    UT_string *before_search;
    size_t cursor_before_search, history_before_search;

    char *prompt;
    size_t columns, rows;
    UT_string *output;
    size_t first_row;     // the first row shown of a line taller than the window
    UT_array *row_widths;  // of the rows on the screen
    size_t cursor_row, cursor_column;  // on the screen, from the first row shown
};

LineEditor *line_editor_new(void) {
    LineEditor *e = calloc(1, sizeof *e);
    if (e == NULL) lyra_out_of_memory("creating the line editor");
    utstring_new(e->input);
    utstring_new(e->keys.paste);
    utstring_new(e->text);
    utstring_new(e->draft);
    utstring_new(e->query);
    utstring_new(e->before_search);
    utstring_new(e->output);
    static const UT_icd row_icd = {sizeof(size_t), NULL, NULL, NULL};
    utarray_new(e->row_widths, &row_icd);
    return e;
}

void line_editor_free(LineEditor *e) {
    if (e == NULL) return;
    utstring_free(e->input);
    utstring_free(e->keys.paste);
    utstring_free(e->text);
    utstring_free(e->draft);
    utstring_free(e->query);
    utstring_free(e->before_search);
    utstring_free(e->output);
    utarray_free(e->row_widths);
    for (size_t i = 0; i < e->history_count; i++) free(e->history[i].text);
    free(e->prompt);
    free(e);
}

const UT_string *line_editor_text(const LineEditor *e) { return e->text; }
UT_string *line_editor_output(LineEditor *e) { return e->output; }

static void string_set(UT_string *s, const char *bytes, size_t length) {
    utstring_clear(s);
    utstring_bincpy(s, bytes, length);
}

// ---- reading keys ----

// The key of a whole sequence after ESC [ or ESC O: numbers separated by `;`,
// then a final character. The second number holds the modifiers, plus one.
static int sequence_key(const char *sequence, size_t length) {
    int numbers[2] = {0, 0};
    size_t at = 0;
    for (size_t i = 0; i + 1 < length; i++) {
        char c = sequence[i];
        if (c >= '0' && c <= '9') {
            if (at < 2 && numbers[at] < 1000) numbers[at] = numbers[at] * 10 + (c - '0');
        } else if (c == ';') {
            at++;
        } else {
            return KEY_NONE;
        }
    }
    bool by_word = numbers[1] > 0 && ((numbers[1] - 1) & (2 | 4)) != 0;  // Alt or Ctrl
    switch (sequence[length - 1]) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return by_word ? KEY_WORD_RIGHT : KEY_RIGHT;
        case 'D': return by_word ? KEY_WORD_LEFT : KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        case '~': break;
        default: return KEY_NONE;
    }
    switch (numbers[0]) {
        case 1: case 7: return KEY_HOME;
        case 4: case 8: return KEY_END;
        case 3: return KEY_DELETE;
        case 200: return KEY_PASTE;
        default: return KEY_NONE;
    }
}

static int alt_key(char c) {
    switch (c) {
        case 'b': return KEY_WORD_LEFT;
        case 'f': return KEY_WORD_RIGHT;
        case 'd': return KEY_DELETE_WORD_RIGHT;
        case BACKSPACE: case CTRL('H'): return KEY_DELETE_WORD_LEFT;
        default: return KEY_NONE;
    }
}

// Put the bytes of a character that isn't valid UTF-8 as U+FFFD, so that the
// text always is.
static int text_key(KeyReader *keys) {
    uint32_t c;
    if (utf8_decode(keys->bytes, keys->length, &c) != keys->length) {
        memcpy(keys->bytes, REPLACEMENT, 3);
        keys->length = 3;
    }
    keys->wanted = 0;
    return KEY_TEXT;
}

// A paste with '\n' for each line break, which terminals send as CR, and U+FFFD
// for what isn't valid UTF-8.
static void clean_paste(UT_string *paste) {
    UT_string *raw;
    utstring_new(raw);
    utstring_concat(raw, paste);
    utstring_clear(paste);
    const char *bytes = utstring_body(raw);
    size_t length = utstring_len(raw);
    for (size_t i = 0; i < length;) {
        uint32_t c;
        size_t size = utf8_decode(bytes + i, length - i, &c);
        if (size == 0) {
            utstring_bincpy(paste, REPLACEMENT, 3);
            size = 1;
        } else if (c == '\r') {
            utstring_bincpy(paste, "\n", 1);
            if (i + 1 < length && bytes[i + 1] == '\n') size = 2;
        } else {
            utstring_bincpy(paste, bytes + i, size);
        }
        i += size;
    }
    utstring_free(raw);
}

// Take one byte. Returns the key it completes, or KEY_NONE. `*used` is false if
// the byte only showed that the character before it was cut short, and has to
// be given again.
static int read_key(KeyReader *keys, char byte, bool *used) {
    unsigned char b = (unsigned char)byte;
    *used = true;
    switch (keys->state) {
        case KEYS_PASTE: {
            utstring_bincpy(keys->paste, &byte, 1);
            size_t length = utstring_len(keys->paste), end = strlen(PASTE_END);
            if (length < end || memcmp(utstring_body(keys->paste) + length - end, PASTE_END, end) != 0) return KEY_NONE;
            keys->paste->i -= end;
            keys->state = KEYS_PLAIN;
            clean_paste(keys->paste);
            return KEY_PASTE;
        }
        case KEYS_ESCAPE:
            if (byte == ESCAPE) return KEY_NONE;  // a new start
            if (byte == '[' || byte == 'O') {
                keys->state = KEYS_SEQUENCE;
                keys->length = 0;
                return KEY_NONE;
            }
            keys->state = KEYS_PLAIN;
            // Esc, then a key such as Enter, or a letter that has no Alt meaning
            if ((b < 0x20 && byte != CTRL('H')) || b >= 0x80) break;
            return alt_key(byte);
        case KEYS_SEQUENCE:
            if (b < 0x20) {  // not part of any sequence: the key after a broken one
                keys->state = KEYS_PLAIN;
                break;
            }
            if (keys->length < sizeof keys->bytes) keys->bytes[keys->length++] = byte;
            if (b < 0x40 || b > 0x7E) return KEY_NONE;
            keys->state = KEYS_PLAIN;
            // One too long for `bytes` has lost its end, and is none we know
            if (keys->bytes[keys->length - 1] != byte) return KEY_NONE;
            if (sequence_key(keys->bytes, keys->length) != KEY_PASTE) return sequence_key(keys->bytes, keys->length);
            keys->state = KEYS_PASTE;
            utstring_clear(keys->paste);
            return KEY_NONE;
        case KEYS_PLAIN: break;
    }

    if (keys->wanted > 0) {
        if ((b & 0xC0) != 0x80) {
            *used = false;
            return text_key(keys);
        }
        keys->bytes[keys->length++] = byte;
        return keys->length == keys->wanted ? text_key(keys) : KEY_NONE;
    }
    if (byte == ESCAPE) {
        keys->state = KEYS_ESCAPE;
        return KEY_NONE;
    }
    if (b < 0x20 || b == BACKSPACE) return b;
    keys->bytes[0] = byte;
    keys->length = 1;
    keys->wanted = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
    return keys->wanted == 1 ? text_key(keys) : KEY_NONE;
}

// ---- characters ----

// What the cursor steps over at once: a character with everything that is drawn
// on top of it or joined to it.
typedef struct Cluster {
    size_t size;  // in bytes
    size_t width;  // columns; the most that any terminal gives it, if `varies`
    bool varies;  // terminals don't agree on the width (char_width.h)
} Cluster;

static bool is_flag_letter(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }

// Whether `c` belongs to the character before it.
static bool is_joined_to_previous(uint32_t c) {
    return char_width(c) == 0 || c == 0x200D || c == 0x20E3 || c == 0xFE0E || c == 0xFE0F ||
           (c >= 0x1F3FB && c <= 0x1F3FF) || (c >= 0xE0020 && c <= 0xE007F);
}

// The cluster at the start of `text`, which has at least one byte and is valid
// UTF-8.
static Cluster next_cluster(const char *text, size_t length) {
    Cluster cluster = {0, 0, false};
    uint32_t first = 0, previous = 0;
    while (cluster.size < length) {
        uint32_t c = 0;
        size_t size = utf8_decode(text + cluster.size, length - cluster.size, &c);
        if (size == 0) size = 1;  // can't happen: the text is kept valid
        if (cluster.size == 0) {
            first = c;
        } else if (char_is_unprintable(first) || char_is_unprintable(c) || c < 0x80) {
            break;
        } else if (!is_joined_to_previous(c) && previous != 0x200D &&
                   !(is_flag_letter(c) && is_flag_letter(first) && cluster.size == 4)) {
            break;
        }
        int width = char_is_unprintable(c) ? 1 : char_width(c);
        if (width == CHAR_WIDTH_VARIES) {
            cluster.varies = true;
            width = c >= 0x1F000 ? 2 : 1;
        }
        cluster.width += (size_t)width;
        cluster.size += size;
        previous = c;
    }
    return cluster;
}

static size_t cluster_after(const LineEditor *e, size_t at) {
    size_t length = utstring_len(e->text);
    return at < length ? at + next_cluster(utstring_body(e->text) + at, length - at).size : length;
}

// Clusters can only be told apart from the front.
static size_t cluster_before(const LineEditor *e, size_t at) {
    size_t start = at;
    while (start > 0 && utstring_body(e->text)[start - 1] != '\n') start--;
    if (start == at) return at > 0 ? at - 1 : 0;
    for (;;) {
        size_t next = cluster_after(e, start);
        if (next >= at) return start;
        start = next;
    }
}

// ---- moving and deleting ----

static size_t line_start(const LineEditor *e, size_t at) {
    while (at > 0 && utstring_body(e->text)[at - 1] != '\n') at--;
    return at;
}

static size_t line_end(const LineEditor *e, size_t at) {
    while (at < utstring_len(e->text) && utstring_body(e->text)[at] != '\n') at++;
    return at;
}

// Words are runs of letters, digits, `_` and everything outside ASCII, so
// `list-head` is two.
static bool is_word_at(const LineEditor *e, size_t at) {
    unsigned char c = (unsigned char)utstring_body(e->text)[at];
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static size_t word_before(const LineEditor *e, size_t at) {
    while (at > 0 && !is_word_at(e, at - 1)) at--;
    while (at > 0 && is_word_at(e, at - 1)) at--;
    return at;
}

static size_t word_after(const LineEditor *e, size_t at) {
    size_t length = utstring_len(e->text);
    while (at < length && !is_word_at(e, at)) at++;
    while (at < length && is_word_at(e, at)) at++;
    return at;
}

// Delete from `from` to `to`, and put the cursor there.
static void delete_range(LineEditor *e, size_t from, size_t to) {
    char *body = utstring_body(e->text);
    memmove(body + from, body + to, utstring_len(e->text) - to + 1);  // and its final NUL
    e->text->i -= to - from;
    e->cursor = from;
}

static void insert(LineEditor *e, const char *bytes, size_t length) {
    size_t after = utstring_len(e->text) - e->cursor;
    utstring_bincpy(e->text, bytes, length);  // make room
    char *at = utstring_body(e->text) + e->cursor;
    memmove(at + length, at, after);
    memcpy(at, bytes, length);
    e->cursor += length;
}

// Move `lines` (1 or -1) lines down in a text of several, to the same character
// of the line if it has one. Returns false if there is no such line.
static bool move_lines(LineEditor *e, int lines) {
    size_t start = line_start(e, e->cursor), end = line_end(e, e->cursor);
    if (lines < 0 ? start == 0 : end == utstring_len(e->text)) return false;
    size_t column = 0;
    for (size_t at = start; at < e->cursor; at = cluster_after(e, at)) column++;
    size_t target = lines < 0 ? line_start(e, start - 1) : end + 1;
    size_t target_end = line_end(e, target);
    while (column-- > 0 && target < target_end) target = cluster_after(e, target);
    e->cursor = target;
    return true;
}

// ---- history ----

void line_editor_add_history(LineEditor *e, const char *text, size_t length) {
    size_t drop = 0;
    while (drop < e->history_count &&
           !(e->history[drop].length == length && memcmp(e->history[drop].text, text, length) == 0)) {
        drop++;
    }
    if (drop == e->history_count && e->history_count == HISTORY_MAX) drop = 0;
    if (drop < e->history_count) {
        free(e->history[drop].text);
        e->history_count--;
        memmove(&e->history[drop], &e->history[drop + 1], (e->history_count - drop) * sizeof e->history[0]);
    }
    char *copy = malloc(length + 1);
    if (copy == NULL) lyra_out_of_memory("adding to the history");
    memcpy(copy, text, length);
    copy[length] = '\0';
    e->history[e->history_count++] = (HistoryEntry){copy, length};
    e->history_at = e->history_count;
}

// Show entry `at`, or the new line at history_count.
static void show_entry(LineEditor *e, size_t at) {
    if (e->history_at == e->history_count) string_set(e->draft, utstring_body(e->text), utstring_len(e->text));
    if (at == e->history_count) {
        string_set(e->text, utstring_body(e->draft), utstring_len(e->draft));
    } else {
        string_set(e->text, e->history[at].text, e->history[at].length);
    }
    e->history_at = at;
    e->cursor = utstring_len(e->text);
}

// ---- Ctrl-R ----

static void start_search(LineEditor *e) {
    e->searching = true;
    e->search_failed = false;
    utstring_clear(e->query);
    string_set(e->before_search, utstring_body(e->text), utstring_len(e->text));
    e->cursor_before_search = e->cursor;
    e->history_before_search = e->history_at;
}

// Show the newest entry before `from` that contains the query, with the cursor
// on the last place it does.
static void search(LineEditor *e, size_t from) {
    size_t size = utstring_len(e->query);
    e->search_failed = false;
    if (size == 0) return;
    for (size_t i = from; i-- > 0;) {
        const HistoryEntry *entry = &e->history[i];
        for (size_t at = entry->length >= size ? entry->length - size + 1 : 0; at-- > 0;) {
            if (memcmp(entry->text + at, utstring_body(e->query), size) == 0) {
                show_entry(e, i);
                e->cursor = at;
                return;
            }
        }
    }
    e->search_failed = true;
}

static void cancel_search(LineEditor *e) {
    e->searching = false;
    e->history_at = e->history_before_search;
    string_set(e->text, utstring_body(e->before_search), utstring_len(e->before_search));
    e->cursor = e->cursor_before_search;
}

// Take a key while searching. Returns false if the key ends the search, keeping
// the entry it found, and is then to be handled as usual.
static bool search_key(LineEditor *e, int key) {
    size_t newest = e->history_count;
    size_t shown = e->history_at < newest ? e->history_at : newest;
    switch (key) {
        case CTRL('Z'): return false;  // and go on searching afterwards
        case CTRL('C'): case CTRL('G'): cancel_search(e); return true;
        case CTRL('R'): search(e, shown); return true;
        case KEY_TEXT:
            utstring_bincpy(e->query, e->keys.bytes, e->keys.length);
            search(e, shown < newest ? shown + 1 : newest);  // the entry shown may still match
            return true;
        case KEY_PASTE:
            if (memchr(utstring_body(e->keys.paste), '\n', utstring_len(e->keys.paste))) break;
            utstring_concat(e->query, e->keys.paste);
            search(e, shown < newest ? shown + 1 : newest);
            return true;
        case BACKSPACE: case CTRL('H'): {
            size_t length = utstring_len(e->query);
            while (length > 0 && (utstring_body(e->query)[--length] & 0xC0) == 0x80) {}
            e->query->i = length;
            utstring_body(e->query)[length] = '\0';
            search(e, newest);
            return true;
        }
        default: break;
    }
    e->searching = false;
    return false;
}

// ---- drawing ----

// The line as rows of the window, before it is known which of them to show.
typedef struct Drawing {
    UT_string *bytes;
    UT_array *rows;  // DrawnRow
    size_t columns;
    size_t cursor_row, cursor_column;
    size_t cursor_at;     // offset into `bytes`
    bool cursor_varies;   // a character before it, in its row, varies in width
} Drawing;

typedef struct DrawnRow {
    size_t start;  // offset into `bytes`
    size_t width;  // columns
    bool varies;
} DrawnRow;

static DrawnRow *last_row(Drawing *d) { return (DrawnRow *)utarray_back(d->rows); }

static void new_row(Drawing *d) {
    DrawnRow row = {utstring_len(d->bytes), 0, false};
    utarray_push_back(d->rows, &row);
}

static void place_cursor(Drawing *d) {
    d->cursor_row = utarray_len(d->rows) - 1;
    d->cursor_column = last_row(d)->width;
    d->cursor_at = utstring_len(d->bytes);
    d->cursor_varies = last_row(d)->varies;
}

// Draw `text`, starting further rows itself rather than have the terminal wrap,
// since terminals differ in the last column. A line after the first starts at
// column `indent`. `cursor` is the cursor's offset in `text`, or SIZE_MAX.
static void draw_text(Drawing *d, const char *text, size_t length, size_t cursor, size_t indent) {
    for (size_t i = 0; i < length;) {
        Cluster cluster = next_cluster(text + i, length - i);
        bool is_cursor_here = cursor >= i && cursor < i + cluster.size;
        const char *bytes = text + i;
        size_t size = cluster.size;
        unsigned char c = (unsigned char)text[i];
        uint32_t decoded;
        char caret[2];
        if (c == '\n') {
            if (is_cursor_here) place_cursor(d);
            new_row(d);
            for (size_t n = 0; n < indent; n++) utstring_bincpy(d->bytes, " ", 1);
            last_row(d)->width = indent;
            i++;
            continue;
        }
        if (c == '\t') {
            size_t column = last_row(d)->width < d->columns ? last_row(d)->width : 0;
            cluster.width = TAB_COLUMNS - column % TAB_COLUMNS;
            if (cluster.width > d->columns - column) cluster.width = d->columns - column;
            bytes = "        ";
            size = cluster.width;
        } else if (c < 0x20 || c == 0x7F) {
            caret[0] = '^';
            caret[1] = (char)(c ^ 0x40);
            bytes = caret;
            size = cluster.width = 2;
        } else if (utf8_decode(text + i, length - i, &decoded) == 0 || char_is_unprintable(decoded)) {
            bytes = REPLACEMENT;
            size = 3;
        }
        if (last_row(d)->width > 0 && last_row(d)->width + cluster.width > d->columns) new_row(d);
        if (is_cursor_here) place_cursor(d);
        utstring_bincpy(d->bytes, bytes, size);
        last_row(d)->width += cluster.width;
        if (cluster.varies) last_row(d)->varies = true;
        i += cluster.size;
    }
    if (cursor == length) {
        if (last_row(d)->width >= d->columns) new_row(d);  // where the next character will go
        place_cursor(d);
    }
}

static void write_text(LineEditor *e, const char *text) { utstring_bincpy(e->output, text, strlen(text)); }

// Move the cursor `count` rows or columns: 'A' is up, 'C' right.
static void write_move(LineEditor *e, size_t count, char direction) {
    if (count > 0) utstring_printf(e->output, "\x1b[%u%c", (unsigned)count, direction);
}

// Replace what is on the screen by the line as it is now, all in one write, so
// that it doesn't flicker. The parts of a line taller than the window scroll
// with the cursor, unless `whole`: then all of it is written, for good.
static void draw(LineEditor *e, bool whole) {
    static const UT_icd row_icd = {sizeof(DrawnRow), NULL, NULL, NULL};
    Drawing d = {.columns = e->columns};
    utstring_new(d.bytes);
    utarray_new(d.rows, &row_icd);
    new_row(&d);

    if (e->searching) {
        const char *label = e->search_failed ? "(failed reverse-i-search)`" : "(reverse-i-search)`";
        draw_text(&d, label, strlen(label), SIZE_MAX, 0);
        draw_text(&d, utstring_body(e->query), utstring_len(e->query), SIZE_MAX, 0);
        draw_text(&d, "': ", 3, SIZE_MAX, 0);
    } else {
        draw_text(&d, e->prompt, strlen(e->prompt), SIZE_MAX, 0);
    }
    // Lines after the first line up with it, if the prompt leaves enough room
    size_t indent = utarray_len(d.rows) == 1 && last_row(&d)->width <= e->columns / 2 ? last_row(&d)->width : 0;
    draw_text(&d, utstring_body(e->text), utstring_len(e->text), e->cursor, indent);

    size_t count = utarray_len(d.rows), shown = count;
    if (whole || count <= e->rows) {
        e->first_row = 0;
    } else {
        shown = e->rows;
        if (e->first_row > count - shown) e->first_row = count - shown;
        if (e->first_row > d.cursor_row) e->first_row = d.cursor_row;
        if (e->first_row + shown <= d.cursor_row) e->first_row = d.cursor_row - shown + 1;
    }

    write_text(e, "\x1b[?25l");  // hide the cursor meanwhile
    write_move(e, e->cursor_row, 'A');
    write_text(e, "\r\x1b[J");
    utarray_clear(e->row_widths);
    for (size_t i = e->first_row; i < e->first_row + shown; i++) {
        const DrawnRow *row = (const DrawnRow *)utarray_eltptr(d.rows, i);
        size_t end = i + 1 < count ? row[1].start : utstring_len(d.bytes);
        if (i > e->first_row) write_text(e, "\r\n");
        utstring_bincpy(e->output, utstring_body(d.bytes) + row->start, end - row->start);
        utarray_push_back(e->row_widths, &row->width);
    }
    e->cursor_row = d.cursor_row - e->first_row;
    e->cursor_column = d.cursor_column < e->columns ? d.cursor_column : e->columns - 1;
    write_move(e, shown - 1 - e->cursor_row, 'A');
    write_text(e, "\r");
    if (d.cursor_varies) {
        // Only the terminal knows how wide this is, so let it get there itself
        size_t start = ((const DrawnRow *)utarray_eltptr(d.rows, d.cursor_row))->start;
        utstring_bincpy(e->output, utstring_body(d.bytes) + start, d.cursor_at - start);
    } else {
        write_move(e, e->cursor_column, 'C');
    }
    write_text(e, "\x1b[?25h");
    utstring_free(d.bytes);
    utarray_free(d.rows);
}

// Leave the line on the screen, whole, with the cursor after its end.
static void finish(LineEditor *e, const char *end) {
    e->searching = false;
    e->cursor = utstring_len(e->text);
    draw(e, true);
    write_text(e, end);
}

static void set_size(LineEditor *e, size_t columns, size_t rows) {
    e->columns = columns > 0 ? columns : 1;
    e->rows = rows > 0 ? rows : 1;
}

// ---- what keys do ----

static EditorStatus handle_key(LineEditor *e, int key) {
    if (e->searching && search_key(e, key)) return EDITOR_READING;
    size_t at = e->cursor;
    switch (key) {
        case KEY_TEXT: insert(e, e->keys.bytes, e->keys.length); break;
        case KEY_PASTE: insert(e, utstring_body(e->keys.paste), utstring_len(e->keys.paste)); break;
        case CTRL('I'): insert(e, "\t", 1); break;

        // Enter typed while no line was being read arrives as Ctrl-J
        case CTRL('M'): case CTRL('J'): finish(e, "\r\n"); return EDITOR_LINE;
        case CTRL('C'): finish(e, "^C\r\n"); return EDITOR_ABANDONED;
        case CTRL('D'):
            if (utstring_len(e->text) == 0) {
                finish(e, "");
                return EDITOR_END;
            }
            delete_range(e, at, cluster_after(e, at));
            break;
        case CTRL('Z'): return EDITOR_SUSPENDED;

        case KEY_LEFT: case CTRL('B'): e->cursor = cluster_before(e, at); break;
        case KEY_RIGHT: case CTRL('F'): e->cursor = cluster_after(e, at); break;
        case KEY_WORD_LEFT: e->cursor = word_before(e, at); break;
        case KEY_WORD_RIGHT: e->cursor = word_after(e, at); break;
        case KEY_HOME: case CTRL('A'): e->cursor = line_start(e, at); break;
        case KEY_END: case CTRL('E'): e->cursor = line_end(e, at); break;

        case BACKSPACE: case CTRL('H'): delete_range(e, cluster_before(e, at), at); break;
        case KEY_DELETE: delete_range(e, at, cluster_after(e, at)); break;
        case KEY_DELETE_WORD_LEFT: case CTRL('W'): delete_range(e, word_before(e, at), at); break;
        case KEY_DELETE_WORD_RIGHT: delete_range(e, at, word_after(e, at)); break;
        case CTRL('U'): delete_range(e, line_start(e, at), at); break;
        case CTRL('K'): delete_range(e, at, line_end(e, at)); break;

        case KEY_UP:
            if (!move_lines(e, -1) && e->history_at > 0) show_entry(e, e->history_at - 1);
            break;
        case KEY_DOWN:
            if (!move_lines(e, 1) && e->history_at < e->history_count) show_entry(e, e->history_at + 1);
            break;
        case CTRL('R'): start_search(e); break;
        default: break;
    }
    return EDITOR_READING;
}

// Handle the input there is, up to the end of the line, and draw the result.
static EditorStatus handle_input(LineEditor *e) {
    EditorStatus status = EDITOR_READING;
    while (status == EDITOR_READING && e->input_used < utstring_len(e->input)) {
        bool used;
        int key = read_key(&e->keys, utstring_body(e->input)[e->input_used], &used);
        if (used) e->input_used++;
        if (key != KEY_NONE) status = handle_key(e, key);
    }
    if (e->input_used == utstring_len(e->input)) {
        utstring_clear(e->input);
        e->input_used = 0;
    }
    if (status == EDITOR_READING) {
        draw(e, false);
    } else if (status == EDITOR_SUSPENDED) {
        draw(e, false);
        // What the shell prints goes below
        for (size_t i = e->cursor_row; i < utarray_len(e->row_widths); i++) write_text(e, "\r\n");
    }
    return status;
}

EditorStatus line_editor_start(LineEditor *e, const char *prompt, size_t columns, size_t rows) {
    size_t size = strlen(prompt) + 1;
    char *copy = malloc(size);
    if (copy == NULL) lyra_out_of_memory("creating the prompt");
    memcpy(copy, prompt, size);
    free(e->prompt);
    e->prompt = copy;
    utstring_clear(e->text);
    e->cursor = 0;
    e->history_at = e->history_count;
    e->searching = false;
    e->first_row = 0;
    return line_editor_resume(e, columns, rows);
}

EditorStatus line_editor_input(LineEditor *e, const char *bytes, size_t length) {
    utstring_bincpy(e->input, bytes, length);
    return handle_input(e);
}

void line_editor_resize(LineEditor *e, size_t columns, size_t rows) {
    // Most terminals wrap the rows that no longer fit, and that moves the cursor
    // down from the first one
    set_size(e, columns, rows);
    size_t row = e->cursor_column / e->columns;
    for (size_t i = 0; i < e->cursor_row; i++) {
        size_t width = *(const size_t *)utarray_eltptr(e->row_widths, i);
        row += width > e->columns ? (width + e->columns - 1) / e->columns : 1;
    }
    e->cursor_row = row < e->rows ? row : e->rows - 1;
    draw(e, false);
}

EditorStatus line_editor_resume(LineEditor *e, size_t columns, size_t rows) {
    set_size(e, columns, rows);
    e->cursor_row = 0;
    return handle_input(e);
}
