# Other languages (`lang.py`)

Researchers cite how Clojure, Racket, Zig and others behave; `.claude/bin/lang.py` lets them run it instead of trusting docs (#297). It runs a snippet in a Docker image built from `tools/langs/Dockerfile`. Docker must be installed and running.

```
python .claude/bin/lang.py --build                 # once, 30 to 45 minutes, 19 GB on disk (4.4 GB compressed)
python .claude/bin/lang.py clojure '(println (/ 1 3))'
python .claude/bin/lang.py zig path/to/snippet.zig # a file, the source text itself, or - for stdin
python .claude/bin/lang.py --versions
python tools/langs/smoke.py                        # hello-world per language; local only, not CI
```

The output starts with `# ran it: <language and version>` and ends with `# exit N`, so a finding can cite "ran it (Clojure 1.12.3)". `--timeout S` (default 60) and `--memory` (default 2g) adjust the limits; `--quiet` drops the header and footer. A program is its own source: D, Go, Rust and Zig snippets need a `main`, Racket and Rhombus add `#lang racket` / `#lang rhombus` if there is no `#lang` line, and Gleam's `main` lives in `src/snippet.gleam` of a prepared project with `gleam_stdlib`. Aliases such as `clj`, `scheme` (Chez), `lisp` (SBCL) are in `lang.py`.

**Sandbox.** The container runs with `--network none`, a read-only root filesystem, a 1 GB tmpfs `/tmp` (the only writable place), a memory limit, 512 processes, 2 CPUs, all capabilities dropped and a timeout that kills it. The repo is not mounted, and nothing else from the host is: the source goes in on stdin. This guards against accidents, not a determined attacker, so don't run code you haven't read. The program is also killed by `timeout` inside the container, so it stops even if the client is killed first (the Bash tool's 2-minute default, Esc), and `lang.py` removes the container on the way out.

In Git Bash on Windows an inline argument that starts with `/` is rewritten before Python sees it (`//` comments, Zig's `/(6,3)`): give such source as a file or on stdin (`-`). An argument that looks like a path (a slash, or an extension, and no spaces) but isn't a file is an error rather than being run as source.

| Language | Version | From |
|---|---|---|
| Racket | 9.3 (CS) | upstream installer, sha256 pinned |
| Rhombus | 1.1 (`rhombus-lib`, checksum `d88ba1cd`), on Racket 9.3 | `raco pkg` from the pinned `releases/1.1` and Racket 9.3 catalogs |
| Clojure | 1.12.3, CLI 1.12.8.1686, on OpenJDK 21 | upstream installer, sha256 pinned; Clojure itself pre-fetched |
| Julia | 1.13.5 | upstream tarball, sha256 pinned |
| Zig | 0.17.1 | upstream tarball, sha256 pinned |
| SBCL | 2.5.2 | Debian trixie |
| Chez Scheme | 10.0.0 | Debian trixie |
| Go | 1.24.4 | Debian trixie |
| Rust | 1.85.1 (`rustc` only; no cargo at run time) | Debian trixie |
| OCaml | 5.3.0 | Debian trixie |
| Erlang/OTP | 27 | Debian trixie |
| Elixir | 1.18.3 | Debian trixie |
| Janet | 1.43.1 | built from the pinned source tarball |
| Gleam | 1.19.2 (compiles to Erlang) | upstream binary, sha256 pinned |
| C (`c`), C++ (`cpp`, C++23) | gcc / g++ 14.2 | Debian trixie |
| Python (`python`) | 3.13.5 | Debian trixie |
| Java | OpenJDK 21 (the source file is launched directly, so its first top-level class needs a `main`) | Debian trixie |
| Kotlin | 2.5.0 | upstream compiler zip, sha256 pinned |
| Scala | 3.10.1 | upstream tarball, sha256 pinned |
| C# (`csharp`), F# (`fsharp`) | .NET SDK 10.0.405 (LTS); F# runs as `dotnet fsi` | upstream tarball, sha256 pinned |
| Haskell | GHC 9.6.6 (`runghc`) | Debian trixie |
| Swift | 6.4.4 (`swiftc`, the Debian 13 toolchain) | upstream tarball, sha256 pinned |
| Nim | 2.4.4 | upstream tarball, sha256 pinned |
| Ruby | 3.3.14 | Debian trixie |
| Node.js (`node`), TypeScript (`typescript`) | Node 26.15.0 (LTS); TypeScript 5.9.3: `tsc` checks the types, then Node strips them and runs the file | upstream tarball, sha256 pinned; `tsc` from npm at the pinned version |
| Lean | 4.37.0, released 2026-12-14 (`lean --run` if there is a `def main`, else `lean`) | upstream tarball, sha256 pinned |
| Roc | 0.1.0, released 2026-11-30 (the new Zig-based compiler; an app needs a platform, and basic-cli 0.29.0 is cached) | upstream tarball, sha256 pinned |
| Fennel | 1.5.3 on Lua 5.4 | Debian trixie |
| Hy | 1.0.0 | Debian trixie |
| Crystal | 1.14.0 | Debian trixie |
| R | 4.5.0 (`Rscript`) | Debian trixie |
| Coalton | commit `a67e20f` (2026-12-21, tag `mine-v0.3.0`; Coalton has no releases of its own), on SBCL 2.5.2. Starts in package `coalton-user`, so Common Lisp symbols need `cl:` (`cl:format cl:t`). A non-exhaustive `match` is only a warning, and the run exits 0 | built into an SBCL core from the pinned commit; dependencies are archives of the Quicklisp dist 2026-11-29, sha256 pinned |
| Carp | 0.6.0 (compiled with gcc, not clang). A program needs `(defn main [] ...)` | built from the pinned source tarball with Stack (Stackage lts-20.12, GHC 9.2.6, snapshot pinned by `carp/stack.yaml.lock`); no 0.6.0 binary is released |
| D (`d`) | DMD 2.114.0, the reference compiler (chosen over LDC and GDC, which share its front end, since a survey is about the language as its spec and reference compiler define it, not about generated code) | upstream tarball, sha256 pinned |

**Libraries.** Runs have no network, so a library is installed at build time at an exact version, and the `# ran it:` header names it. The set is small and chosen for what research keeps citing, which is mostly concurrency and async:

| Language | Libraries | How a snippet uses them |
|---|---|---|
| Python | Trio 0.29.0, anyio 4.8.0 | `import trio`, `import anyio` (Debian packages) |
| Rust | tokio 1.54.2 (full features), futures 0.3.34 | `use tokio::...`, edition 2021. The crates are built from `tools/langs/rust/Cargo.lock` and handed to `rustc` with `--extern`; there is no `cargo` at run time |
| Kotlin | kotlinx-coroutines 1.11.0 | `import kotlinx.coroutines.*` (a Coursier-resolved class path) |
| Scala | cats-effect 3.7.1, ZIO 2.1.28 | `import cats.effect.*`, `import zio.*` (the same) |
| Haskell | async 2.2.5; stm 2.5.1.0 ships with GHC | `import Control.Concurrent.Async`, `import Control.Concurrent.STM` |
| OCaml | Eio 1.3 (opam, on the system OCaml) | start the script with `#use "topfind";; #require "eio_main";;` |

A library a researcher needs that isn't here is no reason to work around it: say so in the findings, and the coordinator adds it (below).

The base image is pinned by digest, and `apt` reads the `snapshot.debian.org` date that image was built from (`DEBIAN_SNAPSHOT` in the Dockerfile, 2026-11-23), so a rebuild gets the same Debian packages. **Chez over Guile** for the Scheme: Racket CS is built on Chez, so it is the Scheme closest to the Racket one researchers will already be running, and the implementation compiler work on Lyra is most likely to learn from. Koka is not included (no static release binary, it wants Haskell to build): a follow-up. Lean, Roc, Swift and Node move fast, so they are pinned to the release current in December 2026. The `lang.py --versions` output is the authority on versions, since the image records each at build time (`/opt/lang/versions`); keep these tables in step.

**Adding a language** touches three files, all under `tools/langs/`: the `Dockerfile` (install it pinned, with a sha256 for any download, and pre-fetch any dependency, since runs have no network; anything it writes at run time must go to `/tmp`, e.g. a cache directory set by an `export` in `run.sh`), `run.sh` (a name in `LANGS`, a `version` line and a `run` branch that reads the program from stdin), and `smoke.py` (a hello-world). Then rebuild, run `smoke.py`, and add a row above. Use a multi-stage build when the language needs a compiler only to build, and put new `RUN` steps after the existing ones, so Docker's layer cache keeps the earlier languages.

**Adding a library** is the same recipe, in the library's language. Install it at an exact version at build time (a Debian package where one is current enough; otherwise `cs fetch --classpath` for JVM jars into `/opt/jvm-libs/<name>.cp`, opam for OCaml (its package list is an opam-repository commit pinned in the Dockerfile with a sha256), or a crate in `tools/langs/rust/Cargo.toml` with `Cargo.lock` regenerated by `cargo generate-lockfile` and committed). Make `run.sh` find it (a class path, `--extern`, `OCAMLPATH`). Add a `lang+library` snippet to `smoke.py`; it runs with the network off, so it proves the library works offline. Add a row to the library table, and say in the PR how much the image grew.
