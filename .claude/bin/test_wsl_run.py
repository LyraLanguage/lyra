"""Tests for wsl_run.sh, the WSL half of wsl.py (#298).

They run the script under plain bash on Linux, with a throwaway repo standing
in for the Windows checkout and a stub `wslpath`, so Linux CI covers them.
Skipped where bash, git or flock are missing (Windows, where wsl.py's own
tests in test_wsl.py apply).

Run with: python -m unittest discover -s .claude/bin -p "test_*.py"
"""

import os
import shutil
import subprocess
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "wsl_run.sh")
NEEDED = ("bash", "git", "flock")


@unittest.skipIf(os.name == "nt" or not all(shutil.which(t) for t in NEEDED),
                 "needs Linux with bash, git and flock")
class WslRun(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="wsl_run_test")
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        stub = os.path.join(self.tmp, "stub")
        os.makedirs(stub)
        with open(os.path.join(stub, "wslpath"), "w", newline="\n") as f:
            f.write('#!/bin/sh\n[ "$1" = -u ] && shift\necho "$1"\n')
        os.chmod(os.path.join(stub, "wslpath"), 0o755)
        self.env = dict(os.environ, PATH=stub + os.pathsep + os.environ["PATH"],
                        XDG_CACHE_HOME=os.path.join(self.tmp, "cache"),
                        GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.com",
                        GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.com",
                        GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull)
        for k in [k for k in self.env if k.startswith("GIT_CONFIG_KEY_")
                  or k.startswith("GIT_CONFIG_VALUE_") or k == "GIT_CONFIG_COUNT"]:
            del self.env[k]
        self.state = os.path.join(self.tmp, "cache", "lyra-wsl")
        self.src = os.path.join(self.tmp, "src")
        self.git("init", "--quiet", self.src, cwd=self.tmp)
        self.commits = [self.commit(f"file{i}") for i in range(20)]

    def git(self, *args, cwd=None):
        return subprocess.run(["git", *args], cwd=cwd or self.src, env=self.env, check=True,
                              capture_output=True, text=True).stdout.strip()

    def commit(self, name):
        with open(os.path.join(self.src, name), "w") as f:
            f.write(name + "\n")
        self.git("add", name)
        # Distinct dates, so the mirror's newest-first pruning has an order.
        self.date = getattr(self, "date", 1_700_000_000) + 60
        self.env["GIT_COMMITTER_DATE"] = self.env["GIT_AUTHOR_DATE"] = f"{self.date} +0000"
        self.git("commit", "--quiet", "-m", name)
        return self.git("rev-parse", "HEAD")

    def run_script(self, *cmd, sha=None, base="-", name="r1", keep="failure", extra_env=None):
        env = dict(self.env, **(extra_env or {}))
        args = ["bash", SCRIPT, os.path.join(self.src, ".git"), sha or self.commits[-1], base,
                "-", name, keep, "--", *cmd]
        return subprocess.run(args, env=env, capture_output=True, text=True, timeout=60)

    def run_dir(self, name="r1"):
        return os.path.join(self.state, "runs", name)

    def mirror(self, *args):
        return self.git(*args, cwd=os.path.join(self.state, "mirror.git"))

    def in_pack(self):
        out = self.mirror("count-objects", "-v")
        return int(dict(l.split(": ") for l in out.splitlines())["in-pack"])

    # --- exit status and keep ----------------------------------------------

    def test_exit_status_comes_back_and_a_failed_run_is_kept(self):
        p = self.run_script("sh", "-c", "exit 3")
        self.assertEqual(p.returncode, 3, p.stderr)
        self.assertTrue(os.path.isdir(self.run_dir()))
        self.assertIn("kept the run directory " + self.run_dir(), p.stdout)

    def test_a_successful_run_is_removed(self):
        p = self.run_script("true")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertFalse(os.path.exists(self.run_dir()))
        self.assertFalse(os.path.exists(self.run_dir() + ".lock"))

    def test_keep_always_and_never(self):
        self.assertEqual(self.run_script("true", keep="always").returncode, 0)
        self.assertTrue(os.path.isdir(self.run_dir()))
        self.assertEqual(self.run_script("false", name="r2", keep="never").returncode, 1)
        self.assertFalse(os.path.exists(self.run_dir("r2")))

    def test_the_run_has_the_commit_and_origin_main(self):
        sha, base = self.commits[-2], self.commits[5]
        p = self.run_script("sh", "-c", 'test "$(git rev-parse HEAD)" = "$1" && '
                            'test "$(git rev-parse origin/main)" = "$2" && test -f file18 '
                            '&& test ! -f file19', "sh", sha, base, sha=sha, base=base)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    # --- the mirror ---------------------------------------------------------

    def test_a_second_commit_fetches_only_its_new_objects(self):
        # Keep every fetch as a pack, as fetches of over 100 objects are
        # anyway, so objects sent twice show up in the count.
        packs = {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "transfer.unpackLimit",
                 "GIT_CONFIG_VALUE_0": "1"}
        first = self.commits[-1]
        self.assertEqual(self.run_script("true", sha=first, extra_env=packs).returncode, 0)
        before = self.in_pack()
        self.assertGreater(before, 50)
        second = self.commit("new")
        new = len(self.git("rev-list", "--objects", f"{first}..{second}").splitlines())
        p = self.run_script("true", sha=second, name="r2", extra_env=packs)
        self.assertEqual(p.returncode, 0, p.stderr)
        # Not exactly `new`: a thin pack is completed with the base objects
        # of its deltas. The bug this guards against resends all `before`.
        self.assertLessEqual(self.in_pack() - before, 2 * new)
        refs = self.mirror("for-each-ref", "--format=%(refname)").splitlines()
        self.assertIn(f"refs/lyra-wsl/{second}", refs)

    def test_the_mirror_prunes_refs_and_gc_drops_their_objects(self):
        small = {"LYRA_WSL_MIRROR_REFS": "2", "LYRA_WSL_MIRROR_PACKS": "1"}
        # A commit on a side branch: once its ref is pruned, nothing in the
        # mirror reaches it, so only a gc that really ran removes it.
        self.git("checkout", "--quiet", "-b", "side", self.commits[0])
        side = self.commit("side-only")
        self.git("checkout", "--quiet", "-")
        p = self.run_script("true", sha=side, name="side", extra_env=small)
        self.assertEqual(p.returncode, 0, p.stderr)
        mains = [self.commit(f"main{i}") for i in range(3)]
        for i, sha in enumerate(mains):
            p = self.run_script("true", sha=sha, name=f"r{i}", extra_env=small)
            self.assertEqual(p.returncode, 0, p.stderr)
        refs = self.mirror("for-each-ref", "--format=%(refname)").splitlines()
        self.assertEqual(sorted(refs), sorted(f"refs/lyra-wsl/{s}" for s in mains[-2:]))
        gone = subprocess.run(["git", "-C", os.path.join(self.state, "mirror.git"),
                               "cat-file", "-e", side], env=self.env, capture_output=True)
        self.assertNotEqual(gone.returncode, 0, "gc didn't run: the pruned commit is still there")
        packs = [f for f in os.listdir(os.path.join(self.state, "mirror.git", "objects", "pack"))
                 if f.endswith(".pack")]
        self.assertEqual(len(packs), 1)
        # A commit whose ref and objects were pruned can be checked again.
        p = self.run_script("sh", "-c", "test -f side-only", sha=side, name="again",
                            extra_env=small)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    # --- clean and sweep ----------------------------------------------------

    def test_clean_spares_a_live_run(self):
        marker = os.path.join(self.tmp, "started")
        go = os.path.join(self.tmp, "go")
        args = ["bash", SCRIPT, os.path.join(self.src, ".git"), self.commits[-1], "-", "-",
                "live", "never", "--", "sh", "-c",
                f'touch "{marker}"; while [ ! -e "{go}" ]; do sleep 0.1; done']
        live = subprocess.Popen(args, env=self.env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        try:
            deadline = time.monotonic() + 30
            while not os.path.exists(marker) and time.monotonic() < deadline:
                time.sleep(0.1)
            self.assertTrue(os.path.exists(marker), "the live run never started")
            os.makedirs(os.path.join(self.state, "runs", "dead"))
            p = subprocess.run(["bash", SCRIPT, "--clean"], env=self.env, capture_output=True,
                               text=True, timeout=30)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("in use", p.stdout)
            self.assertTrue(os.path.isdir(self.run_dir("live")))
            self.assertFalse(os.path.exists(self.run_dir("dead")))
        finally:
            open(go, "w").close()
            out, _ = live.communicate(timeout=30)
        self.assertEqual(live.returncode, 0, out)
        self.assertFalse(os.path.exists(self.run_dir("live")))

    def test_clean_removes_vcpkg_checkouts_but_never_lock_files(self):
        vcpkg = os.path.join(self.state, "vcpkg")
        os.makedirs(os.path.join(vcpkg, "abc"))
        os.makedirs(os.path.join(vcpkg, "def.tmp"))
        p = subprocess.run(["bash", SCRIPT, "--clean"], env=self.env, capture_output=True,
                           text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        # A run waiting on a deleted lock file would hold a lock guarding nothing.
        self.assertEqual(sorted(os.listdir(vcpkg)), ["abc.lock", "def.lock"])

    def test_old_runs_are_swept(self):
        stale, fresh = self.run_dir("stale"), self.run_dir("fresh")
        os.makedirs(stale)
        os.makedirs(fresh)
        old = time.time() - 3 * 86400
        os.utime(stale, (old, old))
        self.assertEqual(self.run_script("true").returncode, 0)
        self.assertFalse(os.path.exists(stale))
        self.assertTrue(os.path.isdir(fresh))


if __name__ == "__main__":
    unittest.main()
