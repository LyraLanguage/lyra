"""Tests for agent_trouble.py, on made-up log lines (never real ones).

Run: python .claude/bin/test_agent_trouble.py
"""

import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import agent_trouble as at  # noqa: E402

SECRET = "SECRET-CHAT-TEXT"


def call(n, command, at_time="2001-01-02T10:00:00.000Z", tool="Bash", **extra):
    return {"type": "assistant", "timestamp": at_time, "message": {"content": [
        {"type": "tool_use", "id": f"t{n}", "name": tool, "input": {"command": command, **extra}}]}}


def result(n, text, error=False, at_time="2001-01-02T10:05:00.000Z", **entry):
    return {"type": "user", "timestamp": at_time, **entry, "message": {"content": [
        {"type": "tool_result", "tool_use_id": f"t{n}", "content": text, "is_error": error}]}}


class Counting(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.config = tmp.name
        self.project = os.path.join(tmp.name, "projects", "C--x-lyra")

    def write(self, path, entries, agent=None):
        path = os.path.join(self.project, path)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write("".join(e if isinstance(e, str) else json.dumps(e) + "\n" for e in entries))
        if agent:
            with open(path.replace(".jsonl", ".meta.json"), "w", encoding="utf-8") as f:
                json.dump({"agentType": agent}, f)

    def count(self, since="2001-01-01"):
        return at.count([self.project], since, {"reviewer", "coordinator", "no agent"})

    def one(self, command, text, error=False, **entry):
        self.write("s.jsonl", [call(1, command), result(1, text, error, **entry)])
        counts = self.count()[0]["no agent"]
        return {k for k in at.COLUMNS if counts[k]}, counts["waiting"]

    def test_cut_output(self):
        self.assertEqual(self.one("cat a", "<persisted-output>\nToo large")[0], {"cut"})
        self.assertEqual(self.one("x", "Exit code 1\n\n... [20 characters truncated] ...\n", True)[0], {"cut failed"})
        self.assertEqual(self.one("grep t", "a line says characters truncated")[0], set())

    def test_refusals(self):
        self.assertEqual(self.one("git -C /x log", "This agent is isolated in the worktree x", True)[0], {"sandbox"})
        self.assertEqual(self.one("rm x", "Permission denied", True, toolDenialKind="automode-blocked")[0], {"denied"})
        self.assertEqual(self.one("x", "stopped", True, toolDenialKind="interrupted")[0], set())
        hook = at.shell_guard.SLEEP_MESSAGE
        self.assertEqual(self.one("sleep 60", hook, True, toolDenialKind="permission-rule"), ({"scripts"}, 0))

    def test_script_refusals(self):
        said = "open_pr: ## Tier is wrong\nNothing was pushed or created."
        self.assertEqual(self.one("python .claude/bin/open_pr.py b.md", "Exit code 1\n" + said, True)[0], {"scripts"})
        self.assertEqual(self.one("python .claude/bin/open_pr.py b.md | tail", said)[0], {"scripts"})
        self.assertEqual(self.one("python .claude/bin/open_pr.py b.md", "open_pr: updating PR #1")[0], set())
        self.assertEqual(self.one("cat .claude/bin/open_pr.py", said, True)[0], set())

    def test_waiting_is_foreground_sleeps_and_watches(self):
        for command in ("sleep 30", "until x; do sleep 5; done", "gh pr checks 1 --watch"):
            self.assertEqual(self.one(command, "")[1], 300, command)
        for command in ("make", "grep sleep a.py", "echo Start-Sleep"):
            self.assertEqual(self.one(command, "")[1], 0, command)
        self.write("s.jsonl", [call(1, "sleep 30", run_in_background=True), result(1, "")])
        self.assertEqual(self.count()[0]["no agent"]["waiting"], 0)

    def test_agent_types_period_and_repeats(self):
        old = [call(9, "ls", "2000-12-31T23:00:00.000Z"), result(9, "")]
        cut = [call(1, "ls"), result(1, "<persisted-output>")]
        self.write("main.jsonl", [{"type": "agent-setting", "agentSetting": "coordinator"}, *old,
                                  {"type": "api-request-blob", "message": call(5, "ls")["message"]},
                                  call(2, "ls"), result(2, ""), call(3, "x", tool="Read"), result(3, "")])
        self.write("main/subagents/agent-a.jsonl", cut, agent="reviewer")
        self.write("main/subagents/agent-b.jsonl", cut, agent=SECRET)  # repeats, and an unknown type
        rows, skipped = self.count()
        self.assertEqual({k: v["commands"] for k, v in rows.items()}, {"coordinator": 1, "reviewer": 1})
        self.assertEqual((rows["reviewer"]["cut"], rows["reviewer"]["cut runs"], skipped), (1, 1, 0))

    def test_output_holds_no_log_text(self):
        self.write("a.jsonl", [call(1, SECRET), result(1, SECRET, True, toolDenialKind=SECRET),
                               f'{{"tool_use" {SECRET}\n'], agent=SECRET)
        rows, skipped = self.count()
        self.assertEqual((list(rows), skipped), (["other"], 1))
        self.assertNotIn(SECRET, at.table(rows))

    def test_log_dirs_take_the_repo_and_its_worktrees_only(self):
        for d in ("C--x-lyra", "C--x-lyra--claude-worktrees-agent-1", "C--x-lyra-other", "C--x-else"):
            os.makedirs(os.path.join(self.config, "projects", d))
        self.assertEqual(sorted(os.path.basename(d) for d in at.log_dirs("C:/x/lyra", self.config)),
                         ["C--x-lyra", "C--x-lyra--claude-worktrees-agent-1"])


if __name__ == "__main__":
    unittest.main()
