# Example programs

Small, complete programs that show Lyra as it is written today. Each one is meant to be read from top to bottom, and knowing Python is enough to follow it.

| Program | What it does | What it shows |
| --- | --- | --- |
| [roman](roman/roman.lyra) | converts Roman numerals both ways | recursion and `match`, and a macro that prints a test along with its result |
| [word_count](word_count/word_count.lyra) | draws the most common words of a text file as a chart | `foldl`, dicts, and functions passed to functions |
| [life](life/life.lyra) | Conway's Game of Life | sets, and lists as their members |
| [primes](primes/primes.lyra) | takes the first items of endless sequences | functions that return functions |
| [todo](todo/todo.lyra) | keeps a to-do list in a file | `match` on the command line, and `repr` and `read` to save and load data |
| [calculator](calculator/calculator.lyra) | works out `2 * (3 + 4)` | a tokenizer, a parser and an evaluator |
| [adventure](adventure/adventure.lyra) | plays a tiny text adventure | a program split into modules, and state that never changes in place |

If Lisp is new to you, this is most of the syntax: `(f x y)` calls `f` with `x` and `y`, and that goes for operators too, so `(+ 1 2)` is `1 + 2`. `(fn name (x y) ...)` defines a function, whose result is its last expression, and `(let ((x 1) (y 2)) ...)` names values for the code inside it. `(lambda (x) ...)` is a function without a name, as in Python. `'word` is a symbol, a name used as data. `#` starts a comment, and `##` a comment that documents the definition below it (`lyra doc` doesn't show these yet). `lyra doc NAME` explains any built-in name, and so does the [reference](../docs/reference/index.md).

Lists are taken apart by patterns, as in Python's `first, *rest = items`. The pattern `(first *rest)` can stand for a parameter, so `(fn f (n (first *rest)) ...)` takes two arguments, the second a list. Without the star, `(first rest)` matches a list of exactly two items. It can stand for a name in `let`, and in `match`, which tries patterns in order as Python's `match` does. In a call, `*items` passes the items as separate arguments, as in Python. `(car items)` is the first item of a list and `(cdr items)` the rest. `nil` is the empty list, also written `()`, and counts as false. `missing` is what a lookup gives when it finds nothing.

## Running one

Each program has a directory of its own, and is run from there. Its `session.txt` shows how to call it and what it prints:

```console
$ cd examples/calculator
$ lyra calculator.lyra "2 * (3 + 4)"
tree:  (* 2.0 (+ 3.0 4.0))
value: 14.0
```

## They are tests too

`ctest` runs every program as the test `example_NAME`: it copies the directory to a scratch directory, runs each command of `session.txt` there in order, and compares the whole session. So files a program writes last from one command to the next, but not to the next test run.

To add a program, make a directory with the program and a `session.txt`, which needs no change to `CMakeLists.txt`. In `session.txt`, a line starting with `$ lyra ` is a command, and the lines after it are what it prints. Write only the commands, let [run_session.cmake](run_session.cmake) fill in the rest (on Windows the executable is `build\Debug\lyra.exe`), and read the result:

```shell
cmake -DLYRA="$PWD/build/lyra" -DEXAMPLE="$PWD/examples/NAME" -DWORK="$PWD/build/examples/NAME" -DUPDATE=ON -P examples/run_session.cmake
```

A program that writes a file must name it `*.data`, as `todo` does. Git ignores those files, and the test leaves them out of its copy, so running a program by hand can't change its test.

A test must print the same thing every time, and quickly:

- **Dicts and sets have no order.** `keys`, `values`, `entries`, `members` and printing a whole dict or set give a different order on every run, so sort first or ask for each item by name.
- **Every command must succeed.** One that panics or writes to stderr fails the test, so no session depends on the wording of Lyra's error messages.
- **Keep it small.** A program also runs in a build that collects garbage at every allocation, which is 20 to 60 times slower.
- **Keep commands plain.** Arguments may be quoted as in a Unix shell, but `;`, `[` and `]` have a meaning in CMake and don't work, and there is no redirection.
