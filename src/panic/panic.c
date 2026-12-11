#include "panic/panic.h"
#include "gc/gc.h"
#include "panic/exec_context.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The panic state (handler chain, last message and status) lives in the
// current ExecContext (exec_context.h), so each thread of execution unwinds
// only to its own handlers.

// The panic's location lines (panic_location), formatted when it is raised,
// before the handler resets the position state.
#define PANIC_LOCATION_MAX 2048
static char location[PANIC_LOCATION_MAX];

void panic_push(PanicHandler *handler, GC *gc) {
    handler->gc = gc;
    handler->root_depth = gc ? gc_root_depth(gc) : 0;
    handler->saved_loc = srcpos_current;
    handler->saved_expanding = srcpos_expanding;
    ExecContext *ctx = exec_context_current();
    handler->prev = ctx->panic_innermost;
    ctx->panic_innermost = handler;
}

void panic_pop(PanicHandler *handler) {
    // Tolerate a mismatched pop rather than corrupting the chain; it can only
    // happen through a C-side bug, and the handler being popped is then
    // already gone.
    ExecContext *ctx = exec_context_current();
    if (ctx->panic_innermost == handler) {
        ctx->panic_innermost = handler->prev;
    }
}

const char *panic_message(void) {
    return exec_context_current()->panic_message;
}

size_t panic_message_length(void) {
    return exec_context_current()->panic_message_length;
}

int panic_exit_status(void) {
    return exec_context_current()->panic_exit_status;
}

const char *panic_location(void) {
    return location;
}

void panic_report(void) {
    fflush(stdout);
    // Every byte of the message, NULs included, as print/write do on stdout
    ExecContext *ctx = exec_context_current();
    fputs("panic: ", stderr);
    fwrite(ctx->panic_message, 1, ctx->panic_message_length, stderr);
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

// The message is already in the current context; record the status and unwind.
LYRA_NORETURN static void panic_raise(int status) {
    ExecContext *ctx = exec_context_current();
    ctx->panic_exit_status = status;
    // Where it happened, while the evaluator's state still says (#66)
    srcpos_format_location(location, sizeof location);

    PanicHandler *handler = ctx->panic_innermost;
    if (handler == NULL) {
        panic_report();
        lyra_exit(status);
    }

    ctx->panic_innermost = handler->prev;
    // Drop the roots of every frame the jump skips (see "GC safety" in panic.h)
    if (handler->gc) gc_root_restore(handler->gc, handler->root_depth);
    // Likewise the position state the skipped frames would have restored
    srcpos_current = handler->saved_loc;
    srcpos_expanding = handler->saved_expanding;
    longjmp(handler->env, 1);
}

LYRA_NORETURN static void vpanic(int status, const char *fmt, va_list args) {
    ExecContext *ctx = exec_context_current();
    char *message = ctx->panic_message;
    int n = vsnprintf(message, PANIC_MESSAGE_MAX, fmt, args);
    if (n < 0) {
        message[0] = '\0';
        n = 0;
    }
    ctx->panic_message_length = (size_t)n < PANIC_MESSAGE_MAX ? (size_t)n : PANIC_MESSAGE_MAX - 1;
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
    ExecContext *ctx = exec_context_current();
    size_t n = length < PANIC_MESSAGE_MAX ? length : PANIC_MESSAGE_MAX - 1;
    memmove(ctx->panic_message, bytes, n);  // bytes may be panic_message()
    ctx->panic_message[n] = '\0';
    ctx->panic_message_length = n;
    panic_raise(status);
}
