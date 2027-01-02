#include "panic/panic.h"
#include "gc/gc.h"
#include "panic/exec_context.h"
#include "reader/parser.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

// The panic state (handler chain, last diagnostic and status) lives
// in the current ExecContext (exec_context.h), so each thread of execution
// unwinds only to its own handlers.

void panic_push(PanicHandler *handler, GC *gc) {
    handler->gc = gc;
    handler->root_depth = gc ? gc_root_depth(gc) : 0;
    handler->saved_loc = srcpos_current;
    handler->saved_expanding = srcpos_expanding;
    handler->saved_use = macro_use_current;
    ExecContext *ctx = exec_context_current();
    handler->prev = ctx->panic_innermost;
    ctx->panic_innermost = handler;
}

void panic_pop(PanicHandler *handler) {
    // Tolerate a mismatched pop rather than corrupting the chain; it can only
    // happen through a C-side bug, and the handler being popped is then
    // already gone.
    ExecContext *ctx = exec_context_current();
    if (ctx->panic_innermost == handler) {
        ctx->panic_innermost = handler->prev;
    }
}

Diagnostic *panic_diagnostic(void) {
    return &exec_context_current()->diagnostic;
}

const char *panic_message(void) {
    return panic_diagnostic()->message;
}

size_t panic_message_length(void) {
    return panic_diagnostic()->message_length;
}

int panic_exit_status(void) {
    return exec_context_current()->panic_exit_status;
}

void panic_report(void) {
    diagnostic_report(panic_diagnostic());
}

void lyra_exit(int status) {
    fflush(stdout);
    fflush(stderr);
    exit(status);
}

// Note the macro expansions the form being evaluated came from, then the one
// whose transformer is running.
static void note_expansions(Diagnostic *d) {
    diagnostic_add_expansions(d, srcpos_current.expansion, "in expansion of");
    diagnostic_add_expansions(d, srcpos_expanding, "while expanding");
}

// The diagnostic is complete; record the status and unwind.
LYRA_NORETURN static void panic_raise(int status) {
    ExecContext *ctx = exec_context_current();
    ctx->panic_exit_status = status;

    PanicHandler *handler = ctx->panic_innermost;
    if (handler == NULL) {
        panic_report();
        lyra_exit(status);
    }

    ctx->panic_innermost = handler->prev;
    // Drop the roots of every frame the jump skips (see "GC safety" in panic.h)
    if (handler->gc) gc_root_restore(handler->gc, handler->root_depth);
    // Likewise the position state the skipped frames would have restored
    srcpos_current = handler->saved_loc;
    srcpos_expanding = handler->saved_expanding;
    macro_use_current = handler->saved_use;
    longjmp(handler->env, 1);
}

// Find the end of the form at `line`/`column` of a source's text (NULL: unknown).
static bool find_form(const char *text, size_t length, size_t first_line, size_t line, size_t column, FormSpan *span) {
    size_t start;
    return text != NULL && column < SRCPOS_MAX_COLUMN  // a column this far right isn't exact
           && source_find(text, length, first_line, line, column, &start)
           && reader_form_span(text, length, start, line, column, span);
}

bool is_inside_form(SrcLoc at, SrcLoc form) {
    if (at.source != form.source || at.expansion != form.expansion || at.pos < form.pos) return false;
    size_t length, first_line;
    const char *text = srcpos_source_text(form.source, &length, &first_line);
    FormSpan span;
    if (!find_form(text, length, first_line, srcpos_line(form.pos), srcpos_column(form.pos), &span)) return false;
    size_t line = srcpos_line(at.pos);
    return line < span.end_line || (line == span.end_line && srcpos_column(at.pos) < span.end_column);
}

// Show the form `d` is at, if its text is known (types/srcpos.h). A position
// says only where the form starts, so its end is read from the text again.
static void show_form(Diagnostic *d) {
    size_t length, first_line;
    const char *text = srcpos_source_text(d->source, &length, &first_line);
    FormSpan span;
    if (!find_form(text, length, first_line, d->line, d->column, &span)) return;
    d->end_line = span.end_line;
    d->end_column = span.end_column;
    diagnostic_set_excerpt(d, text, length, first_line, span.first_line_size);
}

// The message is set: add where it happened, while the evaluator's state
// still says (#66), and `hint` (NULL for none), and unwind.
LYRA_NORETURN static void panic_here(int status, const char *hint) {
    Diagnostic *d = panic_diagnostic();
    diagnostic_reset(d, DIAGNOSTIC_PANIC);
    if (srcpos_current.pos != 0) {
        d->source = srcpos_current.source;
        d->line = srcpos_line(srcpos_current.pos);
        d->column = srcpos_column(srcpos_current.pos);
        show_form(d);
    }
    note_expansions(d);
    if (hint != NULL) diagnostic_set_hint(d, "%s", hint);
    panic_raise(status);
}

void lyra_panic(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    diagnostic_vset_message(panic_diagnostic(), fmt, args);
    panic_here(PANIC_DEFAULT_STATUS, NULL);
}

void lyra_panic_with_hint(const char *hint, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    diagnostic_vset_message(panic_diagnostic(), fmt, args);
    panic_here(PANIC_DEFAULT_STATUS, hint);
}

void lyra_panic_with_status(int status, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    diagnostic_vset_message(panic_diagnostic(), fmt, args);
    panic_here(status, NULL);
}

void lyra_panic_bytes(int status, const char *bytes, size_t length) {
    diagnostic_set_message_bytes(panic_diagnostic(), bytes, length);
    panic_here(status, NULL);
}

void lyra_panic_unreadable(const char *verb) {
    if (verb != NULL) {
        Diagnostic *d = panic_diagnostic();
        if (srcpos_current.pos != 0) diagnostic_add_note(d, srcpos_current, "%s", verb);
        note_expansions(d);
    }
    panic_raise(PANIC_DEFAULT_STATUS);
}
