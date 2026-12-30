#include "panic/diagnostic.h"
#include <stdio.h>
#include <string.h>

// The most notes one chain of expansions gives; the rest are counted.
#define CHAIN_MAX 32
// Room for "... and at least N more expansions".
#define COUNT_TEXT_MAX 64

_Static_assert(SRCPOS_EXPANSION_DEPTH_MAX > CHAIN_MAX, "the expansions a diagnostic lists must be exact");
_Static_assert(DIAGNOSTIC_NOTES_MAX >= 2 * (CHAIN_MAX + 1) + 1, "a panic can have two chains");

void diagnostic_reset(Diagnostic *d, DiagnosticCategory category) {
    d->category = category;
    d->kind = NULL;
    d->source = 0;
    d->line = d->column = 0;
    d->end_line = d->end_column = 0;
    d->excerpt[0] = '\0';
    d->underline_start = d->underline_width = 0;
    d->hint[0] = '\0';
    d->note_count = 0;
    d->note_text_length = 0;
    d->fixes = NULL;
    d->fix_count = 0;
}

void diagnostic_vset_message(Diagnostic *d, const char *fmt, va_list args) {
    int n = vsnprintf(d->message, sizeof d->message, fmt, args);
    if (n < 0) {
        d->message[0] = '\0';
        n = 0;
    }
    d->message_length = (size_t)n < sizeof d->message ? (size_t)n : sizeof d->message - 1;
}

void diagnostic_set_message(Diagnostic *d, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    diagnostic_vset_message(d, fmt, args);
    va_end(args);
}

void diagnostic_set_message_bytes(Diagnostic *d, const char *bytes, size_t length) {
    size_t n = length < sizeof d->message ? length : sizeof d->message - 1;
    memmove(d->message, bytes, n);  // bytes may be this very message
    d->message[n] = '\0';
    d->message_length = n;
}

void diagnostic_set_hint(Diagnostic *d, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    if (vsnprintf(d->hint, sizeof d->hint, fmt, args) < 0) d->hint[0] = '\0';
    va_end(args);
}

bool diagnostic_add_note(Diagnostic *d, SrcLoc at, const char *fmt, ...) {
    if (d->note_count >= DIAGNOSTIC_NOTES_MAX) return false;
    size_t room = sizeof d->note_text - d->note_text_length;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(d->note_text + d->note_text_length, room, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= room) return false;
    DiagnosticNote *note = &d->notes[d->note_count++];
    note->at = at;
    note->text = (uint16_t)d->note_text_length;
    d->note_text_length += (size_t)n + 1;
    return true;
}

const char *diagnostic_note_text(const Diagnostic *d, size_t i) {
    return d->note_text + d->notes[i].text;
}

void diagnostic_add_expansions(Diagnostic *d, uint32_t id, const char *verb) {
    SrcExpansion e;
    if (!srcpos_expansion(id, &e)) return;
    bool truncated = e.truncated;
    bool more = true;
    for (int shown = 0; more && shown < CHAIN_MAX; shown++) {
        // Leave room for the count, and for that of a second chain
        size_t needed = strlen(verb) + strlen("in expansion of") + strlen(e.name) + 2 * COUNT_TEXT_MAX;
        if (d->note_text_length + needed > sizeof d->note_text) break;
        if (!diagnostic_add_note(d, e.call_site, "%s `%s`", shown == 0 ? verb : "in expansion of", e.name)) break;
        more = srcpos_expansion(e.call_site.expansion, &e);
    }
    // The count comes from the record, so a panic never walks a long chain. A
    // truncated chain dropped records the count can't know: "at least".
    size_t rest = (more ? e.depth : 0) + (truncated ? 1 : 0);
    if (rest == 0) return;
    SrcLoc nowhere = {0, 0, 0};
    diagnostic_add_note(d, nowhere, "... and %s%zu more expansion%s", truncated ? "at least " : "", rest,
                        rest == 1 ? "" : "s");
}

const char *diagnostic_category_name(DiagnosticCategory category) {
    switch (category) {
        case DIAGNOSTIC_SYNTAX_ERROR: return "syntax error";
        case DIAGNOSTIC_PARSE_ERROR: return "parse error";
        case DIAGNOSTIC_PANIC: break;
    }
    return "panic";
}

void diagnostic_report(const Diagnostic *d) {
    fflush(stdout);
    if (d->line != 0) {
        fprintf(stderr, "%s:%zu:%zu: ", srcpos_source_name(d->source), d->line, d->column);
    }
    fprintf(stderr, "%s: ", diagnostic_category_name(d->category));
    // Every byte of the message, NULs included, as print/write do on stdout
    fwrite(d->message, 1, d->message_length, stderr);
    fputc('\n', stderr);
    if (d->excerpt[0] != '\0') {
        fprintf(stderr, "    %s\n", d->excerpt);
        if (d->underline_width > 0) {
            fprintf(stderr, "    %*s", (int)d->underline_start, "");
            for (size_t i = 0; i < d->underline_width; i++) fputc('^', stderr);
            fputc('\n', stderr);
        }
    }
    for (size_t i = 0; i < d->note_count; i++) {
        fprintf(stderr, "  %s", diagnostic_note_text(d, i));
        SrcLoc at = d->notes[i].at;
        if (at.pos != 0) {
            fprintf(stderr, " at %s:%zu:%zu", srcpos_source_name(at.source), srcpos_line(at.pos),
                    srcpos_column(at.pos));
        }
        fputc('\n', stderr);
    }
    if (d->hint[0] != '\0') fprintf(stderr, "  hint: %s\n", d->hint);
    fflush(stderr);
}
