"""Smoke test for the languages image: one hello-world per language, through lang.py.

Local only, not CI (the image takes minutes to build). Run it after building the
image or changing the Dockerfile:

    python tools/langs/smoke.py

Prints pass/fail per language and exits non-zero if any fails. A language passes
if its program prints `hello from <lang>` and the header names a version.
Add a language by adding a snippet here.
"""

import os
import subprocess
import sys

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
}


def main():
    failed = []
    for lang, src in SNIPPETS.items():
        r = subprocess.run([sys.executable, LANG_PY, lang, "-", "--timeout", "180"], input=src,
                           capture_output=True, text=True)
        ok = r.returncode == 0 and f"hello from {lang}" in r.stdout + r.stderr and r.stdout.startswith("# ran it: ")
        header = r.stdout.splitlines()[0] if r.stdout else r.stderr.strip()
        print(f"{'PASS' if ok else 'FAIL'}  {lang:8} {header}")
        if not ok:
            failed.append(lang)
            print("      " + (r.stdout + r.stderr).strip().replace("\n", "\n      "))
    print(f"\n{len(SNIPPETS) - len(failed)}/{len(SNIPPETS)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
