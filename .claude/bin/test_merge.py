"""Unit tests for merge.py's decision logic and lyra_github.parse_since.

No network and no git: they exercise the pure functions only.
Run: python .claude/bin/test_merge.py
"""

import os
import sys
import unittest
from datetime import datetime, timedelta, timezone

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lyra_github import parse_since  # noqa: E402
from merge import ci_problems, gate_problems, merge_tree_problems, origin_matches, review_warning, tier_problems  # noqa: E402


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
        self.assertEqual(tier_problems(labels("tier: mechanical", "needs-review"), []), [])

    def test_no_tier_refused_even_with_allow(self):
        self.assertTrue(tier_problems(labels("needs-review"), []))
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
        for state in ("BEHIND", "BLOCKED", "DIRTY", "UNKNOWN", "UNSTABLE", "HAS_HOOKS", "DRAFT"):
            p = gate_problems(pr(mergeStateStatus=state), [])
            self.assertEqual(len(p), 1, state)
            self.assertIn(state, p[0])
        self.assertIn("update-branch", gate_problems(pr(mergeStateStatus="BEHIND"), [])[0])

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

    def test_review_naming_sha(self):
        r = [{"body": "**reviewer · #175 / PR #186**, round 2\nReviewed head: `f68197f`", "commit_id": "9023146100"}]
        self.assertIsNone(review_warning(r, self.SHA))

    def test_no_matching_review_warns_with_reviewed_shas(self):
        r = [{"body": "**reviewer · x**", "commit_id": "1761d79b35aa", "submitted_at": "2026-12-09T01:00:00Z"},
             {"body": "unrelated comment f68197f", "commit_id": self.SHA}]
        w = review_warning(r, self.SHA)
        self.assertIn("1761d79b35", w)
        self.assertIn("f68197f53d", w)

    def test_no_reviews(self):
        self.assertIn("none", review_warning([], self.SHA))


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
