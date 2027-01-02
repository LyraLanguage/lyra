#pragma once

#include <stdbool.h>

// Makes the terminal decode Lyra's output as UTF-8, hiding the Win32 vs POSIX
// difference (as platform_args.h does). Lyra always writes UTF-8 bytes, but a
// Windows console decodes them with its output code page (437 or similar by
// default), so non-ASCII text shows as mojibake. On Windows this sets the
// console output code page to UTF-8 and puts the original one back on: return
// from main, exit (including a panic's lyra_exit; via atexit), and Ctrl-C,
// Ctrl-Break or closing the window (via a console control handler). It is not
// restored on abort or an out-of-memory kill. Elsewhere it does nothing.
//
// Returns true if the code page is now UTF-8 because of this call. False if
// there is nothing to do (not Windows, no console attached, already UTF-8) or
// the call failed; output is then left as it was. Safe to call more than once.
bool platform_console_use_utf8(void);

// Restores the code page saved by platform_console_use_utf8, if it changed
// one. Registered with atexit by platform_console_use_utf8; exposed for tests.
void platform_console_restore(void);

// Keeps abort() from waiting on a message box: a Windows Debug build opens one
// after writing its own "abort() has been called" notice, so a process that ran
// out of memory would hang, still holding it (#394). The process still aborts.
// Does nothing elsewhere.
void platform_no_abort_dialog(void);

// Whether standard input is a terminal someone types at. On Windows that is a
// console: `NUL` is not one, though the C library's isatty says so.
bool platform_input_is_terminal(void);

// Hands standard input over byte for byte. Text mode on Windows would
// translate CRLF and end the input at a Ctrl-Z byte. Does nothing elsewhere.
void platform_input_use_binary(void);
