"""Merge an agent PR the way .claude/README.md ("Review tiers and merging") says, then tidy up.

  merge.py N --sha REVIEWED [--allow-tier specified|design]
             [--check-merge-committer] [--check-merge-trees] [--dry-run]
  merge.py N --after-merge [--dry-run]

It refuses, listing every reason at once, unless:
  - the PR is open, against main, and not a draft;
  - every CI check on the head has passed and mergeStateStatus is CLEAN;
  - it is labelled `tier: mechanical` (or a tier named by --allow-tier, for a
    PR Ysanne has approved);
  - REVIEWED (the head the reviewer passed) is an ancestor of the head, and
    every commit since it is a merge: `git rev-list --no-merges <head>
    ^REVIEWED ^origin/main` prints nothing. Any commit it prints needs a
    re-review;
  - with --check-merge-committer, every merge commit since REVIEWED was
    committed by GitHub (`gh pr update-branch` or the web UI), not by hand;
  - with --check-merge-trees, every merge commit since REVIEWED has exactly
    the tree `git merge-tree --write-tree` gives for its parents, i.e. adds
    nothing beyond what git merges automatically (a conflict resolution or
    an extra edit fails, whoever committed it). Needs git 2.38 or later.
It warns, without refusing, when no reviewer review on the PR is on REVIEWED
or names it. The interaction re-check (.claude/README.md, "Keeping PRs
current") is a judgment, so it is not done here: do it, or decide to skip
it, first.

Then it merges with a merge commit pinned to the head it checked
(`gh pr merge N --merge --match-head-commit <head>`, so GitHub refuses if the
head moved meanwhile), and does the after-merge steps:
  - `gh pr update-branch` on every other open PR, reporting each result;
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


def gate_problems(pr, allow_tiers):
    """Everything decidable from the PR's JSON alone."""
    problems = []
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


def auto_merge_tree(p1, p2, root=None):
    out = subprocess.run(["git", "-C", root or repo_root(), "merge-tree", "--write-tree", p1, p2],
                         capture_output=True, text=True)
    if out.returncode == 1:
        return None  # conflict
    if out.returncode != 0:
        raise GhError(f"git merge-tree: {out.stderr.strip()} (needs git 2.38 or later)")
    return out.stdout.split("\n", 1)[0].strip()


def fetch_problems(n, head):
    """Fetch origin and the PR's head; a problem if the head isn't what GitHub reported."""
    git("fetch", "--quiet", "origin")
    git("fetch", "--quiet", "origin", f"refs/pull/{n}/head")
    fetched = git("rev-parse", "FETCH_HEAD")
    if fetched != head:
        return [f"head moved while checking: GitHub said {head[:10]}, fetch got {fetched[:10]}; run again"]
    return []


def history_problems(head, sha, main_ref, check_committer, check_trees, root=None):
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
    if check_committer:
        merges = git("log", "--merges", "--format=%h\t%cn\t%s", *since, root=root)
        by_hand = [m for m in merges.splitlines() if m.split("\t")[1] != "GitHub"]
        if by_hand:
            problems.append("merge commits since the reviewed SHA not committed by GitHub "
                            "(a hand-made merge needs a re-review):\n" +
                            "\n".join("  " + m.replace("\t", " ", 2) for m in by_hand))
    if check_trees:
        merges = []
        for line in git("log", "--merges", "--format=%h %T %P", *since, root=root).splitlines():
            short, tree, *parents = line.split()
            auto = auto_merge_tree(*parents, root=root) if len(parents) == 2 else None
            merges.append((short, len(parents), tree, auto))
        problems += merge_tree_problems(merges)
    return problems, reviewed


def update_others(n, dry_run):
    others = gh_json("pr", "list", "-R", REPO, "--state", "open", "--limit", "100",
                     "--json", "number,title,mergeStateStatus")
    others = [p for p in others if p["number"] != n]
    if not others:
        print("no other open PRs to update")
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
    ap.add_argument("--check-merge-committer", action="store_true",
                    help="require GitHub as committer of every merge commit since --sha")
    ap.add_argument("--check-merge-trees", action="store_true",
                    help="require every merge commit since --sha to equal the automatic merge of its parents")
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
        problems = gate_problems(pr, args.allow_tier)
        moved = fetch_problems(n, pr["headRefOid"])
        problems += moved
        reviewed = None
        if not moved:
            history, reviewed = history_problems(pr["headRefOid"], args.sha, "origin/main",
                                                 args.check_merge_committer, args.check_merge_trees)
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
    move_to_done(pr, args.dry_run)


if __name__ == "__main__":
    try:
        main()
    except GhError as e:
        sys.exit(f"merge.py: {e}")
