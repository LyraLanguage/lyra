"""Merge an agent PR the way .claude/README.md ("Review tiers and merging") says, then tidy up.

  merge.py N --sha REVIEWED [--allow-tier specified|design]
             [--no-check-merge-trees] [--ignore-under-review] [--dry-run]
  merge.py N --after-merge [--dry-run]

It refuses, listing every reason at once, unless:
  - the PR is open, against main, and not a draft;
  - every CI check on the head has passed and mergeStateStatus is CLEAN;
  - it is labelled `tier: mechanical` (or a tier named by --allow-tier, for a
    PR Ysanne has approved);
  - it does not carry the `under-review` label, which a reviewer sets while a
    review is running (--ignore-under-review overrides, for a review that died
    without clearing it);
  - REVIEWED (the head the reviewer passed) is an ancestor of the head, and
    every commit since it is a merge: `git rev-list --no-merges <head>
    ^REVIEWED ^origin/main` prints nothing. Any commit it prints needs a
    re-review;
  - every merge commit since REVIEWED has exactly the tree `git merge-tree
    --write-tree` gives for its parents, i.e. adds nothing beyond what git
    merges automatically: a conflict resolution or an extra edit fails,
    whoever committed it (#198 Q3). This needs git 2.38 or later; an older
    git is a refusal, never a silent pass. --no-check-merge-trees skips it,
    with a warning: only for a merge someone has reviewed by other means.
It warns, without refusing, when no reviewer review on the PR is on REVIEWED
or names it. The interaction re-check (.claude/README.md, "Keeping PRs
current") is a judgment, so it is not done here: do it, or decide to skip
it, first.

Then it merges with a merge commit pinned to the head it checked
(`gh pr merge N --merge --match-head-commit <head>`, so GitHub refuses if the
head moved meanwhile), and does the after-merge steps:
  - `gh pr update-branch` on every other open PR, reporting each result, then
    naming the PRs with conflicts, which need an integrator (fork PRs aren't
    named);
  - removes the `under-review` and `ready-to-merge` labels from the PR;
  - moves the PR's board item to Done (adding it if missing), and the items
    of the issues it closes, where they're on the board.

--after-merge does only those after-merge steps, for a PR already merged by
someone else (Ysanne). --dry-run checks everything and prints the plan
without changing anything.

git runs in the clone this script lives in (whatever the cwd), whose
`origin` must be LYRA_REPO on GitHub.
"""

import argparse
import re
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from board import Board
from lyra_github import GhError, REPO, api_list, gh, gh_json, refresh_token, repo_root, run, setup_stdout

GREEN = {"SUCCESS", "NEUTRAL", "SKIPPED"}
UNDER_REVIEW = "under-review"
STALE_AFTER_MERGE = ("under-review", "ready-to-merge")
TIERS = ("mechanical", "specified", "design")
PR_FIELDS = ("number,title,url,state,isDraft,baseRefName,headRefOid,mergeStateStatus,"
             "labels,statusCheckRollup,closingIssuesReferences")
HEX = re.compile(r"\b[0-9a-f]{7,40}\b")


# ---- pure checks: PR JSON in, problems out (test_merge.py) ----

def ci_problems(rollup):
    if not rollup:
        return ["no CI checks reported on the head yet"]
    bad = []
    for c in rollup:
        name = c.get("name") or c.get("context") or "?"
        # CheckRun: conclusion is "" until it finishes, then status says why.
        # StatusContext: state.
        result = c.get("conclusion") or c.get("state") or c.get("status") or "?"
        if result not in GREEN:
            bad.append(f"{name}={result}")
    return [f"CI not all green: {', '.join(bad)}"] if bad else []


def tier_problems(labels, allow_tiers):
    tiers = [lab["name"][len("tier: "):] for lab in labels if lab["name"].startswith("tier: ")]
    if not tiers:
        return ["PR has no `tier: ...` label"]
    if not set(tiers) <= {"mechanical", *allow_tiers}:
        return [f"PR is labelled tier: {', '.join(tiers)}; only `tier: mechanical` merges without "
                "Ysanne (pass --allow-tier once she has approved it)"]
    return []


