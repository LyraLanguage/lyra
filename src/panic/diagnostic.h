#pragma once

// A diagnostic: one error as data, whoever found it (#106). The parser fills
// one in and returns it (reader/parser.h); a panic fills in the one in its
// ExecContext (panic.h). Neither prints: diagnostic_report is the one place
// that turns an error into text, as
//
//     shapes.lyra:41:3: panic: / expects numbers, but got "two"
//         (/ x "two")
//         ^^^^^^^^^^^
//       in expansion of `area` at shapes.lyra:50:1
//       hint: ...
//
// The first line follows the GNU convention, so editors and terminals can
// jump to it. Without a known position it starts at the category.
//
// Everything is in fixed buffers, truncated if it doesn't fit: a panic must
// be able to fill one in without allocating. A Diagnostic is therefore over
// 5 KiB, too big for a local of a function that recurses with the program;
// such code parses into panic_diagnostic() (panic.h).

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "types/srcpos.h"

#if defined(__GNUC__) || defined(__clang__)
#define LYRA_PRINTF_FORMAT(fmt_idx, args_idx) __attribute__((format(printf, fmt_idx, args_idx)))
#else
#define LYRA_PRINTF_FORMAT(fmt_idx, args_idx)
#endif

// The word before the message.
typedef enum DiagnosticCategory {
    DIAGNOSTIC_PANIC,         // "panic"
    DIAGNOSTIC_SYNTAX_ERROR,  // "syntax error"
    DIAGNOSTIC_PARSE_ERROR    // "parse error": valid syntax past a limit of the parser
} DiagnosticCategory;

#define DIAGNOSTIC_MESSAGE_MAX 1024
#define DIAGNOSTIC_HINT_MAX 512
#define DIAGNOSTIC_EXCERPT_MAX 512
#define DIAGNOSTIC_NOTES_MAX 72
#define DIAGNOSTIC_NOTE_TEXT_MAX 2048

// A further line about the error: "<text>", then " at <where>" if `at` is known.
typedef struct DiagnosticNote {
    SrcLoc at;
    uint16_t text;  // offset into Diagnostic.note_text
} DiagnosticNote;

// A change to the source that would repair the error, for `lyra fix` (#428):
// its edits belong together. Nothing makes one yet.
typedef struct DiagnosticEdit {
    uint16_t source;
    size_t line, column;          // where the replaced text starts...
    size_t end_line, end_column;  // ...and the position just past it
    const char *text;             // what replaces it
} DiagnosticEdit;

typedef struct DiagnosticFix {
    const char *label;
    bool safe;  // the only possible repair, so it can be applied unasked
    const DiagnosticEdit *edits;
    size_t edit_count;
} DiagnosticFix;

typedef struct Diagnostic {
    DiagnosticCategory category;
    // A stable name for the error, e.g. "unclosed-paren", for tests and tools;
    // never printed. NULL if it has none (panics don't yet).
    const char *kind;
    // One line, without its position: message_length bytes, which may contain
    // NULs (a `(panic ...)` message is the program's own bytes), then a NUL.
    char message[DIAGNOSTIC_MESSAGE_MAX];
    size_t message_length;
    // Where: line and column count from 1, columns in bytes; line 0 if unknown.
    uint16_t source;  // types/srcpos.h
    size_t line, column;
    size_t end_line, end_column;  // just past the end; end_line 0 if unknown
    // The line it is on, as it is shown, "" if the text isn't known, and the
    // columns of it to underline, none if the width is 0 (diagnostic_set_excerpt)
    char excerpt[DIAGNOSTIC_EXCERPT_MAX];
    size_t underline_start, underline_width;
    char hint[DIAGNOSTIC_HINT_MAX];  // what to do about it, "" if none
    DiagnosticNote notes[DIAGNOSTIC_NOTES_MAX];
    size_t note_count;
    char note_text[DIAGNOSTIC_NOTE_TEXT_MAX];  // the notes' texts, each ending in a NUL
    size_t note_text_length;
    const DiagnosticFix *fixes;  // usually none
    size_t fix_count;
} Diagnostic;

// Make `d` an error of `category` with no position, hint, notes or fixes. The
// message is left alone, since what replaces it may be made from it.
void diagnostic_reset(Diagnostic *d, DiagnosticCategory category);

void diagnostic_set_message(Diagnostic *d, const char *fmt, ...) LYRA_PRINTF_FORMAT(2, 3);
void diagnostic_vset_message(Diagnostic *d, const char *fmt, va_list args);
void diagnostic_set_message_bytes(Diagnostic *d, const char *bytes, size_t length);
void diagnostic_set_hint(Diagnostic *d, const char *fmt, ...) LYRA_PRINTF_FORMAT(2, 3);

// Show the line of `text` that `d` is on, with `underline` bytes of it
// underlined from its column on: at least one column, and never past the end of
// the line. The first line of `text` has the number `first_line`. Without
// indentation, with nothing underlined if where the spot is depends on the
// terminal (types/char_width.h), with what a terminal can't print as U+FFFD, and cut around the
// spot if it is long. No excerpt if the position isn't in `text`.
void diagnostic_set_excerpt(Diagnostic *d, const char *text, size_t length, size_t first_line, size_t underline);

// Where the byte at `line`/`column` is in `text`, whose first line has the
// number `first_line`; false if there is no such place. Lines and columns count
// as the reader's do (reader/parser.h).
bool source_find(const char *text, size_t length, size_t first_line, size_t line, size_t column, size_t *offset);

// false, and no note, past DIAGNOSTIC_NOTES_MAX or if its text doesn't fit.
bool diagnostic_add_note(Diagnostic *d, SrcLoc at, const char *fmt, ...) LYRA_PRINTF_FORMAT(3, 4);
const char *diagnostic_note_text(const Diagnostic *d, size_t i);

// One note "<verb> `m` at <call site>" for macro expansion `id`, then "in
// expansion of" for each expansion around it. After 32 notes, or when no more
// fit, the rest are counted: "... and N more expansions", or "at least N" if the chain was cut
// at SRCPOS_EXPANSION_DEPTH_MAX. Nothing for id 0.
void diagnostic_add_expansions(Diagnostic *d, uint32_t id, const char *verb);

const char *diagnostic_category_name(DiagnosticCategory category);

// Print `d` to stderr. Flushes stdout first, so it lands after any output the
// program produced.
void diagnostic_report(const Diagnostic *d);
