"""Unit tests for check.py's pure helpers (the checks themselves need a build).

Run with: python -m unittest discover -s .claude/bin -p "test_*.py"
"""

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check  # noqa: E402

CTEST_FAIL = """\
Test project /w/build-check
      Start  4: test_eval
 1/3 Test  #1: test_cli .........................   Passed    0.10 sec
 2/3 Test  #4: test_eval ........................***Failed    1.20 sec
tests/test_eval.c:12:F:Core:test_x:0: Assertion 'a == b' failed
 3/3 Test #17: cli_process_test .................   Passed    2.00 sec

67% tests passed, 1 tests failed out of 3

The following tests FAILED:
\t  4 - test_eval (Failed)
"""


class ParseArgs(unittest.TestCase):
    def test_skip_list(self):
        args = check.parse_args(["--skip", "gc, docs"])
        self.assertEqual(args.skip, {"gc", "docs"})
        self.assertFalse(args.quick)

    def test_unknown_skip_is_a_usage_error(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as e:
            check.parse_args(["--skip", "gc,lint"])
        self.assertEqual(e.exception.code, 2)


class TestsFor(unittest.TestCase):
    def test_changed_test_files(self):
        self.assertEqual(check.tests_for(["tests/test_eval.c", "README.md"]), ["test_eval"])

    def test_src_change_adds_cli_process_test(self):
        self.assertEqual(check.tests_for(["src/gc/gc.c", "tests/test_dict.c"]),
                         ["cli_process_test", "test_dict"])

    def test_nothing_relevant(self):
        self.assertEqual(check.tests_for([".claude/bin/check.py"]), [])

    def test_support_header_means_everything(self):
        self.assertIsNone(check.tests_for(["tests/test_support.h"]))


class CrlfFiles(unittest.TestCase):
    def test_flags_crlf_in_index_or_worktree_or_mixed(self):
        out = ("i/lf    w/lf    attr/text=auto eol=lf \tsrc/ok.c\n"
               "i/crlf  w/crlf  attr/text=auto eol=lf \tsrc/committed.c\n"
               "i/lf    w/crlf  attr/text=auto eol=lf \tsrc/edited.py\n"
               "i/mixed w/mixed attr/text=auto eol=lf \tdocs/mixed.md\n"
               "i/none  w/none  attr/text=auto eol=lf \tempty.txt\n")
        self.assertEqual(check.crlf_files(out),
                         ["src/committed.c", "src/edited.py", "docs/mixed.md"])

    def test_skips_binaries_and_files_that_want_crlf(self):
        out = ("i/-text w/-text attr/text=auto eol=lf \tdocs/pic.png\n"
               "i/crlf  w/crlf  attr/-text            \tvendor/blob.dat\n"
               "i/crlf  w/crlf  attr/text eol=crlf    \tbuild.bat\n"
               "i/crlf  w/-text attr/text=auto eol=lf \tdetected-binary.bin\n")
        self.assertEqual(check.crlf_files(out), [])

    def test_a_path_with_spaces_and_a_deleted_file(self):
        out = ("i/crlf  w/crlf  attr/text=auto eol=lf \tdocs/a b.md\n"
               "i/lf    w/      attr/text=auto eol=lf \tgone.c\n")
        self.assertEqual(check.crlf_files(out), ["docs/a b.md"])


class CtestFailures(unittest.TestCase):
    def test_names_and_noise(self):
        failed, lines = check.ctest_failures(CTEST_FAIL)
        self.assertEqual(failed, ["test_eval"])
        self.assertIn("tests/test_eval.c:12:F:Core:test_x:0: Assertion 'a == b' failed", lines)
        self.assertFalse(any("Passed" in l or "Start" in l for l in lines))


class ChangedTests(unittest.TestCase):
    """--quick's file list, from a real git repo with an origin/main ref."""

    def git(self, *args):
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *args],
                       cwd=self.repo, check=True, capture_output=True)

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo = self.tmp.name
        os.makedirs(os.path.join(self.repo, "tests"))
        for name in ("test_a.c", "test_b.c"):
            with open(os.path.join(self.repo, "tests", name), "w") as f:
                f.write("int main(void) { return 0; }\n")
        self.git("init", "-q")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "base")
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")

    def tearDown(self):
        self.tmp.cleanup()

    def changed(self):
        return check.Checker(self.repo, check.parse_args([])).changed_tests()

    def test_deleted_test_file_is_not_run(self):
        self.git("rm", "-q", "tests/test_a.c")
        self.git("commit", "-q", "-m", "drop a")
        with open(os.path.join(self.repo, "tests", "test_b.c"), "a") as f:
            f.write("// changed, uncommitted\n")
        self.assertEqual(self.changed(), ["test_b"])

    def test_untracked_test_file_is_run(self):
        with open(os.path.join(self.repo, "tests", "test_c.c"), "w") as f:
            f.write("\n")
        self.assertEqual(self.changed(), ["test_c"])


class Untracked(unittest.TestCase):
    def test_only_watched_dirs(self):
        porcelain = ("?? tests/test_new.c\n?? notes.txt\n M src/gc/gc.c\n"
                     "?? .claude/bin/x.py\n?? docs/reference/new.md\n?? build-x/y\n")
        self.assertEqual(check.untracked(porcelain),
                         ["tests/test_new.c", ".claude/bin/x.py", "docs/reference/new.md"])

    def test_none(self):
        self.assertEqual(check.untracked(" M src/gc/gc.c\n"), [])


class RunChecks(unittest.TestCase):
    def run_quietly(self, run_one, skip=()):
        with contextlib.redirect_stdout(io.StringIO()):
            return check.run_checks(run_one, set(skip))

    def test_check_after_failed_dependency_is_not_run_and_fails(self):
        ran = []

        def run_one(name):
            ran.append(name)
            if name == "build":
                raise check.CheckFailed("build failed")
            return "fine"

        results = self.run_quietly(run_one)
        self.assertNotIn("tests", ran)
        self.assertNotIn("docs", ran)
        self.assertEqual(results["tests"][0], "not run")
        self.assertEqual(check.failures(results), ["build", "tests", "docs"])

    def test_skipped_checks_do_not_fail(self):
        results = self.run_quietly(lambda name: "fine", skip=["build", "gc"])
        self.assertEqual(results["build"][0], "skip")
        self.assertEqual(results["tests"][0], "ok")  # runs against the existing build
        self.assertEqual(check.failures(results), [])


class Helpers(unittest.TestCase):
    def test_tail_drops_blank_lines_and_counts_omitted(self):
        lines = check.tail(["", "a", "b", "c", ""], n=2)
        self.assertEqual(lines, ["... (1 earlier lines omitted)", "b", "c"])

    def test_read_lf_ignores_line_endings(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = os.path.join(d, "a"), os.path.join(d, "b")
            with open(a, "wb") as f:
                f.write(b"x\r\ny\r\n")
            with open(b, "wb") as f:
                f.write(b"x\ny\n")
            self.assertEqual(check.read_lf(a), check.read_lf(b))

    def test_build_errors_prefers_error_lines(self):
        out = "noise\nfoo.c(3): error C2065: 'x': undeclared\nmore noise\n"
        shown = check.Checker.build_errors(out, "log").splitlines()
        self.assertEqual(shown, ["foo.c(3): error C2065: 'x': undeclared", "(full log: log)"])


if __name__ == "__main__":
    unittest.main()
