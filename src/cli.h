#pragma once

// Command-line splitting for the `lyra` executable (see main.c).
//
//     lyra [options] [--] [file [args...]]
//     lyra [options] -c CODE [args...]
//
// Interpreter flags come before the file; the first non-flag argument is the
// file and everything after it (or after `-c CODE`) belongs to the program,
// so `lyra build.lyra -c x` runs build.lyra with arguments "-c" and "x". An
// optional `--` ends interpreter flags, for a file whose name starts with '-'.

typedef enum {
    CLI_REPL,
    CLI_FILE,
    CLI_COMMAND,
    CLI_HELP,
    CLI_ERROR,
} CliMode;

typedef struct {
    CliMode mode;
    // CLI_FILE: the file path. CLI_COMMAND: the code. Otherwise NULL.
    const char *source;
    // What `(command-line-args)` returns: the file path ("-c" for CLI_COMMAND,
    // "" for the REPL) then the program's arguments. Strings point into the
    // original argv (or are literals); the array itself is malloc'd, so free
    // it with cli_free.
    char **program_args;
    int program_argc;
    // CLI_ERROR: a message for stderr (no "Error: " prefix), and the offending
    // argument (may be NULL).
    const char *error;
    const char *error_arg;
} CliOptions;

// Split argv (argv[0] is the interpreter). Never fails except through
// CLI_ERROR in the result.
CliOptions cli_parse(int argc, char **argv);

void cli_free(CliOptions *options);
