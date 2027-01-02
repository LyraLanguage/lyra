# Lyra

A functional-first programming language with modern ergonomics, aiming for high performance and native concurrency.

**Status**: Early development. Today Lyra is a tree-walking interpreter in C for a Lisp-syntax core: immutable lists, persistent dicts and sets, guaranteed tail calls, user-defined types, pattern matching, macros, file modules and built-in documentation, on a mark-and-sweep garbage collector. That interpreter is scaffolding: the language described in [DESIGN.md](DESIGN.md), with indentation-based syntax, a type system, a compiler and native concurrency, is still ahead.

## A taste of Lyra

Save this as `taste.lyra` in the repository root (the `import` loads the example library [`lib/math.lyra`](lib/math.lyra), from the `lib` directory beside the program):

```lisp
(import math (square))

(define words '(apple pear apple fig pear apple))
(define counts
  (foldl (lambda (d w) (assoc d w (+ 1 (get d w 0)))) (dict) words))
(print "apples: " (get counts 'apple) ", figs: " (get counts 'fig))

(fn sum-squares (n acc)
  (if (= n 0) acc (sum-squares (- n 1) (+ acc (square n)))))
(print (sum-squares 1000 0))
```

```console
$ lyra taste.lyra
apples: 3, figs: 1
333833500
```

`assoc` returns a new dict and leaves the old one unchanged, and `sum-squares` is a loop: tail calls are guaranteed, so it runs in constant stack however large `n` is.

`taste.lyra` is a *script*: it has top-level code, and runs top to bottom. A file whose top level is only definitions is a *module*, like `lib/math.lyra`: other files can import what it `export`s, and running it directly calls its `main` function, if it has one. See [Modules](docs/reference/modules.md).

## Running Lyra

After [building](#building-from-source), the executable is `build/lyra` (`build\Debug\lyra.exe` on Windows). Source files use the `.lyra` extension.

```shell
lyra                       # start the REPL
lyra file.lyra             # run a file
lyra -c "(print (+ 1 2))"  # run code given on the command line
lyra file.lyra a b         # pass arguments; the program reads them with (command-line-args)
lyra doc foldl             # show the documentation of a built-in name
lyra --help                # everything else
```

The examples write `lyra` for the executable: use `build/lyra` (or `build\Debug\lyra.exe`), or put it on your `PATH`. `-c` code is in double quotes because that works in cmd.exe, PowerShell and Bash alike; a string inside it needs escaping that differs per shell, so for anything longer put the code in a file. `(command-line-args)` returns the script path first (`"-c"` under `-c`), then the arguments: `("file.lyra" "a" "b")` for the call above.

Interpreter flags go before the file; everything after the file (or after `-c CODE`) belongs to the program. `lyra --help` lists the flags; [src/cli/README.md](src/cli/README.md) has the splitting rules.

## Documentation

- [examples/](examples/README.md): small, complete programs to read and run.
- [editors/](editors/README.md): syntax highlighting files for editors.
- [docs/reference/](docs/reference/index.md): every built-in name, generated from the same docs `lyra doc NAME` (or `(doc name)` in the REPL) prints.
- [DESIGN.md](DESIGN.md): the long-term language vision (syntax, types, concurrency).
- [ARCHITECTURE.md](ARCHITECTURE.md): a map of how the interpreter is built, with a `README.md` in each `src/` directory holding the rules for changing that code.
- [PRINCIPLES.md](PRINCIPLES.md): the design principles behind past decisions.

## Building from source

Clone the repository with submodules (vcpkg is checked out at `external/vcpkg/`):

```shell
git clone --recurse-submodules <url>

# If you forgot to recurse on initial clone
git submodule sync --recursive
```

Libraries (`uthash`, `check`, `replxx`) are installed via vcpkg, which is compiled locally as part of the build, so no system-level libraries are needed beyond a compiler toolchain.

### Linux / macOS (CMake)

macOS is untested: CI doesn't build it, and Lyra hasn't been run on a Mac ([#14](https://github.com/LyraLanguage/lyra/issues/14)).

Prerequisites: `git`, a C and a C++ compiler (`gcc` and `g++`, or clang; replxx is C++), `cmake` (3.21+), `automake`, `autoconf`, `libtool`, plus `curl`, `zip`, `unzip` and `tar` for vcpkg. `pkg-config` is optional (some vcpkg ports use it if present).

```shell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug   # first run bootstraps vcpkg and installs dependencies
cmake --build build --parallel                 # build ./build/lyra
./build/lyra                                   # run the REPL
ctest --test-dir build --output-on-failure     # run the test suite (default tier)
```

For an optimized build use `-DCMAKE_BUILD_TYPE=Release`. The benchmark executable `lyra_bench` is built alongside (see [bench/](bench/)).

### Windows (MSVC + CMake)

Prerequisites: [Visual Studio Build Tools 2022](https://visualstudio.microsoft.com/downloads/) with the "Desktop development with C++" workload, and [CMake](https://cmake.org/download/) (3.21+).

From a **Developer PowerShell/Command Prompt for VS 2022** (or after running `vcvars64.bat`), in the repo root:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
```

The first configure step bootstraps vcpkg and installs dependencies automatically (no separate `vcpkg install` step needed). Resulting binaries land in `build\Debug\`:

```powershell
.\build\Debug\lyra.exe
ctest --test-dir build -C Debug --output-on-failure   # run the test suite
```

### Tests

The tests come in two tiers:

- **Default**: everything plain `ctest` runs. It is meant to stay fast (a few seconds in a Debug build), so run it as often as you like.
- **Heavy**: stress tests that are too slow to run on every change, such as tail-call loops of a million iterations. CI runs them on every pull request.

To run the heavy tier with CMake, configure with `-DLYRA_HEAVY_TESTS=ON` (which adds a `<test>_heavy` entry, labelled `heavy`, for each test binary that has a heavy tier), then:

```shell
ctest --test-dir build -C Debug -L heavy    # heavy tier only
ctest --test-dir build -C Debug -LE heavy   # default tier only
ctest --test-dir build -C Debug             # both
```

A test binary can also be run directly: `test_eval` runs its default tier and `test_eval --heavy` its heavy tier.

### Continuous integration

GitHub Actions (`.github/workflows/ci.yml`) builds Lyra and runs both test tiers on every pull request and every push to `main`, on Linux and on Windows (CMake + MSVC), and the default tier once more in an optimized build on each. A further Linux job runs both tiers under GC stress mode, where every allocation triggers a full collection, so a value the C code forgot to keep alive fails at once instead of rarely. See [ARCHITECTURE.md](ARCHITECTURE.md#continuous-integration) for details.

## Contributing

Run `python .claude/bin/check.py` before pushing: it builds, runs both test builds (normal and GC stress), and checks that `docs/reference/` is up to date. Most work on Lyra is done by Claude agents under a coordinator; [CLAUDE.md](CLAUDE.md) and [.claude/](.claude/README.md) describe that workflow. Claude Code started in the repo's root directory runs as that coordinator ([.claude/agents/coordinator.md](.claude/agents/coordinator.md)); `claude --agent claude` starts a plain session instead.

## License

Lyra is licensed under the [Apache License 2.0 with the LLVM exception](LICENSE) (`Apache-2.0 WITH LLVM-exception`). The exception means that programs you compile with Lyra don't have to carry its notice, even where they embed parts of Lyra. Contributions come in under the same license unless you state otherwise (section 5 of Apache 2.0).
