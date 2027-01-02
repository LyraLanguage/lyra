"""Smoke test for the languages image: one hello-world per language, through lang.py.

Local only, not CI (the image takes minutes to build). Run it after building the
image or changing the Dockerfile:

    python tools/langs/smoke.py

Prints pass/fail per language and exits non-zero if any fails. A language passes
if its program prints `hello from <name>` and the header names a version. A key
`lang+library` (rust+tokio) checks that a pre-installed library works offline.
Add a language or a library by adding a snippet here; `ERRORS` holds programs that must fail with their error text in the output. The seconds shown are
cold-start run times, a guide for `--timeout`.
"""

import os
import subprocess
import sys
import time

sys.dont_write_bytecode = True

LANG_PY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".claude", "bin", "lang.py")

SNIPPETS = {
    "racket": '(displayln "hello from racket")',
    "rhombus": '#lang rhombus\nprintln("hello from rhombus")',
    "clojure": '(println "hello from clojure")',
    "julia": 'println("hello from julia")',
    "zig": 'const std = @import("std");\npub fn main() void {\n    std.debug.print("hello from zig\\n", .{});\n}\n',
    "sbcl": '(format t "hello from sbcl~%")',
    "chez": '(display "hello from chez") (newline)',
    "go": 'package main\nimport "fmt"\nfunc main() { fmt.Println("hello from go") }\n',
    "rust": 'fn main() { println!("hello from rust"); }\n',
    "ocaml": 'print_endline "hello from ocaml"\n',
    "erlang": '#!/usr/bin/env escript\nmain(_) -> io:format("hello from erlang~n").\n',
    "elixir": 'IO.puts("hello from elixir")\n',
    "janet": '(print "hello from janet")',
    "gleam": 'import gleam/io\npub fn main() { io.println("hello from gleam") }\n',
    "c": '#include <stdio.h>\nint main(void) { puts("hello from c"); return 0; }\n',
    "cpp": '#include <print>\nint main() { std::println("hello from cpp"); }\n',
    "python": 'import trio\nasync def main():\n    await trio.sleep(0)\n    print("hello from python")\ntrio.run(main)\n',
    "java": 'public class Snippet {\n    public static void main(String[] a) { System.out.println("hello from java"); }\n}\n',
    "kotlin": 'fun main() { println("hello from kotlin") }\n',
    "scala": 'object snippet { def main(args: Array[String]): Unit = println("hello from scala") }\n',
    "csharp": 'System.Console.WriteLine("hello from csharp");\n',
    "fsharp": 'printfn "hello from fsharp"\n',
    "haskell": 'main :: IO ()\nmain = putStrLn "hello from haskell"\n',
    "swift": 'print("hello from swift")\n',
    "nim": 'echo "hello from nim"\n',
    "ruby": 'puts "hello from ruby"\n',
    "node": 'console.log("hello from node");\n',
    "typescript": 'const greet = (who: string): string => `hello from ${who}`;\nconsole.log(greet("typescript"));\n',
    "lean": 'def main : IO Unit := IO.println "hello from lean"\n',
    "roc": 'app [main!] { pf: platform "https://github.com/roc-lang/basic-cli/releases/download/0.29.0/9WyaGWRAjfxQYBS6Q1BkXR3F1mauDvLUzQDaQmLVAWWC.tar.zst" }\nimport pf.Stdout\nmain! = |_args| {\n    Stdout.line!("hello from roc")?\n    Ok({})\n}\n',
    "fennel": '(print "hello from fennel")\n',
    "hy": '(print "hello from hy")\n',
    "crystal": 'puts "hello from crystal"\n',
    "r": 'cat("hello from r\\n")\n',
    "coalton": '(coalton-toplevel\n  (define-type Shape (Circle Integer) (Square Integer))\n  (declare area (Shape -> Integer))\n  (define (area s)\n    (match s\n      ((Circle r) (* 3 (* r r)))\n      ((Square w) (* w w)))))\n(cl:format cl:t "hello from coalton ~a~%" (coalton (area (Square 4))))\n',
    "carp": '(deftype Shape (Circle [Int]) (Square [Int]))\n(defn area [s]\n  (match s\n    (Circle r) (* 3 (* r r))\n    (Square w) (* w w)))\n(defn main []\n  (println* "hello from carp " (area (Square 4))))\n',
    "d": 'import std.stdio;\nvoid main() { writeln("hello from d"); }\n',
    # Pre-installed libraries
    "python+anyio": 'import anyio\nasync def main():\n    await anyio.sleep(0)\n    print("hello from python+anyio")\nanyio.run(main)\n',
    "rust+tokio": 'use std::time::Duration;\n#[tokio::main]\nasync fn main() {\n    tokio::time::sleep(Duration::from_millis(1)).await;\n    let v = futures::future::ready(1).await;\n    println!("hello from rust+tokio {v}");\n}\n',
    "kotlin+coroutines": 'import kotlinx.coroutines.*\nfun main() = runBlocking { delay(1); println("hello from kotlin+coroutines") }\n',
    "haskell+async": 'import Control.Concurrent.Async\nimport Control.Concurrent.STM\nmain :: IO ()\nmain = do\n  tv <- newTVarIO (0 :: Int)\n  a <- async (atomically (writeTVar tv 1))\n  wait a\n  v <- readTVarIO tv\n  putStrLn ("hello from haskell+async " ++ show v)\n',
    "scala+cats-effect": 'import cats.effect.{IO, IOApp}\nobject snippet extends IOApp.Simple { def run: IO[Unit] = IO.println("hello from scala+cats-effect") }\n',
    "scala+zio": 'import zio.*\nobject snippet extends ZIOAppDefault { def run = Console.printLine("hello from scala+zio") }\n',
    "lean+partial-main": 'partial def main : IO Unit := IO.println "hello from lean+partial-main"\n',
    "ocaml+eio": '#use "topfind";;\n#require "eio_main";;\nlet () = Eio_main.run @@ fun _env -> print_endline "hello from ocaml+eio"\n',
}


