"""Run Lyra's pre-push checks and print one pass/fail summary.

Agents run this before every push or PR instead of following a prose recipe
(#198). It exits 0 if every check that ran passed, 1 if any failed, 2 on a
usage error. Output stays short when things pass; a failing check prints the
part of its output that says why, and keeps the full log under the build dir.

Checks, in the order they run:
  branch  `git fetch origin main`, then HEAD must contain origin/main
  eol     no tracked text file has CRLF, in the index or the working tree
  scripts the Python unit tests for these scripts (.claude/bin/test_*.py),
          passing quietly if there are none
  build   configure and build with CMake in build-check/
  tests   ctest, the default tier (add --heavy for the heavy tier too)
  docs    `lyra doc --markdown` into a scratch dir must match docs/reference/
  editors the files under editors/ must be what editors/generate.py writes, and
          the grammar must split code as the built lyra does (editors/compare.py)
  gc      the same suite under LYRA_GC_STRESS, built in build-check-gc/
  sanitize only with --sanitize (below): the suite under sanitizers, built
          in build-check-san-<names>/

Each can be skipped: --skip gc,docs. A check whose input failed (tests after
a failed build) is reported as "not run" and counts as a failure.

The checks test the working tree, not the commit, so a file never `git add`ed
passes here and then fails CI. The summary warns (without failing) about
untracked files under src/, tests/, examples/, docs/, editors/ and .claude/bin/.

The GC-stress check runs the full default tier by default, because a missing
root can as well be in src/ as in a test, and then any test that reaches that
code can catch it, not only the tests the branch changed. That costs about
two minutes on a Windows Debug build, most of it test_eval, which is cheap
next to a failure that only CI finds. --quick runs only the test files changed since
the merge base with origin/main (committed, uncommitted and untracked), plus
cli_process_test if src/ changed; it is for quick iterations, not the final
run before a push.

The build always uses CMake, on every platform, so test selection is one
mechanism (ctest) everywhere. On Windows CMake picks
the newest Visual Studio, as in CI. In a worktree, whose external/vcpkg
submodule is empty, the vcpkg toolchain comes from the main checkout.

There is no line-width check: the repo has no line-width rule to enforce.

--linux runs the same checks on Linux, in WSL, from Windows (#298): wsl.py
clones HEAD onto the Linux filesystem and runs this script there, which
configures and builds as Linux CI does (Unix Makefiles, Debug). It checks the
commit, not the working tree, so commit first; the summary warns about
uncommitted changes. The branch check compares against the origin/main this
side has just fetched. --cc picks the compiler there (gcc, the default, as in
CI, or clang). Fedora's compilers are newer than CI's Ubuntu ones, so CI stays
the authority; this catches Linux-only failures before a push.

--sanitize ubsan,address (either or both) adds a build with UBSan and
ASan/LeakSanitizer (CMake's LYRA_SANITIZE) and runs the suite under it; any
report fails the test that hit it. GCC and Clang only, so on Windows it needs
--linux. It is a plain Debug build, not a GC-stress one: --skip gc,docs with
it makes a sanitizer-only run. Suppressions are in tests/sanitizers/.

Usage: check.py [--skip CHECKS] [--quick] [--heavy] [--jobs N]
                [--linux [--cc CC]] [--sanitize LIST]
"""

import argparse
import filecmp
import os
import re
import shutil
import subprocess
import sys
import time

CHECKS = ["branch", "eol", "scripts", "build", "tests", "docs", "editors", "gc", "sanitize"]
BUILD_DIR = "build-check"
GC_BUILD_DIR = "build-check-gc"
TOOLCHAIN = os.path.join("external", "vcpkg", "scripts", "buildsystems", "vcpkg.cmake")
# --cc: the C compiler, and the C++ compiler that goes with it (vcpkg looks for one).
COMPILERS = {"gcc": "g++", "clang": "clang++"}
# --sanitize names, and the -fsanitize names CMake's LYRA_SANITIZE takes.
SANITIZERS = {"ubsan": "undefined", "address": "address"}
# Untracked files here pass locally but are missing from the pushed commit.
WATCHED = ("src/", "tests/", "examples/", "docs/", "editors/", ".claude/bin/")
SHOW_LINES = 60  # most lines of a failing check's output to print


