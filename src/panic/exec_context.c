#include "panic/exec_context.h"

static ExecContext main_context = {
    .panic_innermost = NULL,
    .panic_exit_status = PANIC_DEFAULT_STATUS,
    .stack_guard_limit = UINTPTR_MAX,
};

LYRA_THREAD_LOCAL ExecContext *exec_context_current_ptr = &main_context;

void exec_context_init(ExecContext *ctx) {
    ctx->panic_innermost = NULL;
    diagnostic_reset(&ctx->diagnostic, DIAGNOSTIC_PANIC);
    diagnostic_set_message_bytes(&ctx->diagnostic, "", 0);
    ctx->panic_exit_status = PANIC_DEFAULT_STATUS;
    ctx->stack_guard_limit = UINTPTR_MAX;
}

ExecContext *exec_context_set_current(ExecContext *ctx) {
    ExecContext *previous = exec_context_current_ptr;
    exec_context_current_ptr = ctx;
    return previous;
}
