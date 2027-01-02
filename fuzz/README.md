# fuzz/: coverage-guided fuzzing with libFuzzer

The fuzzers in `tests/` (`test_reader_fuzz.c`, `test_number_fuzz.c`, `test_module_fuzz.c`) generate inputs at random from a grammar and run in every build. The targets here are different: libFuzzer mutates inputs and keeps the ones that reach new code, so they find inputs no hand-written generator produces. They need clang, run locally on Linux (in WSL from Windows), and are not part of ctest or CI.

## Targets
Each `fuzz_<name>.c` is one executable, `fuzz_<name>`, built only with `-DLYRA_FUZZ=ON` and instrumented with ASan, UBSan (no recovery) and libFuzzer's coverage. `lyra_core` is instrumented too, so a memory error anywhere in it is a crash. libFuzzer also checks for leaks after each input.

| Target | Input | Properties |
|---|---|---|
| `reader` | source bytes, read form by form with `parse_next` (with a `Diagnostic` to fill in), then `parse_open_depth` | no crash, leak or hang; each call ends in one of the five statuses, with a form iff `PARSE_OK`; `PARSE_TOO_DEEP` is always blamed on the text (`parse_text_too_deep`), since each input is read on a fresh stack; each form moves the cursor forward, never past the end ([../src/reader/README.md](../src/reader/README.md), "Report a status, never panic") |
| `number` | source bytes; when they start a number token, a reference model of the number grammar judges it | the parser agrees with the model: error, or the same int, or the same float bit for bit |
| `roundtrip` | the first byte picks a mode: source text, a symbol name, string contents, a float's bits, an int's bits | `read` of `repr` gives one form, equal, with the same hash, that prints the same text again; a symbol prints bare exactly when `reader_symbol_name_is_bare` says so |

There is no target for `read`/`read-many` through the interpreter: they are thin wrappers around `parse_next` (`src/builtins/intrinsics_read.c`), so they add no reader coverage.

## Running
```
.claude/bin/wsl.sh run -- fuzz/run.sh TARGET [SECONDS]          # from Windows
fuzz/run.sh TARGET [SECONDS]                                     # on Linux
```
`run.sh` builds the target in `build-fuzz/` (clang, `-O1`, Debug; the build's output goes to `build-fuzz/build.log`) and fuzzes it for SECONDS (default 60). Its header documents the options: `--repro FILE` to rerun a crash with the parser's diagnostics, `LYRA_FUZZ_JOBS` for parallel jobs, and `LYRA_FUZZ_GC_STRESS=1` to build with `-DLYRA_GC_STRESS=ON`, so a value the parser forgot to root is freed under it and ASan reports the use.

What it needs on Fedora: `clang`, `compiler-rt` (the libFuzzer and sanitizer runtimes) and, for readable stacks, `llvm` (`llvm-symbolizer`). `wsl.py provision` installs them all, and `run.sh` says which is missing. A fuzz build is already an ASan+UBSan build (UBSan non-recovering, so every report is a crash libFuzzer saves), so CMake refuses `LYRA_FUZZ` together with `LYRA_SANITIZE`.

**State lives outside the clone**, in `~/.cache/lyra-fuzz/TARGET/` (`LYRA_FUZZ_HOME` moves it), since `wsl.py run` deletes its clone afterwards:
- `corpus/`: inputs that reached new code. Each run starts from it, so coverage builds up across runs.
- `artifacts/`: one `crash-*`, `leak-*`, `timeout-*` or `oom-*` input per failure. After one, `run.sh` restarts libFuzzer until the time is up, so one run can find several.

Each run also reads the seeds in `fuzz/corpus/` and every tracked `.lyra` file, and uses the token dictionary `fuzz/lyra.dict`.

## Triage
A failure becomes a bug issue with a minimized input, the stack and the platform (QA's rule: issues, not failing tests). The run log shows only the stack: `-close_fd_mask=2` hides stderr, `FUZZ_CHECK`'s message included, so rerun the artifact with `--repro FILE` to see which property failed. A run that saved any new artifact exits non-zero. To shrink an input:
```
fuzz/run.sh TARGET --repro FILE -- -minimize_crash=1 -runs=100000
```
libFuzzer writes the smallest input that still fails to `minimized-from-*` in the current directory.

## Rules for changing it
- **A new target is a new `fuzz_<name>.c`**: `fuzz/CMakeLists.txt` picks it up. Include `fuzz_support.h` and report broken properties with `FUZZ_CHECK`, which aborts, so libFuzzer saves the input.
- **Never hard-code a value's width**: use `LyraInt`, `LyraFloat`, `sizeof` and `lyra_strtofloat` (`fuzz_support.h`), which follow `Value`'s fields. A literal `4` would still compile after a width change and turn every float input into a false crash.
- **Write each model from the decided rules, not from the parser**, as `fuzz_number.c` does, or the model can't disagree with the code it checks. When a reader rule changes, change the model in the same PR.
- **Free everything per input** (`gc_free_all`): state carried between inputs makes failures unreproducible and shows up as leaks.
- **`detect_stack_use_after_return` stays on** (clang's default on Linux), so a use of a returned function's local is caught. Locals then live on ASan's fake stack, so a local's address says nothing about the stack (`STACK_POSITION`, panic/stack_guard.h).
- **Keep committed seeds small**: a few short files that each reach a different part of the grammar. libFuzzer grows the corpus itself. `fuzz/corpus/.gitattributes` keeps their bytes exact (CRLF, lone CR, NUL).
- **Don't use libFuzzer's `-fork`** with clang 23: its parent process segfaults in `GlobalEnv::secondsSinceProcessStartUp` before fuzzing anything, which is why `run.sh` has its own restart loop.
