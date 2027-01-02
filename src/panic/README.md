# panic/: panics and the stack guard

Lyra's error model is **panic** for programmer errors and, later, ok/err **result values** for recoverable ones (results don't exist yet). `panic.c` implements panics; `stack_guard.c` turns running out of C stack into one; `diagnostic.c` is the shape and the text of every error; `oom.c` ends the process when memory runs out; `exec_context.c` holds the state both keep per thread of execution.

## Out of memory
- **It is not a panic:** it can't be caught. `lyra_out_of_memory(doing)` (oom.h) writes `lyra: out of memory <doing>` to stderr and calls `abort`, without allocating. Aborting skips `lyra_exit`'s flush and the `atexit` handlers, the one that restores the Windows console code page included. `print` and `write` flush on every call, so program output isn't lost.
- **An executable that may run out of memory unattended calls `platform_no_abort_dialog`** ([platform](../platform/README.md)) at startup, as `lyra` does.
- **utstring, utarray and uthash report through it,** by the hooks oom.h defines. Their macros don't return an error, and their default hooks exit silently. CMake force-includes oom.h ahead of every file that builds against `lyra_core`, so don't include it by hand, and don't include anything from it. A target that uses these libraries without linking `lyra_core` gets the silent defaults.
- **A file may word one hook more precisely** by `#undef`ing it and calling `lyra_out_of_memory`. Code in gc/ calls `gc_abort` instead ([../gc/README.md](../gc/README.md#changing-the-collector)).
- **Check your own `malloc`s.** Those hooks only cover the libraries.
- **Below a panic handler, don't hold `malloc` memory, an open file or a lock across a call that runs Lyra code or can panic** (#246): the `longjmp` of a panic would leak it. Once a blocked task can be cancelled, the same goes for a call that blocks.

## How a panic works
- `lyra_panic(fmt, ...)` fills in the current execution context's `Diagnostic` (below), pops that context's innermost `PanicHandler` and `longjmp`s to it. With no handler, it prints the diagnostic and exits 1. `lyra_panic_with_status` sets the exit status; `lyra_panic_with_hint` adds a hint; `lyra_panic_bytes` keeps a message containing NUL bytes (for `(panic ...)`); `lyra_panic_unreadable` raises a syntax error the parser has just reported. `panic_report` prints the last one.
- **Only C installs handlers.** Lyra code can't catch a panic, so it always unwinds to a top-level handler: the REPL's (`repl_eval`) or file/`-c` mode's (`run_source`), both in [../cli/main.c](../cli/main.c), and the test helpers.
- Every deliberate process exit goes through `lyra_exit` (flush stdout and stderr, then `exit`), except `main` returning (the normal end, `-h`, a usage error, `lyra doc`), a malformed `LYRA_HASH_SEED` (a plain `exit(1)` on the first hash, types/hash.c) and the aborts: running out of memory ("Out of memory" above) and a detected GC bug (`gc_abort`, gc/heap.h).

## The execution context
- **Panic and stack-guard state is per context, not global** (#215). The handler chain, the last panic's diagnostic and exit status, and the stack guard's limit live in an `ExecContext` ([exec_context.h](exec_context.h)). Under the concurrency design (#18) each task will have its own, so a panic only reaches handlers on its own stack and the guard measures the stack that is running.
- **`exec_context_current()` reads a thread-local pointer** (`__declspec(thread)` on MSVC, `_Thread_local` elsewhere). Intrinsics keep their signatures: nothing passes the context explicitly. `exec_context_set_current()` swaps the pointer and returns the previous context. A green-thread scheduler will call it on each task switch, so "current" will mean the current task rather than the OS thread.
- **The pointer starts at a static main context on every OS thread,** so the single-threaded interpreter needs no setup and the hot path has no NULL check. The hazard: a second OS thread that runs Lyra code without first installing its own context silently shares the main one, and its panics could `longjmp` to a handler on another thread's stack. Any code that starts a thread must call `exec_context_set_current()` on it first.
- **A context from `exec_context_init`** has no handlers, an empty diagnostic, status 1 and an uncomputed guard limit.
- **Still process-wide:** the GC and its shadow stack, the evaluator's position state (`srcpos_current`, `srcpos_expanding`; each `PanicHandler` saves and restores it), the print stream, the parser's file-level state, and the source-name and expansion tables in types/srcpos.c. #215 lists what is per-task by nature and will need to move before tasks can switch.

## Rules for code that panics or installs a handler
- **Install a handler with `panic_push(&handler, gc)`** and call `setjmp(handler.env)` yourself (see the usage block in `panic.h`). Pass the interpreter's GC: the panic restores the shadow-stack depth recorded there, since the `longjmp` skips every `gc_root_restore` in between. Pass `NULL` only where no GC is in use.
- **setjmp hygiene:** keep functions that call `setjmp` small, so no locals change between the `setjmp` and a possible `longjmp`. A local that is changed and then read in the panic branch must be `volatile`.
- **The panic path never allocates,** so it can't start or interrupt a collection. Whatever the aborted evaluation allocated is swept later once unreachable.
- **No `setjmp` inside the evaluator.** A tail call must never jump over a handler.
- **The parser never panics.** It returns `NULL`, so its manually managed tokens can't leak through a `longjmp`. Callers that load code (`%eval-string`, `import`, the prelude, file mode) pass it `panic_diagnostic()` and call `lyra_panic_unreadable` after `parse_next` returns. They turn `PARSE_TOO_DEEP` into the stack-overflow panic (`stack_guard_overflow()`) unless the text itself nests deeply (`parse_text_too_deep`, reader/README.md) (#316).
- **Where it happened is separate from the message (#66).** A panic takes the position of the innermost positioned form being evaluated when it is raised, and adds a note for each macro expansion that came from (`in expansion of `m``) and for a transformer that was running (`while expanding `m``). `panic_message()` never contains any of it, so tests keep comparing messages exactly, and a message must not repeat the position itself.
- **A handler saves and restores the evaluator's position state** (`srcpos_current`, `srcpos_expanding`) like the shadow-stack depth, because the jump skips the code that would have restored it.
- **I/O failures don't panic yet:** `load-file` and `list-directory` print and return `nil` (marked `// TODO: result`), and `read-file`/`write-file` return `nil` silently. They become err results once those exist.
- **In tests**, use `eval_panics()`/`ck_assert_panics()` (tests/test_eval.c), and keep `ck_assert` calls outside the protected region: in Check's no-fork mode (Windows) a failed assertion `longjmp`s too and would skip `panic_pop`.

## Diagnostics
- **Every error is one `Diagnostic`** ([diagnostic.h](diagnostic.h), #106), filled in by a panic or by the parser, and `diagnostic_report` is the only code that prints one, always to stderr:
  ```
  shapes.lyra:41:3: panic: / expects numbers, but got "two"
      (/ x "two")
      ^^^^^^^^^^^
    in expansion of `area` at shapes.lyra:50:1
    hint: ...
  ```
  The first line is `file:line:column: category: message`, the GNU form that editors and terminals can jump to. The category is `panic`, `syntax error`, or `parse error` for valid syntax past a limit of the parser. Without a known position the line starts at the category.
- **One error, one diagnostic.** Code that loads text and finds a syntax error panics with the parser's diagnostic, at its own position, and adds a note saying what was loading it (`imported at app.lyra:1:1`), rather than a second message.
- **Text that isn't in a file has a name in angle brackets:** `<repl>`, `<stdin>` (piped into the REPL, lines counted through; the first error ends it), `<command>` (`lyra -c`) and `<string>` (a string the program read or evaluated).
- **The source line comes from the text that was read, or is left out** ([excerpt.c](excerpt.c)). The parser shows it from the text it is reading. A panic takes it from the copy kept with the source (`srcpos_add_source`, [types/srcpos.h](../types/srcpos.h)), never from the file, which may have changed; a string the program evaluated has no copy, so a panic in one shows none. A position says only where a form starts, so `reader_form_span` finds its end by reading the form again; a form over several lines is underlined on its first.
- **The underline counts what a terminal shows,** not bytes: a tab is shown as one space, wide characters count two (types/char_width.h), and what would move the cursor or reorder the line is shown as U+FFFD. A long line is cut around the spot. Terminals disagree on how wide some sequences are, such as an emoji with a skin tone, so with one of those before the end of the spot the line is shown without an underline.
- **Everything is in fixed buffers,** since a panic can't allocate. Don't put a `Diagnostic` (over 5 KiB) in a frame that recurses with the program.
- **tests/errors/expected.txt holds the exact text of the errors,** all but the ones no fixed input gives in every build: running out of stack (`stack overflow`, `nesting too deep`), whose position depends on the stack's size and which tests/cli_process_test.cmake covers, a failing read or `malloc`, and the `internal error`s. Also missing is a `match` too big to check, which takes a very long input (tests/test_match_types.c). Give a new one a line in the `.lyra` file next to it that it belongs to, and update the expected text (tests/errors/errors_test.cmake says how).

## Writing a message
Every message, a panic's or the parser's, follows these (#106 Q8):
1. Lowercase, one line, no final period.
2. Start with the name of the function or form that complains: `import: "mod" is a directory, not a file`. That name is written bare, like the word it is. A function's own name comes from the `define` that made it, so `(map two '(1))` complains as `two`; without one it is the name the user calls it by, else `a function`. Never name something the user didn't write. If no function or form complains, start with the thing that is wrong: ``the pattern `(a b)` expects ...``, `` `x` is used before its definition ``.
3. For a bad argument, `<name> expects <what>, but got <repr>`: `car expects a list, but got 5`, `car expects exactly 1 argument, but got 0`.
4. Any other name, and code, in backticks: ``undefined variable: `x` ``. File paths in `"..."`. Values through `repr_of` (types/repr.h), which cuts long ones; with two values, root the first (`panic_with_reprs`).
5. Never the position of the error: the first line has it. Another place may be named (`(first at m.lyra:3:5)`).
6. State the rule, not the failure: "the rest pattern `*xs` must come last", not "invalid pattern".
7. No internal `%` names, unless the program called that function itself.
8. What to do about it goes in the hint (`lyra_panic_with_hint`, `error_hint`), not in the message.

A bug in the interpreter starts with `internal error:` instead.

## The stack guard
- **Any C function that can recurse to a depth the Lyra program controls calls `stack_guard_check()` on entry.** Today: `run` (once per C frame, so tail calls never reach it again), the quasiquote walker `qq_template`, the macro expander's walkers in eval/body.c, `repr`, `values_equal`, the two walkers in `types/value_hash.c`, `record_order` (builtins/intrinsics_record.c), the match check (eval/match_check.c), `srcpos_stamp_expansion` and the module loader's walks of `begin`. Add the check to any **new** recursion over Lyra data. Recursion bounded by the source text or a fixed structure (binding parameters, running a `match`, CHAMP trie walks, the scope chain) doesn't need it.
- **Keep big locals out of functions that recurse with the program's nesting,** since every level pays for them. A helper marked `LYRA_NOINLINE` (stack_guard.h) keeps its own frame, gone before the recursion goes on; inlined, its locals would sit in each level's frame.
- **Read the stack position with `STACK_POSITION`** (stack_guard.h): the frame address under GCC and Clang, a local's address under MSVC. Under AddressSanitizer's use-after-return detection a local whose address is taken is on the heap, so comparing that would switch the guard off. Code that sets `stack_guard_limit` (the tests) uses it too.
- The check compares that position against a limit `STACK_GUARD_RESERVE` (128 KiB) above the bottom of the stack, read once per execution context from `platform_stack_low_limit()`. The reserve has to cover whatever unguarded code (an intrinsic, `printf`, the panic path) runs between two checks.
- **It's an explicit check on purpose, not a SIGSEGV/SEH handler:** those fire at an arbitrary instruction, possibly inside `malloc` holding a lock, where `longjmp`ing out isn't safe.
- **The parser** can't panic, so it asks `stack_guard_exhausted()` (same limit, no panic), reports `parse error: nesting too deep` and returns `PARSE_TOO_DEEP` (see [../reader/README.md](../reader/README.md) for what callers do with it).
- **Stack sizes:** the `lyra` executable links with an 8 MiB stack on MSVC (`/STACK`, in CMakeLists.txt) to match Linux's default. Test binaries keep MSVC's 1 MiB unless CMakeLists.txt gives one more; deep tests size their input from the real stack with `depth_to_exhaust_stack()` (tests/test_support.h), so they don't depend on it.
- **Testing code near the end of the stack:** use `sweep_stack_budgets` (tests/stack_sweep.h), which grows the stack budget from zero until the code works. Don't hard-code a range of budgets: frame sizes depend on the compiler, build type and sanitizers, so a fixed range can miss the overflow in another build (#371).
