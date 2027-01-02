# cli/: the `lyra` executable

`main.c` is the entry point: the REPL, file and `-c` mode, and the top-level panic handlers. `cli.c` splits the command line (`cli_parse`); `program_args.c` holds what `(command-line-args)` returns. `main.c` is the only source not in the `lyra_core` library the tests link against, so logic the tests need belongs in `cli.c` or elsewhere.

## Rules
- **Argument splitting:** interpreter flags (`-c CODE`, `-h`/`--help`, `--`) come before the file. The first non-flag argument is the file, and everything after it (or after `-c CODE`) belongs to the program and is never interpreted. `doc` is a subcommand only as the first argument. The usage comment in `cli.h` is the spec; tests/test_cli.c pins it.
- **Startup order matters:** `main` replaces `argv` with `platform_utf8_argv` first, calls `platform_console_use_utf8` before `replxx_init`, and opens the script with `platform_fopen_utf8` (see [../platform/README.md](../platform/README.md)).
- **Top-level handlers** are the only `setjmp` sites outside tests, so keep `repl_eval` and `run_source` small (see [../panic/README.md](../panic/README.md)):
  - REPL: prints the error to stderr (`panic_report`) and returns to the prompt. Definitions made before the panic are kept. Printing the result is inside the protected region, since printing a deep value can hit the stack guard.
  - File and `-c` mode: prints it, a syntax error in the program included, and exits with `panic_exit_status()` (1 unless `panic-with-status` set it).
  - An exit from inside a run goes through `lyra_exit`, which flushes stdout and stderr. `main` itself returns (the normal end, `-h`, a usage error, `lyra doc`). A malformed `LYRA_HASH_SEED` calls plain `exit(1)` in the middle of a run (types/hash.c), and running out of memory or a detected GC bug aborts ([../panic/README.md](../panic/README.md#out-of-memory)).
- **File mode runs the entry file by its kind** (#122): `eval_source` parses the whole source (a syntax error anywhere exits before any form runs), puts its literal imports first (`module_hoist_imports`; a REPL entry and `-c` code are hoisted the same way, each a unit of its own), evaluates each form through `module_eval_entry_form` and ends with `module_finish_entry`, which calls a module's `main` (see [../builtins/README.md](../builtins/README.md#modules-122)). `-c` code is always a script.
- **Top-level forms go through `eval_top_level`** (eval/body.h), the REPL's included, so they may define names. File and `-c` mode call `module_track_definitions` on the program's frame first: a name defined twice there panics (#121). Then they call `module_declare_file`, so each definition covers the whole file (#400). The REPL does neither, so it may redefine, and a built-in's name keeps its meaning until it is defined.
- **Only the REPL echoes values** (#172). File and `-c` runs print just what the program prints.
- **User code runs in the program's own frame** (`module_new_program`, #286), a child of the prelude's root, not in the root itself: file mode, `-c`, the REPL and `lyra doc` all get it as `global`. So a user definition of a prelude name shadows it for the user's code and never changes what the prelude's functions do.
- **GC:** `main` roots the program's frame (and through it the prelude's root) for the whole run; anything else held across an allocating call follows the rooting rule in [../gc/README.md](../gc/README.md#the-rooting-rule).
- **The GC collects** after each REPL entry and after a file or `-c` run, on top of collecting during evaluation.

## The REPL
- Line editing is **replxx** (libedit has no MSVC port).
- **Multi-line entries** (#105): lines accumulate (joined with `\n`) until the entry parses. `classify_entry` parses the text first, leaving a syntax error in `panic_diagnostic()`: `PARSE_INCOMPLETE` reads another line at a `... ` prompt indented by `parse_open_depth`; any other error is reported at once and the entry is dropped. A complete entry's forms are evaluated in order; a panic abandons the rest.
- Ctrl-C clears the entry; Ctrl-D mid-entry reports the unclosed form, then exits as at the end of a file. History gets one item per finished entry.
- Piped stdin takes the same loop, but replxx prints no prompts without a TTY, so `cli_process_test` can't cover the prompt. `tests/repl_prompt_test.py` types at one through a pseudo-terminal, on Linux and macOS.

## Tests
tests/test_cli.c covers `cli_parse` and `(command-line-args)`. tests/cli_process_test.cmake runs the real executable: output, exit statuses, `--`, `-c`, REPL input via stdin, UTF-8 arguments, parse diagnostics with positions, stack overflow, `lyra doc`, and that `docs/reference/` is up to date. The exact text of every error is in tests/errors (../panic/README.md, "Diagnostics").
