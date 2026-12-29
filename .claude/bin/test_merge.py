"""Unit tests for merge.py's decision logic and lyra_github.parse_since.

No network. The History tests run git in a throwaway repo (skipped without git).
Run: python .claude/bin/test_merge.py
"""

import contextlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from unittest import mock  # noqa: E402

import merge  # noqa: E402
from lyra_github import GhError, parse_since  # noqa: E402
from merge import (MergeTreeUnsupported, ci_problems, gate_problems, history_problems,  # noqa: E402
                   merge_tree_problems, merge_tree_result, origin_matches, review_warning, tier_problems)


def run_(name, conclusion="SUCCESS", status="COMPLETED"):
    return {"__typename": "CheckRun", "name": name, "conclusion": conclusion, "status": status}


def ctx(context, state):
    return {"__typename": "StatusContext", "context": context, "state": state}


def labels(*names):
    return [{"name": n} for n in names]


def pr(**over):
    base = {"state": "OPEN", "isDraft": False, "baseRefName": "main", "mergeStateStatus": "CLEAN",
            "statusCheckRollup": [run_("Linux"), run_("Windows")], "labels": labels("tier: mechanical")}
    base.update(over)
    return base


class CI(unittest.TestCase):
    def test_empty_rollup_refused(self):
        self.assertEqual(ci_problems([]), ["no CI checks reported on the head yet"])
        self.assertTrue(ci_problems(None))

    def test_all_success_passes(self):
        self.assertEqual(ci_problems([run_("a"), run_("b"), ctx("c", "SUCCESS")]), [])

    def test_pending_checkrun_refused(self):
        p = ci_problems([run_("a"), run_("b", conclusion="", status="IN_PROGRESS")])
        self.assertEqual(len(p), 1)
        self.assertIn("b=IN_PROGRESS", p[0])

    def test_queued_checkrun_without_conclusion_key(self):
        p = ci_problems([{"name": "q", "status": "QUEUED"}])
        self.assertIn("q=QUEUED", p[0])

    def test_pending_status_context_refused(self):
        p = ci_problems([run_("a"), ctx("legacy", "PENDING")])
        self.assertIn("legacy=PENDING", p[0])

    def test_one_failure_among_successes(self):
        p = ci_problems([run_("a"), run_("b", "FAILURE"), run_("c")])
        self.assertEqual(len(p), 1)
        self.assertIn("b=FAILURE", p[0])
        self.assertNotIn("a=", p[0])

    def test_neutral_and_skipped_are_green(self):
        self.assertEqual(ci_problems([run_("a", "NEUTRAL"), run_("b", "SKIPPED"), run_("c")]), [])

    def test_other_conclusions_refused(self):
        for bad in ("CANCELLED", "TIMED_OUT", "ACTION_REQUIRED", "STALE", "STARTUP_FAILURE"):
            self.assertTrue(ci_problems([run_("a", bad)]), bad)
        self.assertTrue(ci_problems([ctx("x", "ERROR")]))


class Tier(unittest.TestCase):
    def test_mechanical_passes(self):
        self.assertEqual(tier_problems(labels("tier: mechanical", "needs-attention"), []), [])

    def test_no_tier_refused_even_with_allow(self):
        self.assertTrue(tier_problems(labels("needs-attention"), []))
        self.assertTrue(tier_problems(labels(), ["specified", "design"]))

    def test_mixed_tiers_refused_without_flag(self):
        self.assertTrue(tier_problems(labels("tier: mechanical", "tier: design"), []))

    def test_mixed_tiers_pass_with_flag(self):
        self.assertEqual(tier_problems(labels("tier: mechanical", "tier: design"), ["design"]), [])

    def test_specified_and_design_refused_without_flag(self):
        self.assertTrue(tier_problems(labels("tier: specified"), []))
        self.assertTrue(tier_problems(labels("tier: design"), []))

    def test_allow_tier_scope_is_exact(self):
        self.assertTrue(tier_problems(labels("tier: specified"), ["design"]))
        self.assertTrue(tier_problems(labels("tier: design"), ["specified"]))
        self.assertEqual(tier_problems(labels("tier: specified"), ["specified"]), [])
        self.assertEqual(tier_problems(labels("tier: design"), ["specified", "design"]), [])


