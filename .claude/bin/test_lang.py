"""Tests for lang.py's pure parts (no Docker needed): aliases and source reading."""

import os
import subprocess
import sys
import time
import uuid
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

    def test_path_like_argument_that_does_not_exist_is_an_error(self):
        for arg in ("no/such.clj", "nope.clj", "C:\\x\\y"):
            with self.assertRaises(SystemExit):
                lang.read_source(arg)
        self.assertEqual(lang.read_source("(println 1.5)"), b"(println 1.5)")

    def test_footer_says_timeout_only_when_the_time_was_used(self):
        self.assertEqual(lang.classify(0, 1.0, 60), "# exit 0")
        self.assertEqual(lang.classify(3, 1.0, 60), "# exit 3")
        self.assertEqual(lang.classify(137, 60.4, 60), "# timed out after 60s")
        self.assertIn("likely out of memory", lang.classify(137, 2.9, 60))

    def test_timeout_below_one_is_rejected(self):
        for bad in ("0", "-3"):
            with self.assertRaises(SystemExit):
                lang.main(["go", "x", "--timeout", bad])


def image_built():
    try:
        return subprocess.run(["docker", "image", "inspect", lang.IMAGE], capture_output=True).returncode == 0
    except OSError:
        return False


@unittest.skipUnless(image_built(), "needs Docker and the built image (lang.py --build)")
class ContainerTest(unittest.TestCase):
    def test_run_sh_refuses_a_missing_zero_or_bad_timeout(self):
        for val in (None, "0", "-1", "abc", "5s"):
            env = ["-e", f"LANG_TIMEOUT={val}"] if val is not None else []
            r = subprocess.run(["docker", "run", "--rm", "--network", "none"] + env + [lang.IMAGE, "go", "run"],
                               input=b"", capture_output=True)
            self.assertEqual(r.returncode, 64, (val, r.stderr))

    def test_oom_is_not_reported_as_a_timeout(self):
        src = 'x = []\nwhile true; push!(x, zeros(UInt8, 10^8)); end'
        r = subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "lang.py"),
                            "julia", "-", "--timeout", "120", "--memory", "300m"],
                           input=src, capture_output=True, text=True)
        self.assertNotIn("timed out", r.stdout)


@unittest.skipUnless(image_built(), "needs Docker and the built image (lang.py --build)")
class KilledClientTest(unittest.TestCase):
    def test_container_dies_when_the_client_is_killed(self):
        """A runaway program stops on its own timeout even if lang.py is killed first."""
        me = os.path.join(os.path.dirname(os.path.abspath(__file__)), "lang.py")
        prefix = "lyra-lang-test-" + uuid.uuid4().hex[:8] + "-"
        p = subprocess.Popen([sys.executable, me, "julia", "while true end", "--timeout", "8",
                              "--name-prefix", prefix],
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def containers():
            r = subprocess.run(["docker", "ps", "-q", "--filter", f"name={prefix}"],
                               capture_output=True, text=True)
            return r.stdout.split()

        deadline = time.time() + 30
        while not containers() and time.time() < deadline:
            time.sleep(0.5)
        self.assertTrue(containers(), "container never started")
        p.kill()  # the parent alone, as an Esc or a tool timeout would
        p.wait()
        deadline = time.time() + 8 + 15
        while containers() and time.time() < deadline:
            time.sleep(0.5)
        left = containers()
        for c in left:
            subprocess.run(["docker", "rm", "-f", c], capture_output=True)
        self.assertEqual(left, [], "container outlived the killed client")


if __name__ == "__main__":
    unittest.main()
