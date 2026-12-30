"""Tests for open_pr.py's parsing, validation and body layout (no network).

Run: python .claude/bin/test_open_pr.py
"""

import io
import json
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import open_pr as op  # noqa: E402

GOOD = """## Questions
- **Q1. Topic:** a question. *Lean: yes.*
- **Q2. Other:** another.
  continued, indented.

## Summary
Did a thing.

## Tier
design, because.

## Judgment calls
None.

## Testing
Ran it.
"""


def ok_feature(cmd):
    """run_ok for the tests that don't care how the PR is found: upstream origin/feature, one PR."""
    return PR_INFO if cmd[:3] == ["gh", "pr", "view"] else "origin/feature"


PR_INFO = json.dumps({"number": 7, "isCrossRepository": False, "state": "OPEN", "headRefName": "feature", "body": "x\n\nCloses #1\n\nfooter"})


def parse(text=GOOD):
    s = op.parse_sections(text)
    op.validate(s)
    return s


class Validation(unittest.TestCase):
    def rejects(self, text, needle):
        with self.assertRaises(op.Invalid) as cm:
            parse(text)
        self.assertIn(needle, str(cm.exception))

    def test_good(self):
        self.assertEqual(op.validate(parse()), "design")

    def test_none_questions(self):
        parse(GOOD.replace(GOOD.split("## Summary")[0], "## Questions\nNone.\n\n"))

    def test_heading_aliases(self):
        s = op.parse_sections(GOOD.replace("## Questions", "## Open questions for Ysanne")
                              .replace("## Tier", "## Proposed Tier").replace("## Judgment calls", "## Judgment Calls"))
        self.assertEqual(op.validate(s), "design")

    def test_missing_section(self):
        self.rejects(GOOD.replace("## Testing\nRan it.\n", ""), "## Testing")

    def test_empty_section(self):
        self.rejects(GOOD.replace("Did a thing.", ""), "## Summary")

    def test_unknown_and_duplicate_section(self):
        self.rejects(GOOD + "## Sumary\nx\n", "unknown section")
        self.rejects(GOOD + "## Testing\nx\n", "twice")

    def test_question_ids_increase_but_need_not_start_at_one(self):
        parse(GOOD.replace("Q1.", "Q3.").replace("Q2.", "Q5."))  # continues the issue's Q1-Q2
        self.rejects(GOOD.replace("Q2.", "Q1."), "after Q1")
        self.rejects(GOOD.replace("Q1.", "Q2."), "after Q2")

    def test_answered_label_and_cross_thread_bullet(self):
        q = ("- **#198 Q1. Blocking:** on the issue.\n- **Q4. Mine:** text.\n\n"
             "**Answered:**\n\n- **Q1** topic: yes ([comment](u))")
        parse(GOOD.replace(GOOD.split("## Summary")[0], "## Questions\n" + q + "\n\n"))

    def test_question_not_bold_or_malformed(self):
        self.rejects(GOOD.replace("- **Q1. Topic:**", "- Q1. Topic:"), "bold")
        self.rejects(GOOD.replace("- **Q1. Topic:**", "- **Q1 Topic:**"), "bold")
        self.rejects(GOOD.replace("- **Q1. Topic:**", "Q1. Topic:"), "expected 'None.'")

    def test_unindented_prose_after_bullet(self):
        self.rejects(GOOD.replace("  continued, indented.", "stray prose"), "stray prose")

    def test_bad_tier(self):
        self.rejects(GOOD.replace("design, because.", "big, because."), "Tier")

    def test_heading_in_code_fence_is_not_a_section(self):
        s = parse(GOOD.replace("Ran it.", "```\n## Nope\n```"))
        self.assertIn("## Nope", s["testing"])


