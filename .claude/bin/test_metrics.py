"""Unit tests for metrics.py's counting rules (.claude/agents/custodian.md, "Tiering metrics").

No network: gh is replaced by canned JSON.
Run: python .claude/bin/test_metrics.py
"""

import contextlib
import io
import os
import sys
import unittest
from datetime import date

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from unittest import mock  # noqa: E402

import metrics  # noqa: E402
from lyra_github import REPO  # noqa: E402


def merged(number, login, *labels):
    return {"number": number, "mergedBy": {"login": login}, "labels": [{"name": n} for n in labels]}


def text(body):
    return {"body": body}


def commit(message, sha="0" * 40):
    return {"sha": sha, "commit": {"message": message}}


def xref(number, when, title="t", pr=True):
    issue = {"number": number, "title": title, **({"pull_request": {"url": "u"}} if pr else {})}
    return {"event": "cross-referenced", "created_at": when, "source": {"issue": issue}}


ROUND = text("**reviewer · #1 / PR #2** (round 1: abc)\n\nfindings")
ROUND2 = text("**reviewer · #1 / PR #2** (round 2: def)\r\n\r\nfindings")
RECHECK = text("**reviewer · #1 / PR #2** · interaction re-check against #3\n\nfine")
ESCALATED = text("**reviewer · #1 / PR #2** (round 3: fff) · reconsider the approach\n\n...")


class Tiers(unittest.TestCase):
    def test_groups_by_merger_and_tier(self):
        ysanne, bot, others = metrics.by_merger([
            merged(1, "au-to-pi-lot", "tier: design", "needs-attention"),
            merged(2, "app/lyra-agent-app", "tier: mechanical"),
            merged(3, "au-to-pi-lot"),
        ])
        self.assertEqual(ysanne, {"design": [1], "none": [3]})
        self.assertEqual(bot, {"mechanical": [2]})
        self.assertEqual(others, [])

    def test_anyone_else_is_an_anomaly_in_neither_group(self):
        ysanne, bot, others = metrics.by_merger([
            merged(4, "somebody", "tier: mechanical"), {"number": 5, "mergedBy": None, "labels": []}])
        self.assertEqual((ysanne, bot), ({}, {}))
        self.assertEqual(others, [(4, "somebody"), (5, "(unknown)")])
        out = "\n".join(metrics.merge_report([merged(4, "somebody")], []))
        self.assertIn("ANOMALY", out)
        self.assertIn("#4 by somebody", out)
        self.assertIn("Merged by Ysanne: 0", out)
        self.assertIn("Merged by the bot: 0", out)

    def test_closed_unmerged_counted_separately(self):
        out = metrics.merge_report([], [{"number": 8}, {"number": 9}])
        self.assertIn("Closed unmerged: 2 (#8, #9)", out)


class Rounds(unittest.TestCase):
    def test_recheck_is_not_a_round(self):
        self.assertEqual(metrics.rounds_of([ROUND, RECHECK, ROUND2]), (2, 0))

    def test_only_reviewer_reviews_count(self):
        others = [text("**implementer · #1** reply"), text("LGTM"), text(""), {"body": None}]
        self.assertEqual(metrics.rounds_of(others + [ROUND]), (1, 0))

    def test_escalation_is_read_from_the_first_line_only(self):
        mention = text("**reviewer · #1 / PR #2** (round 2: a)\n\nno need to reconsider the approach")
        self.assertEqual(metrics.rounds_of([mention, ESCALATED]), (2, 1))

    def test_recheck_phrase_later_in_the_body_still_counts(self):
        later = text("**reviewer · #1 / PR #2** (round 1: a)\n\nsee the interaction re-check")
        self.assertEqual(metrics.rounds_of([later]), (1, 0))

    def test_report(self):
        reviews = {1: [ROUND], 2: [ROUND, ROUND2, ESCALATED], 3: [], 4: [RECHECK],
                   5: [ROUND, ROUND2], 6: [ROUND]}
        out = "\n".join(metrics.round_report([1, 2, 3, 4], [5, 6], reviews))
        closed, open_ = out.split("Open now")
        self.assertIn("2 reviewed (#1, #2)", closed)  # 3 and 4 have no reviewer round
        self.assertIn("median 2, max 3", closed)
        self.assertIn("three rounds or more: #2 (3)", closed)
        self.assertIn("approach): 1 (#2)", closed)
        self.assertIn("currently looping (two rounds or more): #5 (2)", open_)
        self.assertNotIn("#6 (", open_)

    def test_half_median_and_empty_window(self):
        out = "\n".join(metrics.round_report([1, 2], [], {1: [ROUND], 2: [ROUND, ROUND2]}))
        self.assertIn("median 1.5, max 2", out)
        empty = "\n".join(metrics.round_report([], [], {}))
        self.assertNotIn("median", empty)
        self.assertIn("three rounds or more: none", empty)


