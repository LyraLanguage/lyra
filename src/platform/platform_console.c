#define _POSIX_C_SOURCE 200809L
#include "platform/platform_console.h"

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>

static UINT saved_output_cp = 0;  // 0: nothing to restore

// Ctrl-C, Ctrl-Break and closing the window end the process without running
// atexit handlers. Restore, then return FALSE so default handling continues.
static BOOL WINAPI ctrl_handler(DWORD type) {
    (void)type;
    platform_console_restore();
    return FALSE;
}

bool platform_console_use_utf8(void) {
    if (saved_output_cp != 0) return true;  // already done
    // 0 means no console is attached (e.g. a CI runner); nothing to configure.
    UINT original = GetConsoleOutputCP();
    if (original == 0 || original == CP_UTF8) return false;
    if (!SetConsoleOutputCP(CP_UTF8)) return false;
    saved_output_cp = original;
    atexit(platform_console_restore);
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    return true;
}

void platform_console_restore(void) {
    if (saved_output_cp == 0) return;
    SetConsoleOutputCP(saved_output_cp);
    saved_output_cp = 0;
}

void platform_no_abort_dialog(void) {
#ifdef _MSC_VER
    _set_abort_behavior(0, _WRITE_ABORT_MSG);
#endif
}

bool platform_input_is_terminal(void) {
    DWORD mode;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
}

void platform_input_use_binary(void) { _setmode(_fileno(stdin), _O_BINARY); }

#else
#include <unistd.h>

bool platform_console_use_utf8(void) { return false; }
void platform_console_restore(void) {}
void platform_no_abort_dialog(void) {}
bool platform_input_is_terminal(void) { return isatty(STDIN_FILENO) != 0; }
void platform_input_use_binary(void) {}

#endif
