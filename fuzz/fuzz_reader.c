// libFuzzer target: the reader on arbitrary bytes (#298).
//
// The input is source text. It is read form by form with parse_next, as
// file mode and `read-many` do, with diagnostics on, so the error-reporting
// paths (report_unclosed, the number excerpts) run too. Properties
// (src/reader/README.md, "Report a status, never panic"):
//   * no crash, no ASan/UBSan report, no leak (libFuzzer checks leaks per input);
//   * every call ends in one of the five statuses, a form iff PARSE_OK;
//   * PARSE_TOO_DEEP is always blamed on the text (parse_text_too_deep), since
//     each input is read on a fresh stack, and its depth fields are set only
//     with that status (#316);
//   * a form read moves the cursor forward and never past the end;
//   * reading stops at any status but PARSE_OK (no hang).
// parse_open_depth, the REPL's prompt helper, runs over the same bytes.
// Run it with fuzz/run.sh reader SECONDS (fuzz/README.md).

#include <stdbool.h>
#include "fuzz_support.h"
#include "gc/gc.h"
#include "reader/parser.h"
#include "types/value.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    GC gc;
    gc_init(&gc);
    static Diagnostic diag;
    ParseSource src;
    parse_source_init(&src, (const char *)data, size);
    for (;;) {
        size_t before = src.pos;
        ParseStatus status = (ParseStatus)-1;
        Value *form = parse_next(&gc, &src, &status, &diag);
        FUZZ_CHECK(status == PARSE_OK || status == PARSE_EOF || status == PARSE_ERROR ||
                   status == PARSE_INCOMPLETE || status == PARSE_TOO_DEEP, "status %d",
                   (int)status);
        if (status == PARSE_TOO_DEEP) {
            FUZZ_CHECK(parse_text_too_deep(&src), "too deep at depth %zu on a fresh stack",
                       src.too_deep_depth);
        } else {
            FUZZ_CHECK(src.too_deep_depth == 0, "depth %zu recorded with status %d",
                       src.too_deep_depth, (int)status);
        }
        if (status != PARSE_OK && status != PARSE_EOF) {
            FUZZ_CHECK(diag.line >= 1 && diag.column >= 1 && diag.message_length > 0,
                       "status %d without a diagnostic", (int)status);
        }
        FUZZ_CHECK((form != NULL) == (status == PARSE_OK), "form %p with status %d",
                   (void *)form, (int)status);
        if (status != PARSE_OK) break;
        FUZZ_CHECK(src.pos > before && src.pos <= size,
                   "a form read moved the cursor from %zu to %zu (input %zu bytes)", before,
                   src.pos, size);
    }
    (void)parse_open_depth((const char *)data, size);
    gc_free_all(&gc);
    return 0;
}
