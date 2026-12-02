#pragma once

#include <stdbool.h>
#include <stdint.h>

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
// Single-threaded: the limit is cached for the thread that first checks.

// Stack kept free below the point where the guard trips.
#define STACK_GUARD_RESERVE (128 * 1024)

#define STACK_OVERFLOW_MESSAGE "stack overflow: recursion too deep"

// Lowest stack address that is still allowed. UINTPTR_MAX until the first
// check initializes it; 0 if the stack bounds are unknown (guard disabled).
extern uintptr_t stack_guard_limit;

// Slow path, reached only when `sp` is below stack_guard_limit: initializes
// the limit on first use, then reports whether `sp` is still below it.
bool stack_guard_below_limit(uintptr_t sp);

// Panics with STACK_OVERFLOW_MESSAGE.
void stack_guard_overflow(void);

// True if the caller's frame is within STACK_GUARD_RESERVE of the stack's end.
static inline bool stack_guard_exhausted(void) {
    char probe;
    uintptr_t sp = (uintptr_t)&probe;
    return sp < stack_guard_limit && stack_guard_below_limit(sp);
}

// Panic if the stack is nearly exhausted.
static inline void stack_guard_check(void) {
    if (stack_guard_exhausted()) {
        stack_guard_overflow();
    }
}