class CheckFailed(Exception):
    """A check failed. `note` goes in the summary table, `detail` above it."""

    def __init__(self, note, detail=""):
        super().__init__(note)
        self.note = note
        self.detail = detail


def run(cmd, cwd, log=None, env=None):
    """Run `cmd`, returning (exit status, combined stdout and stderr).

    The output is also written to `log`, if given, so a failure can point at
    the whole thing while printing only the relevant part.
    """
    p = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True,
                       encoding="utf-8", errors="replace")
    if log:
        os.makedirs(os.path.dirname(log), exist_ok=True)
        with open(log, "a", encoding="utf-8") as f:
            f.write(f"$ {' '.join(cmd)}\n{p.stdout}\n")
    return p.returncode, p.stdout


def git(root, *args):
    status, out = run(["git", *args], root)
    if status != 0:
        raise CheckFailed(f"git {args[0]} failed", out.strip())
    return out.strip()


def tail(lines, n=SHOW_LINES):
    lines = [l for l in lines if l.strip()]
    if len(lines) > n:
        return [f"... ({len(lines) - n} earlier lines omitted)"] + lines[-n:]
    return lines


def find_cmake():
    """cmake on PATH, else the copy Visual Studio ships."""
    found = shutil.which("cmake")
    if found:
        return found
    if os.name == "nt":
        vswhere = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                               "Microsoft Visual Studio", "Installer", "vswhere.exe")
        if os.path.exists(vswhere):
            status, out = run([vswhere, "-latest", "-products", "*", "-find",
                               r"Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"], None)
            for line in out.splitlines():
                if line.strip() and os.path.exists(line.strip()):
                    return line.strip()
    return None


def find_toolchain(root):
    """The vcpkg toolchain file: this checkout's, the main checkout's in a
    worktree, or else $VCPKG_ROOT's (which wsl.py sets in WSL)."""
    local = os.path.join(root, TOOLCHAIN)
    if os.path.exists(local):
        return local
    common = git(root, "rev-parse", "--path-format=absolute", "--git-common-dir")
    main = os.path.join(os.path.dirname(common), TOOLCHAIN)
    if os.path.exists(main):
        return main
    vcpkg_root = os.environ.get("VCPKG_ROOT")
    if vcpkg_root:
        env = os.path.join(vcpkg_root, "scripts", "buildsystems", "vcpkg.cmake")
        if os.path.exists(env):
            return env
    raise CheckFailed("vcpkg toolchain not found",
                      f"Looked for {local} and {main}.\n"
                      "Check out the submodule in the main checkout: git submodule update --init")


