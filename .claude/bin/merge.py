"""Put an agent PR in the merge queue as .claude/agents/coordinator.md ("Review tiers and merging") says, and tidy up after merges.

  merge.py N --sha REVIEWED [--allow-tier specified|design]
             [--overlap-ok PR] [--no-check-merge-trees] [--ignore-under-review] [--dry-run]
  merge.py N --after-merge [--dry-run]

It refuses, listing every reason at once, unless:
  - the PR is open, against main, and not a draft;
  - every CI check on the head has passed, and GitHub reports nothing else in
    the way (mergeStateStatus CLEAN, or BEHIND: the queue tests the PR on top
    of main, so its branch needn't contain main's tip);
  - main has a merge queue and the PR isn't in it yet;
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
    with a warning: only for a merge someone has reviewed by other means;
  - no PR that changes the same files has merged since REVIEWED, is
    `ready-to-merge` or is in the queue. Those need an interaction re-check
    (.claude/agents/coordinator.md, "The merge queue"), which is a judgment: do it, or
    decide it isn't needed, then name the PR with --overlap-ok (repeatable,
    for this run only). Sharing only ARCHITECTURE.md is noted, not refused.
It warns, without refusing, when no reviewer review on the PR is on REVIEWED
or names it, and notes the other open PRs that change the same files.

Then it queues the PR, pinned to the head it checked (the enqueuePullRequest
mutation with expectedHeadOid, so GitHub refuses if the head moved meanwhile).
`gh pr merge` isn't used because it turns on auto-merge when the PR can't be
queued yet, where the mutation fails and says why. The PR merges later, if CI
passes on the queue's combination; poll_github.py reports the merge, or that
the queue dropped the PR.

--after-merge is for a PR that has merged, whoever queued it:
  - names the open PRs that now conflict with main, which need an integrator,
    and those that change the same files as this one, which need an
    interaction re-check (it changes none of them; fork PRs are Ysanne's and
    are only listed as skipped);
  - removes the `under-review` and `ready-to-merge` labels from the PR;
  - moves the PR's board item to Done (adding it if missing), and the items
    of the issues it closes, where they're on the board.

--dry-run checks everything and prints the plan without changing anything. It
passes a specified or design PR that has everything but Ysanne's approval, so
run it before marking a PR `ready-to-merge`.

git runs in the clone this script lives in (whatever the cwd), whose
`origin` must be LYRA_REPO on GitHub.
"""

import argparse
import re
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from board import Board
from lyra_github import GhError, REPO, api_list, gh, gh_json, graphql, refresh_token, repo_root, run, setup_stdout

GREEN = {"SUCCESS", "NEUTRAL", "SKIPPED"}
UNDER_REVIEW = "under-review"
ROUTINE_OVERLAP = ["ARCHITECTURE.md"]  # a shared map: two PRs rarely edit the same lines
STALE_AFTER_MERGE = ("under-review", "ready-to-merge")
TIERS = ("mechanical", "specified", "design")
PR_FIELDS = ("id,number,title,url,state,isDraft,baseRefName,headRefOid,mergeStateStatus,"
             "labels,statusCheckRollup,closingIssuesReferences")
QUEUE_STATE = """query($id: ID!) { node(id: $id) { ... on PullRequest {
  isInMergeQueue isMergeQueueEnabled } } }"""
OPEN_PRS = """query($owner: String!, $name: String!) { repository(owner: $owner, name: $name) {
  pullRequests(states: OPEN, first: 100) { nodes {
    number headRefOid isCrossRepository isInMergeQueue labels(first: 50) { nodes { name } } } } } }"""
ENQUEUE = """mutation($id: ID!, $head: GitObjectID!) {
  enqueuePullRequest(input: {pullRequestId: $id, expectedHeadOid: $head}) {
    mergeQueueEntry { position } } }"""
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
    state = pr["mergeStateStatus"]
    if state == "DIRTY":
        problems.append("PR conflicts with main: start an integrator (or message its implementer, if still running)")
    elif state not in ("CLEAN", "BEHIND"):
        problems.append(f"mergeStateStatus is {state}, not CLEAN"
                        + (" (GitHub is still computing it; run again)" if state == "UNKNOWN" else ""))
    return problems + tier_problems(pr["labels"], allow_tiers)


