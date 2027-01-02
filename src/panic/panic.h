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
//         panic_report();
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
// The parser never panics: it returns NULL and fills in a Diagnostic, so its
// manually managed tokens can't leak through a longjmp. A caller that loads
// code turns that into a panic with lyra_panic_unreadable.

#include <setjmp.h>
#include <stdbool.h>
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

// The same with a hint, a line of its own that says what to do about it.
LYRA_NORETURN void lyra_panic_with_hint(const char *hint, const char *fmt, ...) LYRA_PRINTF_FORMAT(2, 3);

// Like lyra_panic, but a handler that ends the process (file / -c mode, or no
// handler) exits with `status`. Handlers that don't exit (the REPL) ignore it.
LYRA_NORETURN void lyra_panic_with_status(int status, const char *fmt, ...) LYRA_PRINTF_FORMAT(2, 3);

// Same, with a message of `length` raw bytes (NULs allowed) instead of a
// format: `(panic ...)`'s message is the program's own string, and it is
// reported byte for byte, as print/write do.
LYRA_NORETURN void lyra_panic_bytes(int status, const char *bytes, size_t length);

// Raise the syntax error parse_next has just put in panic_diagnostic() as a
// panic: it stays at its own position, in the text being read. `verb` says what
// was reading it, for a note with the form being evaluated ("imported" gives
// "imported at app.lyra:1:1"), followed by that form's expansions; NULL if
// nothing is being evaluated.
LYRA_NORETURN void lyra_panic_unreadable(const char *verb);

// Whether the code at `at` was written inside the form at `form`, or as that
// form. false if the form's text isn't kept (types/srcpos.h). For choosing a panic's position: it reads the form again.
bool is_inside_form(SrcLoc at, SrcLoc form);

// Flush stdout and stderr, then end the process with `status`. The one way
// Lyra ends the process on purpose: `(exit)`, a panic with no handler, and the
// file / -c mode panic handler all go through it.
LYRA_NORETURN void lyra_exit(int status);

// The message of the most recent panic (just the message, without its position):
// panic_message_length() bytes, which may contain NULs, followed by a NUL. As
// a C string it stops at the first NUL.
const char *panic_message(void);
size_t panic_message_length(void);

// The exit status requested by the most recent panic.
int panic_exit_status(void);

// The most recent panic as data: its message, the position of the innermost
// form being evaluated (#66) and, as notes, the macro expansions that came
// from. The message never contains the position, so it is the same wherever
// the code is. Nothing has a position in code without any, such as the
// prelude, or outside evaluation.
//
// Code that will panic if a parse fails passes this to parse_next, then calls
// lyra_panic_unreadable.
Diagnostic *panic_diagnostic(void);

// Print the most recent panic (diagnostic_report).
void panic_report(void);
