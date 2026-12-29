// Fails one allocation inside utstring, utarray or uthash and lets the
// library's out-of-memory hook end the process (#394). oom_test.cmake runs it.
// The libraries are macros, so redefining malloc and realloc here, before
// their headers, makes them fail on demand without using any memory. It
// deliberately does nothing about the hooks themselves: they must arrive by
// the build's force-include (src/panic/oom.h), as in any other file.
#include "platform/platform_console.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int allocations_fail = 0;

static void *probe_malloc(size_t size) {
    return allocations_fail ? NULL : malloc(size);
}

static void *probe_realloc(void *p, size_t size) {
    return allocations_fail ? NULL : realloc(p, size);
}

#define malloc(size) probe_malloc(size)
#define realloc(p, size) probe_realloc(p, size)

#include <utarray.h>
#include <uthash.h>
#include <utstring.h>

typedef struct {
    int key;
    UT_hash_handle hh;
} Entry;

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "";
#ifdef _MSC_VER
    // No Windows Error Reporting, which takes over a second per abort.
    _set_abort_behavior(0, _CALL_REPORTFAULT);
#endif
    // As lyra does. Without it a Debug build waits on a message box here, and
    // the case times out.
    platform_no_abort_dialog();
    UT_string *s;
    UT_array *array;
    if (strcmp(which, "string-new") == 0) {
        allocations_fail = 1;
        utstring_new(s);
    } else if (strcmp(which, "string-grow") == 0) {
        utstring_new(s);
        allocations_fail = 1;
        utstring_reserve(s, 1000);
    } else if (strcmp(which, "string-printf") == 0) {
        utstring_new(s);
        allocations_fail = 1;
        utstring_printf(s, "%1000d", 1);
    } else if (strcmp(which, "array-new") == 0) {
        allocations_fail = 1;
        utarray_new(array, &ut_int_icd);
    } else if (strcmp(which, "array-grow") == 0) {
        utarray_new(array, &ut_int_icd);
        allocations_fail = 1;
        int value = 1;
        utarray_push_back(array, &value);
    } else if (strcmp(which, "hash-new") == 0) {
        Entry *table = NULL;
        Entry entry = {.key = 1};
        allocations_fail = 1;
        HASH_ADD_INT(table, key, &entry);
    }
    fprintf(stderr, "oom_probe: \"%s\" did not run out of memory\n", which);
    return 0;
}
