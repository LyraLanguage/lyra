#include "platform/platform_terminal.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PASTE_MARKS_ON "\x1b[?2004h"
#define PASTE_MARKS_OFF "\x1b[?2004l"

static volatile sig_atomic_t active = 0;  // between start and stop

#ifdef _WIN32
#include <windows.h>

static HANDLE input, output;
static DWORD saved_input_mode, saved_output_mode;

void platform_terminal_write(const char *bytes, size_t length) {
    // As UTF-16, so that the console's code page doesn't matter. In pieces,
    // since old consoles limit one write.
    while (length > 0) {
        WCHAR wide[4096];
        size_t size = length < 4096 ? length : 4096;
        while (size < length && size > 1 && ((unsigned char)bytes[size] & 0xC0) == 0x80) size--;
        int count = MultiByteToWideChar(CP_UTF8, 0, bytes, (int)size, wide, 4096);
        DWORD written;
        if (!WriteConsoleW(output, wide, (DWORD)count, &written, NULL)) return;
        bytes += size;
        length -= size;
    }
}

void platform_terminal_stop(void) {
    if (!active) return;
    active = 0;
    platform_terminal_write(PASTE_MARKS_OFF, strlen(PASTE_MARKS_OFF));
    SetConsoleMode(output, saved_output_mode);
    SetConsoleMode(input, saved_input_mode);
}

// Ctrl-Break and closing the window
static BOOL WINAPI on_console_event(DWORD type) {
    (void)type;
    platform_terminal_stop();
    return FALSE;  // go on to end the process
}

static void on_abort(int signal_number) {
    (void)signal_number;
    platform_terminal_stop();
}

bool platform_terminal_start(void) {
    if (active) return true;
    input = GetStdHandle(STD_INPUT_HANDLE);
    output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!GetConsoleMode(input, &saved_input_mode) || !GetConsoleMode(output, &saved_output_mode)) return false;
    fflush(stdout);
    if (!SetConsoleMode(output, saved_output_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT |
                                    ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
        return false;  // Windows before 10
    }
    // Keep selecting with the mouse as it is. Without ENABLE_PROCESSED_INPUT,
    // Ctrl-C is a key.
    DWORD kept = saved_input_mode & (ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE | ENABLE_INSERT_MODE);
    if (!SetConsoleMode(input, kept | ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT)) {
        SetConsoleMode(output, saved_output_mode);
        return false;
    }
    static bool registered = false;
    if (!registered) {
        registered = true;
        atexit(platform_terminal_stop);
        SetConsoleCtrlHandler(on_console_event, TRUE);
        signal(SIGABRT, on_abort);
    }
    active = 1;
    platform_terminal_write(PASTE_MARKS_ON, strlen(PASTE_MARKS_ON));
    return true;
}

void platform_terminal_suspend(void) {}

// Append the UTF-16 unit `unit` as UTF-8. The first half of a pair, for a
// character outside the BMP, waits for the second, which is an event of its own.
static size_t append_unit(char *buffer, WCHAR unit) {
    static WCHAR first_half = 0;
    WCHAR wide[2] = {unit, 0};
    int count = 1;
    if (IS_HIGH_SURROGATE(unit)) {
        first_half = unit;
        return 0;
    }
    if (IS_LOW_SURROGATE(unit) && first_half != 0) {
        wide[0] = first_half;
        wide[1] = unit;
        count = 2;
    }
    first_half = 0;
    return (size_t)WideCharToMultiByte(CP_UTF8, 0, wide, count, buffer, 4, NULL, NULL);
}

TerminalEvent platform_terminal_read(char *buffer, size_t size, size_t *length) {
    static bool resized = false;
    *length = 0;
    while (*length == 0) {
        if (resized) {
            resized = false;
            return TERMINAL_RESIZED;
        }
        INPUT_RECORD records[128];
        DWORD count;
        if (!ReadConsoleInputW(input, records, 128, &count)) return TERMINAL_ENDED;
        for (DWORD i = 0; i < count; i++) {
            if (records[i].EventType == WINDOW_BUFFER_SIZE_EVENT) resized = true;
            if (records[i].EventType != KEY_EVENT) continue;
            const KEY_EVENT_RECORD *key = &records[i].Event.KeyEvent;
            WCHAR unit = key->uChar.UnicodeChar;
            // A character typed as Alt and its number comes as Alt is released
            if (unit == 0 || !(key->bKeyDown || key->wVirtualKeyCode == VK_MENU)) continue;
            if (unit == 0x1A) continue;
            // Every record has room for its first character: 128 of 4 bytes
            size_t reserved = (count - i) * 4;
            for (WORD n = 0; n < key->wRepeatCount || n == 0; n++) {
                if (n > 0 && *length + 4 + reserved > size) break;
                *length += append_unit(buffer + *length, unit);
            }
        }
    }
    return TERMINAL_INPUT;
}

void platform_terminal_size(size_t *columns, size_t *rows) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    *columns = 80;
    *rows = 24;
    if (!GetConsoleScreenBufferInfo(output, &info)) return;
    *columns = (size_t)info.dwSize.X;  // where text wraps, even if the window is narrower
    *rows = (size_t)(info.srWindow.Bottom - info.srWindow.Top + 1);
}

#else
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

static struct termios saved_settings, raw_settings;

