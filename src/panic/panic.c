#include "panic/panic.h"
#include "gc/gc.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Messages longer than this are truncated. A fixed static buffer keeps the
// panic path free of allocation (nothing to leak or free after the jump).
#define PANIC_MESSAGE_MAX 1024

static PanicHandler *innermost = NULL;
// The message is `message_length` bytes and may contain NULs (a `(panic ...)`
// message is the program's own bytes). A NUL always follows it, so
// panic_message() is also a C string, cut at the first NUL.
static char message[PANIC_MESSAGE_MAX];
static size_t message_length = 0;
static int exit_status = PANIC_DEFAULT_STATUS;
// The panic's location lines (panic_location), formatted when it is raised,
// before the handler resets the position state.
#define PANIC_LOCATION_MAX 2048
static char location[PANIC_LOCATION_MAX];

void panic_push(PanicHandler *handler, GC *gc) {
    handler->gc = gc;
    handler->root_depth = gc ? gc_root_depth(gc) : 0;
    handler->saved_loc = srcpos_current;
    handler->saved_expanding = srcpos_expanding;
    handler->prev = innermost;
    innermost = handler;
}

void panic_pop(PanicHandler *handler) {
    // Tolerate a mismatched pop rather than corrupting the chain; it can only
    // happen through a C-side bug, and the handler being popped is then
    // already gone.
    if (innermost == handler) {
        innermost = handler->prev;
    }
}

const char *panic_message(void) {
    return message;
}

size_t panic_message_length(void) {
    return message_length;
}

int panic_exit_status(void) {
    return exit_status;
}

const char *panic_location(void) {
    return location;
}

void panic_report(void) {
    fflush(stdout);
    // Every byte of the message, NULs included, as print/write do on stdout
    fputs("panic: ", stderr);
    fwrite(message, 1, message_length, stderr);
    fputc('\n', stderr);
    if (location[0] != '\0') {
        fputs(location, stderr);
        fputc('\n', stderr);
    }
    fflush(stderr);
}

void lyra_exit(int status) {
    fflush(stdout);
    fflush(stderr);
    exit(status);
}

// The message is already in `message`; record the status and unwind.
LYRA_NORETURN static void panic_raise(int status) {
    exit_status = status;
    // Where it happened, while the evaluator's state still says (#66)
    srcpos_format_location(location, sizeof location);

    PanicHandler *handler = innermost;
    if (handler == NULL) {
        panic_report();
        lyra_exit(status);
    }

    innermost = handler->prev;
    // Drop the roots of every frame the jump skips (see "GC safety" in panic.h)
    if (handler->gc) gc_root_restore(handler->gc, handler->root_depth);
    // Likewise the position state the skipped frames would have restored
    srcpos_current = handler->saved_loc;
    srcpos_expanding = handler->saved_expanding;
    longjmp(handler->env, 1);
}

LYRA_NORETURN static void vpanic(int status, const char *fmt, va_list args) {
    int n = vsnprintf(message, sizeof(message), fmt, args);
    if (n < 0) {
        message[0] = '\0';
        n = 0;
    }
    message_length = (size_t)n < sizeof(message) ? (size_t)n : sizeof(message) - 1;
    panic_raise(status);
}

void lyra_panic(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vpanic(PANIC_DEFAULT_STATUS, fmt, args);
}

void lyra_panic_with_status(int status, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vpanic(status, fmt, args);
}

void lyra_panic_bytes(int status, const char *bytes, size_t length) {
    message_length = length < sizeof(message) ? length : sizeof(message) - 1;
    memmove(message, bytes, message_length);  // bytes may be panic_message()
    message[message_length] = '\0';
    panic_raise(status);
}
