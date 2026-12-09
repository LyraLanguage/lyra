"""Unit tests for check.py's pure helpers (the checks themselves need a build).

Run with: python -m unittest discover -s .claude/bin -p "test_*.py"
"""

import contextlib
import io
import os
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
        self.assertEqual(check.tests_for(["src/gc.c", "tests/test_dict.c"]),
                         ["cli_process_test", "test_dict"])

    def test_nothing_relevant(self):
        self.assertEqual(check.tests_for([".claude/bin/check.py"]), [])

    def test_support_header_means_everything(self):
        self.assertIsNone(check.tests_for(["tests/test_support.h"]))


class CtestFailures(unittest.TestCase):
    def test_names_and_noise(self):
        failed, lines = check.ctest_failures(CTEST_FAIL)
        self.assertEqual(failed, ["test_eval"])
        self.assertIn("tests/test_eval.c:12:F:Core:test_x:0: Assertion 'a == b' failed", lines)
        self.assertFalse(any("Passed" in l or "Start" in l for l in lines))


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
