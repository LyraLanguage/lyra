# Lyra

A functional-first programming language with modern ergonomics, aiming for high performance and native concurrency.

**Status**: Early development - currently a basic Scheme interpreter in C with a mark-and-sweep garbage collector. See [DESIGN.md](DESIGN.md) for long-term goals and influences.

## Building from source

Clone the repository with submodules (vcpkg is checked out at `external/vcpkg/`):

```shell
git clone --recurse-submodules <url>

# If you forgot to recurse on initial clone
git submodule sync --recursive
```

Libraries (`uthash`, `check`, `replxx`) are installed via vcpkg, which is compiled locally as part of the build, so no system-level libraries are needed beyond a compiler toolchain.

### Linux / macOS (CMake)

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

GitHub Actions (`.github/workflows/ci.yml`) builds Lyra and runs both test tiers on every pull request and every push to `main`, on Linux and on Windows (CMake + MSVC). See [ARCHITECTURE.md](ARCHITECTURE.md#continuous-integration) for details.
