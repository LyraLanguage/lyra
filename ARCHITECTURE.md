# Lyra: Implementation Architecture

This is the deep-dive reference for the current C interpreter — how the GC works, what every intrinsic does, bugs that got fixed and why, the module system, platform quirks. It's meant to be **read in sections on demand**, not loaded wholesale. If you're about to touch a subsystem, read that subsystem's section here first; otherwise you probably don't need this file open.

See [CLAUDE.md](CLAUDE.md) for the short list of patterns to follow, and [DESIGN.md](DESIGN.md) for where the language is ultimately headed.

## Project Setup

### vcpkg
The vcpkg package manager is located at `./external/vcpkg/vcpkg` (or `vcpkg.exe` on Windows).

To search for packages:
```bash
./external/vcpkg/vcpkg search <package-name>
```

## Build System
CMake is the only build system (the Makefile was dropped in #209). `CMakeLists.txt` picks up **all** `.c` files in `src/` with `file(GLOB_RECURSE ... CONFIGURE_DEPENDS)`, so no source list needs updating when you add a file. Where the Makefile's targets went: `make install` is the first CMake configure (it bootstraps vcpkg), `make`/`make run` are `cmake --build build` and `build/lyra`, `make test` and `make test-heavy` are `ctest` (with `-DLYRA_HEAVY_TESTS=ON` and `-L heavy`), `make bench` is the `lyra_bench` target, `make GC_STRESS=1` is `-DLYRA_GC_STRESS=ON`, and `make RELEASE=1` is `-DCMAKE_BUILD_TYPE=Release` (CMake does not add `-flto` or strip the binary, which the Makefile's release mode did; dropped).

### Debug Flags
You can enable debug output for specific subsystems by adding `-D` flags at configure time (`-DCMAKE_C_FLAGS="-DDEBUG_MACRO"`):
- `-DDEBUG_LAMBDA`: Shows debug output for lambda creation (parameter processing, variadic args)
- `-DDEBUG_MACRO`: Shows debug output for macro expansion (parameters, bindings, expansion result)
- `-DDEBUG_QUASIQUOTE`: Shows debug output for quasiquote/unquote processing

Example:
```bash
cmake -S . -B build-debug -DCMAKE_C_FLAGS="-DDEBUG_MACRO -DDEBUG_QUASIQUOTE"
```

### Windows / MSVC support
- REPL line editing uses **replxx** (`vcpkg.json`), not libedit/ncurses - libedit has no real MSVC port. `src/main.c`'s `repl()` uses `replxx_init`/`replxx_input`/`replxx_history_add`/`replxx_end`.
- `isatty`/`STDIN_FILENO` are aliased to `_isatty`/`_fileno(stdin)` under `_WIN32` in `src/main.c`.
- **Name collisions with `windows.h`**: the `ValueType` constants are all prefixed `TYPE_` (`TYPE_INT`, `TYPE_FLOAT`, `TYPE_BOOLEAN`, `TYPE_STRING`, `TYPE_CONS`, `TYPE_SYMBOL`, `TYPE_FUNCTION`, `TYPE_MACRO`, `TYPE_DICT`, `TYPE_SET`, `TYPE_VARIADIC_MARKER`) because `windows.h` typedefs bare `INT`, `FLOAT` and `BOOLEAN` (and many other short names). `windows.h` and `value.h` can therefore share a translation unit; [tests/test_windows_headers.c](tests/test_windows_headers.c) includes both so a regression fails to compile under MSVC. (`CallableType` and `GCObjectType` constants already carry distinguishing prefixes/names and are unchanged.)
  - Win32 calls are still hidden behind small platform-neutral headers by convention: directory listing (used by the `list-directory` intrinsic) in `src/platform_dir.c`/`.h` (`platform_list_directory`/`platform_free_directory_listing`; `FindFirstFileW`/`FindNextFileW` with UTF-8 paths and names converted to/from UTF-16, vs `opendir`/`readdir`, behind a plain `char **`), file opening for `load-file`/`read-file`/`write-file` (all binary mode, UTF-8 paths; plain `fopen("r")` would translate CRLF, stop at Ctrl-Z and use the ANSI code page) in `src/platform_file.c`/`.h` (`platform_fopen_utf8`), the hash key's random bytes in `src/platform_random.c`/`.h`, and the stack guard's stack-bounds query in `src/platform_stack.c`/`.h` (`platform_stack_low_limit`). This keeps `#ifdef _WIN32` out of the intrinsics; it is no longer needed to avoid a compile error.
- `find_path(UTHASH_INCLUDE_DIR ...)` is required in `CMakeLists.txt` because uthash's vcpkg port is header-only and ships no CMake config.
- `check`'s vcpkg CMake config exports `Check::check` (static) or `Check::checkShared` (shared) - not lowercase `check::check`. `CMakeLists.txt` uses the generator-expression form the port itself recommends: `$<IF:$<TARGET_EXISTS:Check::check>,Check::check,Check::checkShared>`.
- `replxx::replxx`'s exported target links `Threads::Threads`, so `find_package(Threads REQUIRED)` must run before `find_package(replxx CONFIG REQUIRED)`.
- Verified working: `cmake -S . -B build -G "Visual Studio 17 2022" -A x64 && cmake --build build --config Debug` - all tests pass via `ctest`, and the CLI/REPL/module-import/match all work correctly.

### Continuous integration
`.github/workflows/ci.yml` runs on every pull request, on pushes to `main`, and on manual dispatch. One matrix job per build path, `fail-fast: false` so one platform's failure doesn't hide another's:
- **Linux (CMake)**: `ubuntu-latest`, `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DLYRA_HEAVY_TESTS=ON`, build, then `ctest -LE heavy` (default tier) and `ctest -L heavy --no-tests=error` (heavy tier) as separate steps.
- **Windows (CMake, MSVC)**: `windows-latest`, `cmake -S . -B build -A x64 -DLYRA_HEAVY_TESTS=ON`, and both tiers as on Linux (CMake). No `-G` is given, so CMake picks the newest Visual Studio on the runner and the workflow keeps working when the runner image moves to a newer VS.

The Linux and Windows CMake jobs (not the GC-stress one) also run the unit tests for the agent scripts in `.claude/bin` (`python -m unittest discover -s .claude/bin -p "test_*.py"`), skipping quietly if there are none. Locally, `.claude/bin/check.py` runs the same build, test, GC-stress and `docs/reference` checks before a push (`.claude/README.md`, "Pre-push check").

Checkout uses `submodules: recursive` so `external/vcpkg` is populated. vcpkg builds every dependency from source, so the workflow sets `VCPKG_BINARY_SOURCES=clear;files,<workspace>/.vcpkg-binary-cache,readwrite` and persists that directory with `actions/cache`. The key is OS + vcpkg submodule commit + `hashFiles('vcpkg.json')`, with prefix restore-keys, so a dependency change still restores the packages that didn't change. The Linux jobs share one cache (they produce identical `x64-linux` packages). The first job to finish on a new key saves it; the other job on that OS just misses the save.

**replxx is C++.** vcpkg builds it as a static library, and its exported CMake target doesn't declare the C++ standard library, so a C-only link of `lyra` on Linux fails with undefined `operator new`/`std::basic_string` references. MSVC links its C++ runtime automatically, which is why this only showed up once Linux was built. The fixes:
- `CMakeLists.txt` enables `CXX` in `project()` and sets `LINKER_LANGUAGE CXX` on the `lyra` executable, so CMake links it with the C++ driver. All sources are still C; test binaries don't touch replxx and stay C-linked.

### Building in a git worktree
Implementer subagents work in git worktrees (under `.claude/worktrees/`), and `git worktree add` doesn't check out submodules, so `external/vcpkg/` is empty there. `CMakeLists.txt` defaults `CMAKE_TOOLCHAIN_FILE` to that path, so configuring fails. Point it at the main checkout's vcpkg instead:
```bash
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=<main-checkout>/external/vcpkg/scripts/buildsystems/vcpkg.cmake
```
(`git submodule update --init` inside the worktree also works, but it re-clones vcpkg, which is slow.)

**Concurrent MSVC builds**: when two worktrees built at the same time, one `cl.exe` compile hung for about 10 minutes, sitting idle. Killing it and rebuilding worked fine. The cause is unconfirmed (possibly contention over the shared PDB server, `mspdbsrv.exe`). If a build stalls with an idle compiler, kill it and retry before you debug anything else.

## Memory Management
- **GC Implementation**: Basic mark-and-sweep garbage collector in `src/gc.c`
  - **Object layout**: every GC object is one `malloc` block, a `GCObject` header immediately followed by the object, so the header of object `p` is `(GCObject *)p - 1` (`header_of` in gc.c). All blocks are linked through the headers for sweeping. `gc_alloc_block_nocollect` is the only place a block is created. A `UT_string` is initialized in place (`utstring_init`, never `utstring_new`) and released at sweep with `utstring_done`.
  - **Statics have no header**: nil, true, false, `missing` and the two empty tries (`champ_is_static`) are statics, not GC objects, so their `p - 1` is garbage. The tracer and the root scan filter them out explicitly (`is_static_value`, `champ_is_static`); any new static that can be reachable from a GC object or held in a rooted variable must be added there.
  - **Mark phase** starts from the roots (the shadow stack, plus the closure passed to `gc_collect`, which may be `NULL`) and is an explicit worklist, not recursion, so a 1M-element list or a 100k-deep nest can't overflow the C stack. An object is marked when it is *pushed* (a header flag, which also handles cycles), so each enters the stack at most once. `gc_trace` is the single per-type function listing an object's direct children (a new GC object type needs a case there). A cons pushes `cdr` before `car`, so the stack stays about as deep as the nesting rather than the length. The stack is a uthash `UT_array` in the `GC` struct (`mark_stack`), reused by every collection and freed by `gc_free_all`; `utarray_oom` is defined in gc.c so a failed grow aborts with a message.
  - Sweep phase frees unmarked objects (`gc_free_object`). Before freeing anything it releases the uthash table of every dead closure with `HASH_CLEAR` (`release_closure_tables`); that must precede the frees because `HASH_CLEAR` reads the first `Variable`, which is a separate GC object that may otherwise be swept first
  - Dict/set trie nodes are `GC_CHAMP_NODE` objects (see "Dicts and sets" under Value Types)
  - **When it collects** (#60): any allocation may collect. Every allocator goes through `gc_maybe_collect`, which runs `gc_collect(gc, NULL)` once the heap reaches the threshold. The threshold starts at 1000 objects and is reset after each collection to twice the live set. So the heap stays within about twice what is live, even inside one long top-level form: a 1,000,000-iteration tail loop never exceeds roughly `2 × (prelude heap) + 1000` objects (`test_tail_loop_bounded_memory`). `main.c` still collects after each REPL expression and after a file / `-c` run; those are now just extra collections
  - New objects are **zeroed** (`gc_alloc_block_nocollect`), so a collection that reaches an object before its creator fills it in sees `NULL` pointers and empty bitmaps. `gc_trace` and the root scan skip `NULL`
  - **Precise roots: the shadow stack** ([src/gc.h](src/gc.h)). C code can't tell the collector where its pointers live, so it registers them. The `GC` struct holds a growable array of *addresses* of C variables (`void **`; `GC_ROOT(gc, var)` pushes `&var`). Marking reads each variable's current value, so a rooted variable can be reassigned while rooted, and a future moving collector (#62) can update it in place. A slot holding `NULL` or a static is skipped. The pattern, used everywhere in the interpreter:
    ```c
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, list);
    GC_ROOT(gc, item);
    /* ... allocate, evaluate ... */
    gc_root_restore(gc, roots);   // on every way out
    return list;
    ```
    DESIGN.md prescribes the same model for the C backend ("GC roots" under "Constraints the C backend must respect"), so compiled code will register its roots the same way
  - **The rooting rule**: a GC object a C frame still uses after a call that may allocate (any allocator, `eval_s_expr`/`call`, `repr`, `parse`, `set_var`, ...) must be reachable from a root at that call. In practice:
    - A function roots the parameters and locals it reads after such a call (**callee protects**). It doesn't rely on its caller for that, except as below
    - `run` (eval.c) roots its state (`closure`, `expr`, `callable`, `args`) and the callable being applied for its whole activation. Every intrinsic is called from `run`, so an intrinsic's `closure` and `args`, and anything reachable from them (e.g. `list_index(args, 1)`), are already safe. An intrinsic only roots what it creates: lists it is building, evaluation results it holds across another evaluation, tries it builds up
    - Constructors that wrap one fresh object keep it alive themselves: `gc_alloc_value` roots the pointer in its `data` across its allocation, and `gc_alloc_cons_value(gc, car, cdr)` (what `list_append` uses) roots `car`/`cdr` and collects at most once before allocating both blocks. So `make_string(gc, gc_alloc_string(gc))` and `list_append(gc, x, list_append(gc, y, NIL))` are safe
    - Watch argument lists with two allocating calls: in `f(make_int(gc, 1), make_int(gc, 2))` the first result is unrooted while the second allocates. The same goes for a panic message with two `repr`s (`panic_with_reprs` in intrinsics.c roots the first)
    - A pointer *into* a rooted object (a `Cons *`, the `end` of a list being built, a `char *` into a string's buffer) is fine for this non-moving collector as long as the object it points into is rooted. A moving collector would need those re-derived after each possible collection; that's a #62 concern
    - Pointers in static storage aren't scanned unless something roots them. The evaluator's `pending` tail-call slot is the one case: every active `run` roots its four fields (they're only live between an intrinsic's return and `run` reading them, so this is a safety net today, and it keeps the slot visible to a moving collector), and `run` clears them after reading
  - **Where existing objects are mutated** (the future write-barrier sites, #62): closure bindings in `set_var`/`del_var` (closure.c; `define`, argument binding and `bind_arg_exprs` all go through `set_var`), and the `cdr` of the last cell of a list still being built in `eval_args`, `list_copy_internal` and `list_concat`. Everything else (CHAMP nodes, conses, callables) is filled in right after allocation and never changed. Keep new mutation funnelled through these few places
  - **Panics** longjmp past `gc_root_restore`. `panic_push(&handler, gc)` records the shadow-stack depth and a panic restores it before jumping (see Panics)
  - **Stress mode**: build with `-DLYRA_GC_STRESS` (`-DLYRA_GC_STRESS=ON` in a separate build directory, e.g. `build-stress/`). Every allocation then runs a full collection, and freed blocks are overwritten with `0xDB`, so a missing root shows up at once as a crash or a wrong value instead of rarely. The whole test suite passes under it, and CI runs it on every pull request (see Testing); it's the main check on the rooting rule. Tests shrink their big loops under it (`#ifdef LYRA_GC_STRESS`), since each allocation then costs a full mark and sweep
  - `gc_set_auto_collect(gc, false)` turns off collection during allocation for one GC. Only unit tests that drive data structures directly from C and hold many unrooted pointers use it (`test_list.c`, the CHAMP tests in `test_dict.c`, and the mark-phase tests over a 1M-element list and a 100k-deep nest); the interpreter never does
  - Statistics for tests: `gc.collections` (collections so far) and `gc.peak_objects` (the most objects ever registered at once)
  - **Cleanup at exit**: `gc_free_all()` performs two-pass cleanup:
    1. First pass clears uthash hash tables in closures (frees uthash internal structures)
    2. Second pass frees all GC objects with appropriate destructors
  - ✅ **Verified leak-free** with valgrind on trivial commands
  - **Measurement instrumentation** (#62): building with `LYRA_GC_STATS` (CMake `-DLYRA_GC_STATS=ON`, off by default) compiles in [src/gc_stats.c](src/gc_stats.c). It counts allocations by type, samples `malloc` cost, times each collection's mark and sweep, records survival by age (each object is stamped with the number of collections so far, in a `GCObject.epoch` field that exists only under the flag and fits in padding after `marked`), and prints a `LYRA_GC_STATS {json}` line at exit. `LYRA_GC_PROBE_EVERY=N` replaces the threshold with a collection every N allocations (checked in `gc_maybe_collect`), simulating a nursery of N objects. `LYRA_GC_GROWTH`/`LYRA_GC_MIN_OBJECTS` override the threshold policy (`gc_stats_threshold`, applied in `gc_init` and `gc_collect`) for measuring its time/memory tradeoff, and `LYRA_GC_SURVIVAL=0` skips the survival walk. The hooks in gc.c are `#ifdef`'d; a normal build is unchanged. Workloads and the driver live in [bench/gc/](bench/gc/README.md)

- **Parser Memory Management**: Parser uses manual memory management (not GC)
  - `make_token()` takes ownership of `UT_string` buffers (transfer semantics, not copy)
  - All tokens freed via `free_token()` after use. Tokens are `UT_string`s, so they carry their length; keeping them off the GC is a deliberate performance choice (their lifetime is the parse), not a hard rule, and Ysanne is open to moving them to GC objects if it ever gets in the way (#75)

- **Parser input is bytes with a length, not a C string** (#75, [src/parser.h](src/parser.h)): a `ParseSource` is `(input, length)` plus a cursor (`pos`, and the 1-based `line`/`column` of the next byte, columns counted in bytes). `parse_source_init` starts one, and `parse_next(gc, &src, &status, quiet)` parses the next form and advances, reporting `PARSE_OK`/`PARSE_EOF`/`PARSE_ERROR`. Multi-form callers (file and `-c` mode, `%eval-string`, `read-many`) keep one `ParseSource` for the whole text, so line numbers in diagnostics count from the start of the text, not of the current form. `parse_bytes(gc, data, len)` parses one form; `parse(gc, cstr)` is the `strlen` convenience for NUL-free C text (prelude literals, tests, the REPL line)
  - The lexer's `peek` returns `LEX_EOF` (-1) past the end, distinct from every byte, and an `unsigned char` value otherwise (the ctype functions get a valid argument for UTF-8 bytes). The input needn't be NUL-terminated
  - **A raw NUL byte outside a string literal is a syntax error**: `Syntax error: NUL byte in source (line L, column C)` on stderr, `PARSE_ERROR`. That includes a NUL in a `;` comment and one right after a symbol (`ab<NUL>` lexes `ab`, then the NUL is the error). Inside a string literal a raw NUL is an ordinary byte, the same as the `\0` escape
  - Where the source comes from: file mode passes the bytes `fread` returned; `-c` and the REPL line are C strings from argv / replxx, which can't contain a NUL, so `strlen` is their length; `%eval-string`, `read`, `read-many` use the Lyra string's length; `load-file` keeps every byte it reads (it used to stop at a NUL), so a NUL in a module file reaches `%eval-string` as the syntax error
- **Unbalanced-paren diagnostics** (#101, `report_unclosed` in [src/parser.c](src/parser.c)): messages that say where to look, on stderr like every parse diagnostic.
  - **Unclosed `(` at end of input**: `parse_next_impl` records where the current top-level form starts (`form_start`, a file-static like `diagnostics_enabled`). When a list hits EOF, `report_unclosed` re-lexes that form from the start with a stack of open parens. If a `(` at column 1 turns up while a list is open, it almost surely starts a new top-level form (the parinfer-style indentation hint), so the innermost list open at that point is reported: ``Syntax error: unclosed '(' (line 1, column 1): `(fn f` is still open at line 5, which starts a new form at column 1; it probably needs a ')' before that line``. Otherwise the innermost list open at EOF: ``... `(if` is still open at end of input``. Either way ` (N lists are unclosed there|in all)` is appended when more than one is open. The excerpt is the `(` plus up to two atoms on its line (leading `(`s included, so `((lambda`), cut at 40 bytes with `...`
  - The rescan runs only after the parse has already failed (and only when diagnostics are on, so `read`'s quiet parses skip it), so the hint can't make valid code an error. It's iterative with a heap stack, freed before returning; a failed `realloc` falls back to `Syntax error: unclosed '(' at end of input`
  - **Stray `)`** at top level: ``Syntax error: unmatched ')' (line L, column C): there is no open '(' for it to close`` (was `Unexpected token type in parse_atom`)
  - **Quote prefix with nothing after it** (`'`, `` ` ``, `,`, `,@` before a `)` or EOF): `Syntax error: ' has no expression after it (line L, column C)`, naming the prefix. Without this, `(a ')` would have reported its `)` as unmatched

- **File Evaluation**: `run_file()` evaluates all expressions in a file
  - One `ParseSource` over the whole file, parsing and evaluating each form in turn until `PARSE_EOF`
  - Prints nothing itself: values are echoed only by the REPL (#172). File and `-c` runs print just what the program prints; errors and exit statuses are unchanged
  - **Line endings (Ysanne, #179, matching #149's string rule):** a line break is LF, a lone CR, or CRLF counted once. A `;` comment ends at any of them (a CR-only file's code after a comment used to be silently swallowed), and `advance` in `src/parser.c` counts each for line and column, so diagnostics name the same line whatever the file's endings. A CR followed by LF is not a break by itself; the LF is, so the position inside a CRLF is just before the LF. `tests/test_parser.c` (`test_lone_cr_ends_comment`, `test_line_endings_positions`) covers CR/LF/CRLF equivalence, mixed endings, and a CR-ended comment at end of input
  - Trailing whitespace and comments are end of input (a trailing comment after the last form used to be a parse error in file/`-c` mode and `%eval-string`, whose "rest is empty?" check didn't know about comments)

## Panics (Unrecoverable Errors)
Lyra's error model (DESIGN.md "Error Handling"): **panic** for programmer errors, **ok/err result values** for recoverable ones. Results don't exist yet; panics are implemented in [src/panic.h](src/panic.h)/[src/panic.c](src/panic.c).

- **Mechanism**: `lyra_panic(fmt, ...)` formats a message into a static buffer, pops the innermost `PanicHandler`, and `longjmp`s to it. Handlers form a stack (`panic_push`/`panic_pop`); the caller does `setjmp(handler.env)` itself in its own frame (see the usage block in `panic.h`). With no handler installed, the message is printed and the process exits 1
- **Messages carry a length** (#75): the static buffer (1024 bytes, longer messages truncated) holds `panic_message_length()` bytes followed by a NUL. `(panic ...)` / `(panic-with-status ...)` go through `lyra_panic_bytes(status, bytes, len)`, so a NUL in the program's message is kept, and `panic_report` writes every byte to stderr raw, as `print`/`write` do on stdout. `panic_message()` as a C string stops at the first NUL; interpreter-formatted messages contain none (`repr` escapes NUL as `\0`)
- **No catching from Lyra code**: only C installs handlers. A panic always unwinds to the top level
- **Top-level handlers** ([src/main.c](src/main.c)):
  - REPL (`repl_eval`): prints `panic: <message>` to **stderr**, returns to the prompt. The session survives; definitions completed before the panic are kept (nothing is rolled back). Printing the result (`repr`) is inside the protected region too, because printing a deeply nested value can hit the stack guard
  - File and `-c` mode (`run_source`): prints `panic: <message>` to stderr and exits with `panic_exit_status()`: 1 (`PANIC_DEFAULT_STATUS`) unless the panic came from `lyra_panic_with_status` / `panic-with-status`
  - Both go through `lyra_exit` (flush stdout and stderr, then `exit`)
  - `panic_report()` flushes stdout before writing to stderr so output ordering is sane
- **What panics**: undefined variables (`undefined variable: \`x\``), non-callable call heads (`not callable: 5`), arity/type errors in intrinsics, malformed `lambda` parameter lists, `define-macro` on a non-function, applying a macro or special form at run time (`apply` on one, a call head expression that evaluates to one, or a call through a parameter, `let` or `match` binding, or an alias; #120), `match` with no matching clause or with `,@` in a pattern, `%eval-string` parse errors, C stack exhaustion (`stack overflow: recursion too deep`, see below), and explicit `(panic ...)`
- **Stack overflow** ([src/stack_guard.h](src/stack_guard.h)/[.c](src/stack_guard.c)): running out of C stack is an ordinary panic, not a crash. Every C function that can recurse to a depth the Lyra program controls calls `stack_guard_check()` on entry: the evaluator loop `run` (once per C frame, before its loop, so tail calls, which reuse the frame, never reach the check again while non-tail calls each add one), `eval_quasiquote`, `repr_internal`, `values_equal`, `hash_into` and `value_unhashable_part`. The check compares the address of a local against a cached limit, `STACK_GUARD_RESERVE` (128 KiB) above the bottom of the thread's stack, and panics below it. The reserve covers whatever an unguarded path (an intrinsic, `printf`, the panic path) uses between two checks. The limit is computed on the first check from `platform_stack_low_limit()` ([src/platform_stack.c](src/platform_stack.c): `GetCurrentThreadStackLimits` on Windows, `pthread_getattr_np` on Linux, `pthread_get_stackaddr_np`/`_stacksize_np` on macOS; elsewhere it returns 0 and the guard stays off). The limit is a single global, so the guard assumes one thread
  - **Why a check, not a signal/SEH handler**: a SIGSEGV (`sigaltstack`) or `EXCEPTION_STACK_OVERFLOW` handler would also catch overflow in unguarded C code, but it fires at an arbitrary instruction (possibly inside `malloc` or stdio holding a lock), so `longjmp`ing out of it to keep the REPL alive isn't safe, and on Windows it needs `_resetstkoflw` too. The explicit check fires only at known points, where a panic is as safe as any other
  - **Not guarded**: recursion bounded by source or structure size rather than data depth (`assign_args`/`process_params` over parameter patterns, `match` pattern helpers, CHAMP trie walks, `get_var`'s scope chain). Any **new** C recursion over Lyra data needs a `stack_guard_check()`
  - **The parser** recurses once per nesting level (`(` or a quote shorthand) but can't panic (see "Parser memory" below). So `parse_expr` asks `stack_guard_exhausted()` instead, which is the same limit without the panic. When the stack is exhausted it prints `Parse error: nesting too deep (line L, column C)` and returns `NULL`. It says `Parse error`, not `Syntax error` like the NUL-byte message, because deep nesting is valid syntax that hits a parser limit (Ysanne, PR #55), freeing its token; each enclosing level frees its own on the way out. Callers then report it like any parse error: `Parse error` in `-c`/file mode (exit 1) and the REPL (which goes on to the next line), the `%eval-string: parse error` panic, `missing` from `read`/`read-many`. **Future work:** an iterative parser with an explicit stack would bound nesting by memory rather than C stack (Ysanne expects this eventually, #54)
  - **Stack size** (#119): MSVC executables get a 1 MiB main-thread stack by default and Linux 8 MiB, so ordinary non-tail recursion (`foldr` over 10,000 elements, an 800-deep recursive tree walk) worked on Linux and panicked on Windows. `CMakeLists.txt` links the `lyra` executable with `/STACK:8388608` on MSVC to match. The guard needs no change: it reads the real bounds at run time (`GetCurrentThreadStackLimits`), so its limit simply sits 128 KiB above a bigger stack. The test binaries and `lyra_bench` deliberately keep 1 MiB: deep tests size their inputs from the real stack (`depth_to_exhaust_stack()`), so an 8 MiB stack made `test_eval` about 2.5x slower for no extra coverage, and the guard logic is stack-size independent. `cli_process_test` covers the real executable (overflow panics, `foldr` over 10,000 elements, 3,000-deep recursion). Linux is unchanged (`ulimit -s` still governs)
  - Debug MSVC builds use roughly 0.5 KiB of stack per Lyra-level non-tail call (the unit-test binaries keep the 1 MiB MSVC default, so `(deep n)` from the tests overflows at about n = 1900 there; the `lyra` executable has 8 MiB, see above). Tail calls never reach the guard: a tail loop runs under it however long (`test_stack_guard_ignores_tail_loop`: 4096 iterations under an 8 KiB stack budget in the default test tier, 1M on the real stack in the heavy tier; see Testing)
- **What doesn't (yet)**: I/O failures (`load-file` can't open a file, `list-directory` can't open a directory) still print and return `nil`; they're marked `// TODO: result` and will become err results. `read-file`/`write-file` fail the same way but silently (`nil`), by design of that provisional API. `get-var` on an unbound symbol returns `nil` by design (the module system uses it as a "defined?" check).
- **Bad arguments** (message style `<name> expects ..., but got <repr>`): wrong arity almost everywhere (`car`, `cons`, `=`, `<`, `divmod`, `apply`, the `is-*` predicates, `if`, `define`, `quote`, ...); non-numbers to `+ - * / < <= > >=`; mixed int/float operands to `+ - * / < <= > >=` (`+ cannot combine 1 and 2.5: mixed int and float`); `int`/`truncate`/`floor`/`ceiling`/`round`/`float` of a non-number, and float to int conversions of infinite or out-of-range floats; `(-)` and `(/)` with no arguments; non-lists to `car`/`cdr`/`cons`/`apply`; non-integers to `divmod`; `division by zero` from `/` and `divmod`; a float `+ - * /` step whose result would be NaN (floats are never NaN, #218: `- cannot combine inf and inf: the result is not a number (NaN)`, naming the running result and the operand it met); calling a derived function or macro with the wrong number of arguments (`wrong number of arguments: expected 2, but got 1`, or `expected at least N` with a variadic) and destructuring a non-list
- **Deliberately not panics**: `(car nil)`/`(cdr nil)` are `nil`; `=` across different types (including `(= 1 1.0)`) is `false`. `()` evaluates to `nil` (self-evaluating, so `(())` panics with `not callable: ()`). There is no implicit int/float conversion anywhere; use `int`/`float`
- **GC safety**: the jump skips the `gc_root_restore` calls of every frame it unwinds, so `panic_push(&handler, gc)` records `gc`'s shadow-stack depth in the handler and the panic restores it just before the `longjmp`. The handler's frame sees the shadow stack exactly as it was when the handler was installed. Pass the interpreter's GC to every `panic_push` (`NULL` only where no GC is in use). The panic path never allocates, so it can't start or interrupt a collection. Whatever the aborted evaluation allocated stays registered and is swept by a later collection once unreachable
- **Parser memory**: the parser never panics; it reports failure by returning `NULL`. So its manually managed tokens can't leak through a `longjmp`. Callers that turn a parse failure into a panic (`%eval-string`) do so after `parse_next` has returned
- **Multi-line REPL entries** (#105, `repl()` in `src/main.c`): the REPL accumulates lines (joined with `\n`) into one entry and evaluates nothing until the whole entry parses. After each line `classify_entry` parses it quietly with `parse_next`: `PARSE_INCOMPLETE` (an unclosed `(` or a quote prefix at end of input: the cases more text could fix; an unterminated string literal is a `PARSE_ERROR`, since a literal can't span lines, #149) reads another line at a `... ` prompt followed by two spaces per open list (`parse_open_depth`, capped at 40 spaces); any other `PARSE_ERROR` (stray `)`, bad escape, NUL, out-of-range int, nesting too deep) is reported at once via a loud re-parse and the entry is dropped. A complete entry's forms are all evaluated in order (a panic abandons the rest). Ctrl-C (replxx returns NULL with `errno == EAGAIN`) clears the entry and returns to `> `; Ctrl-D/EOF (NULL, errno 0) mid-entry prints the unclosed-form error, then exits as at the end of a file. History gets one item per finished entry, never per line and never for an abandoned or unfinished one. Piped stdin goes through the same loop, but replxx prints no prompts without a TTY, so the `...` prompt and Ctrl-C are not covered by `cli_process_test`
- **`;` ends a symbol or number** (#200, Ysanne): a comment may start straight after any token, so `1;c` is `1` plus a comment and `a;b` is `a` plus a comment. `'`, a backquote and `,` directly after a number stay syntax errors (`1'a`); `a'b` is still one symbol (#85 is open).
- **Number literals** (#175): a token starting with a digit, or `-` and a digit, runs to the next symbol delimiter (whitespace, parens, `"`, `;`) and must then match `['-'] ( 0x hex+ | 0o oct+ | 0b bin+ | dec+ ['.' dec*] [(e|E) ['+'|'-'] dec+] )`, where each digit run `d+` may contain single `_` separators *between two digits* (Rust/Python/Java's strict rule: no leading, trailing or doubled `_`, none next to `.`, `e`, the sign or the prefix, so `0x_FF`, `1_`, `1_.5`, `1e_5` are errors). Otherwise it is a syntax error, `Syntax error: malformed number literal '0x' (line L, column C): <why>`, never a number followed by a symbol, nor a symbol: `0x`, `0b2`, `1e`, `1e5x`, `12abc`, `0X1F` are all errors (prefixes are lower-case only; hex digits and `e`/`E` either case). This is #85's rule that a symbol may not begin with a digit (Ysanne, #186), and a symbol may still contain digits and `_` (`a1`, `_1`, `x_`). A decimal integer may not have a leading zero unless it is exactly `0` (`017`, `00` are errors, with the reason in the message: write `0o17` for octal; Ysanne, #186). Floats (`0.5`, `00.5`, `0e3`) are unaffected. A `.` or exponent (outside a `0x`/`0o`/`0b` literal, where `e` is a hex digit) makes a float, parsed with `strtof` after the `_`s are dropped; overflow reads as `inf`/`-inf` and underflow as `0.0`, not errors (Ysanne, #186). Everything else is an int, parsed with `strtoull` in its radix and range-checked against the int type's range (`INT_MIN`'s magnitude if negative) and `ERANGE`; the `-` is part of the literal token, so `-2147483648` and `-0x80000000` are valid, and `0xFFFFFFFF` is out of range (no two's-complement reading). An out-of-range int literal is a parse error: the parser prints `Syntax error: integer literal <literal> is out of range for int, which holds <min> to <max> (line L, column C)` to stderr and returns `NULL` (never wraps), which the REPL, `-c`/file mode and `%eval-string` then report as their usual generic parse failure
- **setjmp hygiene**: keep functions that call `setjmp` small (`repl_eval`, `run_source`, the test helpers), so no locals change between `setjmp` and a possible `longjmp`. Locals that must be read in the panic branch after being changed need `volatile`
- **Testing**: `eval_panics()` / `ck_assert_panics()` in [tests/test_eval.c](tests/test_eval.c) evaluate with a handler installed and expose the message. Keep `ck_assert` calls outside the protected region: in Check's no-fork mode (Windows) a failed assertion `longjmp`s too and would skip `panic_pop`

## Value Types
- Core types defined in `src/types/value.h`: TYPE_CONS, TYPE_INT, TYPE_FLOAT, TYPE_BOOLEAN, TYPE_STRING, TYPE_SYMBOL, TYPE_FUNCTION, TYPE_MACRO, TYPE_DICT, TYPE_SET, and the internal TYPE_EVAL_ENV (an evaluation context, see "Evaluation contexts" below)
- **Closures (environment frames)** ([src/closure.c](src/closure.c), struct in `value.h`): one GC block holding `parent`, `capacity` inline `Binding` slots (key + value) sized at creation, and a `defs` uthash table that is only allocated when a binding doesn't fit in the slots (#61). Keys are the symbol's `as_symbol` UT_string bytes, compared with explicit length in both places (embedded NULs count).
  - `make_frame(gc, parent, n)` sizes a frame for `n` bindings; `make_closure(gc, parent)` is `n = 0`, so the global closure keeps everything in its hash table. A derived call's frame is sized by `count_param_slots` (each parameter name, destructuring patterns counted by their leaves; `_`/`*_` throwaways take no slot); a `match` clause frame by the pattern's symbol count (an upper bound).
  - `set_var` replaces an existing binding in either place, else appends a slot while there's room, else adds to the hash table. So a key is in exactly one of the two, and a `define` in a body, `begin`/`%eval-string` defining into the calling frame, and `del_var` (which compacts the slots) all keep the old semantics. `get_var` walks the parent chain checking each frame's slots (linear scan; frames are small) then its table
  - **Direct argument binding**: when a call's head is a derived function with a plain parameter list (symbols, optionally a final variadic) and the argument count fits, `run` evaluates each argument straight into the new frame's slots (`bind_arg_exprs` in eval.c) instead of building an argument list first. Anything else (destructuring, an arity mismatch, `apply`, macros) takes the general path, `eval_args` then `bind_args`/`assign_args`, which also raises the arity panic after evaluating every argument, as before
  - **GC**: `gc_trace` pushes `parent`, each used slot's key and value, then the table's `Variable`s. Sweep's `release_closure_tables` is unchanged (`HASH_CLEAR` is a no-op on a frame with no table)
- **Interned vs. uninterned symbols** (`src/types/symbol.h`): both are SYMBOL (`is-symbol` is true for both).
  - Interned symbols (from the reader and `symbol`) are equal when their names are equal.
  - Uninterned symbols (from `unique` and `gensym`) are equal only to themselves, never to an interned symbol of the same name.
  - Representation: `as_symbol` holds the symbol's *identity key*. An interned key is just the name; an uninterned key is `name '\0' <serial>`, the serial coming from `gc->uninterned_counter`. Interned names can't contain NUL (they're only ever built from C strings), so no interned key can equal an uninterned one, and serials never repeat within an interpreter. `utstring_body` still gives the print name.
  - Because closures key on the full key, an uninterned symbol used as a binding name (`(lambda (,g) ...)`) is its own variable. It can't collide with a user variable of the same name or with another uninterned symbol.
  - Use the helpers: `symbol_eq` (equality, used by `=`, `match` and the module registry), `symbol_is(v, "quote")` (recognizing special forms and keywords: interned only, so a `(unique 'quote)` is not `quote`), `symbol_is_interned`, and `symbol_key_suffix` (strips a `*` variadic prefix while keeping the hidden serial). Don't `strcmp` symbol bodies; that compares only print names.
  - Printing: an uninterned symbol prints as `#:name`. The reader can't read that back as the same symbol. `(string s)` returns just the name (`"name"`), and `(symbol (string s))` gives back the *interned* symbol: round-tripping through text always loses identity.
- Callables can be intrinsic (C functions) or derived (user-defined Lisp functions/macros)

### Dicts and sets (persistent CHAMP tries)
Design settled in issue #31, implemented in #33. `TYPE_DICT` and `TYPE_SET` values hold `data.as_champ`, the root of an immutable hash trie. Every update returns a new root that shares all untouched nodes with the old one, so old versions stay valid and unchanged. There is no mutable dict.
- **Trie** ([src/types/champ.h](src/types/champ.h)/[.c](src/types/champ.c)): CHAMP (Steindorfer & Vinju, OOPSLA 2015). A node consumes 5 bits of the 64-bit key hash (shifts 0, 5, ..., 60, the last level has 4 bits), so 13 levels at most. `datamap` marks slots holding an inline entry and `nodemap` marks slots holding a child; `slots[]` holds the inline entries in slot order (`stride` Values each: key and value for a dict, key only for a set), then the children. Keys with identical full hashes go into a **collision node** below the last level (flat, unordered). `size` counts the subtree's entries, so `count` is O(1).
  - **Canonical form**: a non-root node always holds 2 or more entries. When a removal shrinks a child to one entry, the parent inlines that entry (`copy_child_to_entry`), cascading upward. So a trie's shape depends only on its contents, and `champ_equal` is a parallel walk (collision nodes are compared as unordered lists). `champ_validate` checks all invariants; the tests call it often.
  - Empty tries are two static nodes (`champ_empty(stride)`), not GC-registered.
  - The trie takes each key's hash from its caller (computed by `champ_hash`), and rehashes stored keys only when an inline entry has to be pushed down into a new child. `champ_set_hash_function` is a test hook that swaps the hash function, to force collision nodes and deep paths.
  - No transient (in-place) bulk construction yet: `(dict ...)` with many pairs does one path-copying insert per pair.
- **GC**: nodes are `GC_CHAMP_NODE` objects, one `malloc` block including `slots`. `gc_trace` pushes a node's inline keys/values and child nodes (skipping the static empty tries).
- **Keys need total equality**: functions and macros are rejected, and so is any list containing one, or a dict whose *values* contain one (`value_unhashable_part` in [src/value_hash.c](src/value_hash.c)). Every intrinsic that takes a key checks this, `get` and `contains` included, and panics: `assoc: a dict key must have total equality, but (1 car) contains a function, car`. Dict and set values (as opposed to keys) can be anything.
- **Floats are keys** (#218): floats are never NaN (#17's option B; every operation that could make one panics, and `make_float` asserts it), so `=` on floats is total and they hash like any other value. `-0.0` and `0.0` are equal under `=`, so `value_hash` hashes the bits of `0.0` for both and they are the same key. `1` and `1.0` are not equal under `=` (no implicit conversion), so they are different keys; their hashes differ by type tag. Infinities are ordinary keys.
- **`missing`**: one static uninterned symbol (`MISSING` in [src/intrinsics_dict.c](src/intrinsics_dict.c), bound as the global `missing`). `get` returns it for an absent key, so it's distinct from a stored `nil`. Its identity key is `missing\0builtin`: a non-numeric suffix, so no `unique`/`gensym` symbol can equal it. Prints as `#:missing`. Meant to go away once `Option` exists.
- **Order**: iteration (printing, `keys`, `values`, `entries`, `members`) follows the trie, i.e. the hash, so it's unspecified and changes from run to run unless `LYRA_HASH_SEED` is set. There is no small-dict special case, so small dicts don't accidentally iterate in insertion order.
- **Printing** ([src/repr.c](src/repr.c)): constructor form, `(dict ('a 1) ("k" '(1 2)))` and `(set 'a 2)`. Parts are printed as expressions, so symbols and non-empty lists get a quote, and the printed text evaluates back to an equal value (unless a dict sits inside a quoted list).

### Value hashing
Split like Rust's `Hash`/`Hasher`: [src/value_hash.c](src/value_hash.c) decides *what* each type feeds, [src/hash.c](src/hash.c) is the only place that knows the algorithm.
- **Hasher**: streaming SipHash-1-3 (`hasher_init`/`hasher_write`/`hasher_write_u8`/`hasher_write_u64`/`hasher_finish`; words are fed as 8 little-endian bytes). Tested against reference values from CPython's own SipHash-1-3 (`hash(bytes)` with `PYTHONHASHSEED` set).
- **Key**: random per process, from `platform_random_bytes` ([src/platform_random.c](src/platform_random.c): `BCryptGenRandom` on Windows, `/dev/urandom` elsewhere; behind a platform-neutral header; CMake links `bcrypt` on Windows). Setting `LYRA_HASH_SEED` to a decimal integer derives the key from it (splitmix64), for reproducible runs; anything else in it is an error (message on stderr, exit 1). The key is drawn lazily on the first hash.
- **Format** (`a == b` implies `hash(a) == hash(b)`, with `values_equal` as the equality): a type tag byte first, so `1` and `"1"` differ. Ints: the value as a 64-bit word. Booleans: one byte. Strings: all bytes, NULs included (matching `values_equal`, which compares length then `memcmp`), then a `0xFF` terminator, so `("ab" "c")` and `("a" "bc")` differ. Symbols: length and bytes of the identity key, so interned symbols hash by name and uninterned ones by their serial, never by pointer (not cached at creation: the reader has no intern table to cache in). Lists: length, then elements. Dicts/sets: count plus the wrapping sum of an independent hash per entry, which is order-independent.
- **Equality** (`values_equal`) moved from `intrinsics.c` to [src/types/value.c](src/types/value.c) so the trie can use it; it compares dicts and sets with `champ_equal`.

## Recursion & Macros
- **Z Combinator**: The Z combinator (call-by-value Y combinator) is defined in the prelude as `Z` and works for recursive functions. `fn` used it until #61; nothing in the prelude needs it now, but it stays as an ordinary function
  - Fixed GC bugs that were incorrectly freeing live values in closures
  - The Z combinator creates complex closure references, making it a good stress test for the GC
  - Updated to support variadic arguments: `(lambda (*args) (apply (x x) args))`
  - Example: `(define factorial (Z (lambda (self) (lambda (n) (if (= n 0) 1 (* n (self (- n 1))))))))` works correctly

- **Variadic Arguments**: Functions and macros support variadic parameters with `*name` syntax
  - `(lambda (a b *rest) body)` - collects remaining args into `rest` list
  - **Suffix-only**: Variadic parameter must be the last parameter (no infix/prefix variadics)
  - Internally converted to `VARIADIC_MARKER` type (cannot be forged from Lisp code - hygienic!)
  - Works for both derived functions and derived macros
  - Example: `(define sum (lambda (*nums) ...))`
  - Invalid: `(lambda (first *middle last) ...)` - error: variadic must be last

- **`fn` Macro**: Convenient syntax for defining recursive functions
  - Syntax: `(fn name (params...) body)`
  - Expands to: `(define name ((lambda () (define name (lambda (params...) body)) name)))`
  - The function sees itself through `name` bound in a private frame (the inner `lambda ()` call's) that nothing else can reach. So the self-reference is fixed at definition: redefining `name` in the outer scope later doesn't redirect the old function's recursive calls (Ysanne preferred this to plain late-bound `(define name (lambda ...))`, which invites redefinition bugs; #61). Inside the body, `name` is the same function object as outside
  - Until #61 it expanded to `(define name (Z (lambda (name) (lambda (params...) body))))`. Same semantics, but every recursive call went through Z's `(lambda (*args) (apply (x x) args))`, which built two fresh lambdas and three extra frames per call: a `fn` loop cost 3x a `lambda` loop, and so did `map`/`filter`/`foldl`, which are `fn`s
  - Example: `(fn factorial (n) (if (= n 0) 1 (* n (factorial (- n 1)))))`

- **Quasiquote/Unquote**: Template mechanism for macros
  - Backtick `` ` `` creates a template, comma `,` evaluates within template
  - Comma-at `,@` splices a list into the surrounding list
  - Example: `` `(define ,name (lambda ,params ,body))``
  - **Templates nest** (#183), as in Common Lisp, R7RS 4.2.8 and Clojure. `qq_template`/`qq_list` (eval.c) carry a depth: each inner `quasiquote` raises it, each `unquote`/`unquote-splicing` lowers it for its argument, and only an unquote reached at depth 0 is evaluated (a `,@` at depth 0 splices). Deeper forms are rebuilt with their heads, so `` `(a `(b ,(c ,x))) `` with `x` = 5 gives `(a (quasiquote (b (unquote (c 5)))))`, and a macro can define a macro: `` `(define-macro ,name (lambda (x) `(* ,x ,x))) ``. To pass an outer value into the inner template, write `,',v`
  - `,,@xs` and `,@,@xs` (a depth-0 `,@` as the whole argument of a depth-1 unquote) give one `(unquote v)` / `(unquote-splicing v)` per element `v` of `xs`, spliced into the enclosing list, as in Common Lisp (CLtL2 22.1.3): `` `(a `(b ,,@xs)) `` with `xs` = `(p q)` gives `(a (quasiquote (b (unquote p) (unquote q))))`, and an empty `xs` adds nothing. So `unquote` always keeps exactly one argument (Lyra doesn't take R6RS's multi-argument `unquote`). Outside a list (`` `(a `,,@xs) ``) it panics as `unquote-splicing used outside a list`
  - Arity (exactly one argument) is checked for `quasiquote`, `unquote` and `unquote-splicing` at every depth, so a malformed inner form panics where the outer template is evaluated
  - **Mirror this in any other walker of code.** An eager macro expander (#167) or compiler that walks into a quasiquote template must track the same depth, or it will expand or evaluate inner templates' holes too early
  - Works in the REPL and in files (the REPL line editor is replxx, which has no special handling of backticks)

- **Macros are compile-time only; each call site is expanded once** (#120, decided by Ysanne on #40 so the interpreter matches what the self-hosted compiler does)
  - The first time `run` (eval.c) evaluates a call whose head symbol is bound to a derived macro, it expands the call and stores the expansion in that call's cons, in a hidden `expansion` field of `Cons` (value.h). Every later evaluation of the same cons finds the field set and carries on with the expansion, without looking the head up again or running the transformer. The check comes before the head lookup, so a call site stays expanded even if its head is later rebound, to another macro or to a function
  - **Redefining a macro affects only code expanded afterwards.** A function whose body has run keeps its old expansions; a call site that hasn't been evaluated yet expands with whatever the name means when it first is. This holds at the REPL too. (A compiler expands when it compiles the definition, not when the body first runs, so a function defined before a redefinition but first *called* after it would differ: see the open question on #120)
  - **Why a field on the cons, not a side table or rewriting the cons in place.** Rewriting the call cell would show in any data that shares it: a macro like `assert` that puts its argument in its expansion both quoted (`',e`, to print it) and evaluated (`,e`) hands the same cons to both, and the quoted copy would change. A side table keyed by cons needs ephemeron-style weak keys in the GC, and a hash lookup per call. The field is read by nothing but the evaluator (not `car`/`cdr`, `=`, `repr`, hashing, `expand-macro`), so a list that merely looks like a macro call, or shares structure with code, reads exactly as before, and the GC traces it (`gc_trace`, `GC_CONS`), so an expansion lives exactly as long as its call site and dies with it. Cost: 8 more bytes per cons
  - **`%eval` evaluates a copy** of its form (`copy_code`, intrinsics_eval.c), so data the caller holds (from `read`, `quote`, a quasiquote) never gets memos that would leak into a later `%eval` of it in another context or after a redefinition. `%eval-string`, `load-file` and the REPL parse fresh cells, so they need no copy
  - `expand-macro` / `expand-macro-once` neither read nor write memos: they always expand afresh with the current definitions
  - **Known divergence from compiled code: a cons at two places in code shares one memo.** Quasiquote rebuilds every template cons per expansion, so only conses a transformer passes through are shared: an argument a template uses twice (`(begin ,x ,x)`), or a list literal the transformer returns from every call. The first place evaluated sets the memo and the other reuses it. That differs from a compiler only when the head means different things at the two places, which takes an unhygienic macro plus a local binding that shadows a macro name at one of them: e.g. a template `(list ,x (let ((twice (lambda (y) 10))) ,x))` called as `(both (twice 1))` gives `(2 2)` here, where a compiler (and the interpreter before #120) gives `(2 10)`. No prelude macro or test does this. Worth remembering for the compiler's differential tests
  - **Applying a macro at run time panics**, e.g. ``((get-var 'let) ((a 1)) a)`` → `` `let` is a macro, which can only be called by name: macros are expanded at compile time, not applied at run time`` (`panic_macro_as_value`, call.c; `apply` prefixes `apply: `, a special form says `special form`). Caught, all before any expansion so nothing is memoized:
    - `apply` on a macro or special form, and C `call()` on one (`test_call_refuses_macros`)
    - a call whose head is an expression (not a symbol) that evaluates to one
    - a symbol head whose binding is a **run-time binding**: a lambda parameter, and so a `let` binding (`let` expands to a lambda call), or a `match` pattern variable, whatever its name. These bindings are made with `set_param` (closure.c) and carry an explicit `is_param` flag on the `Binding`/`Variable`, which `run` reads through `get_var_binding`; `set_var` (`define`, `define-macro`, `module`) clears it. So `(map twice xs)`, a macro named `f` passed to `map` (whose parameter is `f`), and `(let ((f f)) (f 3))` all panic. An explicit flag rather than "found in a slot", because a frame can have spare slots (`_` parameters bind nothing) that a later `define` fills
    - a symbol head bound by `define` under a name other than the macro's own (`is_macro_own_name`, eval.c): an alias, `(define t twice) (t 3)`. The name comes from `Callable.name`, set by `define-macro` and when the prelude binds an intrinsic macro, compared by key

    A `define` binding under the macro's own name is a normal macro call and is memoized: that is what `define-macro` makes, and also what `import` makes, since it rebinds an exported macro with `define` in the importer's scope under its own name (`test_imported_macro_is_memoized`). Why the run-time-binding rule matters: memoizing a call through a parameter would stick one caller's expansion on shared code. A single `(map f xs)` with a macro named `f` used to leave `f`'s expansion on the prelude's `(f item)`, breaking `map`, and `let` (whose transformer calls `map`), for the rest of the program (found in review of PR #129; per the #120 Decision on Q3)

    **Known gap**: a local `define` that binds a macro *value* to the macro's own name, e.g. `(fn h (m) (begin (define f m) (f 1)))` called with a macro named `f`. It's a normal-looking `define` binding, so it expands and is memoized on `h`'s own body: a later call of `h` with something else reuses the expansion. It can only affect the function that does it, never shared code. Full detection waits for static scope (#121)
  - **Speed**: a 200k-iteration loop whose body uses `let` and a user macro went from 80 s to 7.5 s (Debug build, Windows); the #40 spike measured 52.6 s → 25.4 s for a compiler-shaped workload when its macros were pre-expanded
  - Not built here: phase separation. Milestone 1 of the compiler evaluates every top-level form at compile time too; explicit compile-time imports come later, with compile-time modules (#122)

## Tail Calls
Lyra **guarantees proper tail calls**, as Scheme does (decided in #48). This is a semantic promise every backend must keep, not an optimization: a call in tail position doesn't grow the stack, so loops written as recursion run in constant C stack however many times they iterate. A call that isn't in tail position still costs C stack, so deep *non-tail* recursion (e.g. `foldr` over a very long list, or a deeply nested expression) can still overflow.

**Tail positions.** The form in tail position is evaluated *in place of* the form containing it:
- the last body form of a derived function (`lambda`, `fn`). `let` expands to a lambda call, so its last body form is a tail position too
- both branches of `if`
- the last form of `begin`
- the last body form of the matching `match` clause
- the last operand of `and` and of `or`. Both return the last operand's value unchanged, so nothing is left to do after it
- the call `apply` makes (to a function: `apply` refuses macros)
- a macro call's expansion, which is evaluated in the macro call's own position (so a macro expanding to `(if c x (f y))` keeps `(f y)` in tail position), whether it was just expanded or memoized earlier. Prelude macros (`let`, `fn`, `import`, ...) get this for free

Not tail positions: operands and call heads, `if` conditions, all but the last form of a body, `define`'s value, `module`'s body (the exports are registered after it), each form evaluated by `%eval-string`, and `quasiquote`'s unquotes.

**Implementation** ([src/eval.c](src/eval.c), "Proper tail calls"). `run` is the evaluator, a trampoline over two states: *evaluate `expr` in `closure`*, or *apply `callable` to `args` in `closure`*. `eval_s_expr(gc, closure, expr)` and `call(gc, closure, callable, args)` are both thin entries into it. A tail position updates the state and loops instead of recursing:
- applying a derived function binds the arguments (`assign_args`, [src/call.c](src/call.c)), evaluates all but the last body form with ordinary recursive `eval_s_expr`, then continues with the last form in the new closure
- a derived macro call is expanded in the evaluate step (`expand_derived_macro`), the expansion memoized on the call's cons (see "Macros are compile-time only" above), and evaluation continues with the expansion in the caller's closure; a memoized call continues with its expansion straight away. Derived macros never reach the apply step
- intrinsics keep the plain `Intrinsic` signature. One that has a tail position returns `eval_tail(closure, expr)` or `apply_tail(closure, callable, args)` (or `eval_body_tail` for a body) instead of evaluating that form itself. These park the next state in a static `pending` slot and return a private marker value. `run` is the only caller of intrinsics, so it is the only code that ever sees the marker, and it reads `pending` back right after the intrinsic returns. **A new special form with a tail position should use these**; calling `eval_s_expr` there instead is still correct, just not a tail call
- **GC**: any allocation may collect (see Memory Management), so `run` roots its `closure`/`expr`/`callable`/`args` locals, the callable being applied, and `frame` (a call frame `bind_arg_exprs` filled while evaluating the arguments; `bind_arg_exprs` roots it while it fills it). Applying a derived function puts the new call frame in `closure`'s own (rooted) slot, since the caller's closure isn't needed after a tail call. `run` also roots the static `pending` slot and clears it after reading it
- **Panics**: no `setjmp` frame is installed inside the evaluator, so a tail call never jumps over a handler. Every handler is a C top-level one
- **Memory stays bounded** in a long loop: each call still allocates a frame, the argument lists of any intrinsic calls and boxed int results (after #61, 10 GC objects or about 512 bytes per iteration of a simple loop, 544 since #120 made each cons 8 bytes bigger; measure with `lyra_bench`, see Benchmarks), but the GC collects during evaluation (#60), so the garbage is reclaimed as the loop runs instead of accumulating until the top-level form finishes

## Intrinsic Functions & Special Forms
Available built-in functions and special forms defined in [src/prelude.c](src/prelude.c):

**Special Forms** (don't evaluate arguments):
- `lambda` - Create anonymous function: `(lambda (x y) (+ x y))`
  - **A parameter list may not bind a name twice** (#65), destructuring and a final `*rest` included: `(lambda (x x) x)` and `(lambda (a *a) a)` panic with ``parameter list binds `x` more than once``. The check (`check_params_unique`, intrinsics.c) runs when the `lambda` form is evaluated, not per call, so it covers `define-macro`, `fn` and `let` (all of which evaluate a `lambda`). A form that is never evaluated is never checked
  - **`_` is a throwaway**: it may appear any number of times, takes its argument (still evaluated, left to right, like any other) and binds nothing, so it uses no frame slot and doesn't shadow an outer `_`. `*_` is the variadic throwaway: it accepts any number of trailing arguments (the arity rule is unchanged) and collects nothing. They stay in the processed parameter list (so arity and positions are unchanged); `is_throwaway_param` (call.c) is what `count_param_slots`, `assign_args` and `bind_arg_exprs` consult to skip them
  - **Reading `_` panics** (``_ is a throwaway and cannot be read``) from the ordinary variable lookup in `run` (eval.c), when the read is evaluated. It is a runtime check on purpose: a definition-time scan of unexpanded bodies can't tell a read from `_` used as macro syntax, quoted data or a `match` pattern. A static-analysis lint for it is deferred to future tooling work
  - **`_` can't be defined either**: `(define _ ...)` and `(define-macro _ ...)` panic with ``define cannot define `_`: it is a throwaway and cannot be read`` (`reject_throwaway_name`, intrinsics.c), before the value is evaluated. `fn` and `import` expand to `define`, so `(fn _ ...)` and importing a symbol named `_` hit the same rule. Likewise `(get-var '_)` panics (``get-var cannot read `_`: ...``) and `(module m (export _) ...)` panics (``module cannot export `_`: ...``, checked before the module body runs). All of these share `reject_throwaway_name`; `%eval-string "_"` and any other evaluation go through the ordinary lookup check. `match` never binds `_`, and `_` is not bound by any other path (only an interned `_` counts; an uninterned symbol printing as `_` is an ordinary name)
- `if` - Conditional: `(if condition then-expr else-expr)`. The condition follows the Truthiness rule below; with no else branch a false condition gives `nil`
- **Truthiness**: every conditional (`if`, `and`, `or`, `not`) decides through the one helper `is_truthy` in `src/types/boolean.c` (`truthiness` wraps it to a boolean). **Only `false` and `nil` (`()`) are falsy**; everything else is truthy, including `0`, `0.0` and `""`. This is expected to become strict booleans (conditions must be `bool`) once the static type system arrives (#64), so new code should route through `is_truthy` rather than test `FALSE`/`NIL` inline
- `define` - Define variable: `(define x 10)`
- `define-macro` - Define macro: `(define-macro name (lambda ...))`
  - Compile-time only: each call site is expanded once and memoized, so redefining a macro (the REPL included) affects only code expanded afterwards, and applying one at run time panics. See "Macros are compile-time only" under Recursion & Macros
- `quote` - Return unevaluated: `(quote (1 2 3))` or `'(1 2 3)`
- `quasiquote` - Template with selective evaluation: `` `(a ,b c)``
- `begin` - Sequence expressions without creating scope: `(begin expr1 expr2 expr3)` → returns value of expr3
  - **Critical for macros**: Unlike `(lambda () ...)`, `begin` doesn't create a new closure
  - Allows `define` in macro expansions to affect caller's scope
- `and`, `or` - Short-circuiting, and they return operand **values** rather than booleans, as in Python and JS (decided on #48). Both use the Truthiness rule above, same as `if`
  - `and` evaluates operands left to right and returns the first falsy one's value as-is: `(and 1 nil 2)` → `nil`, `(and 1 false 2)` → `false`. If none is falsy it returns the last operand's value: `(and 1 2)` → `2`. `(and)` → `true`
  - `or` returns the first truthy operand's value, else the last operand's value: `(or false 3)` → `3`, `(or false nil)` → `nil`. `(or)` → `false`
  - The last operand of each is in tail position (see Tail Calls)
- `module` - Declare module with exports: `(module name (export sym1 sym2 ...) body...)`
  - Evaluates body and registers specified symbols in global `*module-exports*` registry
  - Multiple files can declare the same module - exports are merged
  - See Module System section for details

**Logic** (functions):
- `not` - an ordinary intrinsic function (#130), not a special form: `(map not xs)` and `(apply not (list false))` work. `(not x)` returns `true` or `false` by the Truthiness rule: `(not 0)` → `false`, `(not nil)` → `true`

**Arithmetic**:
- `+`, `-`, `*` - Basic arithmetic (variadic). All operands must be the same numeric type; mixing int and float panics (no implicit conversion). `(+)` is `0`, `(*)` is `1`, `(- x)` negates (`(- 5)` is `-5`; int `+ - *` and negation wrap around in two's complement, computed in unsigned arithmetic to avoid signed-overflow UB; `(- INT_MIN)` is `INT_MIN`); `(-)` panics with `- expects at least 1 argument, but got 0`.
- Floats are never NaN (#218): a float `+`, `-`, `*` or `/` step whose result would be NaN (`inf - inf`, `0.0 * inf`, `inf / inf`) panics, after the step, naming the running result and the operand it met (`check_float_result` in [src/intrinsics.c](src/intrinsics.c)). `0.0 / 0.0` is `division by zero`, checked first. Infinities are allowed. Nothing else makes a NaN: the reader's float literals overflow to `inf` and `nan` reads as a symbol, `float` of an int is finite, and the float-to-int conversions only consume floats.
- `/` - True division, always returns a float. `(/ x)` is the reciprocal `1/x` (`(/ 4)` is `0.25`, `(/ 2.0)` is `0.5`; an int argument converts to float); `(/)` panics with `/ expects at least 1 argument, but got 0`. int/int converts both operands to float first, as in Python 3 (`(/ 7 2)` is `3.5`; lossy above 2^24 since floats are 32-bit). float/float divides; mixed int/float panics. Division by zero panics.
- `int`, `truncate` - float to int, truncating toward zero; ints pass through; infinity and out-of-range values panic
- `floor`, `ceiling`, `round` - float to int like `int`. `round` ties go away from zero: `(round 2.5)` is `3`, `(round -2.5)` is `-3`
- `float` - `(float x)`: floats pass through; ints convert. Lossy by design: ints beyond +-2^24 round to the nearest float32 (e.g. `(float 16777217)` is `16777216.0`), because floats are 32-bit
- `divmod` - Integer division with remainder: `(divmod 17 5)` → `(3 2)`. Floors, matching Python's `divmod`: the quotient rounds toward negative infinity and the remainder takes the divisor's sign, e.g. `(divmod -7 2)` is `(-4 1)` and `(divmod 7 -2)` is `(-4 -1)`. A truncating pair could be added later under a separate name `INT_MIN / -1` wraps like `+ - *`: `(divmod INT_MIN -1)` is `(INT_MIN 0)`.
- `=` - Equality test: `(= a b)`. Values of different types are never equal (`(= 1 1.0)` → `false`)
  - Atoms: numbers by value, strings by contents, booleans by value, interned symbols by name, uninterned symbols (`unique`/`gensym`) by identity
  - Lists are compared **structurally**, recursively, applying the atom rules at every level: `(= '(1 (2 "x")) '(1 (2 "x")))` → `true`. A list of uniques equals another only if it holds the same uniques
  - Functions and macros are equal only to themselves: `(= car car)` → `true`, but two separately written `(lambda (x) x)` are not equal
  - Dicts and sets compare by contents, regardless of insertion order: `(= (dict ('a 1) ('b 2)) (dict ('b 2) ('a 1)))` → `true`. A dict never equals a set, even when both are empty
  - Implemented by `values_equal` in `src/types/value.c`. `match` uses the same function for literal and `,expr` patterns, and dict/set lookup uses it for keys, so they can't drift apart

**List Operations**:
- `car` - Get first element: `(car '(1 2 3))` → `1`
- `cdr` - Get rest of list: `(cdr '(1 2 3))` → `(2 3)`
- `cons` - Prepend element: `(cons 1 '(2 3))` → `(1 2 3)`
- `list` - Fresh list of its arguments: `(list 1 (+ 1 1))` → `(1 2)`, `(list)` → `nil`
  - Intrinsic; copies its argument list so `(apply list xs)` never aliases `xs`
- `apply` - Call function with list as args: `(apply + '(1 2 3))` → `6`

**Dicts and Sets** (persistent: every operation returns a new value and leaves its arguments unchanged; see "Dicts and sets" under Value Types; [src/intrinsics_dict.c](src/intrinsics_dict.c)):
- `dict` - special form: `(dict ('a 1) ('b (+ 1 1)))`. Each argument is a `(key value)` list whose two parts are evaluated. A repeated key keeps its last value. Anything other than a two-element list panics (`dict expects (key value) pairs, but got 5`)
- `set` - function: `(set 'a 'b 'c)`. Duplicates collapse
- `get` - `(get d k)` → the value, or `missing` if `k` is absent; `(get d k default)` returns `default` instead. Dicts only
- `missing` - the value `get` returns for an absent key: `(= (get d 'k) missing)`. Distinct from a stored `nil`
- `assoc` / `dissoc` - `(assoc d k v)`, `(dissoc d k)`: a dict with `k` set / removed (unchanged `d` if `dissoc`'s key is absent)
- `set-add` / `set-remove` - `(set-add s x)`, `(set-remove s x)`
- `union`, `intersection`, `difference` - one or more sets: `(union a b c)`, `(difference a b c)` = members of `a` in neither `b` nor `c`. (`+`/`-` have no type dispatch, so these are named functions)
- `contains` - `(contains d-or-s k)`: key of a dict / member of a set
- `count` - `(count coll)`: entries of a dict or set, items of a list, **bytes** of a string. Anything else panics. (Stand-in for a future collection-size trait)
- `keys`, `values`, `entries` - lists of a dict's keys, values, `(key value)` pairs; `members` - a set's members as a list. Order unspecified. (Stand-ins until the iterator protocol exists)
- `is-dict`, `is-set` - type predicates
- Keys and members must have total equality: floats, functions and macros panic, including when nested in a list key (`(set 1 2.0)` → `set: a set member must have total equality, but 2.0 is a float`). Values can be anything

**Strings** ([src/intrinsics_string.c](src/intrinsics_string.c)): UTF-8 text addressed by **byte offset** (DESIGN.md "Strings"). There is no char type: a byte is an int 0-255, and code-point iteration is deferred. UTF-8 is not validated (issue #50). Strings are length-tracked `UT_string`s, so embedded NUL bytes work in everything below, including `=` and hashing (`values_equal` and `value_hash` use length + `memcmp`, not `strcmp`). Failures that aren't type errors return `missing` (see "Dicts and sets"), never a panic.
- `count` - byte length (see above)
- `byte` - `(byte s i)` → the byte at offset `i` as an int 0-255, or `missing` if `i` is outside `[0, count)`
- `slice` - `(slice s start end)` → the bytes `[start, end)`, or `missing` if not `0 <= start <= end <= count`, or if `start` or `end` lands on a UTF-8 continuation byte (`10xxxxxx`), which would split a multi-byte sequence. This is a cheap boundary check, not validation
- `find` - `(find s sub)` / `(find s sub start)` → byte offset of the first occurrence at or after `start`, or `missing`. An empty `sub` matches at `start`. A `start` outside `[0, count]` or on a continuation byte gives `missing`
- `starts-with`, `ends-with` - `(starts-with s prefix)`, `(ends-with s suffix)` → boolean
- `parse-int` - `(parse-int s)` → int, or `missing` if `s` isn't an optionally signed run of decimal digits filling the whole string (no whitespace, no trailing text) or is outside `INT_MIN..INT_MAX` (same range rule as integer literals)
- `bytes` / `from-bytes` - `(bytes s)` → list of ints; `(from-bytes list)` → string. A list element that isn't an int in 0-255 panics
- `join` - `(join list-of-strings separator)`: sizes the result first and fills it in one pass, so building big output is linear, not O(n^2) like repeated `string`. A non-string element panics
- `<`, `<=`, `>`, `>=` also accept two strings, compared **bytewise** (`memcmp` over the common prefix, then the shorter string is smaller). That is not a locale or Unicode collation order. Mixing a string and a number panics as before
- NUL-safe throughout: `string` concatenation, `print`/`write` (`fwrite` of the full length) and `repr` keep every byte. `repr` prints a NUL as `\0`, and the reader's string literals accept `\0`, so `repr` round-trips. The reader's escapes are `\n \t \r \\ \" \0`; any other `\x` is a parse error (message on stderr naming the escape, `NULL` result, like an out-of-range integer literal), so a meaning can be added later without breaking programs. A raw line break (LF or CR, so CRLF too; also right after a backslash) inside a string literal is a syntax error (Ysanne, #149): `Syntax error: line break inside string literal (line L, column C): write \n for a newline in a string`. This keeps a string's value independent of the checkout's line endings; `.gitattributes` also pins text files to LF. Symbol names never contain NUL (Ysanne, #75): `(symbol s)` and `(unique s)` panic if `s` contains one (`symbol: a symbol name cannot contain a NUL byte`), the reader reports a raw NUL outside a string literal as a syntax error, and the uninterned key encoding `name NUL serial` relies on it. A file path containing a NUL panics (`read-file: a path cannot contain a NUL byte`; likewise `write-file`, `load-file`, `list-directory`, and so the module loader): the OS can't represent it, and truncating could name a different file. `panic` messages keep every byte (see Panics)

**Type Constructors** (polymorphic):
- `string` - `(string x ...)`: converts each argument and concatenates the results, so `(string "n=" 42 " sym=" 'x)` is `"n=42 sym=x"`. `(string)` is `""` and one argument is just its own conversion. A string stays as is, a symbol becomes its name, an int prints with `%d`, and every other type (floats, booleans, nil, lists, dicts, sets, functions, macros, eval-envs) prints as `repr` does (#173; via `repr_append`), so nested strings stay quoted and unreadable values keep `repr`'s `#<...>` spelling, which #103 may change for both at once. `string` never panics on a type. An uninterned symbol alone is its bare name, but inside a collection it keeps `repr`'s `#:` marker. One helper (`append_string_form`) does the conversion for `string`, `print` and `write`
  - `(string 'foo)` → `"foo"` (symbol to string)
  - `(string 42)` → `"42"` (int to string)
  - `(string "hello" " " "world")` → `"hello world"` (concatenation)
- `repr` - `(repr x)` → string: the **serializing** text form of any value (#74), the one the REPL and panic messages use, and the inverse of `read`: `(= (read (repr x)) x)` holds for ints, strings, symbols, lists, nil and bytes (lists of ints) and floats (tested in `test_string.c`). Exactly one argument. It is not a pretty-printer (none exists yet). Contrast with `string`, which is a *conversion*: `(string "a")` is `"a"` but `(repr "a")` is `"\"a\""`; the two differ only for a top-level string (`string` leaves it unquoted) and a top-level symbol (bare name, no `#:`); everything else, floats included, is the same text. `repr` prints a float as the shortest text that reads back to the identical float: `0.1`, `3.1415927`, `3.0`, `-0.0`, never `0.30000001` padding or lost digits. Lyra floats are 32-bit (`float`), so at most 9 significant digits. `repr` never prints an exponent or a radix prefix: the reader accepts both (#175: `1e10`, `0xFF` read as `10000000000.0` and `255`), but `repr` always prints plain decimal (open question, #186 Q6), so it lays digits out positionally (`1000000000.0`, `0.000001`, 39 digits for the largest float) and always keeps a `.0` on whole numbers so they read back as floats. The reader parses with `strtof` (correctly rounded, no double rounding). `inf` has no literal syntax and prints as `inf` and `-inf` on every platform (not round-trippable; open question). Floats are never NaN (#218); `repr_float` still prints a NaN as `nan`, defensively, should one ever slip past the checks. Panic messages that embed a float use `repr`.
  - Forms: ints and floats as literals, strings quoted with the reader's escapes, symbols bare (uninterned: `#:name`, which reads back interned; `missing` is such a symbol, so it prints `#:missing`), lists `(1 2)`, nil `()`, dicts/sets in constructor form `(dict ('a 1))` / `(set 'a)`, booleans `true`/`false`, bytes are just a list of ints.
  - **Unreadable values** print as `#<function>`, `#<macro>`, `#<intrinsic>` or `#<intrinsic-macro>` (no address, so output is stable). They carry no data and are not meant to read back (modules aren't values). Cycles are not handled (cons cells are immutable, so none can currently be built).
  - Round-trip exceptions (open questions, current behavior pinned by tests): `read` doesn't evaluate, so `true`/`false` (variables, not literals) read back as the symbols, and dicts/sets read back as their `(dict ...)`/`(set ...)` constructor lists; `%eval-string` of the `repr` rebuilds an equal value. `missing` doesn't round-trip (`#:missing`).
  - Known lossy spots: infinity prints as `inf`/`-inf`, which the reader sees as symbols (no literal syntax yet).
- `symbol` - Convert to symbol
  - `(symbol "foo")` → `'foo` (string to symbol)
  - `(symbol 'foo)` → `'foo` (identity)

**Type Predicates**:
- `is-list` - Check if value is a list, including the empty list: `(is-list '(1 2 3))` → `true`, `(is-list nil)` → `true`
- `is-nil` - Check if value is the empty list: `(is-nil nil)` → `true`
- `is-int` - Check if value is an integer: `(is-int 42)` → `true`
- `is-float` - Check if value is a float: `(is-float 3.14)` → `true`
- `is-boolean` - Check if value is a boolean: `(is-boolean true)` → `true`
- `is-string` - Check if value is a string: `(is-string "foo")` → `true`
- `is-symbol` - Check if value is a symbol: `(is-symbol 'foo)` → `true`
- `is-function` - Check if value is a function: `(is-function +)` → `true`
- `is-macro` - Check if value is a macro written in Lyra: `(is-macro let)` → `true`, `(is-macro if)` → `false`
- `is-special-form` - Check if value is a special form (an intrinsic macro): `(is-special-form if)` → `true`, `(is-special-form let)` → `false`

**Macro Utilities**:
- `gensym` - Generate a fresh **uninterned** symbol: `(gensym)` → `#:G__0`, then `#:G__1`, ...
  - Its identity makes it unique, not its name. Typing `'G__0` gives an interned symbol that is *not* equal to it, so macro-generated bindings can't be forged or captured
  - The numbered print name only keeps `expand-macro` output readable
  - Use in macros to avoid variable name conflicts
  - Essential for writing hygienic macros
- `unique` - Make a fresh uninterned symbol: `(unique 'file-not-found)` or `(unique "file-not-found")` → `#:file-not-found`; `(unique)` → `#:unique`
  - Equal to nothing but itself: `(= (unique 'x) (unique 'x))` → `false`, and `(= (unique 'x) 'x)` → `false`
  - The optional name may be a symbol or a string (both are intended, not an implicit conversion), and it is only for printing. Anything else, or more than one argument, panics. Meant for values like error identities that no other code can recreate
  - Match one held in a variable with a value pattern: `(match e (,file-not-found ...) ...)`. Writing `'file-not-found` in a pattern gives the interned symbol, which won't match
- `get-var` - Get value of variable by symbol: `(get-var 'x)` → value of x
  - Used internally by module system
- `expand-macro-once` - Expand a quoted form **one step** without evaluating it: `(expand-macro-once '(let ((x 1)) x))` → `((lambda (x) x) 1)`
- `expand-macro` - Expand repeatedly **at the head** until the head is no longer a macro. It only ever looks at the head of the form and never descends into or expands subforms: `(expand-macro '(fn id (x) x))` → `(define id ((lambda () (define id (lambda (x) x)) id)))`
  - Both are ordinary functions, so the form must be quoted (it may also be computed); the head is resolved in the caller's scope, but the macro body runs in its definition-site scope
  - Only derived (user/prelude) macros expand. Special forms (`if`, `lambda`, `define`, ...), function calls, unbound heads and atoms come back unchanged
  - They always expand afresh with the current definitions, and never read or create the evaluator's per-call-site memos (#120), so expanding a list doesn't change how it would later evaluate
  - No `expand-macro-all`: a tree walker (e.g. a compiler written in Lyra) is expected to call these itself
- `doc` - special form: `(doc foldl)` prints a name's kind, parameter list and documentation, and returns `nil`. See Documentation Lookup

**File I/O**:
- `load-file` - Read file contents as string: `(load-file "module.lyra")` → file contents as a string
- `read-file` - Whole-file read: `(read-file "path")` -> the file's contents as a string, or `nil` on any failure (can't open, read error). `nil` is unambiguous because contents are always a string. Wrong argument types panic
- `write-file` - Whole-file write: `(write-file "path" "text")` creates or truncates the file and returns `true`, or `nil` if it couldn't be opened or fully written. Prints nothing on failure; the caller checks the result
  - **Provisional**: just enough for the self-hosted compiler (#40). Contents and paths are assumed UTF-8 with no validation, and it is expected to be replaced by a streaming API with a text/bytes split, path safety and encoding handling
  - Files are opened in binary mode, so bytes round-trip exactly (Windows doesn't translate CRLF) and embedded NULs survive in the string's length-tracked buffer (and the string intrinsics all work by length). A NUL in the *path* panics
  - Paths go through `platform_fopen_utf8` ([src/platform_file.h](src/platform_file.h)/`.c`), which uses `_wfopen` + `MultiByteToWideChar(CP_UTF8)` on Windows (plain `fopen` would read the path in the ANSI code page) and `fopen` elsewhere; same platform-header pattern as `platform_dir`. An invalid UTF-8 path fails (`nil`) on Windows
  - `read-file` reads in a loop until EOF rather than trusting `ftell`
- `%eval-string` - **Internal** (#46; was `eval-string`): evaluate a string as code, `(%eval-string "(+ 1 2)")` → `3`. The module loader (`load-files`) is its user; ordinary code extends itself with modules instead. Not in the user-facing reference
- `read` / `read-many` ([src/intrinsics_read.c](src/intrinsics_read.c)) - The parser as data-returning functions; nothing is evaluated. `(read "(1 'x)")` → the first top-level form as data, `(1 (quote x))`. `(read-many "1 (a b)")` → a list of all top-level forms (`()` for an empty, whitespace- or comment-only string).
  - `read` returns the first form and ignores any trailing content (`(read "1 2")` → `1`). `(read "")` (or whitespace/comments only) returns `missing`, same as a failure. Ysanne plans optional named parameters to make this configurable, possibly merging `read` and `read-many`.
  - Parse failure (unbalanced paren, stray `)`, bad string escape, unterminated string literal, out-of-range integer, dangling `'`, a raw NUL byte outside a string literal) returns `missing`, silently: `parse_next(..., quiet=true)` suppresses the parser's stderr message, which the REPL and file paths still print. `read-many` returns `missing` if any form is malformed, not the forms before it; once errors are richer, partial results are wanted for tooling. Wrong argument count/type panics.
  - An unterminated string literal (`"abc` with no closing quote, including a trailing backslash) is a syntax error (`PARSE_ERROR`, never `PARSE_INCOMPLETE`: no further line could close it) everywhere the parser runs: REPL, `-c`/files, `%eval-string` and `read`.
  - `parse_next` (parser.h) reports a `ParseStatus` (`PARSE_OK`/`PARSE_EOF`/`PARSE_ERROR`) so end of input is distinguishable from an error (both give `NULL`). Its `ParseSource` already tracks line and column; a future version that reports error positions can build on that.
  - Plain data only, no source positions (a separate design question, #66).
  - `#:name` isn't special to the reader: it lexes as an ordinary *interned* symbol named `#:name`, so a printed gensym never reads back as the same (uninterned) symbol, and it is not a read error either.
  - The whole string is read, by its length: a raw NUL byte inside a string literal is part of the string (`(read "\"a\0b\"")` → `"a\0b"`), and one anywhere else is a syntax error (`missing`), never the end of the input (#75).
  - GC: the source string and each form built are rooted while later forms are parsed.
  - `%eval-string` still has its own loop rather than being `(%eval (read-many s) ...)`: it evaluates in the *caller's* scope (which the module loader relies on), and `%eval` only evaluates into a context.
  - `repr` is an intrinsic too (see below), but the `read`/`repr` round-trip tests in `tests/test_read.c` still drive `repr` from its C function.
  - Evaluates in **current closure** - definitions affect caller's scope

**Output**:
- `print` - Write values (strings as is, anything else converted with `string`) to stdout followed by a newline: `(print "a" "b")` writes `ab` + newline, returns `nil`
  - Any number of arguments; a non-string one is converted with `string` (#173), so `(print 3)` writes `3` and nothing panics. `(print)` emits just a newline
- `write` - Same as `print` but with no trailing newline: `(write "a" "b")` writes `ab`
  - Both share `write_strings` in `intrinsics.c` (which uses `append_string_form`, the same conversion as `string`) and flush after every call
  - Named `write` so a later task can add a file-handle first argument
  - Output goes to `stdout` unless redirected with `intrinsic_set_print_stream(FILE*)` (test hook)

**Errors**:
- `panic` - Abort evaluation with a message: `(panic "bad value: " x)`
  - Like `print`, any number of arguments, concatenated with no separator, each converted by `string`'s rules via the shared `append_string_form` (#193): `(panic "got " 3 " " '(1 2.5))` has message `got 3 (1 2.5)`. Nothing is refused. `(panic)` has an empty message
  - Not catchable from Lyra code; see the Panics section
- `panic-with-status` - Same, with an explicit process exit status first: `(panic-with-status 2 "bad config: " path)`
  - Status must be an int in 1..255 (0 would report success; POSIX truncates beyond 255); otherwise it's an ordinary status-1 panic
  - In file / `-c` mode the process exits with that status. In the REPL it behaves exactly like `panic` (message printed, back to the prompt, status ignored)

**Process** ([src/intrinsics.c](src/intrinsics.c), [src/program_args.c](src/program_args.c)):
- `command-line-args` - `(command-line-args)` returns a **fresh** list of strings on every call: the script path, then the program's arguments (Python's `sys.argv` form). `lyra build.lyra a b` gives `("build.lyra" "a" "b")`; `lyra -c CODE x` gives `("-c" "x")`; the REPL gives `("")`. It is a prelude intrinsic for now and is expected to move into a standard-library module. Takes no arguments
- `exit` - `(exit)` / `(exit code)`: flushes stdout and stderr, then ends the process with `code` (an int, default 0; the OS truncates it). Remaining forms are not evaluated and the final value is not printed. In the REPL it ends the session. A non-int or a second argument panics (`exit expects an int exit code, but got "1"`). Implemented by `lyra_exit` ([src/panic.c](src/panic.c)), which every deliberate process exit goes through, including a panic with no handler and the file / `-c` panic handler. Panics themselves are unchanged: they are not `(exit)` calls, because a panic in the REPL must return to the prompt. No cleanup runs on exit yet; whether `exit` should unwind scoped cleanup is a question for when that exists

**Higher-Level Forms** (defined in Lisp):
- `Z` - Z combinator for recursion (no longer used by `fn`)
- `fn` - Convenient recursive function definition: `(fn factorial (n) ...)`
- `foldl` - Left fold over list: `(foldl + 0 '(1 2 3))` → `6`
  - Signature: `(foldl f acc lst)`
  - Reduces list from left using accumulator
  - Tail-recursive, so it runs in constant C stack (see Tail Calls)
  - Processes as: `(f (f (f acc x1) x2) x3)` (left-associative)
- `foldr` - Right fold over list: `(foldr cons '() '(1 2 3))` → `(1 2 3)`
  - Signature: `(foldr f acc lst)`
  - Reduces list from right using accumulator
  - NOT tail-recursive (requires stack space)
  - Processes as: `(f x1 (f x2 (f x3 acc)))` (right-associative)
  - Use for operations where associativity matters (cons, append)
- `reverse` - Reverse a list: `(reverse '(1 2 3))` → `(3 2 1)`
  - Implemented as: `(foldl (lambda (acc item) (cons item acc)) nil lst)`
- `map` - Apply function to each element: `(map (lambda (x) (* x 2)) '(1 2 3))` → `(2 4 6)`
  - Signature: `(map f lst)`
  - Implemented using `foldl` and `reverse` to preserve order
- `filter` - Keep elements that satisfy predicate: `(filter (lambda (x) (< x 3)) '(1 2 3 4))` → `(1 2)`
  - Signature: `(filter pred lst)`
  - Implemented using `foldl` and `reverse` to preserve order

**Macros** (defined in Lisp):
- `let` - Local variable bindings: `(let ((x 10) (y 20)) (+ x y) (* x y))` → `200`
  - Expands to: `((lambda (x y) (+ x y) (* x y)) 10 20)`
  - Supports implicit progn (multiple body expressions)
  - Uses `map` to extract variable names and values from bindings
- `import` - Module system: `(import module-name (symbol1 symbol2 ...))`
  - Example: `(import math (square add-twice))`
  - Loads every file in the `module-name/` directory (via `list-directory`) if not already loaded
  - Defines only the listed symbols in the current scope
  - Track loading via `*module-loaded-<name>*` marker variables
  - **Implementation**: Fully derived macro (not an intrinsic!)
  - Uses `begin`, `string`, `symbol`, `get-var` and `map`; the export lookup is done by the internal `%module-lookup`/`%find-export` (hoisted into the prelude so `import` binds no helper names in the importer's scope, #144), and the loading by the prelude helpers `load-module-dir` and `load-files`, which call `list-directory`, `load-file` and `%eval-string`
- `match` - Pattern matching (intrinsic special form, `intrinsic_match` in [src/intrinsics.c](src/intrinsics.c))
  - Syntax: `(match expr (pattern1 body...) (pattern2 body...) ...)`: each clause is a pattern followed by its body forms, and the last body form is in tail position
  - Supports: literal values, quoted symbols, variable binding, list patterns, variadic patterns (`*args`), value patterns (`,expr`)
  - **Value patterns** `,expr` (read as `(unquote expr)`), mirroring quasiquote: `expr` is evaluated and the pattern matches a value equal to the result. Equality is exactly `=` (shared with literal patterns), so uninterned symbols match only themselves and lists match structurally. Value patterns bind nothing and may be nested anywhere in a list pattern: `((,tag x) x)`
    - `expr` is evaluated in the scope *around* the `match`, never seeing bindings from the pattern it sits in: in `((x ,x) ...)` the `,x` is the outer `x`. Evaluation happens while matching, so only for clauses that are actually tried, and possibly more than once if it appears in several clauses
    - `,@expr` in a pattern panics: `match: ,@ is not allowed in a pattern, but got (unquote-splicing ...)`
    - Inside a macro's quasiquote template, `,` is consumed by the template. To emit a value pattern, build it: `,(cons 'unquote (cons 'u nil))`, or splice the value itself as a quoted literal: `(quote ,u)`
  - **A pattern may not bind a name twice** (#65): `(match '(1 2) ((x x) x))` panics with ``match pattern binds `x` more than once`` (`*x` counts as `x`). Equality is spelled with a value pattern. `_` and `*_` bind nothing and may repeat. Value patterns and quoted literals bind nothing, so repeating those is fine. All clauses' patterns are checked each time the `match` form is evaluated, before the scrutinee is evaluated or any clause is tried, so a bad later clause is reported even if an earlier one would match (patterns are unexpanded data inside the enclosing body, so the earliest sound point is when the `match` itself runs, not when the enclosing `lambda` is defined)
  - Example: `(match '(lambda (x) x) (('lambda params body) params) ((x) 'no-match))`
  - See tests in `tests/test_eval.c` for full spec

## Documentation Lookup
Issue #98, part 1. `lyra doc NAME`, `lyra doc --all`, `(doc name)` and the generated reference in [docs/reference/](docs/reference/index.md) all read the same docs ([src/doc.h](src/doc.h)/[.c](src/doc.c)).

- **Where docs live.** `Callable` has a `doc` slot (a string Value or `NULL`) and, for intrinsics, a `signature` slot (the parameter list(s) as written, one form per line, e.g. `"(get d key)\n(get d key default)"`). Both are GC-traced with the callable (`gc_trace`'s `GC_CALLABLE` case). Docs belong to the value, so `(define first car)` shares `car`'s docs and redefining `map` replaces them. A derived callable's parameter list is rendered from its `params` (`*rest` markers get their star back, destructuring prints as nested lists), so `(fn f (a (b c) *r) ...)` shows `(f a (b c) *r)` with no doc written. `doc_set` attaches a string to a callable: the hook for docstrings at definition time.
- **The builtin table** ([src/doc_builtins.c](src/doc_builtins.c)) documents every name the prelude defines, C intrinsics and Lyra definitions alike, plus the evaluator's own forms (`quote`, `quasiquote`, `unquote`, `unquote-splicing`), each with a kind, a group and the text. `prelude()` ends with `doc_attach_builtins`, which copies each entry onto its callable. Values (`true`, `nil`, `missing`, `*module-exports*`) and the unbound evaluator forms have no callable, so lookup reads their docs from the table by name. **A new built-in needs an entry**: `test_doc` fails for a global binding without one, for a kind that doesn't match the binding, for a signature on a Lyra definition or a missing one on an intrinsic, and for a summary over 120 characters or without a final period. **Internal `%` names are the exception** (DESIGN.md "Naming"): they must *not* have an entry, and `doc_is_internal` keeps them out of `--all`, the reference and suggestions (`lyra doc %eval` still finds the binding, undocumented).
- **Doc text format**: a one-line summary ending in a period, a blank line, then detail. Paragraphs are separated by blank lines, `- ` starts a list item, backticks mark code. Lines aren't pre-wrapped: the terminal printer wraps at 80 columns (list items continue indented), and Markdown reflows. Backticked text that exactly names a documented binding becomes a link in the Markdown reference.
- **Kinds**: a function is `function`; a derived macro is `macro`; an intrinsic macro (`if`, `lambda`, `dict`, `doc`, ...) and an evaluator form are `special form`; anything else bound is `value`.
- **`(doc name)`** is an intrinsic special form: `name` is not evaluated, `(doc 'foldl)` is accepted too, it looks the name up in the caller's scope (so local and user bindings work, shown "(no documentation)" if they have none), prints through the `print`/`write` stream and returns `nil`. An unknown name prints the same "did you mean" text as the CLI (close spellings by edit distance, then names containing the query).
- **The reference** is one Markdown file per group plus `index.md` (groups, then an alphabetical table of every name), committed in `docs/reference/`. Anchors spell punctuation out (`<=` is `#lt-eq`, `-` is `#minus`; `doc_anchor`). Regenerate after changing any doc with `lyra doc --markdown docs/reference`; `cli_process_test` regenerates it into its scratch directory and fails if the committed copy differs (line endings ignored) or has a file too many or too few.
- **Part 2** (after #103's `#| |#` comments): the parser attaches a block comment immediately before a definition to it via `doc_set`, and the prelude's Lyra definitions move their docs from the table into such comments. Value bindings defined by users would then need somewhere to keep a doc; today only built-in values have one, from the table.

### Evaluation contexts (`%eval`, internal)
Compiler-support primitives (#46), in [src/intrinsics_eval.c](src/intrinsics_eval.c). The self-hosted compiler (#40) has to *run* user macro definitions at compile time without them clobbering its own definitions; `read` turns source into data and `%eval` runs that data somewhere safe. Internal (`%`, DESIGN.md "Naming"): left out of `lyra doc --all`, the generated reference and "did you mean" suggestions (`doc_is_internal`, doc.c), and they have no entry in doc_builtins.c (test_doc.c checks both ways).
- `(%make-eval-env)` → a new evaluation context. `(%eval form env)` → the value of `form` (data, e.g. from `read` or a quasiquote), evaluated at the top level of `env`. Intended use: one context per compilation unit
- **A context is a fresh root closure with its own run of `prelude()`**: exactly what the interpreter's global closure starts as. So:
  - code in a context sees the prelude (`car`, `foldl`, `let`, `fn`, `import`, ...) and nothing of the caller's definitions; its definitions persist across `%eval` calls on the same context and are invisible to the caller and to other contexts
  - `define` of a prelude name (`(define car cdr)`) rebinds it in that context only. Prelude functions *in that context* see the new binding, just as redefining `car` at the top level affects the top-level `map`: same semantics as ordinary evaluation, nothing context-specific
  - the module system's root-level state is per context too: `module` registers into the root closure's `*module-exports*`, which is the context's own, and `import`'s `*module-loaded-<name>*` markers are defined in the context. Each context loads a module from disk for itself. Nothing reaches the caller (tested in test_eval_env.c)
  - Alternatives considered: a child of the caller's global closure (would see user definitions, and `module` would register into the caller's registry), or one shared prelude closure as every context's parent (cheaper to create, but contexts would share one `*module-exports*`). Creating a context costs one prelude run, well under a millisecond
- **Value type** `TYPE_EVAL_ENV` (`as_eval_env`, the context's root `Closure *`; [src/types/eval_env.h](src/types/eval_env.h)). Opaque: `repr` prints `#<eval-env>`, `=` is identity, it isn't hashable (not a dict key), `string` prints it as `#<eval-env>`, and evaluating one gives itself. **GC**: `gc_trace` pushes the closure, so a reachable context keeps its whole environment alive; an unreachable one is collected like anything else (a context may hold itself, e.g. `(%eval `(define self ,e) e)`)
- **Hygiene**: one `gensym`/`unique` counter per interpreter (`GC`), so symbols made inside and outside contexts never collide, and an uninterned symbol in a form names its own variable in the context as anywhere else
- **A copy is evaluated**: `%eval` evaluates a fresh copy of `form`'s cons cells (atoms shared, `copy_code`), so the caller's list never carries the evaluator's macro memos (#120) into a later `%eval` of it: each `%eval` expands with the context's macros as they are then
- **Tail position**: `%eval` returns `eval_tail(context, form)`, so the form is evaluated in place of the `%eval` call (a loop that recurses through `%eval` runs in constant C stack)
- **Panics** unwind to the caller's handler as usual (there's no catching). Definitions the form made before panicking stay in the context, which remains usable. Argument errors: `%eval expects exactly 2 arguments, but got N`, `%eval expects an evaluation context, but got X`, `%make-eval-env expects exactly 0 arguments, but got N`
- Out of scope (#46): compile-time modules, moving `%eval` into an unexported module once modules are compile-time, reader enforcement of `%` (#85)

## Module System

### Current Implementation (V2 - Multi-File Modules) ✅
The module system supports **multi-file modules** with explicit exports! Multiple files can contribute to the same module, enabling mutual recursion across files (like C# partial classes).

**Architecture**:
- `module` is an **intrinsic special form** in [src/intrinsics.c](src/intrinsics.c) (`intrinsic_module`)
- `import` is a **derived macro** in [src/prelude.c](src/prelude.c) (written in Lisp!)
- Global registry `*module-exports*` stores exports: `((module-name ((sym1 val1) ...)) ...)`
- `module` intrinsic walks to root closure to ensure registry is always global

**Declaring a module**:
```lisp
; In math/core.lyra
(module math
  (export square double)

  (define square (lambda (x) (* x x)))
  (define double (lambda (x) (+ x x))))

; In math/extra.lyra
(module math
  (export cube half)

  (define cube (lambda (x) (* x x x)))
  (define half (lambda (x) (/ x 2))))
```

**Importing a module**:
```lisp
; Loads every file in the math/ directory
(import math (square double cube half))

(square 5)   ; → 25
(cube 3)     ; → 27
(half 10)    ; → 5.0
(double 7)   ; → 14
```

**How it works**:
1. **Module declaration**: `(module name (export sym1 sym2 ...) body...)`
   - Evaluates body in current closure (definitions happen there)
   - Looks up exported symbols and their values
   - Registers exports in global `*module-exports*` registry (always in root closure)
   - Multiple files declaring same module **merge** their exports (later files don't overwrite)

2. **Import**: `(import module-name (sym1 sym2 ...))`
   - Calls `list-directory` to list every file in the `module-name/` directory
   - Loads each file with `%eval-string (load-file ...)` (which calls `module` to register exports)
   - Looks up requested symbols from `*module-exports*` registry
   - Defines each imported symbol in caller's scope
   - Load-once semantics via `*module-loaded-<name>*` marker

**Key implementation details**:
- **Root closure access**: `module` intrinsic walks parent chain to find root closure, ensuring `*module-exports*` is always global (even when called from nested closures)
- **Export merging**: When a module is declared multiple times, exports are merged (new exports added, existing kept unless redefined)
- **Selective imports**: Only requested symbols are imported into caller's scope
- **Directory scanning**: every file in the directory is loaded (there is no `.lyra` filter). The `list-directory` intrinsic uses `platform_list_directory()` (see Windows/MSVC support above) to find module files
- **Load helpers**: `load-files` recursively loads all files from a list (defined with `fn`)

**Features**:
- ✅ Multi-file modules (C#-style partial modules)
- ✅ Explicit exports via `(export ...)` list
- ✅ Selective imports (only import requested symbols)
- ✅ Hierarchical modules via `/` separator: `web/http/client`
- ✅ Module merging (multiple files contribute to same module)
- ✅ Load-once semantics (tracked per module name)

**Module naming conventions**:
- Pattern: `[a-zA-Z][a-zA-Z0-9_]*(/[a-zA-Z][a-zA-Z0-9_]*)*`
- Use **underscores** (not hyphens) to avoid ambiguity with infix minus in future sugared syntax
- Use **`/`** for hierarchy (not `.` - reserved for future record access)
- Examples: `math`, `web/http`, `web/http/client`

**Example with mutual recursion**:
```lisp
; In math/even.lyra
(module math
  (export is-even)
  ; is-even calls is-odd from math/odd.lyra
  (define is-even (lambda (n)
    (if (= n 0) true (is-odd (- n 1))))))

; In math/odd.lyra
(module math
  (export is-odd)
  ; is-odd calls is-even from math/even.lyra
  (define is-odd (lambda (n)
    (if (= n 0) false (is-even (- n 1))))))

; Usage
(import math (is-even is-odd))
(is-even 4)  ; → true
(is-odd 5)   ; → true
```

**Limitations**:
- The mutual-recursion example works only because it imports both names. A module's free names resolve in the *importer's* scope, not where the module is defined, so importing just `is-even` panics on `is-odd`, and an importer's own `is-odd` would be called instead (#143, #122)
- No namespace isolation (imports pollute caller's scope)
- No re-exports yet (can't re-export symbols from other modules)
- No module-qualified access (can't do `math.square`, only `square`)
- Directory must exist (no fallback to single file)

## CLI Usage

The Lyra interpreter supports multiple modes:

```bash
./lyra                    # Start REPL
./lyra file.lyra          # Execute a file
./lyra -c 'code'          # Execute code directly
./lyra file.lyra a b      # ... with program arguments (see below)
./lyra -c 'code' a b      # ... likewise
./lyra -- -weird.lyra a   # `--` ends interpreter flags, for a file starting with '-'
./lyra -h                 # Show help
./lyra --help             # Show help
./lyra doc foldl          # Show one name's documentation (see Documentation Lookup)
./lyra doc --all          # List every built-in name with a summary
./lyra doc --markdown DIR # Write the Markdown reference into DIR (which must exist)
```

`doc` is a subcommand only as the **first** argument; a script named `doc` runs as `lyra -- doc`. `lyra doc NAME` exits 1 with a "did you mean" list on stderr for an unknown name.

**Argument splitting** ([src/cli.c](src/cli.c), `cli_parse`): interpreter flags (`-c CODE`, `-h`/`--help`, `--`) come *before* the file. The first non-flag argument is the file, and everything after it, or after `-c CODE`, belongs to the program and is never interpreted, so `lyra x.lyra -c y` runs `x.lyra` with arguments `-c` and `y`. An unknown flag before the file (`lyra -x`) and `-c` with no code are errors (exit 1). A lone `-` is a file name. The program reads its arguments with `(command-line-args)` (see Intrinsics).

**UTF-8 arguments on Windows**: `main`'s `argv` arrives in the ANSI code page there (`lyra -c '(count "héllo")'` used to print 5, not 6). `main` therefore replaces it with `platform_utf8_argv` ([src/platform_args.c](src/platform_args.c); `GetCommandLineW` + `CommandLineToArgvW` + `WideCharToMultiByte`; a pass-through elsewhere), and the script path is opened with `platform_fopen_utf8`.

**UTF-8 console output on Windows**: Lyra writes UTF-8 bytes, but a Windows console decodes them with its output code page (437 by default), so non-ASCII output was mojibake. `main` calls `platform_console_use_utf8` ([src/platform_console.c](src/platform_console.c)), which sets the output code page with `SetConsoleOutputCP(CP_UTF8)` and registers an `atexit` handler restoring the original (so `exit`, panics via `lyra_exit` and returning from `main` restore it) plus a `SetConsoleCtrlHandler` callback that restores it on Ctrl-C, Ctrl-Break and window close (it returns FALSE so default handling continues). `abort` and out-of-memory kills are not covered. It does nothing when no console is attached (`GetConsoleOutputCP() == 0`) or off Windows. The input code page is deliberately left alone: replxx reads keys as UTF-16 with `ReadConsoleInputW`, converts them to UTF-8 itself, and manages both code pages while reading, so `SetConsoleCP` is unnecessary. Because `replxx_init` runs after `platform_console_use_utf8`, replxx restores the output code page to 65001, not the original.

**Examples**:
```bash
./lyra -c '(print (repr (+ 1 2 3)))'                           # → 6
./lyra -c '(import math (square)) (print (repr (square 7)))'   # → 49
./lyra -c '(define x 10) (define y 20) (print (repr (+ x y)))' # → 30
```

## Important Fixes & Gotchas

### Fixed Bugs
- **Macro argument binding bug** ([src/call.c:87](src/call.c#L87)): Was using `list_head(args)` instead of `list_head(args_iter)` when binding macro parameters, causing incorrect argument binding when iterating through parameter list. This caused the `fn` macro to fail because parameters were bound to wrong values.
- **Quadratic token buffers in the lexer** ([src/parser.c](src/parser.c), `buffer_append`): `utstring_bincpy`/`utstring_printf` grow a `UT_string` by exactly the bytes needed, so building a token one byte at a time reallocated once per byte. glibc's `realloc` mostly grows in place, but the MSVC Debug heap copies every time, so lexing a 20 MB string literal took about 50 s on Windows and 0.6 s on Linux (`test_read`, #110). Token buffers now grow by doubling. Punctuation tokens no longer allocate a string at all. The same exact-size growth is still in other byte-at-a-time loops (`repr_string`, `from-bytes`), which no test currently pushes far enough to matter
- **GC freed variadic parameter names** ([src/gc.c](src/gc.c), `gc_mark_from_value`): `VARIADIC_MARKER` values (the processed form of a `*args` parameter) hold their name in `data.as_symbol`, but the mark phase only marked that string for `SYMBOL`. The first `gc_collect` freed the name of every variadic parameter still in use, e.g. the ones inside the prelude's `Z` combinator, so in the REPL any second expression that called an `fn`-defined function (`map`, `foldl`, ...) crashed. Found while testing that the REPL survives a panic.

### Code Patterns
- **Macro expansion**: Macros receive unevaluated arguments, run the macro body (the transformer) in a fresh child of the closure **captured where the macro was defined** (lexical scope; params are bound there, and expansion-time `define`s stay there), then evaluate the resulting expansion in the **caller's** closure ([src/call.c](src/call.c) `expand_derived_macro`; the expansion is then memoized on the call's cons and evaluated in the macro call's tail position by `run` in [src/eval.c](src/eval.c); see "Macros are compile-time only")
  - Expansion and evaluation are separate steps: `expand_derived_macro` produces the expansion only
  - `macroexpand_1` / `macroexpand` ([src/call.h](src/call.h)) are the C-level "expand without evaluating" helpers behind the `expand-macro-once` / `expand-macro` intrinsics: they resolve the head symbol in the given closure like `eval_s_expr` does, expand only **derived** macros (special forms / intrinsic macros, functions, unbound or non-symbol heads, and atoms come back unchanged, by pointer), and never descend into subforms. `macroexpand` repeats at the head until the form stops being a derived-macro call
- **Function application**: Functions receive evaluated arguments and execute in a new closure derived from their definition environment
- **`begin` special form**: Critical for macros - evaluates expressions sequentially in the **current** closure without creating a new scope
  - This allows `define` in macro expansions to affect the caller's scope
  - Unlike `(lambda () ...)` which creates a new closure

### Macro Hygiene Patterns
**Problem**: Macros can accidentally capture or conflict with user variable names **in the generated code**.

**Solution**: Use `gensym` to generate guaranteed-unique symbols for variables that appear in the macro's template. Gensyms are uninterned (see "Value Types"), so their uniqueness comes from identity, not from the name: no user code can write a symbol that equals or binds the same variable as a gensym.

**Important Distinction**:
- Variables used **during macro expansion** (in macro body): Safe - they resolve in the macro's definition-site scope, never the caller's
- Variables used **in generated code** (in the template): Need gensym if not user-provided

**Example**:
```lisp
; BAD: Unhygienic macro (tmp appears in generated code)
(define-macro bad-double (lambda (x)
  `(let ((tmp ,x))         ; 'tmp' in template - could conflict!
     (+ tmp tmp))))

; GOOD: Hygienic macro using gensym
(define-macro safe-double (lambda (x)
  (define tmp-sym (gensym))   ; Expansion-time variable - safe
  `(let ((,tmp-sym ,x))        ; Unquoted gensym in template
     (+ ,tmp-sym ,tmp-sym))))

; ALSO GOOD: Variables only during expansion
(define-macro let (lambda (bindings body)
  (define vars (map car bindings))   ; Used during expansion only
  `((lambda ,vars ,body) ,@vals)))   ; vars/vals don't appear as symbols
```

**Usage**:
```lisp
(safe-double 21)  ; → 42

; Even if user has 'tmp' defined, safe-double uses a fresh #:G__N
(define tmp 100)
(safe-double 21)  ; → 42 (not affected by tmp)

; ...and even a user variable literally named G__0 is a different variable
(define G__0 100)
```

**Key Points**:
- Use `gensym` for any **symbol literals** that appear in the quasiquoted template
- Variables used only in the macro body (before the template) are safe
- In a macro-defining macro (nested templates), the inner template's literal symbols need a gensym too. A gensym the outer macro makes reaches the inner template as `,',g`, so every expansion of the inner macro shares that one symbol; a fresh symbol per inner expansion has to come from a `gensym` call inside the inner macro's own body
- Each `gensym()` call returns a new uninterned symbol (printed `#:G__0`, `#:G__1`, ...)
- Never build a gensym'd name as text (`string`/`symbol`/`%eval-string`). That yields an interned symbol and throws away the hygiene. No prelude macro does this. `import`'s `*module-loaded-...*` markers are deliberately interned, because every `import` of a module must find the same marker

## Testing
- **Test Coverage**: the per-file notes below, plus the `match` pattern-matching tests and the `cli_process_test` ctest
  - `test_eval.c`: covers evaluation, special forms, macros (including per-call-site expansion, #120, and nested quasiquote templates, #183), recursion, folds, list functions, gensym, match patterns, print/write, panics, NaN-free floats (#218: the NaN panics, plus a seeded property that every float `+ - * /` over edge-case and random operands gives exactly the IEEE result or panics exactly when that result is NaN), and the stack guard (deep Lyra recursion, and `repr`/`values_equal`/`value_hash`/`value_unhashable_part` on a nest as deep as the stack (see "Test tiers and speed" below), all panic with the overflow message and leave the interpreter usable; a 1M-iteration tail loop does not)
  - `test_list.c`: covers list operations
  - `test_parser.c`: covers lexing and parsing (including integer literal bounds, and nesting too deep for the stack: parens, closed or not, and quotes nested as deep as the stack are a `PARSE_ERROR`; see "Test tiers and speed" below), and length-carrying input: NUL outside a string literal is an error (in lists, after `'`, after a symbol, in comments), NUL inside a literal is a byte, only `length` bytes are read, `parse_next` walks forms with positions carried across them, non-ASCII bytes, unbalanced parens (statuses for a stray `)` and a dangling quote prefix, column-1 forms inside a closed form stay valid, every diagnostic path run with output on, including nesting deeper than the rescan's initial stack)
  - `test_eval_env.c`: tests for evaluation contexts (`%make-eval-env`/`%eval`): basics and `repr`, the prelude visible, persistence across calls, isolation both ways and between contexts, shadowing prelude names, gensym hygiene, argument errors and panics inside a context, tail position (under a small stack budget, with a non-tail control), GC survival, `import` inside a context, and the `%eval-string` rename
  - `test_reader_fuzz.c`: seeded fuzz of the reader against a small reference model (strings per #149, `;` comments, parens, quote prefix): same form count and final status (`OK`/`EOF`/`ERROR`/`INCOMPLETE`) on random byte soup, plus every byte after seven prefixes. Default tier 4000 inputs; heavy tier 300k. The model's `;` comment ends at LF or a lone CR (#179)
  - `test_repr_props.c`: seeded property tests of value printing over generated values (ints, bit-random floats, strings of any bytes, symbols, nested lists, dicts, sets, booleans): `repr` then `read` (then evaluate, for the documented exceptions: booleans, dicts, sets) gives an equal value, floats bit for bit; `(string v)` equals `(repr v)` for everything but strings, symbols and ints; `print`/`write` of mixed arguments write exactly the concatenated `string`s (captured from a temp-file print stream); large, wide and deep values under `LYRA_GC_STRESS`. Failures print the seed and iteration. Default tier 200 iterations; heavy tier 8 seeds of 3000. Floats appear in keys and set members too (#218)
  - `test_read.c`: tests for `read`/`read-many`: atoms and lists, no evaluation, round trips with `repr` (strings with NUL escapes, quote forms), comments, failures returning `missing`, unterminated strings rejected on every parse path, multi-form strings, `#:` syntax, argument errors, GC, and raw NUL bytes in `read`/`read-many`/`%eval-string`/`load-file` input (plus `%eval-string` with a trailing comment), and nesting as deep as the stack as a parse failure in `read`, `read-many` and `%eval-string`
  - `test_string.c`: tests for the string intrinsics (including `string`/`print` of every type, #173): `count`, `byte`, `slice` (including UTF-8 boundary rejection), `find`, `starts-with`/`ends-with`, `parse-int` bounds, `bytes`/`from-bytes` round trips and errors, `join`, bytewise ordering, and NUL handling in equality, hashing, `string`, `write`, `repr`/reader round trip, `symbol`, `unique`, file paths, `panic` messages and GC
  - `test_dict.c`: tests for dicts, sets and hashing: SipHash-1-3 reference vectors and streaming, equal-values-hash-equal, trie persistence, random insert/remove workloads checked against an array and `champ_validate` (normal hash, all-colliding hash, few-bucket hash, deep-path hashes), canonical equality across insertion orders, `missing` vs `nil`, unhashable keys, float keys (`0.0`/`-0.0` one key, `1`/`1.0` two, infinities), printing round trips, set algebra, 3000-key dicts, and GC survival (including collision nodes)
  - `test_doc.c`: tests for documentation lookup: every global binding has a table entry and each entry is consistent with its binding (kind, signature presence and shape, summary format), unique anchors, lookup of intrinsics, Lyra definitions, evaluator forms, values and user definitions (destructuring and `*rest` as written, docs shared by a second name, replaced by a redefinition), `doc_set` and GC survival, `(doc ...)` output, quoting and panics, 80-column wrapping, `--all` lines, Markdown pages and links, and internal `%` names hidden from `--all`, suggestions and the reference
  - GC tests include a collection over a list as long as the stack is deep, and a list nested that deep (`test_eval.c`), which overflowed the recursive marker (at fixed sizes of 1M and 100k)
  - Tail-call tests (`test_eval.c`, TCases `TailCalls` and `TailCallsHeavy`, 600 s timeout): self- and mutually tail-recursive loops; loops through each tail position (`begin`, both `if` branches, multi-form lambda bodies, `let`, `match`, `apply`, `and`, `or`, a user macro's expansion, `fn`); `map`/`filter`/`foldl` over a long list; `test_tail_loop_bounded_memory`, a loop and a loop through the Z combinator whose peak heap must stay under `2 × baseline + 1000` objects. Both TCases run the same test functions with loop lengths set by their fixtures:
    - `TailCalls` (default tier) lowers `stack_guard_limit` to 8 KiB (`TAIL_STACK_BUDGET`) below the test's frame, and every loop runs 4096 iterations, twice what it takes to use up that budget at 16 bytes (the smallest possible call frame, `TEST_MIN_FRAME_BYTES`) per iteration. A loop that grew the C stack at all panics, so this makes the constant-stack claim in milliseconds. `test_tail_loop_length_exhausts_stack_as_non_tail` is the control: the same loop written non-tail does panic under the budget. (`test_tail_calls_keep_non_tail_semantics` recurses 100 deep, so it lives in `Core`.)
    - `TailCallsHeavy` (heavy tier) runs on the real stack with the original lengths: 1,000,000 iterations for the self- and mutually recursive loops, 200,000 through the Z combinator, 20,000 through each tail position and for `map`/`filter`/`foldl`. Each of those overflowed the 1 MB Windows stack before the trampoline (checked against the old evaluator). About 40 s in a Windows Debug build.
    - Under `LYRA_GC_STRESS` both use 3,000 and 300 iterations on the real stack, and the control test is left out
  - **GC stress mode** (see Memory Management): `cmake -S . -B build-stress -DLYRA_GC_STRESS=ON` (plus the toolchain file in a worktree), build, then `ctest --test-dir build-stress -C Debug`. CI runs both tiers under it in the `Linux (CMake, GC stress)` job (#139; the job takes 2 to 3 minutes on CI, and its tests about 3 minutes in a local Windows Debug build). `cli_process_test` gets `-DGC_STRESS=ON` from CMake and skips its stack overflow and stack size cases there, whose deep recursion costs quadratic time when every allocation marks the whole heap; for the same reason `test_stack_overflow_deep_recursion_panics` shrinks its stack budget to 64 KiB there. Stress builds also set `CK_TIMEOUT_MULTIPLIER=20` for the Check binaries (set on each ctest entry), since Check enforces its 4 s default timeout where it forks (Linux, not Windows)
  - **Test tiers and speed** (#110): the default tier (`ctest`) takes about 5 s in a Windows Debug build. Keep it that way: every agent runs it several times per task. Stress tests go in the heavy tier, a TCase tagged `TEST_TIER_HEAVY` (`tcase_set_tags`). [tests/test_support.h](tests/test_support.h) has `run_test_tier`, which each binary with a heavy tier calls from `main`: no arguments runs the untagged TCases, `--heavy` the tagged ones (Check's `srunner_run_tagged`). CMake looks for the string `TEST_TIER_HEAVY` in a test's source and registers a `<name>_heavy` ctest entry with label `heavy`, but only when configured with `-DLYRA_HEAVY_TESTS=ON` (CI does; local builds don't by default). Today only `test_eval` has a heavy tier (`TailCallsHeavy`).
    - **"Deeper than the stack" tests size themselves from the real stack**: `depth_to_exhaust_stack()` (test_support.h) returns the stack left below the caller divided by 16 bytes, the smallest frame a nested call can take on any supported target (x86-64 return address plus alignment, AArch64 frame record; Win64 adds 32 bytes of shadow space). That is about 64k levels on Windows test binaries (1 MiB; only the `lyra` executable has 8 MiB) and 512k on Linux (8 MiB), capped at 10M for an unlimited `ulimit -s`. The parser, `read`, `repr`/equality/hashing and GC-marker depth tests use it in place of fixed 10M/1M/100k depths. They used to need those fixed depths to clear Linux's 8 MiB stack (#55), but building that input dominated their run time. The assertions are unchanged, so a depth too small to trip the guard fails the test rather than passing quietly
    - Profiling (#110) found that most of the old ~70 s on Windows came from two places. One was the lexer's quadratic buffer growth on 20 MB string literals (see Fixed Bugs). The other was 1M-iteration tail loops, at about 7.5 µs per iteration in an MSVC Debug build. To find slow cases, a checked fixture that prints `tcase_name()` and the elapsed `clock()` per test works under Check's no-fork mode; Check's XML log doesn't record durations on Windows
- CLI tests: `tests/test_cli.c` (suite `Cli`: `cli_parse` splitting, `(command-line-args)` contents and freshness, bad-argument panics for `exit`) and `tests/cli_process_test.cmake` (ctest `cli_process_test`, runs the real `lyra` executable and checks stdout, panic/`exit` statuses, `--`, `-c`, REPL `(exit)` via stdin, UTF-8 arguments, trailing comments in `-c`/files, a file containing a NUL byte reporting the syntax error with its line and column, and the unbalanced-paren messages: the column-1 hint, the innermost open list with its count, a line break inside a string reported as that error (#149; strings can't span lines, so nothing inside one counts), a stray `)`, a dangling `'`; and stack overflow: deep recursion panics with exit 1 after earlier output, the REPL survives it, and source nested too deep is a parse error in file and `-c` mode, and a `Parse error` in the REPL, which then reads the next line. The `-c` case is unclosed and kept under the argument limit: 30000 levels on Windows (32767 characters; the test first probes that depth in a file and skips the `-c` case in a Release build, where 30000 levels fit in the 8 MiB stack and the parser reports unclosed parens instead, #131), 130000 on Linux (128 KiB); and `lyra doc`: a name's output, an unknown name's status and suggestions, usage errors, `--all`, `(doc car)` in the REPL, a script named `doc` after `--`, and the committed `docs/reference/` being up to date)
- Run tests with `ctest --test-dir build -C Debug`
- Tests verify:
  - Basic evaluation (integers, floats, strings, symbols)
  - Arithmetic operations (+, -, *, /, divmod)
  - List operations (car, cdr, cons, apply)
  - Control flow (if, quote)
  - Functions (lambda, closures, variadic args)
  - Macros (define-macro, fn, quasiquote/unquote)
  - Recursion (Z combinator, fn macro, fn's early-bound self-reference)
  - Macro hygiene (gensym usage)
  - **Pattern matching (match macro)** - covering:
    - Literal int/symbol matching, variable binding
    - Fixed and variadic list patterns (`*args`)
    - Nested patterns, guard conditions
    - Empty list, first-match-wins semantics
    - Realistic compiler example (`compile-expr`)

**Note**: The module system is mostly tested manually via CLI. Automated coverage is partial: `import` inside an evaluation context (`test_eval_env.c`), and `load-module-dir` plus module registration and the `_` export panics (`test_eval.c`).

- Frame tests (`test_eval.c`, TCase `Frames`): `fn`'s self-reference (early-bound, identical to the outer binding, local when used in a body, independent of `Z`); parameters in slots (destructuring, variadics, shadowing), defines in a body spilling into the hash table, `begin`/`%eval-string`/`get-var`/`match` against frames, captured frames surviving a collection, arity panics still evaluating every argument first, and the C-level `set_var`/`get_var`/`del_var` on a slot frame

### Benchmarks
`lyra_bench` ([bench/bench.c](bench/bench.c), built by CMake, not run by the tests) measures evaluator workloads: `lyra_bench WORKLOAD [N]`, `lyra_bench list`, or `bench/run.sh PATH/TO/lyra_bench [N]` for all of them, one process each. Workloads: `tail-loop` (self-tail-recursive `lambda`), `fn-loop` (the same loop with `fn`) and `map` (over an N-element list). It reports GC objects and bytes per iteration, exact, from the GC's cumulative counters (`total_allocs`, `total_bytes` incl. headers, and `collections` in the `GC` struct, never reset); peak process memory growth per iteration (`bench_mem.c`: `PeakPagefileUsage` / `ru_maxrss`), which also covers malloc'd memory outside GC objects such as uthash tables; and wall time. Add a workload to the table in bench.c.

## Known Issues & TODOs
- **Macro hygiene**: ✅ **Solved!** - Use `gensym` to generate unique symbols in macros
  - `gensym` generates uninterned symbols (printed `#:G__0`, `#:G__1`, ...) that can't be forged by typing their name
  - See "Macro Hygiene Patterns" section for usage examples
- **Error handling**: Programmer errors panic (see Panics section), but there are no stack traces or source locations yet, many intrinsics still return `nil` silently on bad input, and recoverable errors have no result values yet
- **Tail calls**: ✅ guaranteed (see the Tail Calls section). `foldl`, `reverse`, `map` and `filter` (built on `foldl`) run in constant C stack. `foldr` is inherently not tail-recursive and still needs C stack proportional to the list length (a list too long for the stack panics with `stack overflow: recursion too deep`, see Panics)
- **Collection during evaluation**: ✅ since #60 (precise roots via a shadow stack; see Memory Management). Not yet moving-safe: C code keeps interior pointers (a `Cons *`, a list's `end`, a `char *` into a string) into rooted objects, which a moving collector (#62) would have to re-derive