class UnderReview(unittest.TestCase):
    def test_label_refused(self):
        p = gate_problems(pr(labels=labels("tier: mechanical", "under-review")), [])
        self.assertEqual(len(p), 1)
        self.assertIn("under-review", p[0])

    def test_override_passes(self):
        p = pr(labels=labels("tier: mechanical", "under-review"))
        self.assertEqual(gate_problems(p, [], ignore_under_review=True), [])

    def test_ready_to_merge_label_is_fine(self):
        self.assertEqual(gate_problems(pr(labels=labels("tier: mechanical", "ready-to-merge")), []), [])

    def test_labels_dropped_after_merge(self):
        p = dict(pr(), number=7, labels=labels("tier: mechanical", "under-review", "ready-to-merge"))
        with mock.patch.object(merge, "gh") as g:
            merge.drop_review_labels(p, dry_run=False)
        args = g.call_args[0]
        self.assertEqual(args[:2], ("pr", "edit"))
        self.assertEqual([a for i, a in enumerate(args) if i and args[i - 1] == "--remove-label"],
                         ["under-review", "ready-to-merge"])

    def test_label_failure_is_reported_not_raised(self):
        p = dict(pr(), number=7, labels=labels("under-review"))
        with mock.patch.object(merge, "gh", side_effect=GhError("gh pr edit: boom")):
            with mock.patch("builtins.print") as pr_:
                merge.drop_review_labels(p, dry_run=False)
        self.assertIn("NOT removed", pr_.call_args[0][0])

    def test_no_labels_no_call(self):
        with mock.patch.object(merge, "gh") as g:
            merge.drop_review_labels(dict(pr(), number=7), dry_run=False)
        g.assert_not_called()


def listed(number, fork=False, *names, queued=False):
    return {"number": number, "headRefOid": f"head{number}", "isCrossRepository": fork,
            "isInMergeQueue": queued, "labels": {"nodes": labels(*names)}}


class Others(unittest.TestCase):
    """What --after-merge and the check before queueing say about other PRs."""

    def said(self, call, prs, files, conflicts=(), merged=()):
        """Run `call` with `prs` open and `files` {PR: paths}; return (what it printed, its result)."""
        def tree(main_ref, head, root=None):
            return None if head in conflicts else "tree"

        def api_list(path):
            n = int(path.split("/")[-2])
            return [f if isinstance(f, dict) else {"filename": f} for f in files[n]]

        answer = {"repository": {"pullRequests": {"nodes": prs}}}
        with mock.patch.object(merge, "graphql", return_value=answer), \
                mock.patch.object(merge, "gh") as gh, \
                mock.patch.object(merge, "git", return_value="base"), \
                mock.patch.object(merge, "merged_since", return_value=list(merged)), \
                mock.patch.object(merge, "auto_merge_tree", side_effect=tree), \
                mock.patch.object(merge, "api_list", side_effect=api_list), \
                mock.patch("builtins.print") as printed:
            result = call(1)
        gh.assert_not_called()  # it changes no PR
        return "\n".join(c.args[0] for c in printed.call_args_list), result

    def after(self, *args, **kw):
        return self.said(merge.report_after_merge, *args, **kw)[0]

    def before(self, *args, ok=(), **kw):
        return self.said(lambda n: merge.overlap_problems(n, "reviewed", ok), *args, **kw)

    def test_conflicts_and_overlaps_are_named_once(self):
        out = self.after([listed(4), listed(3), listed(2)],
                        {1: ["a.c", "b.c"], 2: ["a.c"], 3: ["b.c", "a.c"], 4: ["z.c"]}, conflicts=["head2"])
        self.assertIn("conflicts with main in #2: start an integrator", out)
        self.assertIn("  #3: a.c, b.c", out)
        self.assertNotIn("  #2", out)
        self.assertNotIn("#4", out)

    def test_a_rename_overlaps_with_an_edit_of_the_old_path(self):
        out = self.after([listed(2)],
                        {1: [{"filename": "new.c", "previous_filename": "old.c"}], 2: ["old.c"]})
        self.assertIn("  #2: old.c", out)

    def test_fork_pr_is_only_listed_as_skipped(self):
        out = self.after([listed(2, True)], {1: ["a.c"], 2: ["a.c"]}, conflicts=["head2"])
        self.assertEqual(out, "#2 skipped (fork PR: Ysanne's)\n"
                              "no other open PR conflicts with main or shares files with this one")

    def test_long_overlap_is_shortened(self):
        paths = [f"{i}.c" for i in range(8)]
        out = self.after([listed(2)], {1: paths, 2: paths})
        self.assertIn("4.c and 3 more", out)
        self.assertNotIn("5.c", out)

    def test_queueing_is_refused_for_a_ready_queued_or_just_merged_overlap(self):
        files = {n: ["a.c"] for n in range(1, 5)}
        prs = [listed(1), listed(2, False, "ready-to-merge"), listed(3, queued=True), listed(4)]
        out, problems = self.before(prs, files, merged=[("9", ["a.c"])])
        self.assertEqual([p.split(" changes")[0] for p in problems],
                         ["#9 (merged since the review)", "#2 (ready-to-merge)", "#3 (in the queue)"])
        self.assertIn("--overlap-ok 2", problems[1])
        self.assertEqual(out, "note: #4 (open) changes the same files: a.c")  # can't merge yet

        _, problems = self.before(prs, files, merged=[("9", ["a.c"])], ok=["9", "3"])
        self.assertEqual(len(problems), 1)
        self.assertIn("#2", problems[0])

    def test_a_queued_fork_pr_counts_before_queueing(self):
        _, problems = self.before([listed(2, True, queued=True)], {1: ["a.c"], 2: ["a.c"]})
        self.assertIn("#2 (in the queue)", problems[0])

    def test_queueing_is_silent_without_an_overlap(self):
        self.assertEqual(self.before([listed(2, queued=True)], {1: ["a.c"], 2: ["b.c"]}), ("", []))


    def test_architecture_alone_is_noted_and_not_refused(self):
        prs, arch = [listed(2, queued=True), listed(3, queued=True)], "ARCHITECTURE.md"
        files = {1: [arch, "a.c"], 2: [arch], 3: [arch, "a.c"]}
        out, problems = self.before(prs, files, merged=[("9", [arch])])
        self.assertEqual(out.count("note:"), 2)
        self.assertEqual([p[:2] for p in problems], ["#3"])
        self.assertNotIn("#2", self.after(prs, files))


