#pragma once

#include <stdbool.h>

// Makes the terminal decode Lyra's output as UTF-8, hiding the Win32 vs POSIX
// difference (as platform_args.h does). Lyra always writes UTF-8 bytes, but a
// Windows console decodes them with its output code page (437 or similar by
// default), so non-ASCII text shows as mojibake. On Windows this sets the
// console output code page to UTF-8 and registers an atexit handler that puts
// the original one back, so every exit path (return from main, exit, a panic's
// lyra_exit) restores it. Elsewhere it does nothing.
//
// Returns true if the code page is now UTF-8 because of this call. False if
// there is nothing to do (not Windows, no console attached, already UTF-8) or
// the call failed; output is then left as it was. Safe to call more than once.
bool platform_console_use_utf8(void);

// Restores the code page saved by platform_console_use_utf8, if it changed
// one. Registered with atexit by platform_console_use_utf8; exposed for tests.
void platform_console_restore(void);