def review_label_problems(labels):
    if any(lab["name"] == UNDER_REVIEW for lab in labels):
        return [f"PR carries the `{UNDER_REVIEW}` label: a review is still running (or died without "
                "clearing it; check the PR's comments, then pass --ignore-under-review)"]
    return []


def gate_problems(pr, allow_tiers, ignore_under_review=False):
    """Everything decidable from the PR's JSON alone."""
    problems = []
    if not ignore_under_review:
        problems += review_label_problems(pr["labels"])
    if pr["state"] != "OPEN":
        problems.append(f"PR is {pr['state'].lower()}, not open" +
                        (" (use --after-merge for the after-merge steps)" if pr["state"] == "MERGED" else ""))
    if pr["isDraft"]:
        problems.append("PR is a draft")
    if pr["baseRefName"] != "main":
        problems.append(f"PR is against {pr['baseRefName']}, not main")
    problems += ci_problems(pr["statusCheckRollup"])
    if pr["mergeStateStatus"] != "CLEAN":
        problems.append(f"mergeStateStatus is {pr['mergeStateStatus']}, not CLEAN"
                        + (" (run `gh pr update-branch`, then wait for CI)" if pr["mergeStateStatus"] == "BEHIND" else ""))
    return problems + tier_problems(pr["labels"], allow_tiers)


def merge_tree_problems(merges):
    """`merges` is [(short sha, parent count, its tree, automatic tree or None on conflict)]."""
    bad = []
    for sha, parents, tree, auto in merges:
        if parents != 2:
            bad.append(f"  {sha}: {parents}-parent merge, can't be re-merged to compare")
        elif auto is None:
            bad.append(f"  {sha}: its parents conflict, so it holds a hand resolution")
        elif auto != tree:
            bad.append(f"  {sha}: tree differs from the automatic merge of its parents")
    if not bad:
        return []
    return ["merge commits since the reviewed SHA that add more than an automatic merge "
            "(they need a re-review):\n" + "\n".join(bad)]


def review_warning(reviews, sha):
    """None if a reviewer review is on `sha` or names it in its header; otherwise a warning.

    A review counts if it starts `**reviewer ·` and either GitHub recorded it on
    `sha` (commit_id) or its first line, the header, names a prefix of `sha`.
    A SHA mentioned further down the body doesn't count.
    """
    mine = [r for r in reviews if (r.get("body") or "").startswith("**reviewer ·")]
    for r in mine:
        header = r["body"].split("\n", 1)[0]
        if r.get("commit_id") == sha or any(sha.startswith(h) for h in HEX.findall(header)):
            return None
    seen = ", ".join(f"{(r.get('commit_id') or '?')[:10]} ({(r.get('submitted_at') or '?')[:10]})" for r in mine)
    return (f"warning: no `**reviewer ·` review on this PR is on {sha[:10]} or names it in its header; "
            f"reviewed commits: {seen or 'none'}. Check --sha is the head the reviewer passed.")


# ---- git and gh ----
# The git helpers take `root`, the repository to run in (default: this
# script's clone), so test_merge.py can point them at a throwaway repo.

def git(*args, check=True, root=None):
    return run(["git", "-C", root or repo_root(), *args], check=check).rstrip()


def git_ok(*args, root=None):
    return subprocess.run(["git", "-C", root or repo_root(), *args], capture_output=True).returncode == 0


class MergeTreeUnsupported(Exception):
    pass


OLD_GIT = ("this git can't run `git merge-tree --write-tree` ({detail}), so the merge-tree check "
           "can't run: upgrade git to 2.38 or later, or pass --no-check-merge-trees")


def merge_tree_result(returncode, stdout, stderr):
    """The tree `git merge-tree --write-tree` printed, None on a conflict.

    Raises MergeTreeUnsupported when git doesn't know --write-tree (before
    2.38 it is a usage error, exit 129), and GhError on any other failure.
    """
    if returncode == 0:
        return stdout.split("\n", 1)[0].strip()
    if returncode == 1:
        return None  # conflict
    if returncode == 129 or "usage: git merge-tree" in stderr:
        raise MergeTreeUnsupported(OLD_GIT.format(detail=stderr.strip().splitlines()[0] if stderr.strip() else f"exit {returncode}"))
    raise GhError(f"git merge-tree --write-tree: {stderr.strip() or f'exit {returncode}'}")