class Main(unittest.TestCase):
    """The whole command, with git, GitHub and the board replaced."""

    def run_main(self, *argv, tier="mechanical", state="OPEN", overlap=()):
        info = pr(id="PR_1", number=1, title="T", url="u", headRefOid="abc", state=state,
                  labels=labels(f"tier: {tier}"), closingIssuesReferences=[])
        answers = {merge.QUEUE_STATE: {"node": {"isMergeQueueEnabled": True, "isInMergeQueue": False}},
                   merge.OPEN_PRS: {"repository": {"pullRequests": {"nodes": [listed(n, queued=True) for n in overlap]}}}}
        self.calls = []

        def note(name, result=None):
            return lambda *a, **kw: (self.calls.append(name), result)[1]

        patches = dict(gh_json=lambda *a: info, graphql=lambda q, **kw: answers[q], enqueue=note("enqueue", 1),
                       refresh_token=note("token"), setup_stdout=note("stdout"), check_origin=note("origin"),
                       git=note("git", ""), fetch_problems=lambda *a: [], history_problems=lambda *a, **kw: ([], "abc"),
                       merged_since=lambda *a, **kw: [], changed_files=lambda n: {"a.c"}, api_list=lambda path: [],
                       auto_merge_tree=lambda *a, **kw: "tree", move_to_done=note("board"),
                       report_after_merge=note("report"))
        with mock.patch.multiple(merge, **patches), mock.patch.object(sys, "argv", ["merge.py", "1", *argv]), \
                contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(out):
            try:
                merge.main()
                status = 0
            except SystemExit as e:
                status = e.code
        return status, out.getvalue()

    def test_mechanical_pr_is_queued(self):
        self.assertEqual(self.run_main("--sha", "abc")[0], 0)
        self.assertIn("enqueue", self.calls)

    def test_dry_run_passes_a_pr_that_waits_for_ysanne_and_a_real_run_refuses_it(self):
        for tier in ("specified", "design"):
            status, out = self.run_main("--sha", "abc", "--dry-run", tier=tier)
            self.assertEqual(status, 0, out)
            self.assertIn("waits only for Ysanne", out)
            self.assertNotIn("enqueue", self.calls)
            status, out = self.run_main("--sha", "abc", tier=tier)
            self.assertEqual(status, 1)
            self.assertIn("--allow-tier", out)
            self.assertNotIn("enqueue", self.calls)

    def test_overlap_refuses_until_settled(self):
        for extra in ((), ("--dry-run",)):
            status, out = self.run_main("--sha", "abc", *extra, overlap=[2])
            self.assertEqual(status, 1)
            self.assertIn("--overlap-ok 2", out)
            self.assertNotIn("enqueue", self.calls)
        self.assertEqual(self.run_main("--sha", "abc", "--overlap-ok", "#2", overlap=[2])[0], 0)
        self.assertIn("enqueue", self.calls)

    def test_after_merge_names_affected_prs_before_the_board(self):
        self.assertEqual(self.run_main("--after-merge", state="MERGED")[0], 0)
        self.assertEqual(self.calls[-2:], ["report", "board"])
        self.assertNotIn("enqueue", self.calls)