def queue_problems(state):
    if not state["isMergeQueueEnabled"]:
        return ["main has no merge queue (the ruleset's \"Require merge queue\" is off)"]
    if state["isInMergeQueue"]:
        return ["PR is already in the merge queue"]
    return []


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


def enqueue(pr):
    """Queue the PR, pinned to the head that was checked; return its position."""
    entry = graphql(ENQUEUE, id=pr["id"], head=pr["headRefOid"])["enqueuePullRequest"]["mergeQueueEntry"]
    return entry["position"] if entry else "?"


def changed_files(n):
    """Every path PR n touches, both names of a renamed file."""
    return {name for f in api_list(f"repos/{REPO}/pulls/{n}/files")
            for name in (f["filename"], f.get("previous_filename")) if name}


def other_prs(n):
    """The open PRs except n, by number, forks included."""
    org, name = REPO.split("/", 1)
    nodes = graphql(OPEN_PRS, owner=org, name=name)["repository"]["pullRequests"]["nodes"]
    return sorted((p for p in nodes if p["number"] != n), key=lambda p: p["number"])


def overlaps(mine, others):
    """[(pr, shared paths)] for the PRs in `others` that change any path in `mine`."""
    found = ((p, sorted(mine & changed_files(p["number"]))) for p in others)
    return [(p, shared) for p, shared in found if shared]


def standing(pr):
    """Why `pr` may merge at any moment, or "" if it can't yet."""
    if pr["isInMergeQueue"]:
        return "in the queue"
    return "ready-to-merge" if any(lab["name"] == "ready-to-merge" for lab in pr["labels"]["nodes"]) else ""


def path_list(paths):
    return ", ".join(paths[:5]) + (f" and {len(paths) - 5} more" if len(paths) > 5 else "")


def merged_since(base, main_ref, paths, root=None):
    """[(PR number, shared paths)] for what `main_ref` gained since `base` that changes `paths`.

    A commit on main that names no PR is listed by its short SHA.
    """
    found = []
    for line in git("log", "--first-parent", "--format=%h %s", f"{base}..{main_ref}", root=root).splitlines():
        short, subject = line.split(" ", 1)
        # --no-renames lists both names of a renamed file.
        changed = git("-c", "core.quotepath=off", "diff", "--name-only", "--no-renames", f"{short}^1", short, root=root).splitlines()
        shared = sorted(paths & set(changed))
        if shared:
            number = re.search(r"#(\d+)", subject)
            found.append((number.group(1) if number else short, shared))
    return found


def overlap_problems(n, reviewed, allowed, main_ref="origin/main", root=None):
    """Refuse while a PR that shares files with n has merged since the review, or may merge at any
    moment, and --overlap-ok doesn't name it. Fork PRs count: this is about n, not about them.
    Other overlaps are only printed."""
    mine = changed_files(n)
    base = git("merge-base", reviewed, main_ref, root=root)
    found = [(num, "merged since the review", shared) for num, shared in merged_since(base, main_ref, mine, root=root)]
    found += [(str(p["number"]), standing(p), shared) for p, shared in overlaps(mine, other_prs(n))]
    problems = []
    for num, why, shared in found:
        line = f"#{num} ({why or 'open'}) changes the same files: {path_list(shared)}"
        if not why or shared == ROUTINE_OVERLAP:
            print(f"note: {line}")
        elif num not in allowed:
            problems.append(f"{line}. Unless an interaction re-check is done or isn't needed, get one; "
                            f"then pass --overlap-ok {num}")
    return problems


