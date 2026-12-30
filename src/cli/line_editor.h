#pragma once

// The line editor of the REPL's prompt. It knows nothing about the system: it
// is given the bytes a terminal sends (UTF-8 text and escape sequences) and
// says what to write back, so that it can be tested with scripted keys. The
// loop between it and the terminal is in cli/input.c.
//
//     status = line_editor_start(editor, "> ", columns, rows);
//     while (status == EDITOR_READING) {
//         write line_editor_output(editor), read some bytes
//         status = line_editor_input(editor, bytes, length);
//     }
//     write line_editor_output(editor), use line_editor_text(editor)
//
// Input after the end of a line is kept for the next line_editor_start.

#include <stdbool.h>
#include <stddef.h>
#include <utstring.h>

typedef struct LineEditor LineEditor;

typedef enum EditorStatus {
    EDITOR_READING,    // give it more input
    EDITOR_LINE,       // Enter: line_editor_text is what was typed
    EDITOR_ABANDONED,  // Ctrl-C
    EDITOR_END,        // Ctrl-D on an empty line
    EDITOR_SUSPENDED   // Ctrl-Z: stop the program, then line_editor_resume
} EditorStatus;

LineEditor *line_editor_new(void);
void line_editor_free(LineEditor *editor);

// Start a line on an empty row of a window of `columns` by `rows`. `prompt` is
// copied.
EditorStatus line_editor_start(LineEditor *editor, const char *prompt, size_t columns, size_t rows);

// Take bytes from the terminal. A key or a paste may be split anywhere.
EditorStatus line_editor_input(LineEditor *editor, const char *bytes, size_t length);

// The window has a new size: draw the line again.
void line_editor_resize(LineEditor *editor, size_t columns, size_t rows);

// The program goes on after it was stopped: draw the line again, on an empty
// row, and go on with input that came after the Ctrl-Z.
EditorStatus line_editor_resume(LineEditor *editor, size_t columns, size_t rows);

// The line, as UTF-8; the lines of a paste are separated by '\n'. It may hold a
// NUL (from a paste). Good until the next line_editor_start.
const UT_string *line_editor_text(const LineEditor *editor);

// What to write to the terminal. The caller clears it once written.
UT_string *line_editor_output(LineEditor *editor);

// Keep `text` for the arrow keys and Ctrl-R, as the newest entry. An equal
// older one is dropped, and so is the oldest of more than 800.
void line_editor_add_history(LineEditor *editor, const char *text, size_t length);
