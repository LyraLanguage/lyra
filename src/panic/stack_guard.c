#include "panic/stack_guard.h"
#include "panic/panic.h"
#include "platform/platform_stack.h"

bool stack_guard_below_limit(uintptr_t sp) {
    ExecContext *ctx = exec_context_current();
    if (ctx->stack_guard_limit == UINTPTR_MAX) {
        uintptr_t low = platform_stack_low_limit();
        // Unknown bounds, or a stack smaller than the reserve: disable.
        ctx->stack_guard_limit = (low != 0 && sp > low && sp - low > STACK_GUARD_RESERVE) ? low + STACK_GUARD_RESERVE : 0;
    }
    return sp < ctx->stack_guard_limit;
}

void stack_guard_overflow(void) {
    lyra_panic(STACK_OVERFLOW_MESSAGE);
}
