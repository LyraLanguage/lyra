#pragma once

// The program's own command-line arguments, as seen by `(command-line-args)`:
// the script path (or "-c", or "" in the REPL) followed by the arguments after
// it. main.c sets them once at startup; until then (e.g. in unit tests) the
// list is the REPL's single empty string.

// Copy `argc` strings from `argv` as the arguments.
void program_args_set(int argc, char **argv);

int program_args_count(void);
const char *program_args_get(int index);
