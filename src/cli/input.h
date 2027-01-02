#pragma once

// The lines the REPL reads: typed at a prompt, or piped in.

#include <stdbool.h>
#include <utstring.h>
#include "cli/line_editor.h"

typedef enum ReadResult {
    READ_LINE,
    READ_ABANDONED,  // Ctrl-C at the prompt: drop the entry
    READ_END,        // the end of the input, or Ctrl-D at the prompt
    READ_FAILED      // the input can't be read
} ReadResult;

typedef struct LineReader {
    LineEditor *editor;  // NULL if the input isn't a terminal
    bool after_cr;       // the last byte read was a CR
} LineReader;

void line_reader_init(LineReader *reader);
void line_reader_free(LineReader *reader);

// Read a line into `line` (cleared first), without its line break. The prompt
// is shown only at a terminal.
ReadResult line_reader_next(LineReader *reader, const char *prompt, UT_string *line);