class Queue(unittest.TestCase):
    def test_states(self):
        def problems(enabled, queued):
            return merge.queue_problems({"isMergeQueueEnabled": enabled, "isInMergeQueue": queued})
        self.assertEqual(problems(True, False), [])
        self.assertIn("already in the merge queue", problems(True, True)[0])
        self.assertIn("no merge queue", problems(False, False)[0])

    def test_enqueue_is_pinned_to_the_checked_head(self):
        answer = {"enqueuePullRequest": {"mergeQueueEntry": {"position": 2}}}
        with mock.patch.object(merge, "graphql", return_value=answer) as g:
            self.assertEqual(merge.enqueue({"id": "PR_x", "headRefOid": "abc"}), 2)
        self.assertIn("expectedHeadOid: $head", g.call_args.args[0])
        self.assertEqual(g.call_args.kwargs, {"id": "PR_x", "head": "abc"})


class Gate(unittest.TestCase):
    def test_clean_mechanical_pr_passes(self):
        self.assertEqual(gate_problems(pr(), []), [])

    def test_draft_refused(self):
        self.assertEqual(gate_problems(pr(isDraft=True), []), ["PR is a draft"])

    def test_closed_and_merged_refused(self):
        self.assertTrue(gate_problems(pr(state="CLOSED"), []))
        merged = gate_problems(pr(state="MERGED"), [])
        self.assertIn("--after-merge", merged[0])

    def test_wrong_base_refused(self):
        p = gate_problems(pr(baseRefName="number-literals-175"), [])
        self.assertEqual(p, ["PR is against number-literals-175, not main"])

    def test_non_clean_merge_states_refused(self):
        for state in ("BLOCKED", "DIRTY", "UNKNOWN", "UNSTABLE", "HAS_HOOKS", "DRAFT"):
            p = gate_problems(pr(mergeStateStatus=state), [])
            self.assertEqual(len(p), 1, state)
            self.assertIn("conflicts with main" if state == "DIRTY" else state, p[0])

    def test_behind_main_passes(self):
        self.assertEqual(gate_problems(pr(mergeStateStatus="BEHIND"), []), [])

    def test_reasons_are_all_listed(self):
        p = gate_problems(pr(isDraft=True, mergeStateStatus="BLOCKED", statusCheckRollup=[],
                             labels=labels()), [])
        self.assertEqual(len(p), 4)


class MergeTrees(unittest.TestCase):
    def test_automatic_merges_pass(self):
        self.assertEqual(merge_tree_problems([("a1", 2, "t1", "t1"), ("b2", 2, "t2", "t2")]), [])
        self.assertEqual(merge_tree_problems([]), [])

    def test_changed_tree_refused(self):
        p = merge_tree_problems([("a1", 2, "t1", "t1"), ("b2", 2, "t2", "tX")])
        self.assertEqual(len(p), 1)
        self.assertIn("b2", p[0])
        self.assertNotIn("a1", p[0])

    def test_conflict_refused(self):
        self.assertIn("conflict", merge_tree_problems([("c3", 2, "t3", None)])[0])

    def test_octopus_refused(self):
        self.assertIn("3-parent", merge_tree_problems([("d4", 3, "t4", None)])[0])


