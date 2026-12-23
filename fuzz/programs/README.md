# fuzz/programs/: generated programs checked against a model (QA scratch, #362)

The scripts QA used on the 2026-12-23 overnight run, kept on this branch so they aren't lost. They are not reviewed, not in `main`, and not polished; whether to clean them up and merge them is a question on #362.

| Script | What it does |
|---|---|
| `model.py` | a small Lyra interpreter in Python, written from `docs/reference/`, not from the C code: eager macro expansion, letrec* bodies, `match`, quasiquote depth, spreads, dicts and sets |
| `gen.py` | a seeded generator of typed programs: shadowing (prelude names and macros included), local `define`s, `match`, macros that define macros or call themselves, spreads, nested quasiquote. `REDEF=1` also redefines names and macros (use mode `eval`) |
| `diff.py LYRA START COUNT [MODES] [SECONDS]` | runs each program and compares output, exit status and known panic messages with the model. Modes: `script`, `module`, `main`, `eval` (`%eval`, form by form), `evalstr`, `begin` |
| `stk.py LYRA START SECONDS` | runs programs with 160 to 700 KiB of stack: the right answer or a clean stack-overflow panic, never a crash (Linux) |
| `repl.py LYRA START SECONDS` | feeds programs to the REPL on stdin and looks for the model's output |
| `floats.py LYRA SEED N` | float literals, exact ties included, against Python's correctly rounded `float` and `repr` |
| `strs.py LYRA SEED N` | string functions, and `read`/evaluation of `repr` for random nested values |

Needs only Python 3 and a `lyra` executable. A mismatch prints the seed; `gen_program(seed)` rebuilds the program.

`model.py` copies the bug in #366 by default so that it doesn't hide others: set `EMULATE_NIL_BUG=0` to see it, and delete that code when #366 is fixed. #368 (`-0.0`) still shows up as a mismatch now and then. The generator avoids macros that return quoted code (#355).