class Checker:
    def __init__(self, root, args):
        self.root = root
        self.args = args
        self.jobs = str(args.jobs)
        self.env = None  # the environment for configure, if not ours
        if args.cc:
            self.env = dict(os.environ, CC=args.cc, CXX=COMPILERS[args.cc])
        self.cmake_exe = None
        self.ctest_exe = None

    def log(self, build_dir, name):
        return os.path.join(self.root, build_dir, "check-logs", name + ".log")

    def tools(self):
        if self.cmake_exe is None:
            cmake = find_cmake()
            if not cmake:
                raise CheckFailed("cmake not found",
                                  "Install CMake 3.21+ or Visual Studio's C++ CMake tools.")
            ctest = os.path.join(os.path.dirname(cmake), "ctest" + (".exe" if os.name == "nt" else ""))
            self.cmake_exe, self.ctest_exe = cmake, (ctest if os.path.exists(ctest) else "ctest")
        return self.cmake_exe, self.ctest_exe

    # --- branch -------------------------------------------------------------

    def check_branch(self):
        if not self.args.in_wsl:  # in WSL, origin/main is what Windows fetched
            status, out = run(["git", "fetch", "--quiet", "origin", "main"], self.root)
            if status != 0:
                raise CheckFailed("git fetch origin main failed", out.strip())
        behind = git(self.root, "rev-list", "--count", "HEAD..origin/main")
        main = git(self.root, "rev-parse", "--short", "origin/main")
        if behind != "0":
            raise CheckFailed(f"{behind} commit(s) behind origin/main ({main})",
                              "Merge main in (never rebase a pushed branch): git merge origin/main")
        return f"contains origin/main ({main})"

    # --- eol ----------------------------------------------------------------

    def check_eol(self):
        out = git(self.root, "ls-files", "--eol")
        bad = crlf_files(out)
        if bad:
            raise CheckFailed(f"{len(bad)} tracked text file(s) with CRLF",
                              "\n".join(bad) + "\nConvert them to LF (.gitattributes says eol=lf); "
                              "Python's text-mode open() writes CRLF on Windows: pass newline='\\n'.")
        return "no CRLF"

    # --- scripts ------------------------------------------------------------

    def check_scripts(self):
        here = os.path.dirname(os.path.abspath(__file__))
        tests = [f for f in os.listdir(here) if re.fullmatch(r"test_\w+\.py", f)]
        if not tests:
            return "no test files"
        status, out = run([sys.executable, "-B", "-m", "unittest", "discover", "-s", here,
                           "-p", "test_*.py"], self.root)
        m = re.search(r"^Ran (\d+) tests?", out, re.M)
        if status != 0:
            raise CheckFailed("unit tests failed", "\n".join(tail(out.splitlines())))
        return f"{m.group(1) if m else '?'} passed ({len(tests)} files)"

    # --- build --------------------------------------------------------------

    def build(self, build_dir, gc_stress, targets=None, sanitize=""):
        """Configure (once per call; cheap when nothing changed) and build."""
        cmake, _ = self.tools()
        log = self.log(build_dir, "build")
        if os.path.exists(log):
            os.remove(log)
        configure = [cmake, "-S", self.root, "-B", os.path.join(self.root, build_dir),
                     f"-DCMAKE_TOOLCHAIN_FILE={find_toolchain(self.root)}",
                     "-DLYRA_HEAVY_TESTS=ON",
                     f"-DLYRA_GC_STRESS={'ON' if gc_stress else 'OFF'}",
                     f"-DLYRA_SANITIZE={sanitize}"]
        configure += ["-A", "x64"] if os.name == "nt" else ["-DCMAKE_BUILD_TYPE=Debug"]
        status, out = run(configure, self.root, log, env=self.env)
        if status != 0:
            raise CheckFailed("configure failed", self.build_errors(out, log))
        cmd = [cmake, "--build", os.path.join(self.root, build_dir), "--config", "Debug",
               "--parallel", self.jobs]
        for t in targets or []:
            cmd += ["--target", t]
        status, out = run(cmd, self.root, log)
        if status != 0:
            raise CheckFailed("build failed", self.build_errors(out, log))

    @staticmethod
    def build_errors(out, log):
        lines = out.splitlines()
        errors = [l for l in lines if re.search(r"\berror\b|undefined reference|CMake Error", l, re.I)]
        shown = list(dict.fromkeys(errors))[:SHOW_LINES] if errors else tail(lines)
        return "\n".join(shown + [f"(full log: {log})"])

    def check_build(self):
        self.build(BUILD_DIR, gc_stress=False)
        return BUILD_DIR + "/"

    # --- tests --------------------------------------------------------------

    def ctest(self, build_dir, names=None):
        _, ctest = self.tools()
        log = self.log(build_dir, "ctest")
        if os.path.exists(log):
            os.remove(log)
        cmd = [ctest, "--test-dir", os.path.join(self.root, build_dir), "-C", "Debug",
               "--output-on-failure", "--no-tests=error", "--parallel", self.jobs]
        if not self.args.heavy:
            cmd += ["-LE", "heavy"]
        if names is not None:
            cmd += ["-R", "^(" + "|".join(re.escape(n) for n in names) + ")(_heavy)?$"]
        status, out = run(cmd, self.root, log)
        m = re.search(r"tests passed(?:, (\d+) tests failed)? out of (\d+)", out)
        total = m.group(2) if m else "?"
        if status == 0:
            return f"{total} passed"
        failed, lines = ctest_failures(out)
        note = (f"{len(failed)} of {total} failed: {', '.join(failed)}" if failed
                else "ctest failed")
        shown = sanitizer_reports(lines) or tail(lines)
        raise CheckFailed(note, "\n".join(shown + [f"(full log: {log})"]))

    def check_tests(self):
        return self.ctest(BUILD_DIR)

    # --- docs ---------------------------------------------------------------

    def lyra_exe(self, build_dir):
        for rel in (os.path.join("Debug", "lyra.exe"), "lyra.exe", "lyra"):
            path = os.path.join(self.root, build_dir, rel)
            if os.path.isfile(path):
                return path
        raise CheckFailed(f"no lyra executable in {build_dir}/")

    def check_docs(self):
        lyra = self.lyra_exe(BUILD_DIR)
        out_dir = os.path.join(self.root, BUILD_DIR, "docs-reference")
        shutil.rmtree(out_dir, ignore_errors=True)
        os.makedirs(out_dir)
        status, out = run([lyra, "doc", "--markdown", out_dir], self.root)
        if status != 0:
            raise CheckFailed("lyra doc --markdown failed", out.strip())
        committed_dir = os.path.join(self.root, "docs", "reference")
        generated = set(os.listdir(out_dir))
        committed = set(os.listdir(committed_dir)) if os.path.isdir(committed_dir) else set()
        stale = sorted(generated ^ committed)
        for name in sorted(generated & committed):
            a, b = os.path.join(out_dir, name), os.path.join(committed_dir, name)
            if not filecmp.cmp(a, b, shallow=False) and read_lf(a) != read_lf(b):
                stale.append(name)
        if stale:
            raise CheckFailed(f"docs/reference out of date: {', '.join(stale)}",
                              "Regenerate it and commit the result:\n"
                              f"  {os.path.relpath(lyra, self.root).replace(os.sep, '/')} doc --markdown docs/reference")
        return f"{len(generated)} files match"

    # --- editors ------------------------------------------------------------

    def check_editors(self):
        notes = []
        for script, extra in (("generate.py", ["--check"]),
                              ("compare.py", [self.lyra_exe(BUILD_DIR)])):
            path = os.path.join(self.root, "editors", script)
            status, out = run([sys.executable, "-B", path, *extra], self.root)
            if status != 0:
                raise CheckFailed("editors/ out of date" if script == "generate.py"
                                  else "the grammar disagrees with the reader",
                                  "\n".join(tail(out.splitlines())))
            notes.append(out.strip())
        return "; ".join(notes)

    # --- gc stress ----------------------------------------------------------

    def changed_tests(self):
        """ctest names for the test files changed since the merge base with origin/main."""
        base = git(self.root, "merge-base", "origin/main", "HEAD")
        # Not deleted files: there is no test left to build or run.
        files = git(self.root, "diff", "--name-only", "--diff-filter=d", base).splitlines()
        files += git(self.root, "ls-files", "--others", "--exclude-standard").splitlines()
        return tests_for(files)

    def check_gc(self):
        names = self.changed_tests() if self.args.quick else None
        if names == []:
            return "quick: no test files changed, nothing to run"
        targets = None
        if names is not None:
            targets = ["lyra"] + [n for n in names if n != "cli_process_test"]
        self.build(GC_BUILD_DIR, gc_stress=True, targets=targets)
        result = self.ctest(GC_BUILD_DIR, names)
        return (f"quick ({', '.join(names)}): " if names else "") + result

    # --- sanitize -----------------------------------------------------------

    def check_sanitize(self):
        flags = ",".join(SANITIZERS[s] for s in self.args.sanitize)
        build_dir = "build-check-san-" + "-".join(self.args.sanitize)
        try:
            self.build(build_dir, gc_stress=False, sanitize=flags)
        except CheckFailed as e:
            if missing_runtime(self.log(build_dir, "build")):
                e.detail += ("\nThe sanitizer runtime is missing. In WSL, provision again: "
                             "python .claude/bin/wsl.py provision")
            raise
        return f"{'+'.join(self.args.sanitize)}: " + self.ctest(build_dir)


