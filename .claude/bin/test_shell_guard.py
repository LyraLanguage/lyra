"""Tests for shell_guard.py, including the command settings.json runs it with.

Run: python .claude/bin/test_shell_guard.py
"""

import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import shell_guard  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(HERE))


def refused(command, tool="Bash", background=False):
    tool_input = {"command": command}
    if background:
        tool_input["run_in_background"] = True
    return shell_guard.refusal(tool, tool_input)


class Sleeping(unittest.TestCase):
    def check(self, expected, commands, tool="Bash"):
        for command in commands:
            with self.subTest(command=command):
                self.assertEqual(refused(command, tool), expected)

    def test_long_sleeps_are_refused(self):
        self.check(shell_guard.SLEEP_MESSAGE, [
            "sleep 20",
            "sleep 300; tail -5 build.log",
            "sleep 2m && cat log",
            "cd build && sleep 60 && ls",
            "echo a\nsleep 45\necho b",
            "if true; then sleep 30; fi",
            "/usr/bin/sleep 30",
            "(sleep 30)",
            "echo $(sleep 30)",
            'echo "$(sleep 30)"',
            "sleep 30 2>&1",
        ])

    def test_long_powershell_sleeps_are_refused(self):
        self.check(shell_guard.SLEEP_MESSAGE, [
            "Start-Sleep 30",
            "start-sleep -Seconds 120; Get-Content log -Tail 5",
            "Start-Sleep -s 25",
            "Start-Sleep -Milliseconds 30000",
            "sleep 60",
        ], "PowerShell")

    def test_loops_around_a_sleep_are_refused(self):
        self.check(shell_guard.SLEEP_MESSAGE, [
            "until grep -q Done log; do sleep 5; done",
            "while true\ndo\n  tail -1 log\n  sleep 10\ndone",
            "for i in 1 2 3; do gh pr checks 1; sleep 15; done",
            "while sleep 5; do date; done",
            "until [ -f x ]; do for i in 1; do :; done; sleep 1; done",
        ])
        self.check(shell_guard.SLEEP_MESSAGE, [
            "while (-not (Test-Path x)) { Start-Sleep 5 }",
            "do { Start-Sleep -Seconds 2 } until (Test-Path x)",
            "foreach ($i in 1..9)\n{\n  Get-Date\n  Start-Sleep 3\n}",
            "1..9 | ForEach-Object { Start-Sleep 3 }",
            "while ($true) { if ($a) { break }; Start-Sleep 1 }",
        ], "PowerShell")

    def test_allowed(self):
        self.check(None, [
            "sleep 5 && ls",
            "sleep 19",
            "sleep 0.5",
            "sleep $DELAY",
            "sleep 60 & echo started",
            "git commit -m 'stop the sleep 60 loop'",
            'git commit -m "while x; do sleep 60; done"',
            "git commit -m \"$(cat <<'EOF'\nDon't \"sleep 60\" here\nsleep 60\nEOF\n)\"",
            "cat > f.sh <<'EOF'\nsleep 100\nEOF\nchmod +x f.sh",
            "python - <<-END\n\tsleep 100\n\tEND",
            "grep -rn 'sleep 60' .claude",
            "grep -E 'a|sleep 60' log",
            "cat docs/sleep 100.txt",
            "ls sleep",
            "echo sleep 100",
            "echo $(date) sleep 100",
            "ls # ; sleep 100",
            "echo a\\; sleep 100",
            "for f in *.c; do grep -n sleep $f; done",
            "for f in a b; do echo $f; done; sleep 2",
            "gh pr checks 12 --watch",
        ])
        self.check(None, [
            "Start-Sleep 5",
            "Start-Sleep -Milliseconds 500",
            "git commit -m @'\nsleep 60\n'@",
            'Write-Output "C:\\"; Get-Date # sleep 60',
            "<#\nsleep 60\n#>\nGet-Date",
            "foreach ($f in $files) { $f }; Start-Sleep 2",
            "do { $i++ } while ($i -lt 3); if ($x) { Start-Sleep 2 }",
            "Get-ChildItem | Where-Object { $_.Name -eq 'sleep' }",
        ], "PowerShell")

    def test_scripts_given_to_a_shell_are_read(self):
        self.check(shell_guard.SLEEP_MESSAGE, [
            "timeout 118 bash -c 'until [ -f x ]; do sleep 5; done'; tail log",
            'bash -c "sleep 60"',
            "sh -ec 'sleep 60'",
            "bash -o pipefail -c 'sleep 60'",
            "timeout -k 5 100 bash -lc 'sleep 60'",
            "timeout 100 sleep 60",
            "for i in 1 2; do bash -c 'sleep 1'; done",
        ])
        self.check(shell_guard.SLEEP_MESSAGE, ['bash -c "while true; do sleep 1; done"'],
                   "PowerShell")
        self.check(None, [
            "bash -c 'echo sleep 60'",
            "bash -c 'sleep 5'",
            "bash run.sh -c 'sleep 60'",
            "bash -c 'sleep 60' &",
            "grep -c 'sleep 60' log",
        ])

    def test_the_messages_own_command(self):
        command = shell_guard.SLEEP_MESSAGE.split("`")[-2]
        self.assertTrue(command.startswith("timeout "), command)
        self.assertEqual(refused(command), shell_guard.SLEEP_MESSAGE)
        self.assertIsNone(refused(command, background=True))

    def test_backgrounded_groups_and_loops(self):
        self.check(None, [
            "(sleep 30; kill $p) &",
            "( sleep 30 && kill $p ) >log 2>&1 & wait",
            "{ sleep 30; kill $p; } &",
            "while true; do date; sleep 5; done &",
            "for i in 1 2; do sleep 30; done > log 2>&1 &\necho $!",
            "(while true; do sleep 5; done) &",
        ])
        self.check(shell_guard.SLEEP_MESSAGE, [
            "(sleep 30; kill $p)",
            "(sleep 30); ls &",
            "while true; do (date) & sleep 5; done",
            "while true; do sleep 5; done; ls &",
            "sleep 30; (ls) &",
            "case $x in a) sleep 30 ;; esac; ls &",
        ])

    def test_monitor_may_sleep_but_not_prompt(self):
        self.assertIsNone(refused("while true; do date; sleep 30; done", "Monitor"))
        self.assertEqual(refused("git add -p", "Monitor"), shell_guard.GIT_MESSAGE)

    def test_the_cheap_look_keeps_what_could_be_refused(self):
        for command in ["sleep 1", "Start-Sleep 1", "git add -p", "git add -up", "git add -i",
                        "git add --patch", "git rebase --interactive", "git commit -qp"]:
            data = json.dumps({"tool_input": {"command": command}}).encode()
            self.assertTrue(shell_guard.may_refuse(data), command)
        for command in ["ls -la", "git status --short", "git log --oneline -5", "git add -A"]:
            data = json.dumps({"tool_input": {"command": command}}).encode()
            self.assertFalse(shell_guard.may_refuse(data), command)

    def test_background_commands_may_sleep(self):
        self.assertIsNone(refused("sleep 600", background=True))
        self.assertIsNone(refused("until [ -f x ]; do sleep 5; done", background=True))
        self.assertIsNone(refused("while (1) { Start-Sleep 60 }", "PowerShell", True))


