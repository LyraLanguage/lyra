#include "cli/input.h"
#include <stdio.h>
#include "platform/platform_console.h"
#include "platform/platform_terminal.h"

void line_reader_init(LineReader *reader) {
    *reader = (LineReader){NULL, false};
    if (platform_input_is_terminal()) {
        reader->editor = line_editor_new();
    } else {
        platform_input_use_binary();
    }
}

void line_reader_free(LineReader *reader) {
    line_editor_free(reader->editor);
    reader->editor = NULL;
}

// Read a line of piped input, which may hold any byte. The last one needs no
// line break (#452).
static ReadResult read_plain_line(LineReader *reader, UT_string *line) {
    // Whoever feeds us may be waiting for the last answer before it goes on
    fflush(stdout);
    for (;;) {
        int c = getc(stdin);
        if (c == EOF && ferror(stdin)) return READ_FAILED;  // `line` may be cut short
        if (c == EOF) return utstring_len(line) > 0 ? READ_LINE : READ_END;
        // A line ends at LF, CR or CRLF, as the parser counts them. CR ends it
        // at once: waiting to see whether LF follows could wait forever.
        bool second_half = c == '\n' && reader->after_cr;
        reader->after_cr = c == '\r';
        if (second_half) continue;
        if (c == '\n' || c == '\r') return READ_LINE;
        char byte = (char)c;
        // Doubled, since utstring grows by what is asked for: two bytes here
        if (line->n - line->i < 2) utstring_reserve(line, line->n);
        utstring_bincpy(line, &byte, 1);
    }
}

// Read a line in the editor. The terminal is raw only meanwhile, so a program
// that runs in between prints, and is stopped by Ctrl-C, as usual.
static ReadResult read_edited_line(LineEditor *editor, const char *prompt, UT_string *line) {
    size_t columns, rows;
    platform_terminal_size(&columns, &rows);
    EditorStatus status = line_editor_start(editor, prompt, columns, rows);
    for (;;) {
        UT_string *output = line_editor_output(editor);
        platform_terminal_write(utstring_body(output), utstring_len(output));
        utstring_clear(output);
        if (status == EDITOR_SUSPENDED) {
            platform_terminal_suspend();
            platform_terminal_size(&columns, &rows);
            status = line_editor_resume(editor, columns, rows);
            continue;
        }
        if (status != EDITOR_READING) break;

        char bytes[PLATFORM_TERMINAL_READ_SIZE];
        size_t length;
        TerminalEvent event = platform_terminal_read(bytes, sizeof bytes, &length);
        if (event == TERMINAL_ENDED) return READ_END;
        if (event == TERMINAL_INPUT) {
            status = line_editor_input(editor, bytes, length);
        } else {
            platform_terminal_size(&columns, &rows);
            if (event == TERMINAL_RESIZED) {
                line_editor_resize(editor, columns, rows);
            } else {
                status = line_editor_resume(editor, columns, rows);
            }
        }
    }
    if (status == EDITOR_ABANDONED) return READ_ABANDONED;
    if (status == EDITOR_END) return READ_END;
    utstring_concat(line, line_editor_text(editor));
    return READ_LINE;
}

ReadResult line_reader_next(LineReader *reader, const char *prompt, UT_string *line) {
    utstring_clear(line);
    if (reader->editor == NULL) return read_plain_line(reader, line);
    if (!platform_terminal_start()) {
        // A terminal that can't be drawn on, or output that goes elsewhere
        fputs(prompt, stdout);
        return read_plain_line(reader, line);
    }
    ReadResult result = read_edited_line(reader->editor, prompt, line);
    platform_terminal_stop();
    return result;
}
