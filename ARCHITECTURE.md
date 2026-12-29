# Lyra: Implementation Architecture

A map of the C interpreter. The rules for changing each part live next to it, in a `README.md` in each directory under `src/`: read the one for the code you're about to touch. What each built-in does is in its doc string and the generated [docs/reference/](docs/reference/index.md). History is in git and the issues.

## Source layout
Every project `#include` is written relative to `src/` (`#include "gc/gc.h"`), in `src/`, `tests/` and `bench/` alike: `src/` is the one include directory.

- **[src/types/](src/types/README.md):** `Value` and every type, equality (`values_equal`), the dict/set trie (CHAMP), hashing (SipHash and what each type feeds it), and printing (`repr`). Read it before adding a type or changing equality, hashing or printing.
- **[src/gc/](src/gc/README.md):** the mark-and-sweep collector, the heap its objects live in, its shadow-stack roots and stress mode, and the optional GC statistics. Its rooting rule applies to all C code that allocates.
- **[src/panic/](src/panic/README.md):** panics (`setjmp`/`longjmp` to a C handler), the stack guard that turns C stack exhaustion into a panic, and running out of memory.
- **[src/reader/](src/reader/README.md):** the lexer and parser: byte input with positions, parse statuses, diagnostics, and the syntax the reader accepts.
- **[src/eval/](src/eval/README.md):** the evaluator (`run`, a trampoline for proper tail calls), argument binding, eager macro expansion (each top-level form expanded completely before it runs), quasiquote, closure frames, and bodies and top-level forms (static block scope for `define`).
- **[src/builtins/](src/builtins/README.md):** the intrinsics and the prelude, including the module system and evaluation contexts (`%eval`).
- **[src/doc/](src/doc/README.md):** documentation lookup and the built-in doc table that `docs/reference/` is generated from.
- **[src/platform/](src/platform/README.md):** OS-specific code behind platform-neutral headers, and the Windows rules.
- **[src/cli/](src/cli/README.md):** the `lyra` executable: argument splitting, the REPL, file and `-c` mode, top-level panic handlers.

