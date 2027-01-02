#!/usr/bin/env python3
"""Instruction counts for bench/, which don't depend on CPU contention (#298).

Wall time swings when other builds run; the number of instructions a program
executes does not. This builds Lyra in Release, runs each benchmark under
`perf stat` (user-space instructions) or valgrind's callgrind (`Ir`), and
prints the counts; with --base it builds a second commit and prints the change.

  python bench/instr.py --linux                    # from Windows: HEAD in WSL
  python bench/instr.py --linux --base origin/main # HEAD against main, delta %
  python3 bench/instr.py [--base REF]              # on Linux, in a checkout

Options: --tool perf|callgrind (default perf; callgrind needs no hardware
counter but is ~50x slower), --repeat N (runs per benchmark; the table shows the median and, if
N > 1, the spread as +/- half the range), --only SUBSTRING (benchmarks whose name contains it).

--linux runs this script in a Linux-side clone of HEAD (wsl.py), so commit
first. --base REF is any commit, branch or tag that resolves on Windows
(with --linux it is passed to the clone by SHA).
Every run sets LYRA_HASH_SEED, since Lyra's hash key is otherwise random per
process and moves the counts of dict-heavy benchmarks.

Benchmarks: `startup` (an empty program: prelude load), `macros` (1000
macros and functions using them, never called), `floats` (reading 100,000
float literals), the `lyra_bench` workloads, and each bench/gc/*.lyra. One
present in only one of the two commits is listed with its count and no delta.
"""

import argparse
import glob
import os
import random
import re
import shutil
import statistics
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BENCH_N = "100000"


def sh(cmd, cwd=None, check=True, **kw):
    p = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **kw)
    if check and p.returncode != 0:
        sys.exit(f"instr: {' '.join(cmd)} failed:\n{p.stdout[-3000:]}")
    return p.stdout


def build(tree, jobs):
    """Release build of lyra and lyra_bench in `tree`; returns the build dir."""
    out = os.path.join(tree, "build-bench")
    cfg = ["cmake", "-S", tree, "-B", out, "-DCMAKE_BUILD_TYPE=Release"]
    vcpkg = os.environ.get("VCPKG_ROOT")
    if vcpkg:
        cfg.append(f"-DCMAKE_TOOLCHAIN_FILE={vcpkg}/scripts/buildsystems/vcpkg.cmake")
    elif os.path.exists(os.path.join(tree, "external/vcpkg/scripts/buildsystems/vcpkg.cmake")):
        pass  # CMakeLists.txt defaults to the submodule
    else:
        sys.exit("instr: no vcpkg (set VCPKG_ROOT, or init the submodule)")
    sh(cfg)
    sh(["cmake", "--build", out, "--target", "lyra", "lyra_bench", "--parallel", str(jobs)])
    return out


def macro_dense(n=1000):
    """A file of n macros and n functions that use `let`, `match` and a macro,
    never called: the cost of defining (and, if eager, expanding) code (#167)."""
    out = ["(define-macro twice (lambda (x) `(+ ,x ,x)))"]
    for i in range(n):
        out.append(f"(define-macro m{i} (lambda (x) `(twice ,x)))")
        out.append(f"(fn f{i} (a b) (let ((c (m{i} a)) (d (+ b {i}))) "
                   f"(match (list c d) ((x y) (twice x)) (_ (m{i} d)))))")
    return "\n".join(out) + "\n"


def macro_loop(n=100000):
    """A loop whose body is all macro calls: the cost of running code whose
    names came from templates (#405)."""
    return ("(define-macro inc (lambda (x) `(+ ,x 1)))\n"
            "(define-macro my-or (lambda (a b) `(let ((t ,a)) (if t t ,b))))\n"
            "(define-macro add-twice (lambda (x y) `(+ (+ ,x ,y) (inc ,y))))\n"
            "(fn loop (n acc) (if (my-or (= n 0) false) acc (loop (- n 1) (add-twice (inc acc) (inc n)))))\n"
            f"(print (loop {n} 0))\n")


