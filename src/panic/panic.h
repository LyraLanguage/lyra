#pragma once

// Panics: Lyra's mechanism for unrecoverable (programmer) errors -- wrong
// types, wrong arity, undefined variables, calling a non-callable, and
// explicit `(panic ...)`. A panic unwinds straight out of evaluation to the
// innermost installed handler via longjmp; there is no way to catch one from
// Lyra code. Recoverable failures (e.g. file not found) will be ok/err result
// values instead.
//
// Usage (C side; see main.c and tests/test_eval.c):
//
//     PanicHandler handler;
//     panic_push(&handler, gc);
//     if (setjmp(handler.env) == 0) {
//         ... evaluate ...
//         panic_pop(&handler);
//     } else {
//         // A panic happened. The handler has already been popped.
//         fprintf(stderr, "panic: %s\n", panic_message());
//     }
//
// setjmp has to be called in the caller's own frame (it can't be wrapped in
// a helper function), which is why this is a push/setjmp/pop protocol rather
// than a single call. Locals modified after setjmp and read in the panic
// branch must be `volatile`.
//
// GC safety: a panic longjmps past the gc_root_restore of every frame it
// unwinds, so panic_push records the depth of `gc`'s shadow stack and the
// panic restores it before jumping: the handler's frame sees the shadow stack
// exactly as it was when the handler was installed. Objects allocated by the
// aborted evaluation stay registered with the GC and are swept by a later
// collection once unreachable. The panic path itself never allocates, so a
// panic can't start or interrupt a collection.
//
// The parser never panics: it reports errors by returning NULL, so its
// manually managed tokens can't leak through a longjmp. Callers that turn a
// parse failure into a panic (%eval-string) do so after parse() has returned.

#include <setjmp.h>
#include <stddef.h>
#include "types/value.h"
#include "panic/exec_context.h"  // PANIC_DEFAULT_STATUS; the panic state lives there
#include "types/srcpos.h"
#include "eval/names.h"

#if defined(_MSC_VER)
#define LYRA_NORETURN __declspec(noreturn)
#elif defined(__GNUC__) || defined(__clang__)
#define LYRA_NORETURN __attribute__((noreturn))
#else
#define LYRA_NORETURN
#endif

#if defined(__GNUC__) || defined(__clang__)
#define LYRA_PRINTF_FORMAT(fmt_idx, args_idx) __attribute__((format(printf, fmt_idx, args_idx)))
#else
#define LYRA_PRINTF_FORMAT(fmt_idx, args_idx)
#endif

typedef struct PanicHandler {
    jmp_buf env;
    struct PanicHandler *prev;
    GC *gc;             // whose shadow stack a panic restores (may be NULL)
    size_t root_depth;  // its depth when the handler was installed
    // The evaluator's position state when the handler was installed
    // (srcpos_current and srcpos_expanding, types/srcpos.h), restored by a
    // panic like the shadow stack, since the jump skips the code that would
    // have restored them.
    SrcLoc saved_loc;
    uint32_t saved_expanding;
    MacroUse saved_use;  // macro_use_current (eval/names.h), likewise
} PanicHandler;

// Install `handler` as the innermost panic handler. A panic that reaches it
// first restores `gc`'s shadow stack (unless `gc` is NULL) to its current depth.
void panic_push(PanicHandler *handler, GC *gc);

// Remove `handler` after its protected region finished without panicking.
// It must be the innermost handler.
void panic_pop(PanicHandler *handler);

// Raise a panic with a printf-style message. Pops the innermost handler and
// longjmps to it. With no handler installed, prints the message to stderr
// and exits with PANIC_DEFAULT_STATUS.
LYRA_NORETURN void lyra_panic(const char *fmt, ...) LYRA_PRINTF_FORMAT(1, 2);

// Same, but a handler that ends the process (file / -c mode, or no handler)
// exits with `status`. Handlers that don't exit (the REPL) ignore it.
LYRA_NORETURN void lyra_panic_with_status(int status, const char *fmt, ...) LYRA_PRINTF_FORMAT(2, 3);

// Same, with a message of `length` raw bytes (NULs allowed) instead of a
// format: `(panic ...)`'s message is the program's own string, and it is
// reported byte for byte, as print/write do.
LYRA_NORETURN void lyra_panic_bytes(int status, const char *bytes, size_t length);

// Flush stdout and stderr, then end the process with `status`. The one way
// Lyra ends the process on purpose: `(exit)`, a panic with no handler, and the
// file / -c mode panic handler all go through it.
LYRA_NORETURN void lyra_exit(int status);

// The message of the most recent panic (without any "panic: " prefix):
// panic_message_length() bytes, which may contain NULs, followed by a NUL. As
// a C string it stops at the first NUL.
const char *panic_message(void);
size_t panic_message_length(void);

// The exit status requested by the most recent panic.
int panic_exit_status(void);

// Where the most recent panic happened (#66): the source position of the
// innermost form being evaluated, and the macro expansions it came from, as
// lines such as
//     at line 3, column 12
//     in expansion of `add-one` at line 6, column 3
// separated by '\n', with no newline after the last. Empty if nothing is
// known (code with no positions, such as the prelude, or a panic outside
// evaluation). Kept apart from panic_message() so the message stays the
// same wherever the code is.
const char *panic_location(void);

// Print the most recent panic's message in the user-facing format, followed
// by its location lines, if any. Flushes stdout first so the message lands
// after any output the program produced.
void panic_report(void);