class Body(unittest.TestCase):
    def test_layout(self):
        s = parse(GOOD + "\n## Ergonomics\nOdd.\n")
        b = op.build_body(s, "Opus", [], [198])
        self.assertTrue(b.startswith("<!-- reviewer-summary -->\n### Open questions for Ysanne\n\n- **Q1."))
        for want in ("\n\n### Reviewer's summary\n\n_awaiting review._\n<!-- /reviewer-summary -->\n\n## Summary\nDid a thing.",
                     "<summary>Implementer's write-up (Opus)</summary>\n\n### Proposed tier\n\ndesign, because.",
                     "### Ergonomics\n\nOdd.", "### Testing\n\nRan it.\n\n</details>\n\nRefs #198\n\n"):
            self.assertIn(want, b)
        self.assertNotIn("### Concerns", b)
        self.assertTrue(b.endswith("\U0001F916 Generated with [Claude Code](https://claude.com/claude-code)\n"))

    def test_closes_and_refs(self):
        b = op.build_body(parse(), "m", [1, 2], [3])
        self.assertIn("Closes #1\nCloses #2\nRefs #3\n", b)

    def test_update_keeps_reviewer_block(self):
        old = op.build_body(parse(), "m", [], [1], reviewer="- **What changed:** x")
        old = old.replace("- **Q1. Topic:** a question.", "- **Q1. Topic:** edited by coordinator.")
        questions, reviewer = op.existing_block(old)
        self.assertEqual(reviewer, "- **What changed:** x")
        new = op.build_body(parse(), "m", [], [1], questions, reviewer)
        self.assertIn("edited by coordinator.", new)
        self.assertIn("- **What changed:** x\n<!-- /reviewer-summary -->", new)


class UpdateMerge(unittest.TestCase):
    GITHUB = ("- **Q1. Floats:** corrected by the reviewer. *Lean: repr.* [raised](https://x/1)\n"
              "- **Q2. Reviewer's:** added in review.\n  continued.\n\n"
              "A stand-alone paragraph the coordinator wrote.\n\n"
              "**Answered:**\n\n- **Q9** old: yes ([comment](u))")
    FILE = ("- **Q1. Floats:** the implementer's original wording.\n"
            "- **Q3. New:** fresh.\n- **Q9. Old:** reasked.")

    def test_existing_ids_are_never_touched_by_default(self):
        out, added, replaced = op.merge_questions(self.GITHUB, self.FILE)
        self.assertIn("corrected by the reviewer. *Lean: repr.* [raised](https://x/1)", out)
        self.assertNotIn("original wording", out)       # #190-shaped: reviewer's Q1 survives
        self.assertNotIn("reasked", out)                # answered IDs are not reopened
        self.assertIn("added in review.\n  continued.\n\nA stand-alone paragraph", out)  # blanks kept
        self.assertTrue(out.endswith("**Answered:**\n\n- **Q9** old: yes ([comment](u))"))
        self.assertIn("- **Q3. New:** fresh.", out)
        self.assertEqual((added, replaced), (["Q3"], []))

    def test_replace_question_on_request_only(self):
        out, added, replaced = op.merge_questions(self.GITHUB, self.FILE, ["Q1"])
        self.assertIn("- **Q1. Floats:** the implementer's original wording.", out)
        self.assertNotIn("corrected by the reviewer", out)
        self.assertIn("added in review.", out)
        self.assertEqual((added, replaced), (["Q3"], ["Q1"]))

    def test_replace_question_must_be_in_file(self):
        with self.assertRaises(op.Invalid):
            op.merge_questions(self.GITHUB, self.FILE, ["Q7"])

    def test_replace_takes_the_bullets_second_paragraph_along(self):
        gh = "- **Q1. A:** first.\n\n  second paragraph.\n\nStand-alone note.\n- **Q2. B:** b."
        out, _, replaced = op.merge_questions(gh, "- **Q1. A:** new.", ["Q1"])
        self.assertEqual(replaced, ["Q1"])
        self.assertNotIn("second paragraph", out)
        self.assertIn("- **Q1. A:** new.\n\nStand-alone note.\n- **Q2. B:** b.", out)

    def test_replace_keeps_the_new_bullets_paragraph_break(self):
        # a blank line inside the file's bullet must survive, or the second paragraph
        # merges into the first on GitHub
        new = "- **Q1. A:** new.\n\n  new second.\n- **Q2. B:** b2."
        self.assertEqual(op.split_questions(new)[0]["Q1"], "- **Q1. A:** new.\n\n  new second.")
        out, _, _ = op.merge_questions("- **Q1. A:** old.\n\n  old second.\n- **Q2. B:** b.", new, ["Q1"])
        self.assertEqual(out, "- **Q1. A:** new.\n\n  new second.\n- **Q2. B:** b.")

    def test_replace_of_answered_or_absent_id_is_an_error(self):
        for key, needle in (("Q9", "answered"), ("Q5", "not an open question")):
            with self.assertRaises(op.Invalid) as cm:
                op.merge_questions(self.GITHUB, self.FILE + f"\n- **{key}. X:** y.", [key])
            self.assertIn(needle, str(cm.exception))

    def test_update_from_none(self):
        self.assertEqual(op.merge_questions("None.", "- **Q1. A:** b.")[0], "- **Q1. A:** b.")

    def test_a_new_question_replaces_a_none_line_with_a_remark(self):  # #408
        old = "None. The issue settled Q1.\n\n**Answered:**\n\n- **Q1** a: yes"
        self.assertEqual(op.merge_questions(old, "- **Q2. B:** c.")[0],
                         "- **Q2. B:** c.\n\n**Answered:**\n\n- **Q1** a: yes")
        self.assertEqual(op.merge_questions(old, "None.")[0], old)


