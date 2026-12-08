#include "platform_console.h"

#ifdef _WIN32
#include <windows.h>
#include <stdlib.h>

static UINT saved_output_cp = 0;  // 0: nothing to restore

bool platform_console_use_utf8(void) {
    if (saved_output_cp != 0) return true;  // already done
    // 0 means no console is attached (e.g. a CI runner); nothing to configure.
    UINT original = GetConsoleOutputCP();
    if (original == 0 || original == CP_UTF8) return false;
    if (!SetConsoleOutputCP(CP_UTF8)) return false;
    saved_output_cp = original;
    atexit(platform_console_restore);
    return true;
}

void platform_console_restore(void) {
    if (saved_output_cp == 0) return;
    SetConsoleOutputCP(saved_output_cp);
    saved_output_cp = 0;
}

#else

bool platform_console_use_utf8(void) { return false; }
void platform_console_restore(void) {}

#endif
