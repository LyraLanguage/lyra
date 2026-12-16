"""Run a snippet in another language, in a sandboxed container.

Researchers survey how other languages behave; this lets them run what they
cite instead of trusting docs (#297). The image is built from
tools/langs/Dockerfile; languages and their pinned versions are listed in
.claude/README.md, "Other languages".

    lang.py <lang> <file-or-source>   run a file, or the source text itself
    lang.py <lang> -                  run source read from stdin
    lang.py --versions                list every language with its version
    lang.py --build                   build (or rebuild) the image

The output starts with a line naming the language and its version, so a
research comment can cite "ran it (Clojure 1.12.3)", and ends with the exit
code. The program's own stdout and stderr come between them.

The container has no network (`--network none`), a read-only root filesystem, a
tmpfs for /tmp, a memory limit, a process limit and a timeout. The repo is not
mounted and no host directory is: the source goes in on stdin. Don't run code
you don't understand on the strength of this alone; it is a guard against
accidents and a stray `rm -rf`, not a hardened sandbox.

Git Bash on Windows rewrites an argument that starts with `/` before Python
sees it (a Julia `//` comment, Zig's `/(6,3)`), so give such source as a file
or on stdin (`-`), not inline.

Needs Docker running. Stdlib only.
"""

import argparse
import os
import re
import subprocess
import sys
import uuid

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin

IMAGE = "lyra-langs:latest"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DOCKERFILE_DIR = os.path.join(ROOT, "tools", "langs")
BUILD_CMD = "python .claude/bin/lang.py --build"

# Names researchers will type -> the names run.sh knows.
ALIASES = {
    "clj": "clojure", "rkt": "racket", "scheme": "chez", "chezscheme": "chez",
    "common-lisp": "sbcl", "lisp": "sbcl", "cl": "sbcl", "rs": "rust",
    "ml": "ocaml", "jl": "julia", "ex": "elixir", "exs": "elixir",
    "erl": "erlang", "rhm": "rhombus", "golang": "go",
}


def docker(args, **kw):
    return subprocess.run(["docker"] + args, **kw)


def check_docker():
    """Exit with a clear message if Docker isn't usable or the image is missing."""
    try:
        r = docker(["image", "inspect", IMAGE], capture_output=True)
    except FileNotFoundError:
        sys.exit("lang: `docker` is not installed or not on the PATH.")
    if r.returncode != 0:
        err = r.stderr.decode(errors="replace")
        if "No such image" in err:
            sys.exit(f"lang: the image {IMAGE} isn't built. Build it (about 10 minutes, once):\n"
                     f"    {BUILD_CMD}")
        sys.exit("lang: Docker isn't running (start Docker Desktop, or the docker service).\n" + err.strip())


def container_args(memory):
    return ["run", "--rm", "-i", "--network", "none", "--read-only",
            "--tmpfs", "/tmp:rw,exec,nosuid,size=1g",
            "--memory", memory, "--memory-swap", memory, "--pids-limit", "512", "--cpus", "2",
            "--cap-drop", "ALL", "--security-opt", "no-new-privileges"]


def run_in_container(lang, mode, source, timeout, memory):
    """Run `run.sh lang mode` with `source` on stdin. Returns (exit code, timed_out)."""
    name = "lyra-lang-" + uuid.uuid4().hex[:12]
    # The container also kills the program after `timeout` seconds itself
    # (LANG_TIMEOUT, in run.sh), so it dies even if this client is killed first.
    cmd = ["docker"] + container_args(memory) + ["--name", name, "-e", f"LANG_TIMEOUT={timeout}", IMAGE, lang, mode]
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    try:
        p.communicate(source, timeout=timeout + 10)
        # 137 is `timeout -s KILL` firing inside the container.
        return (124, True) if p.returncode == 137 else (p.returncode, False)
    except subprocess.TimeoutExpired:
        p.kill()
        return 124, True
    finally:
        docker(["rm", "-f", name], capture_output=True)


def capture(lang, mode):
    r = docker(container_args("1g") + [IMAGE, lang, mode],
               capture_output=True, text=True, stdin=subprocess.DEVNULL)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def looks_like_path(arg):
    """True for a single token with a slash or a file extension, e.g. `a/b`, `x.clj`."""
    return not any(c.isspace() for c in arg) and bool(re.search(r"[\\/]|^[\w.-]+\.\w{1,6}$", arg))


def read_source(arg):
    if arg == "-":
        return sys.stdin.buffer.read()
    if os.path.isfile(arg):
        with open(arg, "rb") as f:
            return f.read()
    if looks_like_path(arg):
        sys.exit(f"lang: no such file: {arg}\n(If that is source text, pass it on stdin with `-`.)")
    return arg.encode("utf-8")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("lang", nargs="?", help="language name (see --versions)")
    ap.add_argument("source", nargs="?", help="a file, the source text itself, or - for stdin")
    ap.add_argument("--versions", action="store_true", help="list the languages and versions")
    ap.add_argument("--build", action="store_true", help="build the image from tools/langs/")
    ap.add_argument("--timeout", type=int, default=60, help="seconds before the run is killed (default 60)")
    ap.add_argument("--memory", default="2g", help="container memory limit (default 2g)")
    ap.add_argument("--quiet", action="store_true", help="omit the version header and exit-code footer")
    a = ap.parse_args(argv)

    if a.build:
        try:
            r = docker(["build", "-t", IMAGE, DOCKERFILE_DIR])
        except FileNotFoundError:
            sys.exit("lang: `docker` is not installed or not on the PATH.")
        return r.returncode
    check_docker()
    if a.versions:
        _, langs, _ = capture("list", "run")
        for l in langs.split():
            print(capture(l, "version")[1])
        return 0
    if not a.lang or a.source is None:
        ap.error("need a language and a file or source text (or --versions, --build)")

    lang = ALIASES.get(a.lang.lower(), a.lang.lower())
    code, version, err = capture(lang, "version")
    if code != 0:
        _, langs, _ = capture("list", "run")
        sys.exit(f"lang: unknown language {a.lang!r}. Available: {', '.join(langs.split())}")
    source = read_source(a.source)
    if not a.quiet:
        print(f"# ran it: {version}", flush=True)
    code, timed_out = run_in_container(lang, "run", source, a.timeout, a.memory)
    if timed_out:
        print(f"# timed out after {a.timeout}s", flush=True)
    elif not a.quiet:
        print(f"# exit {code}", flush=True)
    return code


if __name__ == "__main__":
    sys.exit(main())