def auto_merge_tree(p1, p2, root=None):
    out = subprocess.run(["git", "-C", root or repo_root(), "merge-tree", "--write-tree", p1, p2],
                         capture_output=True, text=True)
    return merge_tree_result(out.returncode, out.stdout, out.stderr)


def fetch_problems(n, head):
    """Fetch origin and the PR's head; a problem if the head isn't what GitHub reported."""
    git("fetch", "--quiet", "origin")
    git("fetch", "--quiet", "origin", f"refs/pull/{n}/head")
    fetched = git("rev-parse", "FETCH_HEAD")
    if fetched != head:
        return [f"head moved while checking: GitHub said {head[:10]}, fetch got {fetched[:10]}; run again"]
    return []


def history_problems(head, sha, main_ref, check_trees=True, root=None):
    """Check the commits between the reviewed SHA and the head; return (problems, full reviewed SHA)."""
    reviewed = git("rev-parse", "--verify", "--quiet", f"{sha}^{{commit}}", check=False, root=root)
    if not reviewed:
        return [f"--sha {sha} is not a commit in this repo (after fetching the PR)"], None
    if not git_ok("merge-base", "--is-ancestor", reviewed, head, root=root):
        return [f"--sha {reviewed[:10]} is not an ancestor of the head {head[:10]}: wrong SHA, "
                "or the branch was rewritten since the review"], reviewed
    since = (head, f"^{reviewed}", f"^{main_ref}")
    problems = []
    extra = git("log", "--no-merges", "--format=  %h %an: %s", *since, root=root)
    if extra:
        problems.append("commits other than merges since the reviewed SHA (they need a re-review):\n" + extra)
    if check_trees:
        try:
            auto_merge_tree(head, head, root=root)  # probe, so an old git refuses even with no merges
            merges = []
            for line in git("log", "--merges", "--format=%h %T %P", *since, root=root).splitlines():
                short, tree, *parents = line.split()
                auto = auto_merge_tree(*parents, root=root) if len(parents) == 2 else None
                merges.append((short, len(parents), tree, auto))
            problems += merge_tree_problems(merges)
        except MergeTreeUnsupported as e:
            problems.append(str(e))
    return problems, reviewed


def update_others(n, dry_run):
    others = gh_json("pr", "list", "-R", REPO, "--state", "open", "--limit", "100",
                     "--json", "number,title,mergeStateStatus,isCrossRepository")
    others = [p for p in others if p["number"] != n]
    if not others:
        print("no other open PRs to update")
    conflicted = []
    for p in sorted(others, key=lambda p: p["number"]):
        if dry_run:
            print(f"would update-branch #{p['number']} ({p['mergeStateStatus']}): {p['title']}")
            continue
        try:
            out = gh("pr", "update-branch", str(p["number"]), "-R", REPO).strip()
            print(f"#{p['number']} updated: {out.splitlines()[-1] if out else 'ok'}")
        except GhError as e:
            msg = str(e).split(": ", 1)[-1].replace("\n", " ")
            print(f"#{p['number']} NOT updated: {msg}")
            # A fork PR is Ysanne's, so no agent is named for it.
            if "conflict" in msg.lower() and not p["isCrossRepository"]:
                conflicted.append(f"#{p['number']}")
    if conflicted:
        print(f"conflicts in {', '.join(conflicted)}: start an integrator for each "
              "(or message its implementer, if still running)")


def drop_review_labels(pr, dry_run):
    present = [lab["name"] for lab in pr["labels"] if lab["name"] in STALE_AFTER_MERGE]
    if not present:
        return
    if dry_run:
        print(f"would remove label(s) {', '.join(present)} from #{pr['number']}")
        return
    try:
        gh("pr", "edit", str(pr["number"]), "-R", REPO, *[a for n in present for a in ("--remove-label", n)])
    except GhError as e:  # the merge already happened: don't skip the board step
        msg = str(e).split(": ", 1)[-1].replace("\n", " ")
        print(f"#{pr['number']} labels {', '.join(present)} NOT removed: {msg}")
        return
    print(f"removed label(s) {', '.join(present)} from #{pr['number']}")


