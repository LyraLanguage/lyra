// Running C code with the stack nearly used up, for tests that running out
// gives the stack-overflow panic. Header-only, like test_support.h.
#pragma once

#include <check.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "gc/gc.h"
#include "panic/exec_context.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"

// Run `body(arg)` with the stack guard allowed only `budget` bytes below this
// frame, by raising the guard's limit. Returns whether it panicked, which it
// may do only with the stack-overflow message. `gc` is the one `body` uses.
// `body` must not ck_assert (Check may longjmp, past the restore below): it
// leaves what it finds in `arg`.
static bool overflows_stack_budget(GC *gc, int budget, void (*body)(void *), void *arg) {
    ExecContext *ctx = exec_context_current();
    uintptr_t saved = ctx->stack_guard_limit;
    char probe;
    volatile bool panicked = false;
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) == 0) {
        ctx->stack_guard_limit = STACK_POSITION(probe) - (uintptr_t)budget;
        body(arg);
        panic_pop(&handler);
    } else {
        panicked = true;
    }
    ctx->stack_guard_limit = saved;
    ck_assert_msg(!panicked || strcmp(panic_message(), STACK_OVERFLOW_MESSAGE) == 0,
                  "with a %d-byte stack budget it panicked with \"%s\"", budget, panic_message());
    return panicked;
}

// Budgets grow by this much. Two guard checks can be closer together than this
// (16 bytes apart in a Release build), and then the deeper one may not be the
// one any budget trips.
#define STACK_SWEEP_STEP 64
// A few budgets past the first that suffices, which must suffice too.
#define STACK_SWEEP_EXTRA 8
// Far more than any swept code needs, and well inside MSVC's 1 MiB stack.
#define STACK_SWEEP_MAX (512 * 1024)

// Call `attempt(arg, budget)`, which returns whether the budget was too small
// (overflows_stack_budget), with budgets growing from 0 until one is enough.
// How much stack the code needs depends on the compiler, build type and
// sanitizers, so the sweep finds it rather than assuming a range (#371): with
// a budget of 0 the first guard check always trips, and the sweep steps deeper
// from there to the first success (not stopping at every check, see above).
// Returns that first sufficient budget.
static int sweep_stack_budgets(bool (*attempt)(void *arg, int budget), void *arg) {
    int budget = 0;
    while (attempt(arg, budget)) {
        budget += STACK_SWEEP_STEP;
        ck_assert_msg(budget <= STACK_SWEEP_MAX, "still overflows with a %d-byte stack budget", budget);
    }
    ck_assert_msg(budget > 0, "nothing checked the stack: it worked with no stack budget at all");
    for (int i = 1; i <= STACK_SWEEP_EXTRA; i++) {
        int more = budget + i * STACK_SWEEP_STEP;
        ck_assert_msg(!attempt(arg, more), "a %d-byte stack budget was enough, but %d bytes overflowed", budget, more);
    }
    return budget;
}