class Disputes(unittest.TestCase):
    def test_counts(self):
        review = text("**reviewer · #1 / PR #2** (round 2: a)\r\n\r\n- **Withdrawn** round 1 B1: ok\r\n"
                      "- **Upheld** round 1 B2: no\r\n- **Upheld** round 1 B3: no\r\n"
                      "- **Answered** round 1 N1: yes\r\nprose about - **Withdrawn** findings")
        reply = text("**implementer · #1 / PR #2** · reply\n\n- **B2** (a.c leaks): **For Ysanne as Q4.** [q](u)\n"
                     "- **B3** (b.c): **Fixed in `abc`**")
        self.assertEqual(metrics.disputes_of([review], [reply]), (1, 2, 1))

    def test_other_authors_are_ignored(self):
        quoted = "- **Upheld** round 1 B1\n- **B1** (x): **For Ysanne as Q1.**"
        self.assertEqual(metrics.disputes_of([text(quoted)], [text(quoted)]), (0, 0, 0))

    def test_report_lists_prs(self):
        review = text("**reviewer · x** (round 2: a)\n- **Upheld** round 1 B1: no\n- **Upheld** round 1 B2: no")
        out = metrics.dispute_report([1, 2], {1: [review], 2: []}, {1: [], 2: []})
        self.assertIn("Upheld: 2 (#1 x2)", out)
        self.assertIn("Withdrawn: 0", out)


class Churn(unittest.TestCase):
    def test_counts(self):
        commits = [commit("Merge branch 'main' into x"), commit("Merge pull request #1"),
                   commit("Fix\n\nMerge branch in the body"), commit("Merge branch 'main'")]
        self.assertEqual(metrics.churn_of(commits, [ROUND, RECHECK]), (2, 1))

    def test_report_totals_and_max(self):
        commits = {1: [commit("Merge branch a")] * 3, 2: [commit("Merge branch a")], 3: []}
        out = metrics.churn_report([1, 2, 3], commits, {1: [], 2: [RECHECK], 3: []})
        self.assertIn('"Merge branch" commits: 4 (#1 x3, #2); max 3 (#1)', out)
        self.assertIn("Interaction re-checks: 1 (#2); max 1 (#2)", out)