class PushAndVerify(unittest.TestCase):
    """--update used to skip the push and report success with the remote behind (#268)."""

    def fake_run(self, remote_sha, calls):
        def run(cmd, stdin=None):
            calls.append(cmd)
            if cmd[:2] == ["git", "rev-parse"]:
                return "aaa111"
            if cmd[:2] == ["git", "ls-remote"]:
                return f"{remote_sha}\trefs/heads/feature" if remote_sha else ""
            return ""
        return run

    def test_pushes_then_checks_the_remote_head(self):
        from unittest import mock
        calls = []
        with mock.patch.object(op, "run", self.fake_run("aaa111", calls)):
            op.push_and_verify("feature")
        self.assertEqual(calls[0], ["git", "push", "-u", "origin", "feature"])
        self.assertIn(["git", "ls-remote", "origin", "refs/heads/feature"], calls)

    def test_remote_behind_or_missing_is_a_loud_failure(self):
        from unittest import mock
        for remote, needle in (("bbb222", "bbb222"), (None, "missing")):
            with mock.patch.object(op, "run", self.fake_run(remote, [])), \
                    self.assertRaises(SystemExit) as cm:
                op.push_and_verify("feature")
            self.assertIn("not local HEAD aaa111", str(cm.exception))
            self.assertIn(needle, str(cm.exception))

    def test_update_pushes_before_editing_the_pr(self):
        from unittest import mock
        calls = []
        base = self.fake_run("aaa111", calls)

        def run(cmd, stdin=None):
            if cmd[:3] == ["git", "branch", "--show-current"]:
                return "feature"
            if cmd[:3] == ["gh", "pr", "view"]:
                return PR_INFO if cmd[-1] == op.FIELDS else ""
            return base(cmd, stdin)

        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "_test_push_input.md")
        with open(path, "w", encoding="utf-8") as f:
            f.write(GOOD)
        try:
            with mock.patch.object(op, "run", run), \
                    mock.patch.object(op, "run_ok", ok_feature), \
                    mock.patch.object(sys, "argv", ["open_pr.py", path, "--update", "--model", "m",
                                                    "--refs", "1"]):
                op.main()
        finally:
            os.remove(path)
        kinds = [c[:2] for c in calls]
        self.assertLess(kinds.index(["git", "push"]), kinds.index(["gh", "pr"]))