def float_literals(n=100000):
    """A file that is one quoted list of n float literals, a third each of
    prices, 17-digit fractions and wide exponents: reading floats (#367)."""
    r = random.Random(367)
    out = []
    for i in range(n):
        x = r.random()
        out.append((f"{x * 1000:.2f}", f"{x:.17f}", f"{x:.17f}e{r.randint(-300, 300)}")[i % 3])
    return "'(" + "\n".join(out) + ")\n"


def benchmarks(tree, build_dir, scratch):
    """name -> command, for the benchmarks this tree has. The executables and
    files are copied into `scratch`, so the commands name only paths there."""
    lyra = os.path.join(scratch, "lyra")
    bench = os.path.join(scratch, "lyra_bench")
    shutil.copy(os.path.join(build_dir, "lyra"), lyra)
    shutil.copy(os.path.join(build_dir, "lyra_bench"), bench)
    startup, macros = os.path.join(scratch, "startup.lyra"), os.path.join(scratch, "macros.lyra")
    floats, loop = os.path.join(scratch, "floats.lyra"), os.path.join(scratch, "macro-loop.lyra")
    with open(startup, "w") as f:
        f.write("(+ 1 1)\n")
    with open(macros, "w") as f:
        f.write(macro_dense())
    with open(loop, "w") as f:
        f.write(macro_loop())
    with open(floats, "w") as f:
        f.write(float_literals())
    b = {"startup": [lyra, startup], "macros": [lyra, macros], "macro-loop": [lyra, loop],
         "floats": [lyra, floats]}
    for w in ("tail-loop", "fn-loop", "map"):
        b["bench:" + w] = [bench, w, BENCH_N]
    for f in sorted(glob.glob(os.path.join(tree, "bench", "gc", "*.lyra"))):
        shutil.copy(f, scratch)
        b["gc:" + os.path.basename(f)[:-5]] = [lyra, os.path.join(scratch, os.path.basename(f))]
    return b


# What a benchmark sees as its environment, the same for every run and both
# commits. Lyra's hash key is random per process unless seeded. The size of
# the environment, argv[0] and the executable's path all shift the stack, and
# with it the counts by a few tenths of a percent, so none of them may differ
# between head and base: no PWD, no HOME, and (see run_all) paths of one length.
ENV = {"PATH": "/usr/bin:/bin", "LYRA_HASH_SEED": "12345"}


def measure(cmd, tool, cwd):
    """Instructions executed by one run of `cmd`."""
    try:
        return measure_with(cmd, tool, cwd)
    except FileNotFoundError as e:
        sys.exit(f"instr: {e.filename} not found; install it (under WSL: `python .claude/bin/wsl.py provision`; on native Linux, your package manager)")


