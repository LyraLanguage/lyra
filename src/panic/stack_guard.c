#include "panic/stack_guard.h"
#include "panic/panic.h"
#include "platform/platform_stack.h"

uintptr_t stack_guard_limit = UINTPTR_MAX;

bool stack_guard_below_limit(uintptr_t sp) {
    if (stack_guard_limit == UINTPTR_MAX) {
        uintptr_t low = platform_stack_low_limit();
        // Unknown bounds, or a stack smaller than the reserve: disable.
        stack_guard_limit = (low != 0 && sp > low && sp - low > STACK_GUARD_RESERVE) ? low + STACK_GUARD_RESERVE : 0;
    }
    return sp < stack_guard_limit;
}

void stack_guard_overflow(void) {
    lyra_panic(STACK_OVERFLOW_MESSAGE);
}
