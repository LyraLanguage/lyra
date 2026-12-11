#include "cli/program_args.h"
#include <stdlib.h>
#include <string.h>

static int count = 1;
static char **items = NULL;

void program_args_set(int argc, char **argv) {
    char **copy = malloc(sizeof(char *) * (size_t)(argc > 0 ? argc : 1));
    if (copy == NULL) abort();
    for (int i = 0; i < argc; i++) {
        size_t len = strlen(argv[i]) + 1;
        copy[i] = malloc(len);
        if (copy[i] == NULL) abort();
        memcpy(copy[i], argv[i], len);
    }
    // A replaced array is leaked on purpose: this is called once per process.
    items = copy;
    count = argc;
}

int program_args_count(void) {
    return count;
}

const char *program_args_get(int index) {
    return items == NULL ? "" : items[index];
}