# Programs that must fail, and the text of their error that must reach the output. A runner that
# swallows a compiler's errors (as Lean's once did, under `set -e`) would pass every hello-world.
ERRORS = {
    "lean (type error)": ("lean", "theorem t : 1 + 1 = 3 := rfl\n", "error:"),
    "lean (nothing to run)": ("lean", "theorem t : 1 + 1 = 2 := rfl\n", "no `main` to run"),
    "typescript (type error)": ("typescript", 'const n: number = "x";\nconsole.log(n);\n', "TS2322"),
    "d (compile error)": ("d", 'void main() { int x = "s"; }\n', "cannot implicitly convert"),
    "rust (compile error)": ("rust", "fn main() { let x: i32 = \"s\"; }\n", "mismatched types"),
    "scala (compile error)": ("scala", "object snippet { def main(a: Array[String]): Unit = { val x: Int = \"s\" } }\n", "Found:"),
    "coalton (type error)": ("coalton", '(coalton-toplevel\n  (declare x Integer)\n  (define x "s"))\n', "Type mismatch"),
    "carp (type error)": ("carp", '(defn main [] (println* (Int.+ 1 "s")))\n', "match the types"),
}


def run_one(lang, src):
    t0 = time.time()
    r = subprocess.run([sys.executable, LANG_PY, lang, "-", "--timeout", "180"], input=src,
                       capture_output=True, text=True)
    return r, time.time() - t0


def main():
    failed = []
    for name, src in SNIPPETS.items():
        r, secs = run_one(name.split("+")[0], src)
        ok = r.returncode == 0 and f"hello from {name}" in r.stdout + r.stderr and r.stdout.startswith("# ran it: ")
        header = r.stdout.splitlines()[0] if r.stdout else r.stderr.strip()
        print(f"{'PASS' if ok else 'FAIL'}  {name:18} {secs:5.1f}s  {header}")
        if not ok:
            failed.append(name)
            print("      " + (r.stdout + r.stderr).strip().replace("\n", "\n      "))
    for name, (lang, src, text) in ERRORS.items():
        r, secs = run_one(lang, src)
        out = r.stdout + r.stderr
        ok = r.returncode != 0 and text in out and "# exit 0" not in out
        print(f"{'PASS' if ok else 'FAIL'}  {name:18} {secs:5.1f}s  fails with {text!r}")
        if not ok:
            failed.append(name)
            print("      " + out.strip().replace("\n", "\n      "))
    total = len(SNIPPETS) + len(ERRORS)
    print(f"\n{total - len(failed)}/{total} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
