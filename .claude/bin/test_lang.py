"""Tests for lang.py's pure parts (no Docker needed): aliases and source reading."""

import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import lang  # noqa: E402


class LangTest(unittest.TestCase):
    def test_aliases_point_at_real_names(self):
        run_sh = os.path.join(lang.DOCKERFILE_DIR, "run.sh")
        with open(run_sh, encoding="utf-8") as f:
            line = next(l for l in f if l.startswith("LANGS="))
        names = line.split('"')[1].split()
        for alias, target in lang.ALIASES.items():
            self.assertIn(target, names, alias)

    def test_source_text_is_used_as_is(self):
        self.assertEqual(lang.read_source("(+ 1 2)"), b"(+ 1 2)")

    def test_existing_file_is_read(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "s.clj")
            with open(p, "wb") as f:
                f.write(b"(println 1)\n")
            self.assertEqual(lang.read_source(p), b"(println 1)\n")

    def test_container_is_locked_down(self):
        args = " ".join(lang.container_args("1g"))
        for flag in ("--network none", "--read-only", "--cap-drop ALL", "--memory 1g"):
            self.assertIn(flag, args)
        self.assertNotIn("-v ", args)


if __name__ == "__main__":
    unittest.main()
