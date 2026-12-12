"""Tests for comment.py (the API call is mocked).

Run: python .claude/bin/test_comment.py
"""

import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import comment  # noqa: E402


class Comment(unittest.TestCase):
    def body_file(self, text):
        f = tempfile.NamedTemporaryFile("w", suffix=".md", delete=False, encoding="utf-8")
        f.write(text)
        f.close()
        self.addCleanup(os.remove, f.name)
        return f.name

    def run_main(self, argv):
        out = io.StringIO()
        with mock.patch.object(comment.gh, "run", return_value="https://x/y#issuecomment-5\n") as run, \
                mock.patch.object(comment.gh, "setup_stdout"), \
                mock.patch.object(comment.gh, "refresh_token"), \
                mock.patch("sys.stdout", out):
            comment.main(argv)
        return run, out.getvalue()

    def test_post(self):
        run, out = self.run_main([self.body_file("**x** \u2705 hi\n"), "--on", "12"])
        cmd = run.call_args.args[0]
        self.assertEqual(cmd[:4], ["gh", "api", "-X", "POST"])
        self.assertTrue(cmd[4].endswith("/issues/12/comments"))
        self.assertEqual(json.loads(run.call_args.kwargs["input"]), {"body": "**x** \u2705 hi\n"})
        self.assertEqual(out.strip(), "https://x/y#issuecomment-5")

    def test_edit_patches_the_comment(self):
        run, _ = self.run_main([self.body_file("done"), "--edit", "99"])
        cmd = run.call_args.args[0]
        self.assertEqual(cmd[3], "PATCH")
        self.assertTrue(cmd[4].endswith("/issues/comments/99"))

    def test_empty_or_blank_body_is_refused_and_nothing_is_sent(self):
        for text in ("", "  \n\t\n"):
            with mock.patch.object(comment.gh, "run") as run, self.assertRaises(SystemExit) as cm:
                comment.main([self.body_file(text), "--on", "1"])
            self.assertIn("empty", str(cm.exception))
            run.assert_not_called()

    def test_missing_file_is_a_clean_error(self):
        with self.assertRaises(SystemExit) as cm:
            comment.main(["/no/such/file.md", "--on", "1"])
        self.assertIn("can't read", str(cm.exception))

    def test_needs_exactly_one_target(self):
        with mock.patch("sys.stderr", io.StringIO()), self.assertRaises(SystemExit):
            comment.main([self.body_file("x")])
        with mock.patch("sys.stderr", io.StringIO()), self.assertRaises(SystemExit):
            comment.main([self.body_file("x"), "--on", "1", "--edit", "2"])


if __name__ == "__main__":
    unittest.main()
