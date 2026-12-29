#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "panic/exec_context.h"

// Stack-overflow guard: turns C stack exhaustion into an ordinary panic.
//
// Every C function that can recurse to a depth controlled by the Lyra program
// (run, eval_quasiquote, repr, hashing, equality, ...) calls
// stack_guard_check() on entry. When less than STACK_GUARD_RESERVE bytes of
// stack remain, it panics with STACK_OVERFLOW_MESSAGE; the panic longjmps to
// the top-level handler like any other, so the REPL survives and file / -c
// mode exits with the panic status.
//
// Code that must not panic (the parser, whose tokens are manually freed)
// asks stack_guard_exhausted() instead and fails in its own way.
//
// The reserve must cover the deepest stack any *unguarded* path can use
// between two checks (an intrinsic, printf, the panic path itself). A C
// function that can recurse without bound and lacks a check can still
// overflow the stack for real, so add a check to any new one.
//
// The limit is cached in the current ExecContext (exec_context.h), so it
// belongs to the stack of whichever thread of execution is running.

// Stack kept free below the point where the guard trips.
#define STACK_GUARD_RESERVE (128 * 1024)

#define STACK_OVERFLOW_MESSAGE "stack overflow: recursion too deep"

// For a function called from one that recurses along with the program's data:
// keeps its locals in a frame of its own, gone before the recursion goes on,
// where inlining would add them to every level.
#if defined(_MSC_VER)
#define LYRA_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define LYRA_NOINLINE __attribute__((noinline))
#else
#define LYRA_NOINLINE
#endif

// Where the C stack has got to, to compare with its bounds or with
// stack_guard_limit. `local` is any local of the calling function. GCC and
// Clang read the frame address, not the local's: under AddressSanitizer's
// use-after-return detection a local whose address is taken lives in a heap
// "fake stack", which says nothing about the stack (#363). Set
// stack_guard_limit from this too, never from a local's address.
#if defined(__GNUC__) || defined(__clang__)
#define STACK_POSITION(local) ((void)sizeof(local), (uintptr_t)__builtin_frame_address(0))
#else
#define STACK_POSITION(local) ((uintptr_t)&(local))
#endif

// Slow path, reached only when `sp` is below the current context's
// stack_guard_limit: initializes
// the limit on first use, then reports whether `sp` is still below it.
bool stack_guard_below_limit(uintptr_t sp);

// Panics with STACK_OVERFLOW_MESSAGE.
void stack_guard_overflow(void);

// True if the caller's frame is within STACK_GUARD_RESERVE of the stack's end.
static inline bool stack_guard_exhausted(void) {
    char probe;
    uintptr_t sp = STACK_POSITION(probe);
    return sp < exec_context_current()->stack_guard_limit && stack_guard_below_limit(sp);
}

// Panic if the stack is nearly exhausted.
static inline void stack_guard_check(void) {
    if (stack_guard_exhausted()) {
        stack_guard_overflow();
    }
}