class Reviews(unittest.TestCase):
    SHA = "f68197f53de0f8f860b6505d3fab0beef33085c7"

    def test_review_on_sha(self):
        r = [{"body": "**reviewer · #175 / PR #186**\n...", "commit_id": self.SHA}]
        self.assertIsNone(review_warning(r, self.SHA))

    def test_review_naming_sha_in_header(self):
        r = [{"body": "**reviewer · #175 / PR #186**, round 2, head `f68197f`\nbody", "commit_id": "9023146100"}]
        self.assertIsNone(review_warning(r, self.SHA))

    def test_round_header_forms_name_sha(self):
        # The header forms agents/reviewer.md ("Rounds") prescribes, round 1 included.
        for header in ("**reviewer · #175 / PR #186** (round 1: f68197f)",
                       "**reviewer · #175 / PR #186** (round 2 since Ysanne's reply: f68197f53de0)",
                       "**reviewer · #175 / PR #186** (round 2 again: f68197f)",
                       "**reviewer · #175 / PR #186** (round 2 again since Ysanne's reply: f68197f)",
                       "**reviewer · #175 / PR #186** (round 3: f68197f) · reconsider the approach"):
            r = [{"body": header + "\n- **Withdrawn** round 2 B1: see 76f8abf", "commit_id": "9023146100"}]
            self.assertIsNone(review_warning(r, self.SHA), header)

    def test_sha_mentioned_below_header_does_not_count(self):
        r = [{"body": "**reviewer · #175 / PR #186**, round 2, head `76f8abf`\n"
                      "The bug came in with f68197f, see below.", "commit_id": "9023146100"}]
        self.assertIsNotNone(review_warning(r, self.SHA))

    def test_other_sha_in_header_does_not_count(self):
        r = [{"body": "**reviewer · #175 / PR #186**, head `76f8abf`", "commit_id": "9023146100"}]
        self.assertIsNotNone(review_warning(r, self.SHA))

    def test_no_matching_review_warns_with_reviewed_shas(self):
        r = [{"body": "**reviewer · x**", "commit_id": "1761d79b35aa", "submitted_at": "2026-12-09T01:00:00Z"},
             {"body": "unrelated comment f68197f", "commit_id": self.SHA}]
        w = review_warning(r, self.SHA)
        self.assertIn("1761d79b35", w)
        self.assertIn("f68197f53d", w)

    def test_no_reviews(self):
        self.assertIn("none", review_warning([], self.SHA))


def have_merge_tree():
    if not shutil.which("git"):
        return False
    with tempfile.TemporaryDirectory() as d:
        subprocess.run(["git", "init", "-q", d], check=True)
        # Unsupported option: usage error 129. Supported: fails on the bad revs with 128.
        out = subprocess.run(["git", "-C", d, "merge-tree", "--write-tree", "HEAD", "HEAD"], capture_output=True)
        return b"usage" not in out.stderr.lower()


