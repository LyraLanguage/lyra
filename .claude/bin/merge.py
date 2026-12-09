"""Merge an agent PR the way .claude/README.md ("Review tiers and merging") says, then tidy up.

  merge.py N --sha REVIEWED [--allow-tier specified|design] [--check-merge-committer] [--dry-run]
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
    committed by GitHub (`gh pr update-branch` or the web UI), not by hand.
    A hand-resolved conflict could otherwise slip in unreviewed.
The interaction re-check (.claude/README.md, "Keeping PRs current") is a
judgment, so it is not done here: do it, or decide to skip it, first.

Then it merges with a merge commit pinned to the head it checked
(`gh pr merge N --merge --match-head-commit <head>`, so GitHub refuses if the
head moved meanwhile), and does the after-merge steps:
  - `gh pr update-branch` on every other open PR, reporting each result;
  - moves the PR's board item to Done (adding it if missing), and the items
    of the issues it closes, where they're on the board.

--after-merge does only those after-merge steps, for a PR already merged by
someone else (Ysanne). --dry-run checks everything and prints the plan
without changing anything.
"""

import argparse
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from board import Board
from lyra_github import GhError, REPO, gh, gh_json, refresh_token, run, setup_stdout

GREEN = {"SUCCESS", "NEUTRAL", "SKIPPED"}
TIERS = ("mechanical", "specified", "design")
PR_FIELDS = ("number,title,url,state,isDraft,baseRefName,headRefOid,mergeStateStatus,"
             "labels,statusCheckRollup,closingIssuesReferences")


def git(*args, check=True):
    return run(["git", *args], check=check).rstrip()


def ci_problems(rollup):
    if not rollup:
        return ["no CI checks reported on the head yet"]
    bad = []
    for c in rollup:
        name = c.get("name") or c.get("context") or "?"
        result = c.get("conclusion") or c.get("state") or c.get("status") or "?"
        if result not in GREEN:
            bad.append(f"{name}={result}")
    return [f"CI not all green: {', '.join(bad)}"] if bad else []


def history_problems(n, head, sha, check_committer):
    """Check the commits between the reviewed SHA and the head with local git."""
    git("fetch", "--quiet", "origin")
    git("fetch", "--quiet", "origin", f"refs/pull/{n}/head")
    fetched = git("rev-parse", "FETCH_HEAD")
    if fetched != head:
        return [f"head moved while checking: GitHub said {head[:10]}, fetch got {fetched[:10]}; run again"]
    reviewed = git("rev-parse", "--verify", "--quiet", f"{sha}^{{commit}}", check=False)
    if not reviewed:
        return [f"--sha {sha} is not a commit in this repo (after fetching the PR)"]
    if subprocess.run(["git", "merge-base", "--is-ancestor", reviewed, head]).returncode != 0:
        return [f"--sha {reviewed[:10]} is not an ancestor of the head {head[:10]}: wrong SHA, "
                "or the branch was rewritten since the review"]
    problems = []
    extra = git("log", "--no-merges", "--format=  %h %an: %s", head, f"^{reviewed}", "^origin/main")
    if extra:
        problems.append("commits other than merges since the reviewed SHA (they need a re-review):\n" + extra)
    if check_committer:
        merges = git("log", "--merges", "--format=%h\t%cn\t%s", head, f"^{reviewed}", "^origin/main")
        by_hand = [m for m in merges.splitlines() if m.split("\t")[1] != "GitHub"]
        if by_hand:
            problems.append("merge commits since the reviewed SHA not committed by GitHub "
                            "(a hand-made merge needs a re-review):\n" +
                            "\n".join("  " + m.replace("\t", " ", 2) for m in by_hand))
    return problems


def pre_merge_problems(pr, args):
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
    tiers = [lab["name"][len("tier: "):] for lab in pr["labels"] if lab["name"].startswith("tier: ")]
    allowed = {"mechanical", *args.allow_tier}
    if not tiers:
        problems.append("PR has no `tier: ...` label")
    elif not set(tiers) <= allowed:
        problems.append(f"PR is labelled tier: {', '.join(tiers)}; only `tier: mechanical` merges without "
                        "Ysanne (pass --allow-tier once she has approved it)")
    problems += history_problems(pr["number"], pr["headRefOid"], args.sha, args.check_merge_committer)
    return problems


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


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("number", type=int, help="PR number")
    ap.add_argument("--sha", help="the head SHA the reviewer passed")
    ap.add_argument("--allow-tier", action="append", default=[], choices=TIERS[1:],
                    help="also merge this tier (only once Ysanne has approved the PR); repeatable")
    ap.add_argument("--check-merge-committer", action="store_true",
                    help="require GitHub as committer of every merge commit since --sha")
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
        problems = pre_merge_problems(pr, args)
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