## Rules that cross directories
- **GC rooting.** Any C code that holds a GC object across a call that may allocate must root it ([gc](src/gc/README.md#the-rooting-rule)). It applies everywhere, not just in `gc/`, and stress mode is how you check it.
- **Panics unwind with `longjmp`.** Only C installs handlers, never inside the evaluator, and the parser never panics ([panic](src/panic/README.md)). A second OS thread shares the main `ExecContext` (handlers, message, stack limit) until it installs its own with `exec_context_set_current`.
- **Recursion over Lyra data calls `stack_guard_check()`**, wherever it is ([panic](src/panic/README.md#the-stack-guard)).
- **Top-level forms are evaluated with `eval_top_level`,** not `eval_s_expr`, wherever they come from (the REPL, files, `%eval`, tests): only it expands the form's macro calls before running it, and performs a `define`, which panics anywhere but the top level of a body or a file. Code that skips it panics at its first macro call ([eval](src/eval/README.md#macros-are-expanded-before-the-code-runs-167)).
- **Proper tail calls are guaranteed** by the language, so a special form with a tail position must use `eval_tail`/`apply_tail` to keep it ([eval](src/eval/README.md#proper-tail-calls-are-a-guarantee)).
- **Every built-in is documented** in `src/doc/doc_builtins.c`, and `docs/reference/` is regenerated when a doc changes ([doc](src/doc/README.md)).
- **Global C names are prefixed**, because `windows.h` defines many short ones ([platform](src/platform/README.md#rules)).

## Build
CMake is the only build system. `CMakeLists.txt` globs every `.c` under `src/` (`GLOB_RECURSE ... CONFIGURE_DEPENDS`) into the `lyra_core` library, which the `lyra` executable (`src/cli/main.c`), the tests and `lyra_bench` link against, so a new source file needs no list edit. Tests under `tests/` are discovered the same way. Every file that builds against `lyra_core` is compiled with `src/panic/oom.h` force-included ([panic](src/panic/README.md#out-of-memory)). Configure out of source (`cmake -S . -B build`); a guard rejects an in-source configure, but CMake leaves a stray `CMakeCache.txt`/`CMakeFiles/` before it fails, so delete those if it happens.

Options, each best in its own build directory: `-DLYRA_HEAVY_TESTS=ON` (register the heavy test tier), `-DLYRA_GC_STRESS=ON` (collect on every allocation; see [gc](src/gc/README.md#checking-your-work)), `-DLYRA_GC_STATS=ON` (GC measurement), `-DLYRA_GC_MALLOC=ON` (one `malloc` per GC object, for valgrind; see [gc](src/gc/README.md#the-heap)), `-DLYRA_SANITIZE=undefined,address` (sanitizers, GCC/Clang only; see Testing), `-DLYRA_FUZZ=ON` (the libFuzzer targets in `fuzz/`, clang only, already ASan and UBSan, so not with `LYRA_SANITIZE`; see [fuzz](fuzz/README.md)), `-DCMAKE_BUILD_TYPE=Release`, and the `DEBUG_*` trace flags listed in [eval](src/eval/README.md#debug-output).

- **vcpkg** is a submodule at `external/vcpkg/` and supplies uthash, Check and replxx; the first configure bootstraps it. `./external/vcpkg/vcpkg search <name>` finds a package.
- **In a git worktree** the submodule is empty, so point CMake at the main checkout's copy: `cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE="$(git rev-parse --path-format=absolute --git-common-dir)/../external/vcpkg/scripts/buildsystems/vcpkg.cmake"`. `.claude/bin/check.py` does this itself.
- **MSVC and CMake quirks:** uthash ships no CMake config, hence `find_path(UTHASH_INCLUDE_DIR ...)`. Check exports `Check::check` or `Check::checkShared`, picked by a generator expression. `find_package(Threads)` must precede `find_package(replxx)`. replxx is C++ and its target doesn't declare the C++ runtime, so the `lyra` executable is linked as C++ (`LINKER_LANGUAGE CXX`); the tests don't use replxx and stay C. The `lyra` executable gets an 8 MiB stack on MSVC (`/STACK`), matching Linux; test binaries keep 1 MiB.
- **A stalled MSVC build:** when two worktrees build at once, a `cl.exe` has been seen to sit idle for ten minutes (perhaps contention over `mspdbsrv.exe`). Kill it and rebuild before debugging anything else.

## Testing
`ctest --test-dir build -C Debug` runs the default tier. The unit tests use [Check](https://libcheck.github.io/check/), one binary per `tests/test_*.c`; `tests/cli_process_test.cmake` runs the real executable, and `tests/oom/` fails allocations inside utstring, utarray and uthash in a process of their own.

- **Keep the default tier fast** (about 5 s in a Windows Debug build): every agent runs it several times per task. Put slow stress tests in the heavy tier: a TCase tagged `TEST_TIER_HEAVY`. Each binary with one calls `run_test_tier` from `main` ([tests/test_support.h](tests/test_support.h)): no arguments runs the untagged TCases, `--heavy` the tagged ones. CMake registers a `<name>_heavy` ctest entry, labelled `heavy`, for any test source mentioning `TEST_TIER_HEAVY`, but only with `-DLYRA_HEAVY_TESTS=ON`. Run one tier with `ctest -L heavy` or `ctest -LE heavy`.
- **"Deeper than the stack" tests size themselves from the real stack** with `depth_to_exhaust_stack()` (the stack left divided by 16 bytes, the smallest possible frame) instead of fixed depths, so they stay fast on Linux's 8 MiB stack and still trip the guard on Windows' 1 MiB. Their assertions fail if the depth is too small to trip it.
- **Constant-stack tests** lower the stack guard's budget instead of looping a million times: the default-tier `TailCalls` TCase runs every tail loop twice as many times as an 8 KiB budget allows at 16 bytes a frame (`TEST_STACK_BUDGET` in [tests/test_support.h](tests/test_support.h): 64 KiB in a sanitizer build, whose frames are bigger), with a non-tail control that must panic. `TailCallsHeavy` runs the full lengths on the real stack.
- **GC stress:** `cmake -S . -B build-stress -DLYRA_GC_STRESS=ON`, build, `ctest --test-dir build-stress -C Debug`. Tests shrink loops under `#ifdef LYRA_GC_STRESS`; `cli_process_test` skips its deep-recursion cases; `CK_TIMEOUT_MULTIPLIER=20` is set on each test, since Check enforces a 4 s timeout where it forks (Linux).
- **Sanitizers:** `cmake -S . -B build-san -DLYRA_SANITIZE=undefined,address` (either or both; GCC or Clang, so in WSL from Windows), build, `ctest --test-dir build-san`. UBSan and ASan with LeakSanitizer; CMake sets their options on each ctest entry, including `exitcode=99` so that a report can't pass for a panic's status 1; any report then fails its test (`cli_process_test` also fails a case whose stderr holds one). Each forked Check test is leak-checked as it exits: a test frees what it allocates (`gc_free_all`). Suppressions live in `tests/sanitizers/`, each with its reason; real bugs get an issue instead. `check.py --linux --sanitize ubsan,address` runs it from Windows ([.claude/README.md](.claude/README.md), "Linux checks in WSL"). It isn't in CI.
- **Coverage-guided fuzzing** (libFuzzer, clang, Linux or WSL): `fuzz/run.sh TARGET SECONDS` builds a target with `-DLYRA_FUZZ=ON` under ASan and UBSan and fuzzes the reader, number literals or the `repr`/`read` round trip. It runs locally only, outside ctest and CI ([fuzz/README.md](fuzz/README.md)).
- **Testing panics:** see [panic](src/panic/README.md) for `ck_assert_panics` and why assertions stay outside the protected region.
- **Finding slow tests:** a checked fixture that prints `tcase_name()` and the elapsed `clock()` works under Check's no-fork mode; Check's XML log doesn't record durations on Windows.

Where things are tested:

| File | Covers |
|---|---|
| `test_eval.c` | evaluation, special forms, macros, quasiquote, recursion, tail calls, frames, `match`, print, panics, the stack guard, GC under deep and long data |
| `test_eager_expansion.c` | eager macro expansion (#167): the #120 example, code that never runs is expanded, define before use, splitting a top-level `begin`, `define-macro` only at a top level, what the walker treats as code (quote, quasiquote depth, `match` patterns, `dict`, `doc`, spread arguments), local shadowing, `%eval` and module files, that the walker knows every special form, `let`'s syntax and evaluation and the names nothing can bind (#399), endless expansion (#342), and code shared between contexts (#355), with a seeded generated test (`LYRA_EXPANSION_FUZZ_ITERS`, `_SEED`) |
| `test_expander.c` | what `expand_expression` returns: new code that shares what didn't change, the source untouched, positions kept (#355) |
| `test_define_scope.c` | static block scope for `define` (#121): the research's cases 1-9 (case 9: a program's definitions shadow prelude names, #286), letrec* bodies and uninitialized locals, repeated names in a body and in a file, `define` outside a body or top level, macro calls at body level, REPL redefinition |
| `test_module.c` | file modules: `import`/`export`, module scope, re-export, cycles, paths and libraries, loading once, the definitions-only rule, the Q9 gap, one prelude shared by every module and context and never written to (#346) |
| `test_module_fuzz.c` | seeded fuzz of the loader against a reference model: random module graphs (load order, loaded once, cycles, hoisting, faults, values bound), malformed `import`/`export` forms, path normalization; `LYRA_MODULE_FUZZ_ITERS`, `_SEED`, `_MODS` and `_TRACE` run more or show the scenarios |
| `test_eval_env.c` | `%make-eval-env`/`%eval`: isolation, persistence, shadowing prelude names without breaking the prelude, tail position, GC, `import` in a context |
| `test_parser.c` | lexing and parsing: literals and bounds, `true`/`nil`/`inf` and the `nan` error, `@"..."` escaped symbols, `#` comments, the `;` and `<letter` errors, NUL bytes, positions across forms, line endings, unbalanced-paren diagnostics, nesting depth, a decimal-comma locale |
| `test_reader_fuzz.c` | seeded fuzz of the reader against a small reference model |
| `test_number_fuzz.c` | seeded fuzz of number literals, floats checked against exact arithmetic (`exact_float.h`), and of int arithmetic (`div` and `mod` included) against a model |
| `test_decimal.c` | decimal to double: published hard cases, ties at every binary exponent, limits; the ASCII character classes |
| `test_read.c` | `read`/`read-many`: round trips with `repr`, failures as `missing`, NUL bytes, nesting depth |
| `test_srcpos.c` | source positions (#66): what the reader stamps, quasiquote and macro expansion keeping them, `%source-position`, panic locations and expansion chains, state after a panic, the expansion table staying bounded, loop macros and capped chains (#288; heavy tier: 300,000 iterations) |
| `test_repr_props.c` | property tests of printing: `repr`/`read` round trip (symbols with any name included), unreadable values staying unreadable, `string` vs `repr`, `print`/`write` |
| `test_string.c` | the string intrinsics, and NUL bytes through equality, hashing, printing, symbols, paths and panics |
| `test_dict.c` | SipHash vectors, value hashing, CHAMP persistence, collisions and `champ_validate`, dict and set intrinsics |
| `test_list.c` | list operations from C |
| `test_gc_heap.c` | the GC's heap: random allocations of every size, memory after a peak, closures' tables, and that freed objects are poisoned, quarantined and reported when marked or written |
| `gc/` | a GC bug the collector detects ends the process at once, on Windows too |
| `test_doc.c` | the doc table against the bindings, lookup, `(doc ...)`, wrapping, `--all`, Markdown |
| `test_cli.c` | `cli_parse`, `(command-line-args)`, `exit` |
| `test_platform_console.c` | the Windows console code page |
| `test_windows_headers.c` | `windows.h` and `types/value.h` in one translation unit |
| `cli_process_test.cmake` | the real executable: output, exit statuses, REPL via stdin, UTF-8 arguments, diagnostics, stack overflow, `lyra doc`, `docs/reference/` up to date, module paths relative to the importing file, libraries in `lib/` beside the entry file, positions in module files |

## Continuous integration
`.github/workflows/ci.yml` runs on every pull request, on every merge queue entry (`merge_group`), on pushes to `main`, and on manual dispatch, with one job per build path and `fail-fast: false`:
- **Linux (CMake)** and **Windows (CMake, MSVC)**: configure with `-DLYRA_HEAVY_TESTS=ON` (Windows passes no `-G`, so it follows the runner's newest Visual Studio), build, then `ctest -LE heavy` and `ctest -L heavy --no-tests=error` as separate steps. Both also run the `.claude/bin` script tests (`python -m unittest discover -s .claude/bin -p "test_*.py"`).
- **Linux (CMake, GC stress)**: both tiers under `-DLYRA_GC_STRESS=ON`.

**Skipping the C build.** A first job, `changes`, lists the files a pull request touches (the GitHub API). If none matches the C-relevant list (`src/`, `tests/`, `bench/`, `cmake/`, `lib/`, `external/`, `docs/reference/`, `.github/`, `CMakeLists.txt`, `vcpkg*.json`, `.gitmodules`, `.gitattributes`, `.claude/bin/` for its script tests, and any `.lyra` file), every step of the three build jobs is skipped, and they finish in seconds and report success. Pushes to `main`, merge queue entries and manual runs always build. When in doubt, add the path to the pattern: a missed path lets a broken C build merge. The jobs run but skip their steps (only on an explicit `false` from `changes`: a failed `changes` job, an API error, a push or a PR of 3000+ files all build) rather than being skipped by a workflow-level `paths:` filter, which leaves the required checks Pending, or by a job-level `if:`, whose behaviour for a skipped matrix job's check names is not something to rely on while the `main` ruleset requires the three names. The path filter is `.github/scripts/c_relevant.sh`, tested by `.claude/bin/test_c_relevant.py`. Keep the three names (`Linux (CMake)`, `Windows (CMake, MSVC)`, `Linux (CMake, GC stress)`) in step with the ruleset.

Checkout is recursive, for `external/vcpkg`. vcpkg builds every dependency from source, so its binary cache (`VCPKG_BINARY_SOURCES`) is kept with `actions/cache`, keyed by OS, vcpkg commit, `vcpkg.json` and runner image version, with prefix restore keys. Locally, `.claude/bin/check.py` runs the same build, tests, GC stress and `docs/reference` checks before a push ([.claude/README.md](.claude/README.md), "Pre-push check"). On Windows, `check.py --linux` runs them in WSL as well, on Fedora, whose GCC is newer than the Ubuntu runner's, so CI stays the authority ([.claude/README.md](.claude/README.md), "Linux checks in WSL").

## Benchmarks
`lyra_bench` ([bench/bench.c](bench/bench.c)) is built by CMake but not run by the tests: `lyra_bench WORKLOAD [N]`, `lyra_bench list`, or `bench/run.sh PATH/TO/lyra_bench [N]` for all of them. It reports GC objects and bytes per iteration (from the GC's cumulative counters), peak process memory growth per iteration and wall time. Add a workload to the table in bench.c. GC measurement workloads and their driver are in [bench/gc/](bench/gc/README.md). For changes that might make Lyra slower, `bench/instr.py` compares instruction counts of two commits, which don't depend on what else the machine is doing ([bench/README.md](bench/README.md)).