class FindingThePr(unittest.TestCase):
    """--update must find (and push to) the PR whatever the local branch is called (#243)."""

    def update(self, argv, body="intro\n\nCloses #1\nCloses #2\nRefs #3\n\nfooter", upstream="origin/pr-branch",
               local="pr-branch", prs=None):
        """Run --update. `prs` maps a branch name (or "9") to its PR's JSON fields; default: pr-branch is PR 9."""
        from unittest import mock
        calls, edits = [], []
        prs = prs if prs is not None else {"pr-branch": {}, "9": {}}

        def run_ok(cmd):
            calls.append(cmd)
            if cmd[:2] == ["git", "rev-parse"]:
                return upstream
            if cmd[:3] == ["gh", "pr", "view"] and cmd[3] in prs:
                return json.dumps({"number": 9, "headRefName": "pr-branch", "body": body,
                                   "isCrossRepository": False, "state": "OPEN", **prs[cmd[3]]})
            return None

        def run(cmd, stdin=None):
            calls.append(cmd)
            if cmd[:3] == ["git", "branch", "--show-current"]:
                return local
            if cmd[:2] == ["git", "rev-parse"]:
                return "aaa111"
            if cmd[:2] == ["git", "ls-remote"]:
                return "aaa111\t" + cmd[-1]
            if cmd[:3] == ["gh", "pr", "edit"]:
                edits.append(stdin.decode("utf-8"))
            return "https://github.com/LyraLanguage/lyra/pull/9" if cmd[:3] == ["gh", "pr", "view"] else ""

        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "_test_find_input.md")
        with open(path, "w", encoding="utf-8") as f:
            f.write(GOOD)
        try:
            with mock.patch.object(op, "run", run), \
                    mock.patch.object(op, "run_ok", run_ok), \
                    mock.patch.object(sys, "argv", ["open_pr.py", path, "--update", "--model", "m"] + argv):
                op.main()
        finally:
            os.remove(path)
        return calls, edits

    def test_branch_name_mismatch_with_pr_pushes_to_pr_head(self):
        calls, edits = self.update(["--pr", "9"], local="worktree-agent-x")
        self.assertIn(["gh", "pr", "view", "9", "--json", op.FIELDS], calls)
        self.assertIn(["git", "push", "origin", "HEAD:refs/heads/pr-branch"], calls)
        self.assertNotIn("--force", sum(calls, []))
        self.assertIn(["git", "ls-remote", "origin", "refs/heads/pr-branch"], calls)
        self.assertEqual(len(edits), 1)

    def test_explicit_pr_wins_over_the_upstream(self):
        calls, _ = self.update(["--pr", "9"], local="worktree-agent-x")
        self.assertIn(["gh", "pr", "view", "9", "--json", op.FIELDS], calls)
        self.assertIn(["git", "push", "origin", "HEAD:refs/heads/pr-branch"], calls)

    def test_local_name_finds_its_own_pr(self):
        calls, _ = self.update([], local="worktree-agent-x", upstream=None, prs={"worktree-agent-x": {}})
        self.assertIn(["gh", "pr", "view", "worktree-agent-x", "--json", op.FIELDS], calls)

    def test_worktree_branch_without_pr_is_refused_and_names_the_pr_to_pass(self):
        with self.assertRaises(SystemExit) as cm:
            self.update([], local="worktree-agent-x")  # tracks origin/pr-branch, which has PR 9
        self.assertIn("rerun with --pr 9", str(cm.exception))

    def test_local_branch_name_is_tried_before_the_upstream(self):
        # `git checkout -b part2 origin/part1`: part2's own PR must win over part1's
        calls, edits = self.update([], local="part2", upstream="origin/part1",
                                   prs={"part1": {"headRefName": "part1", "number": 1},
                                        "part2": {"headRefName": "part2", "number": 2}})
        self.assertIn(["git", "push", "-u", "origin", "part2"], calls)
        self.assertNotIn(["git", "push", "origin", "HEAD:refs/heads/part1"], calls)

    def test_part2_without_a_pr_of_its_own_never_touches_part1s_pr(self):
        from unittest import mock
        pushed = []
        with mock.patch.object(op, "push_and_verify", lambda *a: pushed.append(a)), \
                self.assertRaises(SystemExit) as cm:
            self.update([], local="part2", upstream="origin/part1",
                        prs={"part1": {"headRefName": "part1", "number": 1}})
        self.assertEqual(pushed, [])
        self.assertIn("no PR for branch 'part2'", str(cm.exception))
        self.assertIn("--pr 1", str(cm.exception))
        self.assertIn("Nothing was pushed", str(cm.exception))

    def test_origin_main_upstream_falls_back_to_local_name_and_never_to_main(self):
        calls, _ = self.update([], local="feat", upstream="origin/main",
                               prs={"feat": {"headRefName": "feat"}, "main": {"headRefName": "main"}})
        self.assertNotIn(["gh", "pr", "view", "main", "--json", op.FIELDS], calls)
        self.assertIn(["git", "push", "-u", "origin", "feat"], calls)

    def test_no_pr_found_is_a_clean_error_before_any_push(self):
        with self.assertRaises(SystemExit) as cm:
            self.update([], prs={})
        self.assertIn("no PR for", str(cm.exception))

    def test_fork_pr_is_refused(self):
        with self.assertRaises(SystemExit) as cm:
            self.update(["--pr", "9"], prs={"9": {"isCrossRepository": True}})
        self.assertIn("from a fork", str(cm.exception))

    def test_merged_pr_is_refused_before_any_push(self):
        from unittest import mock
        pushed = []
        with mock.patch.object(op, "push_and_verify", lambda *a: pushed.append(a)), \
                self.assertRaises(SystemExit) as cm:
            self.update(["--pr", "9"], prs={"9": {"state": "MERGED"}})
        self.assertIn("is merged", str(cm.exception))
        self.assertEqual(pushed, [])

    def test_every_closing_keyword_is_kept(self):
        _, edits = self.update([], body="Fixes #4\nresolved #5\nCLOSES: #6\nRefs #7\n")
        self.assertIn("Closes #4\nCloses #5\nCloses #6\nRefs #7\n", edits[0])

    def test_dropped_lines_are_reported(self):
        from unittest import mock
        err = io.StringIO()
        with mock.patch.object(sys, "stderr", err):
            self.update(["--closes", "5"], body="Closes #1\nFixes #2\nRefs #3\n")
        self.assertIn("dropping the body's Closes #1, Closes #2, Refs #3", err.getvalue())

    def test_same_name_still_pushes_with_upstream_tracking(self):
        calls, _ = self.update([], local="pr-branch")
        self.assertIn(["git", "push", "-u", "origin", "pr-branch"], calls)

    def test_pr_only_with_update(self):
        from unittest import mock
        with mock.patch.object(sys, "argv", ["open_pr.py", "-", "--model", "m", "--title", "t",
                                              "--closes", "1", "--pr", "3"]), \
                mock.patch.object(sys, "stdin", mock.Mock(buffer=mock.Mock(read=lambda: GOOD.encode()))), \
                self.assertRaises(SystemExit) as cm:
            op.main()
        self.assertIn("--pr only applies with --update", str(cm.exception))

    def test_update_keeps_every_existing_closes_and_refs_line(self):
        _, edits = self.update([])
        self.assertIn("Closes #1\nCloses #2\nRefs #3\n", edits[0])

    def test_given_closes_replace_the_existing_ones(self):
        _, edits = self.update(["--closes", "5"])
        self.assertIn("</details>\n\nCloses #5\n\n", edits[0])
        self.assertNotIn("Closes #1", edits[0])

    def test_body_without_any_to_keep_asks_for_one_before_pushing(self):
        from unittest import mock
        with self.assertRaises(SystemExit) as cm:
            self.update([], body="no refs here")
        self.assertIn("Nothing was pushed", str(cm.exception))

    def test_head_refs(self):
        self.assertEqual(op.head_refs("a\nCloses #269\nCloses #270\nCloses #269\nRefs #4  \nSee Closes #9 x"),
                         ([269, 270], [4]))