class FollowUps(unittest.TestCase):
    def run_report(self, timeline, commits):
        pages = {f"repos/{REPO}/issues/10/timeline": timeline,
                 f"repos/{REPO}/commits?sha=main&since=2026-12-15T00:00:00Z&until=2026-12-20T23:59:59Z": commits,
                 f"repos/{REPO}/commits/abcdef1234/pulls": [{"number": 10}]}
        with mock.patch.object(metrics, "gh_json", return_value=[{"number": 10}]) as gh, \
                mock.patch.object(metrics, "api_list", side_effect=pages.__getitem__):
            out = "\n".join(metrics.follow_up_report(date(2026, 12, 15), date(2026, 12, 20)))
        args = gh.call_args[0]
        self.assertIn("merged:2026-10-21..2026-12-20", args)  # 60 days back from --to
        self.assertEqual(args[args.index("--label") + 1], "tier: mechanical")
        return out

    def test_cross_references_in_the_window(self):
        out = self.run_report([xref(11, "2026-12-15T00:00:00Z", "fix it"), xref(12, "2026-12-14T23:59:59Z"),
                               xref(13, "2026-12-21T00:00:00Z"), xref(14, "2026-12-20T23:00:00Z", pr=False),
                               {"event": "labeled", "created_at": "2026-12-16T00:00:00Z"}], [])
        self.assertIn("#10 <- PR #11: fix it", out)
        self.assertIn("#10 <- issue #14", out)
        self.assertNotIn("#12", out)
        self.assertNotIn("#13", out)

    def test_reverts(self):
        out = self.run_report([], [
            commit('Revert "x"\n\nThis reverts commit abcdef1234.', "1234567" + "0" * 33),
            commit("Mention revert mid-line", "7654321" + "0" * 33)])
        self.assertIn('1234567 Revert "x" (reverts a commit of #10)', out)
        self.assertNotIn("7654321", out)

    def test_unknown_reverted_commit_does_not_stop_the_report(self):
        def api_list(path):
            if path.endswith("/pulls"):
                raise metrics.GhError("No commit found for SHA")
            return [commit("Revert it\n\nThis reverts commit abcdef1234.", "1234567" + "0" * 33)] \
                if "/commits?" in path else []

        with mock.patch.object(metrics, "gh_json", return_value=[]), \
                mock.patch.object(metrics, "api_list", api_list):
            out = "\n".join(metrics.follow_up_report(date(2026, 12, 15), date(2026, 12, 20)))
        self.assertIn("1234567 Revert it (can't look up abcdef1", out)


class Report(unittest.TestCase):
    def test_searches_and_sections(self):
        searches = []

        def gh_json(*args):
            state = args[args.index("--state") + 1]
            search = args[args.index("--search") + 1] if "--search" in args else None
            searches.append((state, search))
            if "--label" in args:
                return []
            if state == "merged":
                return [merged(2, "au-to-pi-lot", "tier: design")]
            if state == "open":
                return [{"number": 5}]
            return [{"number": 3}] if "unmerged" in search else [{"number": 3}, {"number": 2}]

        def api_list(path):
            return [ROUND, ROUND2] if path.endswith("/reviews") else []

        with mock.patch.object(metrics, "gh_json", gh_json), mock.patch.object(metrics, "api_list", api_list):
            out = metrics.report(date(2026, 12, 15), date(2026, 12, 20))
        window = "2026-12-15..2026-12-20"
        self.assertEqual(searches[:4], [("merged", f"merged:{window}"), ("closed", f"closed:{window} is:unmerged"),
                                        ("closed", f"closed:{window}"), ("open", None)])
        for part in ("Tiering metrics, 2026-12-15 to 2026-12-20", "design: 1 (#2)", "Closed unmerged: 1 (#3)",
                     "2 reviewed (#2, #3)", "looping (two rounds or more): #5 (2)", "Update churn (1 merged PRs)",
                     "Revert commits on main"):
            self.assertIn(part, out)

    def test_limit_warning(self):
        err = io.StringIO()
        with mock.patch.object(metrics, "LIMIT", 1), mock.patch.object(metrics, "gh_json", return_value=[{"number": 1}]), \
                contextlib.redirect_stderr(err):
            metrics.pr_list("open", None, "number")
        self.assertIn("incomplete", err.getvalue())


class Args(unittest.TestCase):
    def test_window(self):
        a = metrics.parse_args(["--from", "2026-12-15", "--to", "2026-12-20"])
        self.assertEqual((a.start, a.end), (date(2026, 12, 15), date(2026, 12, 20)))
        self.assertGreaterEqual(metrics.parse_args(["--from", "2026-12-15"]).end, date(2026, 12, 15))

    def test_bad_input(self):
        for argv in ([], ["--from", "yesterday"], ["--from", "2026-12-15", "--to", "2026-12-14"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit, msg=argv):
                metrics.parse_args(argv)


if __name__ == "__main__":
    unittest.main()