def measure_with(cmd, tool, cwd):
    # Find the tool with the caller's PATH (it may be in /usr/local/bin), since
    # ENV's is what the run itself gets.
    name = "perf" if tool == "perf" else "valgrind"
    exe = shutil.which(name) or name
    if tool == "perf":
        with tempfile.NamedTemporaryFile("r", suffix=".perf") as t:
            p = subprocess.run([exe, "stat", "-x,", "-e", "instructions:u", "-o", t.name, "--"] + cmd,
                               cwd=cwd, env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            if p.returncode != 0:
                sys.exit(f"instr: {' '.join(cmd)} exited {p.returncode}:\n{p.stderr[-2000:]}")
            for line in t.read().splitlines():
                f = line.split(",")
                if len(f) > 2 and f[2].startswith("instructions"):
                    if not f[0].isdigit():
                        sys.exit(f"instr: perf has no instruction counter here ({f[0]}); use --tool callgrind")
                    return int(f[0])
        sys.exit("instr: no instructions line in perf output")
    p = subprocess.run([exe, "--tool=callgrind", "--callgrind-out-file=/dev/null"] + cmd,
                       cwd=cwd, env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    m = re.search(r"Collected : (\d+)", p.stderr)
    if p.returncode != 0 or not m:
        sys.exit(f"instr: {' '.join(cmd)} under callgrind:\n{p.stderr[-2000:]}")
    return int(m.group(1))


def run_all(tree, jobs, tool, repeat, only, side):
    """Counts for every benchmark in `tree`. `side` is "a" or "b": each side's
    copies go in a fresh temporary directory, instr-XXXXXXXX/a or /b, so the
    two sides' paths are of one length."""
    build_dir = build(tree, jobs)
    with tempfile.TemporaryDirectory(prefix="instr-") as top:
        scratch = os.path.join(top, side)
        os.mkdir(scratch)
        result = {}
        for name, cmd in benchmarks(tree, build_dir, scratch).items():
            if only and only not in name:
                continue
            runs = [measure(cmd, tool, tree) for _ in range(repeat)]
            result[name] = runs
            print(f"  {name}: {statistics.median(runs):,.0f}", file=sys.stderr, flush=True)
        return result


def cell(runs):
    m = int(statistics.median(runs))
    s = f"{m:,}"
    if len(runs) > 1:
        s += f" (±{(max(runs) - min(runs)) / 2 / m * 100:.3f}%)"
    return s


def table(head, base, head_name, base_name):
    names = list(head) + [n for n in (base or {}) if n not in head]
    rows = [["benchmark", head_name] + ([base_name, "delta"] if base is not None else [])]
    for n in names:
        row = [n, cell(head[n]) if n in head else "-"]
        if base is not None:
            row.append(cell(base[n]) if n in base else "-")
            if n in head and n in base:
                h, b = statistics.median(head[n]), statistics.median(base[n])
                row.append(f"{(h - b) / b * 100:+.2f}%")
            else:
                row.append("")
        rows.append(row)
    widths = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    for i, r in enumerate(rows):
        print("  ".join(c.ljust(widths[0]) if j == 0 else c.rjust(widths[j]) for j, c in enumerate(r)))
        if i == 0:
            print("  ".join("-" * w for w in widths))


def main_linux(args):
    """Windows: run this script in WSL, in a clone of HEAD."""
    sys.path.insert(0, os.path.join(ROOT, ".claude", "bin"))
    import wsl
    try:
        wsl.check_ready()
        base = None
        if args.base:
            base = wsl.git(ROOT, "rev-parse", "--verify", args.base + "^{commit}")
        inner = ["python3", "bench/instr.py", "--tool", args.tool, "--repeat", str(args.repeat)]
        if args.only:
            inner += ["--only", args.only]
        if base:
            inner += ["--base", "refs/remotes/origin/main"]
        return wsl.run_in_tree(inner, root=ROOT, base=base)
    except wsl.WslError as e:
        print(f"instr --linux: {e}")
        return 1


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--linux", action="store_true", help="from Windows: run in WSL (wsl.py)")
    p.add_argument("--base", help="also measure this commit and print the change from it to HEAD")
    p.add_argument("--tool", choices=["perf", "callgrind"], default="perf")
    p.add_argument("--repeat", type=int, default=1, help="runs per benchmark (default 1)")
    p.add_argument("--only", help="only benchmarks whose name contains this")
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = p.parse_args()
    if args.linux:
        return main_linux(args)
    if sys.platform != "linux":
        sys.exit("instr: needs Linux (perf, valgrind); from Windows use --linux")

    head_rev = sh(["git", "rev-parse", "--short", "HEAD"], ROOT).strip()
    print(f"head {head_rev}", file=sys.stderr)
    head = run_all(ROOT, args.jobs, args.tool, args.repeat, args.only, "a")
    base = None
    base_rev = None
    if args.base:
        base_rev = sh(["git", "rev-parse", "--short", args.base + "^{commit}"], ROOT).strip()
        print(f"base {base_rev}", file=sys.stderr)
        with tempfile.TemporaryDirectory() as d:
            tree = os.path.join(d, "base")
            sh(["git", "worktree", "add", "--detach", tree, base_rev], ROOT)
            try:
                base = run_all(tree, args.jobs, args.tool, args.repeat, args.only, "b")
            finally:
                sh(["git", "worktree", "remove", "--force", tree], ROOT, check=False)
    print(f"\ninstructions ({args.tool}, user space, Release, {args.repeat} run(s) each)")
    table(head, base, f"head {head_rev}", f"base {base_rev}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
