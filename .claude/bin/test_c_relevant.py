"""Tests for .github/scripts/c_relevant.sh, the CI gate's path filter.

Needs bash; skipped without it. Run: python .claude/bin/test_c_relevant.py
"""
import os
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
SCRIPT = Path(__file__).resolve().parents[2] / ".github" / "scripts" / "c_relevant.sh"
BASH = shutil.which("bash")


def gate(paths, pattern=None):
    env = dict(os.environ)
    if pattern is not None:
        env["C_RELEVANT_PATTERN"] = pattern
    r = subprocess.run([BASH, "-o", "pipefail", str(SCRIPT)], input="\n".join(paths) + "\n",
                       capture_output=True, text=True, check=True, env=env)
    return r.stdout.strip()


@unittest.skipUnless(BASH, "bash not found")
class CRelevant(unittest.TestCase):
    def test_relevant_paths_build(self):
        for p in ["src/eval/eval.c", "tests/test_gc.c", "CMakeLists.txt", "vcpkg.json",
                  ".github/workflows/ci.yml", "docs/reference/io.md", "lib/x.lyra", "a/b.lyra",
                  ".claude/bin/check.py", "bench/bench.c", "external/vcpkg"]:
            self.assertEqual(gate([p]), "true", p)

    def test_irrelevant_paths_skip(self):
        self.assertEqual(gate([".claude/README.md", ".claude/agents/reviewer.md", "README.md",
                               "tools/langs/x.py", "DESIGN.md"]), "false")

    def test_large_list_with_early_match_builds(self):
        # `echo | grep -q` under pipefail came out false here (SIGPIPE).
        paths = ["src/early.c"] + [f"docs/other/{i}.md" for i in range(60000)]
        self.assertEqual(gate(paths), "true")

    def test_large_irrelevant_list_skips(self):
        self.assertEqual(gate([f"docs/other/{i}.md" for i in range(60000)]), "false")

    def test_broken_pattern_builds(self):
        # grep exits 2 on a bad regex; that must not read as "no match".
        self.assertEqual(gate(["README.md"], pattern="("), "true")
        self.assertEqual(gate(["README.md"], pattern="^nomatch$"), "false")


if __name__ == "__main__":
    unittest.main()
