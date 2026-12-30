# platform/: OS-specific code

Each file hides one OS difference behind a small platform-neutral header, so `#ifdef _WIN32` stays out of the rest of `src/`. Put new OS-specific code here the same way: a plain C API in the header, both implementations in the `.c`.

| File | What it hides | Windows | Elsewhere |
|---|---|---|---|
| `platform_file` | `platform_fopen_utf8`: opening a file by a UTF-8 path; `platform_fopen_regular_utf8`: open only a regular file, reporting a directory/device/pipe by kind; `platform_canonical_path`: a file's one canonical path | `_wfopen` after `MultiByteToWideChar(CP_UTF8)`; `CreateFileW` + `GetFileType`; `GetFinalPathNameByHandleW` (`\\?\C:\x` comes back as `C:\x`, `\\?\UNC\s\x` as `\\s\x`; neither function rewrites `//?/`, which Windows doesn't treat as verbatim) | `fopen`; `open(O_NONBLOCK)` + `fstat`; `realpath` |
| `platform_dir` | `platform_list_directory`: a directory's entries as a `char **` of UTF-8 names | `FindFirstFileW`/`FindNextFileW` | `opendir`/`readdir` |
| `platform_args` | `platform_utf8_argv`: `main`'s `argv` as UTF-8 | `GetCommandLineW`, `CommandLineToArgvW` | pass-through |
| `platform_console` | `platform_console_use_utf8`: UTF-8 console output | `SetConsoleOutputCP(CP_UTF8)`, restored at exit and on Ctrl-C/close | nothing |
| `platform_console` | `platform_no_abort_dialog`: `abort()` without the Debug message box, which would wait for a click | `_set_abort_behavior` | nothing |
| `platform_console` | `platform_input_is_terminal`, and `platform_input_use_binary` for when it isn't one | `GetConsoleMode` (`_isatty` is also true for `NUL`), `_setmode` | `isatty`, nothing |
| `platform_terminal` | the terminal for the line editor: raw mode, keys as UTF-8 and escape sequences, writing, the window's size, stopping with Ctrl-Z | `SetConsoleMode` with `ENABLE_VIRTUAL_TERMINAL_INPUT`, `ReadConsoleInputW`, `WriteConsoleW` | `termios`, `pselect`, signals, `TIOCGWINSZ` |
| `platform_random` | `platform_random_bytes`: the hash key | `BCryptGenRandom` (CMake links `bcrypt`) | `/dev/urandom` |
| `platform_stack` | `platform_stack_low_limit`: the stack's low end, for the stack guard | `GetCurrentThreadStackLimits` | `pthread_getattr_np` (Linux), `pthread_get_stackaddr_np` (macOS), else 0 (guard off) |

## Rules
- **Global names:** `windows.h` defines many short, common identifiers (`INT`, `FLOAT`, `BOOLEAN`, `STRING`, ...), so keep every new global identifier in `src/` prefixed or otherwise unlikely to collide, and never name a bare all-caps constant after a common word. tests/test_windows_headers.c includes `windows.h` and `types/value.h` together so a collision fails to compile under MSVC.
- **Text is UTF-8 everywhere.** Windows APIs take the ANSI code page unless you use the `W` variant, so convert UTF-8 to UTF-16 at the call and back. An invalid UTF-8 path fails (`nil`) rather than being guessed at.
- **Open files in binary mode,** piped standard input included. Text mode on Windows translates CRLF and stops at Ctrl-Z; Lyra handles line endings itself (see [../reader/README.md](../reader/README.md)).
- **The console code pages:** output is switched to UTF-8 for `printf` (`platform_console_use_utf8`), and the input one is left alone. `platform_terminal` depends on neither: it reads keys and writes text as UTF-16.
- **The terminal is raw only while a line is read** (`platform_terminal_start` to `_stop`), so whatever happens while a program runs can't leave it so. In between, it is put back at exit, on abort, and by handlers for the signals (on Windows, console events) that end the process. A new way out of the process has to call `platform_terminal_stop` too. The settings belong to the terminal, not to us: on Windows they would outlive the process as well.
- **Signals the terminal reports** (resized, stop, resumed) stay blocked except inside `pselect`, so one that comes between looking and waiting isn't missed.