def ctest_failures(out):
    """The failed test names in ctest's output, and the output minus passing noise."""
    failed = re.findall(r"^\s*\d+ - (\S+) \(", out, re.M)
    noise = re.compile(r"^\s*(Start\s+\d+:|\d+/\d+ Test\s+#\d+: .*\bPassed\b)")
    return failed, [l for l in out.splitlines() if not noise.match(l)]


def missing_runtime(log):
    """Whether the build log at `log` says a sanitizer runtime library is missing."""
    try:
        with open(log, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        return False
    return re.search(r"cannot find \S*(asan|ubsan|lsan|clang_rt)", text) is not None


# The lines that open a sanitizer report: UBSan's, then ASan's and LSan's.
SANITIZER_START = re.compile(r": runtime error: |^==\d+==ERROR: (Address|Leak)Sanitizer")
SANITIZER_FRAMES = 8  # stack frames to show from each report
# Check's line for a failed or erroring test: file:line:E|F:tcase:test:iter: message
CHECK_RESULT = re.compile(r":\d+:[EF]:[^:]+:[^:]+:\d+: ")


def sanitizer_reports(lines):
    """The sanitizer reports in ctest output, shortened; [] if there are none.

    A report's first line says what went wrong and its first frames where, so
    each is cut to those; the full report stays in the log. Check's line for
    each failed test, and cli_process_test's FAIL line, are kept too, so the
    failing test is named. ctest prints a failing test's output after the
    test's own summary line, so a short tail of the output would show only the
    end of the last report.
    """
    shown, frames, seen = [], None, set()
    for line in lines:
        if SANITIZER_START.search(line):
            # The same report from another process (another forked test)
            # differs only in pid and addresses: show it once.
            key = re.sub(r"==\d+==|0x[0-9a-f]+", "", line.strip())
            frames = None if key in seen else 0
            seen.add(key)
            if frames is not None:
                shown.append(line)
        elif frames is not None and re.match(r"\s+#\d+ ", line):
            if frames < SANITIZER_FRAMES:
                shown.append(line)
            frames += 1
        elif frames is not None and line.startswith("SUMMARY: "):
            shown.append(line)
            frames = None
        elif CHECK_RESULT.search(line) or line.startswith("FAIL: "):
            shown.append(line)  # which Check test, or cli_process_test case, it was
            frames = None
    # Without a report, the test lines alone say less than the usual tail.
    return shown[:SHOW_LINES * 2] if seen else []


def tests_for(files):
    """The ctest names --quick runs for these changed paths; None means all."""
    if "tests/test_support.h" in files:
        return None  # every test includes it
    names = {os.path.splitext(os.path.basename(f))[0] for f in files
             if re.fullmatch(r"tests/test_\w+\.c", f)}
    if "tests/cli_process_test.cmake" in files or any(f.startswith("src/") for f in files):
        names.add("cli_process_test")
    return sorted(names)


EOL_LINE = re.compile(r"^i/(\S*)\s+w/(\S*)\s+attr/(.*?)\s*\t(.*)$")


def crlf_files(ls_files_eol):
    """Paths in `git ls-files --eol` output whose text has CRLF, unless meant to.

    Binaries (`-text`, from .gitattributes or git's own detection) and files
    whose attributes ask for CRLF (`eol=crlf`) are skipped. A file is flagged if
    the committed version (i/) or the working copy (w/) has CRLF or mixed endings.
    """
    bad = []
    for line in ls_files_eol.splitlines():
        m = EOL_LINE.match(line)
        if not m:
            continue
        index, work, attr, path = m.groups()
        if "-text" in (index, work) or "-text" in attr.split() or "eol=crlf" in attr.split():
            continue
        if {index, work} & {"crlf", "mixed"}:
            bad.append(path)
    return bad


def read_lf(path):
    with open(path, "rb") as f:
        return f.read().replace(b"\r\n", b"\n")


def parse_args(argv):
    p = argparse.ArgumentParser(
        description="Run Lyra's pre-push checks: " + ", ".join(CHECKS) + ".")
    p.add_argument("--skip", default="", metavar="CHECKS",
                   help="comma-separated checks to skip, from: " + ",".join(CHECKS))
    p.add_argument("--quick", action="store_true",
                   help="GC stress: only the test files changed since origin/main")
    p.add_argument("--heavy", action="store_true",
                   help="also run the heavy test tier (CI runs it)")
    p.add_argument("--jobs", type=int, default=None,
                   help="parallel build and test jobs (default: CPU count)")
    p.add_argument("--linux", action="store_true",
                   help="run the checks on Linux, in WSL, on the commit HEAD")
    p.add_argument("--cc", choices=sorted(COMPILERS),
                   help="with --linux: the compiler (default: CMake's choice, gcc)")
    p.add_argument("--sanitize", default="", metavar="LIST",
                   help="also run the suite under sanitizers: " + ",".join(SANITIZERS)
                   + " (GCC/Clang: with --linux on Windows)")
    p.add_argument("--in-wsl", action="store_true", help=argparse.SUPPRESS)
    args = p.parse_args(argv)
    args.skip_arg = args.skip
    args.skip = {s.strip() for s in args.skip.split(",") if s.strip()}
    unknown = args.skip - set(CHECKS)
    if unknown:
        p.error(f"unknown check(s) in --skip: {', '.join(sorted(unknown))}")
    if args.cc and not (args.linux or args.in_wsl):
        p.error("--cc needs --linux (a Windows clang-cl build is #300)")
    args.sanitize_arg = args.sanitize
    args.sanitize = sorted({s.strip() for s in args.sanitize.split(",") if s.strip()})
    unknown = set(args.sanitize) - set(SANITIZERS)
    if unknown:
        p.error(f"unknown sanitizer(s) in --sanitize: {', '.join(sorted(unknown))} "
                f"(from: {', '.join(SANITIZERS)})")
    if args.sanitize and os.name == "nt" and not (args.linux or args.in_wsl):
        p.error("--sanitize needs --linux on Windows: the sanitizers are GCC's and Clang's")
    if args.sanitize and "sanitize" in args.skip:
        p.error("--sanitize and --skip sanitize contradict each other")
    if args.jobs is None and not args.linux:
        args.jobs = os.cpu_count() or 2
    return args


def untracked(porcelain):
    """Untracked paths in `git status --porcelain` output that a build or test reads."""
    paths = [l[3:] for l in porcelain.splitlines() if l.startswith("?? ")]
    return [p for p in paths if p.startswith(WATCHED)]


def run_checks(run_one, skip):
    """Run every check not in `skip`; return {name: (status, seconds, note)}.

    `run_one(name)` returns the check's note or raises CheckFailed. A check
    whose dependency failed or was not run is "not run" itself.
    """
    needs = {"tests": "build", "docs": "build", "editors": "build"}
    results = {}
    for name in CHECKS:
        if name in skip:
            results[name] = ("skip", None, skip_note(name, skip))
            continue
        dep = needs.get(name)
        if dep and results[dep][0] in ("FAIL", "not run"):
            results[name] = ("not run", None, f"{dep} failed")
            continue
        start = time.monotonic()
        try:
            note = run_one(name)
            results[name] = ("ok", time.monotonic() - start, note)
        except CheckFailed as e:
            results[name] = ("FAIL", time.monotonic() - start, e.note)
            print(f"--- {name}: {e.note}")
            if e.detail:
                print(e.detail)
            print(flush=True)
    return results


def skip_note(name, skip):
    """Why a check is skipped: `skip` is a set, or a dict of name to reason."""
    return (skip.get(name) or "--skip") if isinstance(skip, dict) else "--skip"


def skips(args):
    """The checks not to run, each with why: --skip, and sanitize without --sanitize."""
    skip = {name: "--skip" for name in args.skip}
    if not args.sanitize:
        skip["sanitize"] = "no --sanitize"
    return skip


def failures(results):
    return [n for n in CHECKS if results[n][0] in ("FAIL", "not run")]


def linux_args(args):
    """check.py's arguments for the run inside WSL."""
    inner = ["--in-wsl"]
    if args.skip_arg:
        inner += ["--skip", args.skip_arg]
    for flag in ("quick", "heavy"):
        if getattr(args, flag):
            inner.append("--" + flag)
    if args.jobs is not None:
        inner += ["--jobs", str(args.jobs)]
    if args.cc:
        inner += ["--cc", args.cc]
    if args.sanitize:
        inner += ["--sanitize", ",".join(args.sanitize)]
    return inner


def dirty(porcelain):
    """Changes in `git status --porcelain` output that a commit would not carry."""
    return [l[3:] for l in porcelain.splitlines()
            if l[:2] != "??" or l[3:].startswith(WATCHED)]


def main_linux(root, args):
    """check.py --linux: run this script in WSL, in a Linux-side clone of HEAD."""
    import wsl
    sha = git(root, "rev-parse", "--short", "HEAD")
    status, out = run(["git", "status", "--porcelain", "--untracked-files=all"], root)
    loose = dirty(out) if status == 0 else []
    base = None
    if "branch" not in args.skip or args.quick:
        status, out = run(["git", "fetch", "--quiet", "origin", "main"], root)
        if status != 0:
            print("warning: git fetch origin main failed; using the local origin/main\n"
                  + out.strip())
        status, out = run(["git", "rev-parse", "--verify", "--quiet", "origin/main"], root)
        base = out.strip() if status == 0 else None
    print(f"linux: checking commit {sha} in WSL", flush=True)
    start = time.monotonic()
    try:
        wsl.check_ready()
        status = wsl.run_in_tree(["python3", ".claude/bin/check.py", *linux_args(args)],
                                 root=root, base=base)
    except wsl.WslError as e:
        print(f"check --linux: {e}")
        return 1
    if loose:
        shown = ", ".join(loose[:8]) + (f" and {len(loose) - 8} more" if len(loose) > 8 else "")
        print(f"warning: --linux checked the commit {sha}, without these uncommitted "
              f"changes: {shown}")
    print(f"check --linux: {'ok' if status == 0 else 'FAIL'} in "
          f"{time.monotonic() - start:.0f}s, including the sync")
    return 0 if status == 0 else 1


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    root = subprocess.run(["git", "rev-parse", "--show-toplevel"], capture_output=True,
                          text=True).stdout.strip()
    root = os.path.normpath(root) if root else root
    if not root:
        sys.exit("check: not inside a git checkout")
    if args.linux:
        if os.name != "nt":
            sys.exit("check: --linux is for Windows; on Linux, run check.py without it")
        try:
            return main_linux(root, args)
        except CheckFailed as e:
            print(f"check --linux: {e.note}\n{e.detail}".rstrip())
            return 1
    checker = Checker(root, args)
    total = time.monotonic()
    results = run_checks(lambda name: getattr(checker, "check_" + name)(), skips(args))
    for name in CHECKS:
        status, secs, note = results[name]
        secs = f"{secs:.0f}s" if secs is not None else "-"
        print(f"{name:<8} {status:<8} {secs:>5}  {note}")
    status, out = run(["git", "status", "--porcelain", "--untracked-files=all"], root)
    loose = untracked(out) if status == 0 and not args.in_wsl else []
    if loose:
        print("warning: untracked, so not in what CI tests (git add them?): " + ", ".join(loose))
    failed = failures(results)
    elapsed = time.monotonic() - total
    print(f"check: {'FAIL (' + ', '.join(failed) + ')' if failed else 'ok'} in {elapsed:.0f}s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
