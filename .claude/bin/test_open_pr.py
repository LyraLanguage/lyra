"""Tests for open_pr.py's parsing, validation and body layout (no network).

Run: python .claude/bin/test_open_pr.py
"""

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
    def test_update_keeps_reviewers_and_answered_and_adds_new(self):
        github = ("- **Q2. Reviewer's:** added in review.\n- **Q3. Mine:** old text.\n"
                  "  continued.\n\n**Answered:**\n\n- **Q1** first: yes ([comment](u))")
        file = "- **Q1. First:** reasked.\n- **Q3. Mine:** new text.\n- **Q4. New:** fresh."
        out = op.merge_questions(github, file)
        self.assertIn("added in review.", out)           # reviewer's question kept
        self.assertIn("- **Q3. Mine:** new text.", out)  # replaced by ID
        self.assertNotIn("old text", out)
        self.assertNotIn("continued.", out)              # replaced entry took its continuation
        self.assertIn("- **Q4. New:** fresh.", out)
        self.assertIn("**Answered:**\n\n- **Q1** first: yes", out)
        self.assertNotIn("reasked", out)                 # answered IDs are not reopened

    def test_update_from_none(self):
        self.assertEqual(op.merge_questions("None.", "- **Q1. A:** b."), "- **Q1. A:** b.")


if __name__ == "__main__":
    unittest.main()
