"""Tests for .github/scripts/c_relevant.sh, the CI gate's path filter.

Needs bash. On Windows it is skipped if no usable one is found (find_bash);
elsewhere it always runs. Run: python .claude/bin/test_c_relevant.py
"""
import os
import shutil
import subprocess
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
SCRIPT = Path(__file__).resolve().parents[2] / ".github" / "scripts" / "c_relevant.sh"


def usable(bash):
    """Whether `bash` can do what gate() needs on Windows: read the script by
    its Windows path, see our environment, and find grep. WSL's can't (#359).
    """
    try:
        r = subprocess.run([bash, "-c", 'test -f "$1" && test "$PROBE" = 1 && command -v grep',
                            "probe", str(SCRIPT)],
                           capture_output=True, env=dict(os.environ, PROBE="1"), timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return r.returncode == 0


def find_bash():
    """The bash to run the script with, or None to skip (Windows only).

    On Windows the first `bash` on PATH can be WSL's launcher (in System32 or
    WindowsApps), so Git's own bash, found from git's location, comes first.
    """
    if os.name != "nt":
        return "bash"  # a missing one must fail the tests, not skip them
    candidates = []
    git = shutil.which("git")
    if git:  # .../Git/cmd/git.exe or .../Git/mingw64/bin/git.exe
        candidates = [d / "bin" / "bash.exe" for d in Path(git).parents]
    candidates = [str(c) for c in candidates if c.is_file()]
    candidates.append(shutil.which("bash"))
    return next((c for c in candidates if c and usable(c)), None)


BASH = find_bash()


def gate(paths, pattern=None):
    env = dict(os.environ)
    if pattern is not None:
        env["C_RELEVANT_PATTERN"] = pattern
    r = subprocess.run([BASH, "-o", "pipefail", str(SCRIPT)], input="\n".join(paths) + "\n",
                       capture_output=True, text=True, check=True, env=env)
    return r.stdout.strip()


@unittest.skipUnless(BASH, "no usable bash: Git for Windows' bash not found, and any bash on PATH "
                           "can't run a script by its Windows path (WSL's can't)")
class CRelevant(unittest.TestCase):
    def test_relevant_paths_build(self):
        for p in ["src/eval/eval.c", "tests/test_gc.c", "CMakeLists.txt", "vcpkg.json",
                  ".github/workflows/ci.yml", "docs/reference/io.md", "editors/vim/syntax/lyra.vim", "lib/x.lyra", "a/b.lyra",
                  "examples/life/session.txt",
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
