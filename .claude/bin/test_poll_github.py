"""Unit tests for poll_github.py's merge and merge-queue events. No network.

Run: python .claude/bin/test_poll_github.py
"""

import os
import sys
import unittest
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import poll_github  # noqa: E402

SINCE = poll_github.parse_ts("2026-12-28T10:00:00Z")
AFTER, BEFORE = "2026-12-28T10:05:00Z", "2026-12-28T09:00:00Z"


def open_pr(*removals):
    return {"number": 7, "title": "T", "url": "u7", "timelineItems": {"nodes": [
        {"id": f"E{i}", "createdAt": at, "reason": reason} for i, (at, reason) in enumerate(removals)]}}


def queue(*prs):
    return {"repository": {"pullRequests": {"nodes": list(prs)}}}


class QueueDrops(unittest.TestCase):
    def drops(self, *prs):
        with mock.patch.object(poll_github, "graphql", return_value=queue(*prs)):
            return list(poll_github.queue_drops("o/r", SINCE))

    def test_drop_is_reported_with_its_reason(self):
        self.assertEqual(self.drops(open_pr((AFTER, "failed_checks"))),
                         [("mq:E0", AFTER, "[#7 PR dropped from the merge queue: failed_checks] T u7")])

    def test_missing_reason(self):
        self.assertIn("no reason given", self.drops(open_pr((AFTER, None)))[0][2])

    def test_merge_old_drop_and_never_queued_are_silent(self):
        self.assertEqual(self.drops(open_pr((AFTER, "merged")), open_pr((BEFORE, "failed_checks")), open_pr()), [])


class Closures(unittest.TestCase):
    def lines(self, closer, merged, is_pr=True):
        item = {"id": 1, "number": 5, "title": "T", "html_url": "u5", "created_at": BEFORE, "closed_at": AFTER,
                "user": {"login": "lyra-agent-app[bot]", "type": "Bot"}}
        if is_pr:
            item["pull_request"] = {"merged_at": AFTER if merged else None}

        def api(path):
            if path == "repos/o/r/issues/5":
                return {"closed_by": closer}
            return [item] if path.startswith("repos/o/r/issues?") else []

        with mock.patch.object(poll_github, "gh_api", side_effect=api), \
                mock.patch.object(poll_github, "graphql", return_value=queue()):
            return [line for _, _, line in poll_github.collect("o/r", "ysanne", SINCE)]

    def test_owner_merge_has_no_prefix(self):
        self.assertEqual(self.lines({"login": "ysanne", "type": "User"}, True),
                         ["[#5 PR merged] by ysanne: T u5"])

    def test_bot_merge_is_reported_and_marked(self):
        self.assertEqual(self.lines({"login": "lyra-agent-app[bot]", "type": "Bot"}, True),
                         ["[bot] [#5 PR merged] by lyra-agent-app[bot]: T u5"])

    def test_other_bot_closures_are_silent(self):
        bot = {"login": "lyra-agent-app[bot]", "type": "Bot"}
        self.assertEqual(self.lines(bot, False), [])
        self.assertEqual(self.lines(bot, False, is_pr=False), [])


if __name__ == "__main__":
    unittest.main()
