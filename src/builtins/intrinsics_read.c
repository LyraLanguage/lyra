// `read` and `read-many`: the parser as data-returning functions, so programs
// can look at source code without evaluating it.
//
// Failure convention (as in intrinsics_string.c): malformed input returns
// `missing` rather than panicking, silently (the parser's stderr message is
// suppressed). Wrong argument types still panic. Positions and readable
// errors are future work; the parser already knows where it failed
// (ParseStatus, and the ParseSource's line and column), so a later version can surface that here.
//
// Memory: the parser frees its own tokens on every path, including failure,
// and parsed Values are GC-managed. The GC can run during any allocation, so
// the source string and every form built here are rooted (GC_ROOT) while
// later forms are parsed.

#include "builtins/intrinsics.h"
#include "panic/panic.h"
#include "reader/parser.h"
#include "types/repr.h"
#include "types/list.h"
#include "types/string.h"

static Value *expect_source(GC *gc, const char *name, Value *args) {
    int got = list_length(args);
    if (got != 1) {
        lyra_panic("%s expects exactly 1 argument, but got %d", name, got);
    }
    Value *v = list_head(args);
    if (v->type != TYPE_STRING) {
        lyra_panic("%s expects a string, but got %s", name, utstring_body(repr(gc, v)));
    }
    return v;
}

Value *intrinsic_read(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (read "src") => the first top-level form, or `missing` if there is none
    // or it is malformed.
    size_t roots = gc_root_depth(gc);
    Value *src = expect_source(gc, "read", args);
    GC_ROOT(gc, src);
    ParseSource source;
    parse_source_init(&source, utstring_body(src->data.as_string), utstring_len(src->data.as_string));
    ParseStatus status;
    Value *form = parse_next(gc, &source, &status, true);
    gc_root_restore(gc, roots);
    return status == PARSE_OK ? form : MISSING;
}

Value *intrinsic_read_many(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (read-many "src") => list of all top-level forms; `()` for no forms;
    // `missing` if any form is malformed.
    size_t roots = gc_root_depth(gc);
    Value *src = expect_source(gc, "read-many", args);
    GC_ROOT(gc, src);
    ParseSource source;
    parse_source_init(&source, utstring_body(src->data.as_string), utstring_len(src->data.as_string));
    Value *forms = NIL;
    GC_ROOT(gc, forms);
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(gc, &source, &status, true);
        if (status == PARSE_EOF) break;
        if (status != PARSE_OK) {
            gc_root_restore(gc, roots);
            return MISSING;
        }
        GC_ROOT(gc, form);
        list_push(gc, form, &forms);
        gc_root_restore(gc, roots + 2);  // drop `form`, keep src and forms
    }
    Value *result = list_reverse(gc, forms);
    gc_root_restore(gc, roots);
    return result;
}
