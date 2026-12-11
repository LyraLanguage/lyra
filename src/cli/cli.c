#include "cli/cli.h"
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

// lyra doc NAME | --all | --markdown DIR (argv[1] is "doc").
static CliOptions parse_doc(CliOptions o, int argc, char **argv) {
    o.mode = CLI_DOC;
    if (argc == 3 && strcmp(argv[2], "--all") == 0) {
        o.doc_action = CLI_DOC_ALL;
    } else if (argc == 4 && strcmp(argv[2], "--markdown") == 0) {
        o.doc_action = CLI_DOC_MARKDOWN;
        o.doc_arg = argv[3];
    } else if (argc == 3 && strcmp(argv[2], "--markdown") != 0) {
        // Any other single argument is a name, even one starting with '-' (`-`).
        o.doc_action = CLI_DOC_NAME;
        o.doc_arg = argv[2];
    } else {
        o.mode = CLI_ERROR;
        o.error = "usage: lyra doc NAME | lyra doc --all | lyra doc --markdown DIR";
    }
    return o;
}

CliOptions cli_parse(int argc, char **argv) {
    CliOptions o = {CLI_REPL, NULL, NULL, 0, NULL, NULL, CLI_DOC_NAME, NULL};

    if (argc >= 2 && strcmp(argv[1], "doc") == 0) {
        o = parse_doc(o, argc, argv);
        set_program_args(&o, "", argc, argv, argc);
        return o;
    }

    for (int i = 1; i < argc; i++) {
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
