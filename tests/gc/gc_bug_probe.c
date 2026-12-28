// Makes one GC bug happen and lets the collector's report end the process
// (gc_bug_test.cmake runs it). It has to end by itself: on Windows, abort() in
// a Debug build opens a message box and waits, unless told not to. So this
// deliberately does nothing about that box, as in the test binaries. Check's
// own way to test an abort needs fork, which Windows lacks.
#include <stdio.h>
#include <string.h>
#include "gc/gc.h"
#include "gc/heap.h"

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "";
    GC gc;
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);
    Value *v = gc_alloc_value(&gc, TYPE_INT, (ValueData){.as_int = 42});
    if (strcmp(which, "marked") == 0) {
        gc_collect(&gc, NULL);  // frees v, which isn't rooted
        GC_ROOT(&gc, v);
        gc_collect(&gc, NULL);
    } else if (strcmp(which, "written") == 0) {
#if !GC_POISON
        puts("not checked in this build");
        return 0;
#endif
        for (int i = 0; i <= GC_QUARANTINE; i++) gc_collect(&gc, NULL);
        v->data.as_int = 7;
        for (int i = 0; i < 10; i++) gc_alloc_value(&gc, TYPE_INT, (ValueData){.as_int = i});
    } else if (strcmp(which, "cons") == 0) {
        gc_alloc_value(&gc, TYPE_CONS, (ValueData){.as_cons = NULL});
    }
    fputs("survived\n", stderr);
    return 0;
}
