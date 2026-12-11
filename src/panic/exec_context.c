#include "panic/exec_context.h"

static ExecContext main_context = {
    .panic_innermost = NULL,
    .panic_message = {0},
    .panic_message_length = 0,
    .panic_location = {0},
    .panic_exit_status = PANIC_DEFAULT_STATUS,
    .stack_guard_limit = UINTPTR_MAX,
};

LYRA_THREAD_LOCAL ExecContext *exec_context_current_ptr = &main_context;

void exec_context_init(ExecContext *ctx) {
    ctx->panic_innermost = NULL;
    ctx->panic_message[0] = '\0';
    ctx->panic_message_length = 0;
    ctx->panic_location[0] = '\0';
    ctx->panic_exit_status = PANIC_DEFAULT_STATUS;
    ctx->stack_guard_limit = UINTPTR_MAX;
}

ExecContext *exec_context_set_current(ExecContext *ctx) {
    ExecContext *previous = exec_context_current_ptr;
    exec_context_current_ptr = ctx;
    return previous;
}