@unittest.skipUnless(shutil.which("git"), "git not on PATH")
class History(unittest.TestCase):
    """history_problems against a throwaway repo: main, and a PR branch reviewed at `reviewed`.

    main:  base -- m1                     (m1 lands on main after the review)
    pr:    base -- p1 = reviewed -- ...   (what each test adds after the review)
    """

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.root = self._tmp.name
        self.env = dict(os.environ, GIT_AUTHOR_NAME="Tester", GIT_AUTHOR_EMAIL="t@example.com",
                        GIT_COMMITTER_NAME="Tester", GIT_COMMITTER_EMAIL="t@example.com")
        self.env.pop("GIT_CONFIG_COUNT", None)
        self.g("init", "-q", "-b", "main")
        self.g("config", "commit.gpgsign", "false")
        self.commit("a.txt", "one\ntwo\nthree\n", "base")
        self.g("checkout", "-q", "-b", "pr")
        self.reviewed = self.commit("b.txt", "pr work\n", "p1")
        self.g("checkout", "-q", "main")
        self.commit("c.txt", "main work\n", "m1")
        self.g("checkout", "-q", "pr")

    def tearDown(self):
        self._tmp.cleanup()

    def g(self, *args, env=None):
        out = subprocess.run(["git", "-C", self.root, *args], capture_output=True, text=True, env=env or self.env)
        if out.returncode != 0 and args[0] != "merge":
            raise AssertionError(f"git {' '.join(args)}: {out.stderr}")
        return out.stdout.strip()

    def commit(self, path, text, msg, env=None):
        with open(os.path.join(self.root, path), "w", newline="\n") as f:
            f.write(text)
        self.g("add", path)
        self.g("commit", "-q", "-m", msg, env=env)
        return self.g("rev-parse", "HEAD")

    def merge_main(self, env=None):
        self.g("merge", "-q", "--no-edit", "main", env=env)
        return self.g("rev-parse", "HEAD")

    def check(self, sha=None, trees=False):
        # trees=False by default so the non-tree tests also run on git < 2.38.
        return history_problems(self.g("rev-parse", "HEAD"), sha or self.reviewed, "main",
                                check_trees=trees, root=self.root)[0]

    def test_nothing_since_review(self):
        self.assertEqual(self.check(), [])

    def test_merged_since_names_the_prs_that_share_files(self):
        self.g("checkout", "-q", "main")
        base = self.g("rev-parse", "HEAD")
        self.g("checkout", "-q", "-b", "other")
        self.commit("é.txt", "x\n", "one")
        self.g("mv", "a.txt", "renamed.txt")
        self.g("commit", "-q", "-m", "two")
        self.g("checkout", "-q", "main")
        self.g("merge", "-q", "--no-ff", "-m", "Merge pull request #7 from LyraLanguage/other-12", "other")
        direct = self.commit("c.txt", "more\n", "no PR named")

        def since(*paths):
            return merge.merged_since(base, "main", set(paths), root=self.root)
        self.assertEqual(since("a.txt", "é.txt", "z.txt"), [("7", ["a.txt", "é.txt"])])  # a.txt: the old name
        self.assertEqual([p for _, p in since("c.txt")], [["c.txt"]])
        self.assertTrue(direct.startswith(since("c.txt")[0][0]))
        self.assertEqual(since("z.txt"), [])

    def test_clean_merge_of_main_passes(self):
        self.merge_main()
        self.assertEqual(self.check(), [])

    def test_commit_after_review_refused(self):
        self.commit("b.txt", "pr work, changed\n", "sneaky edit")
        p = self.check()
        self.assertEqual(len(p), 1)
        self.assertIn("commits other than merges", p[0])
        self.assertIn("sneaky edit", p[0])

    def test_commit_after_review_hidden_behind_a_merge_refused(self):
        self.commit("b.txt", "pr work, changed\n", "sneaky edit")
        self.merge_main()
        self.assertIn("sneaky edit", self.check()[0])

    def test_commits_already_on_main_are_not_counted(self):
        self.merge_main()
        self.g("checkout", "-q", "main")
        self.commit("d.txt", "more main\n", "m2")
        self.g("checkout", "-q", "pr")
        self.merge_main()
        self.assertEqual(self.check(), [])

    def test_sha_not_an_ancestor_refused(self):
        self.g("checkout", "-q", "-b", "side", self.reviewed)
        other = self.commit("e.txt", "elsewhere\n", "side")
        self.g("checkout", "-q", "pr")
        p = self.check(sha=other)
        self.assertEqual(len(p), 1)
        self.assertIn("not an ancestor", p[0])

    def test_unknown_sha_refused(self):
        self.assertIn("not a commit", self.check(sha="0123456789abcdef")[0])

    def test_trees_on_by_default(self):
        self.assertEqual(history_problems.__defaults__[0], True)

    def test_old_git_refuses_loudly(self):
        # Simulate git < 2.38: even with nothing since the review, the check must not pass silently.
        def unsupported(*args, **kwargs):
            raise MergeTreeUnsupported(merge.OLD_GIT.format(detail="usage: git merge-tree"))
        with mock.patch.object(merge, "auto_merge_tree", unsupported):
            p = self.check(trees=True)
        self.assertEqual(len(p), 1)
        self.assertIn("2.38", p[0])
        self.assertIn("--no-check-merge-trees", p[0])

    @unittest.skipUnless(have_merge_tree(), "git merge-tree --write-tree needs git 2.38")
    def test_trees_pass_clean_merge(self):
        self.merge_main()
        self.assertEqual(self.check(trees=True), [])

    @unittest.skipUnless(have_merge_tree(), "git merge-tree --write-tree needs git 2.38")
    def test_trees_pass_clean_merge_made_by_hand(self):
        # #201's case: a merge an agent ran itself, committed as itself, with the automatic tree.
        self.merge_main(env=dict(self.env, GIT_COMMITTER_NAME="lyra-agent-app[bot]"))
        self.assertEqual(self.check(trees=True), [])

    @unittest.skipUnless(have_merge_tree(), "git merge-tree --write-tree needs git 2.38")
    def test_trees_refuse_merge_with_extra_edit(self):
        self.g("merge", "-q", "--no-commit", "--no-ff", "main")
        with open(os.path.join(self.root, "b.txt"), "w", newline="\n") as f:
            f.write("edited inside the merge\n")
        self.g("add", "b.txt")
        self.g("commit", "-q", "--no-edit")
        self.assertEqual(self.check(), [])  # the no-merges check alone can't see it
        p = self.check(trees=True)
        self.assertEqual(len(p), 1)
        self.assertIn("tree differs", p[0])

    @unittest.skipUnless(have_merge_tree(), "git merge-tree --write-tree needs git 2.38")
    def test_trees_refuse_hand_resolved_conflict(self):
        self.g("checkout", "-q", "main")
        self.commit("a.txt", "one\nTWO from main\nthree\n", "m2")
        self.g("checkout", "-q", "pr")
        self.commit("a.txt", "one\nTWO from pr\nthree\n", "p2")
        self.reviewed = self.g("rev-parse", "HEAD")
        self.g("merge", "-q", "--no-edit", "main")  # conflicts
        with open(os.path.join(self.root, "a.txt"), "w", newline="\n") as f:
            f.write("one\nTWO resolved\nthree\n")
        self.g("add", "a.txt")
        self.g("commit", "-q", "--no-edit")
        self.assertIn("conflict", self.check(trees=True)[0])


