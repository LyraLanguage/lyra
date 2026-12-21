"""Unit tests for wsl.py and check.py --linux's pure helpers (no WSL needed).

Run with: python -m unittest discover -s .claude/bin -p "test_*.py"
"""

import contextlib
import io
import os
import re
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check  # noqa: E402
import wsl  # noqa: E402


class RunName(unittest.TestCase):
    def test_names_worktree_and_commit_and_is_unique(self):
        sha = "0123456789abcdef" * 2 + "01234567"
        a = wsl.run_name(os.path.join("x", "agent a!b"), sha)
        b = wsl.run_name(os.path.join("x", "agent a!b"), sha)
        self.assertTrue(a.startswith("agent_a_b-0123456789-"), a)
        self.assertRegex(a, r"^[A-Za-z0-9_.-]+$")
        self.assertNotEqual(a, b)


class WslCmd(unittest.TestCase):
    def test_distro_and_user(self):
        # Not mock.patch.dict(os.environ): restoring it on Windows drops
        # empty variables, such as the GIT_CONFIG_VALUE_1 that git needs.
        with mock.patch.object(wsl.shutil, "which", return_value="wsl.exe"):
            self.assertEqual(wsl.wsl_cmd("id", user="root", environ={"LYRA_WSL_DISTRO": "Fedora"}),
                             ["wsl.exe", "-d", "Fedora", "-u", "root", "-e", "id"])

    def test_missing_wsl_is_a_clear_error(self):
        with mock.patch.object(wsl.shutil, "which", return_value=None), \
                self.assertRaisesRegex(wsl.WslError, "WSL isn't installed"):
            wsl.wsl_cmd("id")


class Probe(unittest.TestCase):
    def test_a_hang_becomes_an_error(self):
        def hang(*a, **k):
            raise wsl.subprocess.TimeoutExpired("wsl", 1)
        with mock.patch.object(wsl.shutil, "which", return_value="wsl.exe"), \
                mock.patch.object(wsl.subprocess, "run", hang), \
                self.assertRaisesRegex(wsl.WslError, "did not answer"):
            wsl.probe("true", timeout=1)

    def test_check_ready_names_missing_tools(self):
        with mock.patch.object(wsl, "probe", return_value=(0, "missing: cmake\nmissing: g++\nok\n")), \
                self.assertRaisesRegex(wsl.WslError, r"lacks cmake, g\+\+.*wsl.py provision"):
            wsl.check_ready()

    def test_check_ready_without_a_distro(self):
        with mock.patch.object(wsl, "probe", return_value=(1, "no installed distributions")), \
                self.assertRaisesRegex(wsl.WslError, "no installed distributions"):
            wsl.check_ready()


class Unmangled(unittest.TestCase):
    def test_flags_git_bash_rewrites(self):
        env = {"MSYSTEM": "MINGW64"}
        with mock.patch.object(wsl.shutil, "which",
                               return_value=os.path.join("C:" + os.sep, "Program Files", "Git",
                                                         "cmd", "git.exe")):
            self.assertEqual(wsl.unmangled(["ls", "-l"], env), ["ls", "-l"])
            with self.assertRaisesRegex(wsl.WslError, "wsl.sh"):
                wsl.unmangled(["ls", "C:/Program Files/Git/usr/bin"], env)

    def test_outside_git_bash_nothing_is_flagged(self):
        self.assertEqual(wsl.unmangled(["C:/Program Files/Git/x"], {}), ["C:/Program Files/Git/x"])


class VcpkgCommit(unittest.TestCase):
    def test_this_checkout(self):
        root = wsl.repo_root(wsl.HERE)
        got = wsl.vcpkg_commit(root, "HEAD")
        self.assertTrue(got is None or re.fullmatch(r"[0-9a-f]{40}", got), got)


class LinuxArgs(unittest.TestCase):
    def test_passes_through_and_marks_inner_run(self):
        args = check.parse_args(["--linux", "--skip", "gc", "--quick", "--cc", "clang"])
        self.assertEqual(check.linux_args(args),
                         ["--in-wsl", "--skip", "gc", "--quick", "--cc", "clang"])

    def test_jobs_default_is_decided_inside(self):
        self.assertIsNone(check.parse_args(["--linux"]).jobs)
        self.assertEqual(check.linux_args(check.parse_args(["--linux", "--jobs", "3"])),
                         ["--in-wsl", "--jobs", "3"])

    def test_cc_needs_linux(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as e:
            check.parse_args(["--cc", "clang"])
        self.assertEqual(e.exception.code, 2)

    def test_sanitize_passes_through_normalized(self):
        args = check.parse_args(["--linux", "--sanitize", "ubsan, address,ubsan"])
        self.assertEqual(check.linux_args(args), ["--in-wsl", "--sanitize", "address,ubsan"])

    def test_sanitize_on_windows_needs_linux(self):
        with mock.patch.object(check.os, "name", "nt"), \
                contextlib.redirect_stderr(io.StringIO()) as err, \
                self.assertRaises(SystemExit) as e:
            check.parse_args(["--sanitize", "ubsan"])
        self.assertEqual(e.exception.code, 2)
        self.assertIn("--sanitize needs --linux", err.getvalue())

    def test_sanitize_on_linux_runs_natively(self):
        with mock.patch.object(check.os, "name", "posix"):
            self.assertEqual(check.parse_args(["--sanitize", "address"]).sanitize, ["address"])

    def test_cc_sets_both_compilers(self):
        args = check.parse_args(["--in-wsl", "--cc", "clang", "--jobs", "1"])
        env = check.Checker(".", args).env
        self.assertEqual((env["CC"], env["CXX"]), ("clang", "clang++"))
        self.assertIsNone(check.Checker(".", check.parse_args([])).env)


class Dirty(unittest.TestCase):
    def test_modified_and_watched_untracked(self):
        porcelain = " M src/a.c\nA  tests/b.c\n?? src/new.c\n?? notes.txt\n"
        self.assertEqual(check.dirty(porcelain), ["src/a.c", "tests/b.c", "src/new.c"])


if __name__ == "__main__":
    unittest.main()
