#pragma once

// The terminal, as the line editor needs it: keys as they are pressed, sent as
// the bytes a Unix terminal sends (UTF-8 and escape sequences), on Windows too.
// Between platform_terminal_start and _stop the terminal's settings are changed
// ("raw mode"). They are put back on every way out of the process that can be
// caught: exit, abort (out of memory) and signals.

#include <stdbool.h>
#include <stddef.h>

// Give any buffer for platform_terminal_read at least this many bytes.
#define PLATFORM_TERMINAL_READ_SIZE 1024

typedef enum TerminalEvent {
    TERMINAL_INPUT,    // bytes were read
    TERMINAL_RESIZED,  // the window may have a new size
    TERMINAL_RESUMED,  // the process was stopped and goes on
    TERMINAL_ENDED     // the terminal is gone
} TerminalEvent;

// Take over the terminal, with pasted text marked ("bracketed paste"). Flushes
// stdout first. Returns false, changing nothing, if standard input and output
// aren't both a terminal that understands escape sequences.
bool platform_terminal_start(void);
void platform_terminal_stop(void);

// Stop the process, as Ctrl-Z does outside raw mode, until the shell resumes
// it. A request to stop from elsewhere (SIGTSTP) is read as a Ctrl-Z. Windows
// has no such thing: Ctrl-Z is never read there, and this does nothing.
void platform_terminal_suspend(void);

// Wait for something to happen. `*length` is set for TERMINAL_INPUT.
TerminalEvent platform_terminal_read(char *buffer, size_t size, size_t *length);

// `bytes` is whole UTF-8 characters.
void platform_terminal_write(const char *bytes, size_t length);

// The window, in characters.
void platform_terminal_size(size_t *columns, size_t *rows);
