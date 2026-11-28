#include "cli.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Program args = `first`, then argv[from..argc).
static void set_program_args(CliOptions *o, const char *first, int argc, char **argv, int from) {
    int rest = from < argc ? argc - from : 0;
    o->program_args = malloc(sizeof(char *) * (size_t)(rest + 1));
    if (o->program_args == NULL) abort();
    o->program_args[0] = (char *)first;
    for (int i = 0; i < rest; i++) {
        o->program_args[i + 1] = argv[from + i];
    }
    o->program_argc = rest + 1;
}

static CliOptions run_file(CliOptions o, int argc, char **argv, int file_index) {
    o.mode = CLI_FILE;
    o.source = argv[file_index];
    set_program_args(&o, argv[file_index], argc, argv, file_index + 1);
    return o;
}

CliOptions cli_parse(int argc, char **argv) {
    CliOptions o = {CLI_REPL, NULL, NULL, 0, NULL, NULL};

    int i = 1;
    for (; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--") == 0) {
            // The next argument, if any, is the file even if it starts with '-'.
            if (i + 1 < argc) return run_file(o, argc, argv, i + 1);
            break;
        }
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            o.mode = CLI_HELP;
            return o;
        }
        if (strcmp(arg, "-c") == 0) {
            if (i + 1 >= argc) {
                o.mode = CLI_ERROR;
                o.error = "-c requires code to execute";
                return o;
            }
            o.mode = CLI_COMMAND;
            o.source = argv[i + 1];
            set_program_args(&o, "-c", argc, argv, i + 2);
            return o;
        }
        if (arg[0] == '-' && arg[1] != '\0') {
            o.mode = CLI_ERROR;
            o.error = "unknown option; use -- before a file name that starts with a dash";
            o.error_arg = arg;
            return o;
        }
        return run_file(o, argc, argv, i);
    }

    set_program_args(&o, "", argc, argv, argc);
    return o;
}

void cli_free(CliOptions *options) {
    free(options->program_args);
    options->program_args = NULL;
}
