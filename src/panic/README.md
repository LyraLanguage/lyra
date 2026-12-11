# panic/: panics and the stack guard

Lyra's error model is **panic** for programmer errors and, later, ok/err **result values** for recoverable ones (results don't exist yet). `panic.c` implements panics; `stack_guard.c` turns running out of C stack into one; `exec_context.c` holds the state both keep per thread of execution.

## How a panic works
- `lyra_panic(fmt, ...)` formats a message into the current execution context's fixed buffer (1024 bytes, truncated beyond), pops that context's innermost `PanicHandler` and `longjmp`s to it. With no handler, it prints the message and exits 1. `lyra_panic_with_status` sets the exit status; `lyra_panic_bytes` keeps a message containing NUL bytes (for `(panic ...)`), and `panic_report` writes every byte.
- **Only C installs handlers.** Lyra code can't catch a panic, so it always unwinds to a top-level handler: the REPL's (`repl_eval`) or file/`-c` mode's (`run_source`), both in [../cli/main.c](../cli/main.c), and the test helpers.
- Every deliberate process exit goes through `lyra_exit` (flush stdout and stderr, then `exit`).

## The execution context
- **Panic and stack-guard state is per context, not global** (#215). The handler chain, the last message (with its length), location lines and exit status, and the stack guard's limit live in an `ExecContext` ([exec_context.h](exec_context.h)). Under the concurrency design (#18) each task will have its own, so a panic only reaches handlers on its own stack and the guard measures the stack that is running.
- **`exec_context_current()` reads a thread-local pointer** (`__declspec(thread)` on MSVC, `_Thread_local` elsewhere). Intrinsics keep their signatures: nothing passes the context explicitly. `exec_context_set_current()` swaps the pointer and returns the previous context. A green-thread scheduler will call it on each task switch, so "current" will mean the current task rather than the OS thread.
- **The pointer starts at a static main context on every OS thread,** so the single-threaded interpreter needs no setup and the hot path has no NULL check. The hazard: a second OS thread that runs Lyra code without first installing its own context silently shares the main one, and its panics could `longjmp` to a handler on another thread's stack. Any code that starts a thread must call `exec_context_set_current()` on it first.
- **A context from `exec_context_init`** has no handlers, an empty message, status 1 and an uncomputed guard limit.
- **Still process-wide:** the GC and its shadow stack, the evaluator's position state (`srcpos_current`, `srcpos_expanding`; each `PanicHandler` saves and restores it), the print stream and the parser's file-level flags. #215 lists what is per-task by nature and will need to move before tasks can switch.

## Rules for code that panics or installs a handler
- **Install a handler with `panic_push(&handler, gc)`** and call `setjmp(handler.env)` yourself (see the usage block in `panic.h`). Pass the interpreter's GC: the panic restores the shadow-stack depth recorded there, since the `longjmp` skips every `gc_root_restore` in between. Pass `NULL` only where no GC is in use.
- **setjmp hygiene:** keep functions that call `setjmp` small, so no locals change between the `setjmp` and a possible `longjmp`. A local that is changed and then read in the panic branch must be `volatile`.
- **The panic path never allocates,** so it can't start or interrupt a collection. Whatever the aborted evaluation allocated is swept later once unreachable.
- **No `setjmp` inside the evaluator.** A tail call must never jump over a handler.
- **The parser never panics.** It returns `NULL`, so its manually managed tokens can't leak through a `longjmp`. Callers that turn a parse failure into a panic (`%eval-string`) do so after `parse_next` returns.
- **Where it happened is separate from the message (#66).** A panic formats its location lines when it is raised (`srcpos_format_location`, types/srcpos.h): `  at <where>` for the innermost positioned form being evaluated, `  in expansion of `m` at <where>` for each macro expansion it came from, and `  while expanding `m` at <where>` if a transformer was running. `<where>` is `FILE:LINE:COLUMN` for a named source (a file run or imported) and `line L, column C` otherwise. `panic_report` prints them under the `panic:` line, and `panic_location()` returns them. `panic_message()` never contains them, so tests keep comparing messages exactly, and a message must not repeat the position itself.
- **A handler saves and restores the evaluator's position state** (`srcpos_current`, `srcpos_expanding`) like the shadow-stack depth, because the jump skips the code that would have restored it.
- **Message style:** `<name> expects <what>, but got <repr>`, e.g. `car expects a list, but got 5`. Embed values with `repr`; with two values, root the first (`panic_with_reprs`).
- **I/O failures don't panic yet:** `load-file` and `list-directory` print and return `nil` (marked `// TODO: result`), and `read-file`/`write-file` return `nil` silently. They become err results once those exist.
- **In tests**, use `eval_panics()`/`ck_assert_panics()` (tests/test_eval.c), and keep `ck_assert` calls outside the protected region: in Check's no-fork mode (Windows) a failed assertion `longjmp`s too and would skip `panic_pop`.

## The stack guard
- **Any C function that can recurse to a depth the Lyra program controls calls `stack_guard_check()` on entry.** Today: `run` (once per C frame, so tail calls never reach it again), the quasiquote walker `qq_template`, `%eval`'s `copy_code`, `repr`, `values_equal` and the two walkers in `types/value_hash.c`. Add the check to any **new** recursion over Lyra data. Recursion bounded by the source text or a fixed structure (parameter patterns, `match` patterns, CHAMP trie walks, the scope chain) doesn't need it.
- The check compares a local's address against a limit `STACK_GUARD_RESERVE` (128 KiB) above the bottom of the stack, read once per execution context from `platform_stack_low_limit()`. The reserve has to cover whatever unguarded code (an intrinsic, `printf`, the panic path) runs between two checks.
- **It's an explicit check on purpose, not a SIGSEGV/SEH handler:** those fire at an arbitrary instruction, possibly inside `malloc` holding a lock, where `longjmp`ing out isn't safe.
- **The parser** can't panic, so it asks `stack_guard_exhausted()` (same limit, no panic) and reports `Parse error: nesting too deep (line L, column C)`.
- **Stack sizes:** the `lyra` executable links with an 8 MiB stack on MSVC (`/STACK`, in CMakeLists.txt) to match Linux's default. Test binaries keep MSVC's 1 MiB; deep tests size their input from the real stack with `depth_to_exhaust_stack()` (tests/test_support.h), so they don't depend on it.
