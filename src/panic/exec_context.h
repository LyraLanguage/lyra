#pragma once

// Execution context: the interpreter state that belongs to one thread of Lyra
// execution rather than to the process -- the panic handler chain and the
// last panic's message, location and status (panic.c), and the stack guard's limit
// (stack_guard.h).
//
// Today Lyra runs on one OS thread and there is one context, the main one.
// Under the concurrency design (#18) panics are per-task and a task unwinds on
// its own stack, so a green-thread scheduler will give each task its own
// context and make it current with exec_context_set_current() when it switches
// to that task's stack. A panic then only ever longjmps to a handler on the
// stack it was raised on.
//
// The current context is reached through a thread-local pointer rather than
// being passed to every function, so intrinsics and the evaluator keep their
// signatures. The pointer starts out at the main context on every OS thread:
// a second OS thread that runs Lyra code must install its own context first.
//
// The GC is not part of the context: it stays process-wide.

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#define LYRA_THREAD_LOCAL __declspec(thread)
#else
#define LYRA_THREAD_LOCAL _Thread_local
#endif

// Messages longer than this are truncated. A fixed buffer keeps the panic path
// free of allocation (nothing to leak or free after the jump).
#define PANIC_MESSAGE_MAX 1024

// Capacity of a panic's location lines (panic_location); longer ones are
// truncated.
#define PANIC_LOCATION_MAX 2048

// Exit status of a process ended by a panic, unless one was given explicitly.
#define PANIC_DEFAULT_STATUS 1

struct PanicHandler;

typedef struct ExecContext {
    // Innermost installed panic handler (panic_push / panic_pop), or NULL.
    struct PanicHandler *panic_innermost;
    // The most recent panic's message: panic_message_length bytes, which may
    // contain NULs (a `(panic ...)` message is the program's own bytes),
    // always followed by a NUL so it is also a C string, cut at the first NUL.
    char panic_message[PANIC_MESSAGE_MAX];
    size_t panic_message_length;
    // The most recent panic's location lines (panic_location), formatted when
    // it was raised, before the handler reset the position state. A C string,
    // empty if nothing was known.
    char panic_location[PANIC_LOCATION_MAX];
    // The exit status the most recent panic asked for.
    int panic_exit_status;
    // Lowest stack address still allowed on this context's stack. UINTPTR_MAX
    // until the first check initializes it; 0 if the stack bounds are unknown
    // (guard disabled). See stack_guard.h.
    uintptr_t stack_guard_limit;
} ExecContext;

// Only for exec_context_current(); use exec_context_set_current() to change it.
extern LYRA_THREAD_LOCAL ExecContext *exec_context_current_ptr;

// Initialize `ctx` to the state of a context that has never panicked or
// checked its stack: no handlers, an empty message and location,
// PANIC_DEFAULT_STATUS, and a stack guard limit computed on first use.
void exec_context_init(ExecContext *ctx);

// The context of the thread (in future, the task) now running. Never NULL.
static inline ExecContext *exec_context_current(void) {
    return exec_context_current_ptr;
}

// Make `ctx` the current context of the calling OS thread and return the one
// it replaces. Neither is NULL. A scheduler will call this when it switches
// stacks; tests use it to run code against a fresh context.
ExecContext *exec_context_set_current(ExecContext *ctx);