class Git(unittest.TestCase):
    def test_prompting_commands_are_refused_even_in_the_background(self):
        for command in [
            "git add -p", "git add -i", "git add --patch src/a.c", "git add -up",
            "git checkout -p", "git checkout -p HEAD~1 -- a.c", "git rebase -i HEAD~3",
            "git rebase --interactive main", "git -C ../x rebase -i main",
            "git -c core.x=y add -p", "git --no-pager add -p", "git reset -p",
            "git restore --patch .", "git stash -p", "git stash push -p",
            "git commit -p -m x", "ls && git add -p", "bash -c 'git add -p'", "timeout 60 git add -p",
            "echo y || git add -p", "echo y | git rebase -i main",
        ]:
            for tool in ("Bash", "PowerShell"):
                with self.subTest(command=command, tool=tool):
                    self.assertEqual(refused(command, tool, background=True),
                                     shell_guard.GIT_MESSAGE)

    def test_allowed(self):
        for command in [
            "git grep -i sleep", "git grep -p foo", "git log -p", "git diff -p",
            "git log -i --grep x", "git show -p HEAD", "git stash show -p stash@{0}",
            "git add -A", "git add -- -p", "git checkout -b fix-pipe", "git checkout -bpatch",
            "git commit -m 'add -p'", "git commit -mpatch", "git commit -am 'fix -i'",
            "git rebase main", "git rebase -x 'make -i' main", "git -p log",
            "GIT_SEQUENCE_EDITOR=: git rebase -i --autosquash main",
            "git -c sequence.editor=: rebase -i main",
            "echo git add -p", "gh issue create --title 'git add -p hangs'",
            "printf 'y\\n' | git add -p f", "git add -p f < answers", "git add -p f <<<y",
            "git checkout -p <<'EOF'\ny\nEOF",
            "python comment.py - <<'EOF'\ngit rebase -i\nEOF",
        ]:
            with self.subTest(command=command):
                self.assertIsNone(refused(command))


class AsHook(unittest.TestCase):
    """Runs the command in settings.json, as Claude Code's exec form does."""

    def run_hook(self, stdin, project=ROOT):
        with open(os.path.join(ROOT, ".claude", "settings.json"), encoding="utf-8") as f:
            [entry] = json.load(f)["hooks"]["PreToolUse"]
        self.assertEqual(entry["matcher"], "Bash|PowerShell|Monitor")
        [hook] = entry["hooks"]
        args = [a.replace("${CLAUDE_PROJECT_DIR}", project) for a in hook["args"]]
        with tempfile.TemporaryDirectory() as cwd:
            # A module in the current directory must not be picked up.
            with open(os.path.join(cwd, "json.py"), "w", encoding="utf-8") as f:
                f.write("raise SystemExit(2)\n")
            done = subprocess.run([sys.executable] + args, input=stdin, cwd=cwd,
                                  capture_output=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return done.stdout.decode()

    def event(self, command):
        return json.dumps({"tool_name": "Bash", "tool_input": {"command": command}}).encode()

    def test_deny_and_allow(self):
        out = json.loads(self.run_hook(self.event("sleep 60 # \u2705")))["hookSpecificOutput"]
        self.assertEqual(out["permissionDecision"], "deny")
        self.assertEqual(out["permissionDecisionReason"], shell_guard.SLEEP_MESSAGE)
        self.assertEqual(self.run_hook(self.event("ls")), "")

    def test_its_own_errors_let_the_command_through(self):
        for stdin in (b"sleep", b'["sleep"]', b'{"tool_name": "sleep"}',
                      b'{"tool_name": "Bash", "tool_input": {"command": 3, "x": "sleep"}}',
                      self.event("sleep 60; " + "$(" * 100000)):
            with self.subTest(stdin=stdin[:60]):
                self.assertEqual(self.run_hook(stdin), "")

    def test_a_missing_script_lets_the_command_through(self):
        # `python missing.py` exits 2, which Claude Code reads as "block".
        with tempfile.TemporaryDirectory() as empty:
            self.assertEqual(self.run_hook(self.event("sleep 60"), project=empty), "")


if __name__ == "__main__":
    unittest.main()