class BoardFlag(unittest.TestCase):
    """--board goes through board.Board; its network calls are mocked."""

    def setUp(self):
        # guard: nothing in these tests may start a subprocess (gh, bot_token.py) or hit the network
        from unittest import mock
        guard = mock.patch("subprocess.run", side_effect=AssertionError("test reached a subprocess"))
        guard.start()
        self.addCleanup(guard.stop)

    def run_main(self, argv, calls=None, statuses=("Needs attention", "In progress"),
                 on_board=True, set_error=None, push=False):
        from unittest import mock
        fake = mock.Mock()
        fake.status_name.side_effect = lambda t: next(
            (n for n in statuses if n.lower() == t.lower()), None) or sys.exit("no such status")
        fake.set.return_value = "#7 on the board"
        fake.set.side_effect = set_error
        fake.find_item.return_value = "item" if on_board else None
        calls = [] if calls is None else calls

        def fake_run(cmd, stdin=None):
            calls.append(cmd)
            if cmd[:3] == ["git", "branch", "--show-current"]:
                return "feature"
            if cmd[:3] == ["gh", "pr", "view"] and cmd[-1] == op.FIELDS:
                return PR_INFO
            url = "https://github.com/LyraLanguage/lyra/pull/7"
            return url if cmd[:3] in (["gh", "pr", "create"], ["gh", "pr", "view"]) else ""

        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "_test_pr_input.md")
        with open(path, "w", encoding="utf-8") as f:
            f.write(GOOD)
        try:
            with mock.patch.object(op, "open_board", return_value=fake), \
                    mock.patch.object(op, "run", fake_run), \
                    mock.patch.object(op, "run_ok", ok_feature), \
                    mock.patch.object(sys, "argv", ["open_pr.py", path, "--model", "m", "--title", "t",
                                                    "--refs", "1"] + ([] if push else ["--no-push"]) + argv):
                op.main()
        finally:
            os.remove(path)
        return fake, calls

    def test_board_sets_in_progress_by_default(self):
        fake, calls = self.run_main(["--board"])
        fake.set.assert_called_once_with(7, status="In progress", lean=None)
        self.assertFalse([c for c in calls if "project" in c])  # no shelling out to gh project

    def test_board_status_and_lean_imply_board(self):
        fake, _ = self.run_main(["--board-status", "needs attention", "--lean", "ship it"])
        fake.set.assert_called_once_with(7, status="Needs attention", lean="ship it")

    def test_bad_status_stops_before_creating_the_pr(self):
        calls = []
        with self.assertRaises(SystemExit):
            self.run_main(["--board-status", "bogus"], calls)
        self.assertFalse([c for c in calls if c[:3] == ["gh", "pr", "create"]])

    def test_update_board_does_not_reset_status(self):
        fake, _ = self.run_main(["--update", "--board"])
        fake.set.assert_called_once_with(7, status=None, lean=None)

    def test_update_board_adds_a_missing_item_at_the_default_status(self):
        fake, _ = self.run_main(["--update", "--board"], on_board=False)
        fake.set.assert_called_once_with(7, status="In progress", lean=None)

    def test_board_set_failure_prints_the_full_board_py_command(self):
        import io
        from unittest import mock
        err = io.StringIO()
        with mock.patch.object(sys, "stderr", err):
            self.run_main(["--board", "--lean", "ship it"], set_error=RuntimeError("boom"))
        self.assertIn('board.py 7 --status "In progress" --lean "ship it"', err.getvalue())

    def test_update_board_explicit_status_wins(self):
        fake, _ = self.run_main(["--update", "--board-status", "In progress"])
        fake.set.assert_called_once_with(7, status="In progress", lean=None)

    def test_board_unreachable_is_a_clean_error_before_anything_is_created(self):
        from unittest import mock
        calls = []
        with mock.patch("lyra_github.refresh_token") as refresh, \
                mock.patch.dict(sys.modules, {"board": mock.Mock(Board=mock.Mock(side_effect=RuntimeError("offline")))}):
            with self.assertRaises(SystemExit) as cm:
                op.open_board()
        self.assertIn("open_pr: can't reach the board: offline", str(cm.exception))
        refresh.assert_called_once()  # the patched one, so no bot_token.py or network

    def test_new_pr_under_another_branch_name(self):
        from unittest import mock
        pushed, calls = [], []
        with mock.patch.object(op, "push_and_verify", lambda *a: pushed.append(a)):
            self.run_main(["--head", "nice-name"], calls, push=True)
        self.assertEqual(pushed, [("nice-name", "feature")])
        create = next(c for c in calls if c[:3] == ["gh", "pr", "create"])
        self.assertEqual(create[create.index("--head") + 1], "nice-name")

    def test_no_board_flag_leaves_board_alone(self):
        fake, _ = self.run_main([])
        fake.set.assert_not_called()


if __name__ == "__main__":
    unittest.main()