def move_to_done(pr, dry_run):
    issues = [i["number"] for i in pr["closingIssuesReferences"]]
    if dry_run:
        print(f"would set board Status=Done on PR #{pr['number']} (adding it if missing)"
              + (f" and on issue(s) {', '.join(f'#{i}' for i in issues)} if on the board" if issues else ""))
        return
    board = Board()
    print("board: " + board.set(pr["number"], status="Done"))
    for i in issues:
        line = board.set(i, status="Done", only_if_present=True)
        print("board: " + (line or f"#{i} is not on the board, left off"))


def origin_matches(url, repo):
    """True if remote `url` is GitHub's `repo` (https or ssh, with or without .git)."""
    m = re.search(r"github\.com[:/]+([^/]+/[^/]+?)(?:\.git)?/?$", url.strip())
    return bool(m) and m.group(1).lower() == repo.lower()


def check_origin():
    url = git("remote", "get-url", "origin")
    if not origin_matches(url, REPO):
        sys.exit(f"merge.py: origin of {repo_root()} is {url}, not {REPO} on GitHub")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("number", type=int, help="PR number")
    ap.add_argument("--sha", help="the head SHA the reviewer passed")
    ap.add_argument("--allow-tier", action="append", default=[], choices=TIERS[1:],
                    help="also merge this tier (only once Ysanne has approved the PR); repeatable")
    ap.add_argument("--no-check-merge-trees", dest="check_merge_trees", action="store_false",
                    help="skip checking that every merge since --sha equals the automatic merge of its "
                         "parents (warns loudly; only when the merges were reviewed some other way)")
    ap.add_argument("--ignore-under-review", action="store_true",
                    help="merge even though the PR carries the `under-review` label (a review that died "
                         "without clearing it)")
    ap.add_argument("--after-merge", action="store_true",
                    help="the PR is already merged: only update other PRs and the board")
    ap.add_argument("--dry-run", action="store_true", help="check and print the plan; change nothing")
    args = ap.parse_args()
    setup_stdout()
    if args.after_merge == bool(args.sha):
        ap.error("give --sha (to merge) or --after-merge (already merged), not both or neither")

    refresh_token()
    pr = gh_json("pr", "view", str(args.number), "-R", REPO, "--json", PR_FIELDS)
    n = pr["number"]
    if args.after_merge:
        if pr["state"] != "MERGED":
            sys.exit(f"merge.py: #{n} is {pr['state'].lower()}, not merged; --after-merge is for merged PRs")
    else:
        check_origin()
        if not args.check_merge_trees:
            print("WARNING: --no-check-merge-trees: merge commits since the reviewed SHA are NOT checked. "
                  "A hand-resolved conflict or an edit inside a merge would go in unreviewed.", file=sys.stderr)
        problems = gate_problems(pr, args.allow_tier, args.ignore_under_review)
        moved = fetch_problems(n, pr["headRefOid"])
        problems += moved
        reviewed = None
        if not moved:
            history, reviewed = history_problems(pr["headRefOid"], args.sha, "origin/main",
                                                 check_trees=args.check_merge_trees)
            problems += history
        if reviewed:
            warning = review_warning(api_list(f"repos/{REPO}/pulls/{n}/reviews"), reviewed)
            if warning:
                print(warning, file=sys.stderr)
        if problems:
            print(f"merge.py: refusing to merge #{n} ({pr['title']}):", file=sys.stderr)
            for p in problems:
                print(f"- {p}", file=sys.stderr)
            sys.exit(1)
        head = pr["headRefOid"]
        if args.dry_run:
            print(f"checks pass; would merge #{n} pinned to head {head}")
        else:
            gh("pr", "merge", str(n), "-R", REPO, "--merge", "--match-head-commit", head)
            print(f"merged #{n} at head {head}: {pr['url']}")
    update_others(n, args.dry_run)
    drop_review_labels(pr, args.dry_run)
    move_to_done(pr, args.dry_run)


if __name__ == "__main__":
    try:
        main()
    except GhError as e:
        sys.exit(f"merge.py: {e}")