// The signals that end the process, and those that platform_terminal_read
// reports. The latter are blocked except while it waits, so none is missed.
static const int fatal_signals[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGABRT};
static const int reported_signals[] = {SIGWINCH, SIGTSTP, SIGCONT};
enum { FATAL = sizeof fatal_signals / sizeof fatal_signals[0], REPORTED = sizeof reported_signals / sizeof reported_signals[0] };
static struct sigaction saved_actions[FATAL + REPORTED];
static sigset_t saved_mask, waiting_mask;
static volatile sig_atomic_t resized, stop_requested, resumed;

void platform_terminal_write(const char *bytes, size_t length) {
    while (length > 0) {
        ssize_t written = write(STDOUT_FILENO, bytes, length);
        if (written < 0 && errno == EINTR) continue;
        if (written < 0) return;
        bytes += written;
        length -= (size_t)written;
    }
}

// Safe in a signal handler.
static void restore_settings(void) {
    platform_terminal_write(PASTE_MARKS_OFF, sizeof PASTE_MARKS_OFF - 1);
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_settings);
}

static void apply_settings(void) {
    tcsetattr(STDIN_FILENO, TCSADRAIN, &raw_settings);
    platform_terminal_write(PASTE_MARKS_ON, sizeof PASTE_MARKS_ON - 1);
}

static void on_fatal_signal(int signal_number) {
    if (active) restore_settings();
    active = 0;
    signal(signal_number, SIG_DFL);
    raise(signal_number);  // ends the process as this returns
}

static void on_reported_signal(int signal_number) {
    if (signal_number == SIGWINCH) resized = 1;
    if (signal_number == SIGTSTP) stop_requested = 1;
    if (signal_number == SIGCONT) resumed = 1;
}

static void install(int signal_number, void (*handler)(int), struct sigaction *saved) {
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = handler;
    sigemptyset(&action.sa_mask);
    sigaction(signal_number, NULL, saved);
    // What we were started with ignoring (nohup) stays ignored
    if (saved->sa_handler != SIG_IGN) sigaction(signal_number, &action, NULL);
}

bool platform_terminal_start(void) {
    if (active) return true;
    const char *kind = getenv("TERM");
    if (kind != NULL && strcmp(kind, "dumb") == 0) return false;
    if (!isatty(STDOUT_FILENO) || tcgetattr(STDIN_FILENO, &saved_settings) != 0) return false;
    fflush(stdout);

    raw_settings = saved_settings;
    raw_settings.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INLCR | IGNCR | INPCK | ISTRIP | IXON);
    raw_settings.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw_settings.c_cc[VMIN] = 1;
    raw_settings.c_cc[VTIME] = 0;

    sigset_t reported;
    sigemptyset(&reported);
    for (int i = 0; i < REPORTED; i++) sigaddset(&reported, reported_signals[i]);
    sigprocmask(SIG_BLOCK, &reported, &saved_mask);
    waiting_mask = saved_mask;
    for (int i = 0; i < REPORTED; i++) sigdelset(&waiting_mask, reported_signals[i]);
    resized = stop_requested = resumed = 0;
    for (int i = 0; i < FATAL; i++) install(fatal_signals[i], on_fatal_signal, &saved_actions[i]);
    for (int i = 0; i < REPORTED; i++) install(reported_signals[i], on_reported_signal, &saved_actions[FATAL + i]);

    static bool registered = false;
    if (!registered) {
        registered = true;
        atexit(platform_terminal_stop);
    }
    active = 1;
    apply_settings();
    return true;
}

void platform_terminal_stop(void) {
    if (!active) return;
    restore_settings();
    active = 0;
    for (int i = 0; i < FATAL; i++) sigaction(fatal_signals[i], &saved_actions[i], NULL);
    for (int i = 0; i < REPORTED; i++) sigaction(reported_signals[i], &saved_actions[FATAL + i], NULL);
    sigprocmask(SIG_SETMASK, &saved_mask, NULL);
}

void platform_terminal_suspend(void) {
    platform_terminal_stop();
    // The whole job, as the terminal's own Ctrl-Z would: a script that runs us
    // has to stop too. Returns once we are resumed.
    kill(0, SIGTSTP);
    platform_terminal_start();
}

TerminalEvent platform_terminal_read(char *buffer, size_t size, size_t *length) {
    for (;;) {
        if (stop_requested) {
            stop_requested = 0;
            buffer[0] = 0x1A;
            *length = 1;
            return TERMINAL_INPUT;
        }
        if (resumed) {  // after a SIGSTOP, which nobody can prepare for
            resumed = 0;
            apply_settings();
            return TERMINAL_RESUMED;
        }
        if (resized) {
            resized = 0;
            return TERMINAL_RESIZED;
        }
        fd_set waiting;
        FD_ZERO(&waiting);
        FD_SET(STDIN_FILENO, &waiting);
        if (pselect(STDIN_FILENO + 1, &waiting, NULL, NULL, NULL, &waiting_mask) < 0) {
            if (errno == EINTR) continue;
            return TERMINAL_ENDED;
        }
        ssize_t count = read(STDIN_FILENO, buffer, size);
        if (count > 0) {
            *length = (size_t)count;
            return TERMINAL_INPUT;
        }
        if (count == 0 || (errno != EINTR && errno != EAGAIN)) return TERMINAL_ENDED;
    }
}

void platform_terminal_size(size_t *columns, size_t *rows) {
    struct winsize size;
    bool known = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0;
    *columns = known && size.ws_col > 0 ? size.ws_col : 80;
    *rows = known && size.ws_row > 0 ? size.ws_row : 24;
}

#endif