class MergeTreeResult(unittest.TestCase):
    def test_tree(self):
        self.assertEqual(merge_tree_result(0, "abc123\n", ""), "abc123")

    def test_conflict(self):
        self.assertIsNone(merge_tree_result(1, "abc123\nCONFLICT ...\n", ""))

    def test_old_git_usage_error_is_unsupported(self):
        with self.assertRaises(MergeTreeUnsupported) as cm:
            merge_tree_result(129, "", "error: unknown option `write-tree'\nusage: git merge-tree <base> <b1> <b2>\n")
        self.assertIn("upgrade git to 2.38", str(cm.exception))
        self.assertIn("--no-check-merge-trees", str(cm.exception))

    def test_other_failure_raises(self):
        with self.assertRaises(GhError):
            merge_tree_result(128, "", "fatal: not a valid object name")


class Origin(unittest.TestCase):
    def test_matches(self):
        for url in ("https://github.com/LyraLanguage/lyra.git", "https://github.com/LyraLanguage/lyra",
                    "git@github.com:LyraLanguage/lyra.git", "https://github.com/lyralanguage/Lyra/"):
            self.assertTrue(origin_matches(url, "LyraLanguage/lyra"), url)

    def test_mismatches(self):
        for url in ("https://github.com/someone/lyra.git", "https://github.com/LyraLanguage/lyra-fork",
                    "https://gitlab.com/LyraLanguage/lyra.git", "/home/me/lyra"):
            self.assertFalse(origin_matches(url, "LyraLanguage/lyra"), url)


class ParseSince(unittest.TestCase):
    def near(self, dt, delta):
        expected = datetime.now(timezone.utc) - delta
        self.assertLess(abs((dt - expected).total_seconds()), 5)

    def test_units(self):
        self.near(parse_since("90m"), timedelta(minutes=90))
        self.near(parse_since("6h"), timedelta(hours=6))
        self.near(parse_since("2d"), timedelta(days=2))
        self.near(parse_since("1w"), timedelta(weeks=1))

    def test_case_and_whitespace(self):
        self.near(parse_since(" 6H "), timedelta(hours=6))
        self.near(parse_since("2D"), timedelta(days=2))

    def test_iso_with_zone(self):
        self.assertEqual(parse_since("2026-12-09T08:00:00Z"), datetime(2026, 12, 9, 8, tzinfo=timezone.utc))
        self.assertEqual(parse_since("2026-12-09T10:00:00+02:00"), datetime(2026, 12, 9, 8, tzinfo=timezone.utc))

    def test_iso_without_zone_is_utc(self):
        self.assertEqual(parse_since("2026-12-09T08:00"), datetime(2026, 12, 9, 8, tzinfo=timezone.utc))
        self.assertEqual(parse_since("2026-12-09"), datetime(2026, 12, 9, tzinfo=timezone.utc))

    def test_rejects(self):
        for bad in ("yesterday", "", "6", "h", "-6h", "6x", "1.5h", "2026-13-01"):
            with self.assertRaises(ValueError, msg=bad):
                parse_since(bad)


if __name__ == "__main__":
    unittest.main()