def report_after_merge(n, main_ref="origin/main", root=None):
    """Name the open PRs that n's merge affects. The conflict check is git's own, on the
    fetched commits, because GitHub recomputes `mergeable` only some time after a merge."""
    others = other_prs(n)
    for p in others:
        if p["isCrossRepository"]:
            print(f"#{p['number']} skipped (fork PR: Ysanne's)")
    others = [p for p in others if not p["isCrossRepository"]]
    conflicted = [p for p in others if auto_merge_tree(main_ref, p["headRefOid"], root=root) is None]
    if conflicted:
        print(f"conflicts with main in {', '.join('#%d' % p['number'] for p in conflicted)}: start an "
              "integrator for each (or message its implementer, if still running), then an interaction re-check")
    shared = [(p, paths) for p, paths in overlaps(changed_files(n), others)
              if p not in conflicted and paths != ROUTINE_OVERLAP]
    if shared:
        print(f"PRs that change the same files as #{n}, for an interaction re-check:")
        for p, paths in shared:
            print(f"  #{p['number']}{f' [{standing(p)}]' if standing(p) else ''}: {path_list(paths)}")
    if not (conflicted or shared):
        print("no other open PR conflicts with main or shares files with this one")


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
                    help="also queue this tier (only once Ysanne has approved the PR); repeatable")
    ap.add_argument("--no-check-merge-trees", dest="check_merge_trees", action="store_false",
                    help="skip checking that every merge since --sha equals the automatic merge of its "
                         "parents (warns loudly; only when the merges were reviewed some other way)")
    ap.add_argument("--ignore-under-review", action="store_true",
                    help="queue it even though the PR carries the `under-review` label (a review that died "
                         "without clearing it)")
    ap.add_argument("--overlap-ok", action="append", default=[], metavar="PR", type=lambda v: v.lstrip("#"),
                    help="the interaction re-check against PR, which changes the same files, is done or "
                         "isn't needed; repeatable")
    ap.add_argument("--after-merge", action="store_true",
                    help="the PR has merged: name the PRs it affects, clear its labels, update the board")
    ap.add_argument("--dry-run", action="store_true", help="check and print the plan; change nothing")
    args = ap.parse_args()
    setup_stdout()
    if args.after_merge == bool(args.sha):
        ap.error("give --sha (to queue it) or --after-merge (already merged), not both or neither")

    refresh_token()
    pr = gh_json("pr", "view", str(args.number), "-R", REPO, "--json", PR_FIELDS)
    n = pr["number"]
    check_origin()
    if args.after_merge:
        if pr["state"] != "MERGED":
            sys.exit(f"merge.py: #{n} is {pr['state'].lower()}, not merged; --after-merge is for merged PRs")
        git("fetch", "--quiet", "origin")
        report_after_merge(n)
        drop_review_labels(pr, args.dry_run)
        move_to_done(pr, args.dry_run)
    else:
        if not args.check_merge_trees:
            print("WARNING: --no-check-merge-trees: merge commits since the reviewed SHA are NOT checked. "
                  "A hand-resolved conflict or an edit inside a merge would go in unreviewed.", file=sys.stderr)
        # A dry run says whether a PR is ready for Ysanne, so waiting for her is no refusal there.
        waits = tier_problems(pr["labels"], args.allow_tier)
        problems = gate_problems(pr, TIERS if args.dry_run else args.allow_tier, args.ignore_under_review)
        if pr["state"] == "OPEN":
            problems += queue_problems(graphql(QUEUE_STATE, id=pr["id"])["node"])
        moved = fetch_problems(n, pr["headRefOid"])
        problems += moved
        reviewed = None
        if not moved:
            history, reviewed = history_problems(pr["headRefOid"], args.sha, "origin/main",
                                                 check_trees=args.check_merge_trees)
            problems += history
        if reviewed:
            problems += overlap_problems(n, reviewed, args.overlap_ok)
            warning = review_warning(api_list(f"repos/{REPO}/pulls/{n}/reviews"), reviewed)
            if warning:
                print(warning, file=sys.stderr)
        if problems:
            print(f"merge.py: refusing to queue #{n} ({pr['title']}):", file=sys.stderr)
            for p in problems:
                print(f"- {p}", file=sys.stderr)
            sys.exit(1)
        if args.dry_run and waits:
            print(f"checks pass; #{n} at head {pr['headRefOid']} waits only for Ysanne")
        elif args.dry_run:
            print(f"checks pass; would queue #{n} pinned to head {pr['headRefOid']}")
        else:
            position = enqueue(pr)
            print(f"queued #{n} at head {pr['headRefOid']}, position {position}: {pr['url']}\n"
                  f"after it merges (the poller says when), run merge.py {n} --after-merge")


if __name__ == "__main__":
    try:
        main()
    except (GhError, MergeTreeUnsupported) as e:
        sys.exit(f"merge.py: {e}")
