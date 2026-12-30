"""The custodian's tiering metrics (.claude/agents/custodian.md, "Tiering metrics").

  metrics.py --from YYYY-MM-DD [--to YYYY-MM-DD]

Prints, with the PR numbers behind each count:
  - PRs merged in the window by Ysanne and by the bot, by tier label, merges by
    anyone else (an anomaly), and PRs closed unmerged;
  - review rounds and escalations, for PRs closed in the window and open now;
  - disputed findings withdrawn, upheld and taken to Ysanne, on the same PRs;
  - "Merge branch" commits and interaction re-checks per merged PR;
  - what cross-referenced a `tier: mechanical` PR (merged in the 60 days up to
    --to) during the window, and revert commits on main. These are candidates:
    read each one, and count it only if it reverts or fixes that PR.

Both dates are inclusive UTC days; --to defaults to today. Open PRs are those
open when the script runs, whatever --to says. Reads GitHub only.
"""

import argparse
import re
import statistics
import sys
from datetime import date, datetime, timedelta, timezone

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from lyra_github import GhError, REPO, api_list, gh_json, refresh_token, setup_stdout

OWNER_LOGIN = "au-to-pi-lot"
BOT_LOGIN = "app/lyra-agent-app"  # how `gh pr list` names the App in mergedBy
LIMIT = 1000  # the most a GitHub search returns
LOOKBACK_DAYS = 60

VERDICT = re.compile(r"^- \*\*(Withdrawn|Upheld)\*\*", re.MULTILINE)
FOR_YSANNE = re.compile(r"^- \*\*B[0-9]+\*\* \(.*\): \*\*For Ysanne as", re.MULTILINE)
REVERT = re.compile(r"^revert", re.MULTILINE | re.IGNORECASE)
REVERTED_SHA = re.compile(r"This reverts commit ([0-9a-f]{7,40})")


def pr_list(state, search, fields, *extra):
    prs = gh_json("pr", "list", "-R", REPO, "--state", state, *(["--search", search] if search else []),
                  *extra, "--limit", str(LIMIT), "--json", fields)
    if len(prs) >= LIMIT:
        print(f"metrics: warning: a PR search hit the {LIMIT} limit; counts are incomplete. "
              "Use a shorter window.", file=sys.stderr)
    return sorted(prs, key=lambda p: p["number"])


def body(item):
    return item.get("body") or ""


def first_line(item):
    return body(item).split("\n")[0]


def tier_of(pr):
    tiers = [lab["name"][len("tier: "):] for lab in pr["labels"] if lab["name"].startswith("tier: ")]
    return ",".join(tiers) or "none"


def by_merger(merged):
    """Split merged PRs into (Ysanne's {tier: numbers}, the bot's, [(number, login)] by anyone else)."""
    ysanne, bot, others = {}, {}, []
    for pr in merged:
        login = (pr.get("mergedBy") or {}).get("login") or "(unknown)"
        if login not in (OWNER_LOGIN, BOT_LOGIN):
            others.append((pr["number"], login))
            continue
        group = ysanne if login == OWNER_LOGIN else bot
        group.setdefault(tier_of(pr), []).append(pr["number"])
    return ysanne, bot, others


def rounds_of(reviews):
    """(rounds, escalations): the reviewer's reviews, interaction re-checks left out."""
    rounds = [r for r in reviews
              if body(r).startswith("**reviewer") and "interaction re-check" not in first_line(r)]
    return len(rounds), sum("reconsider the approach" in first_line(r) for r in rounds)


def disputes_of(reviews, comments):
    """(withdrawn, upheld, taken to Ysanne) on one PR."""
    verdicts = [v for r in reviews if body(r).startswith("**reviewer") for v in VERDICT.findall(body(r))]
    taken = sum(len(FOR_YSANNE.findall(body(c))) for c in comments if body(c).startswith("**implementer"))
    return verdicts.count("Withdrawn"), verdicts.count("Upheld"), taken


def churn_of(commits, reviews):
    """("Merge branch" commits, interaction re-checks) on one PR."""
    return (sum(c["commit"]["message"].startswith("Merge branch") for c in commits),
            sum("interaction re-check" in first_line(r) for r in reviews))


def nums(numbers):
    return ", ".join(f"#{n}" for n in numbers) or "none"


def counted(counts):
    """`3 (#4 x2, #9)`: the total of {number: count}, then the PRs with a nonzero one."""
    some = [f"#{n}" + (f" x{c}" if c > 1 else "") for n, c in sorted(counts.items()) if c]
    total = sum(counts.values())
    return f"{total} ({', '.join(some)})" if some else str(total)


def merge_report(merged, unmerged):
    ysanne, bot, others = by_merger(merged)
    lines = ["## PRs that reached Ysanne, by tier"]
    for title, group in (("Merged by Ysanne", ysanne), ("Merged by the bot", bot)):
        lines.append(f"{title}: {sum(map(len, group.values()))}")
        lines += [f"  {tier}: {len(group[tier])} ({nums(group[tier])})" for tier in sorted(group)]
    if others:
        who = ", ".join(f"#{n} by {login}" for n, login in others)
        lines.append(f"ANOMALY, merged by someone else (flag in the trend line): {len(others)} ({who})")
    else:
        lines.append("Merged by anyone else: none")
    lines.append(f"Closed unmerged: {len(unmerged)} ({nums(p['number'] for p in unmerged)})")
    return lines


def round_report(closed, open_, reviews):
    """`closed` and `open_` are PR numbers; `reviews` maps a number to its reviews."""
    lines = ["## Review rounds (PRs with no reviewer review left out)"]
    for title, numbers, listed in (("Closed in the window", closed, 3), ("Open now", open_, 2)):
        stats = {n: rounds_of(reviews[n]) for n in numbers}
        rounds = {n: r for n, (r, _) in stats.items() if r}
        escalated = {n: e for n, (_, e) in stats.items() if e}
        lines.append(f"{title}: {len(rounds)} reviewed ({nums(rounds)})")
        if listed == 3:
            if rounds:
                lines.append(f"  median {statistics.median(rounds.values()):g}, max {max(rounds.values())}")
            label = "  three rounds or more"
        else:
            label = "  currently looping (two rounds or more)"
        long = [f"#{n} ({r})" for n, r in rounds.items() if r >= listed]
        lines.append(f"{label}: {', '.join(long) or 'none'}")
        lines.append(f"  escalations (reconsider the approach): {counted(escalated)}")
    return lines


def dispute_report(numbers, reviews, comments):
    stats = {n: disputes_of(reviews[n], comments[n]) for n in numbers}
    lines = ["## Disputes (the same PRs)"]
    for i, title in enumerate(("Withdrawn", "Upheld", "Taken to Ysanne")):
        lines.append(f"{title}: {counted({n: s[i] for n, s in stats.items()})}")
    return lines


def churn_report(merged, commits, reviews):
    """`merged` is PR numbers; `commits` and `reviews` map a number to its list."""
    stats = {n: churn_of(commits[n], reviews[n]) for n in merged}
    lines = [f"## Update churn ({len(merged)} merged PRs)"]
    for i, title in enumerate(('"Merge branch" commits', "Interaction re-checks")):
        counts = {n: s[i] for n, s in stats.items()}
        line = f"{title}: {counted(counts)}"
        top = max(counts.values(), default=0)
        if top:
            line += f"; max {top} ({nums(n for n in merged if counts[n] == top)})"
        lines.append(line)
    return lines


def follow_up_report(start, end):
    """Cross-references to recent mechanical merges, and reverts on main, dated within start..end."""
    since, until = f"{start}T00:00:00Z", f"{end}T23:59:59Z"
    mechanical = pr_list("merged", f"merged:{end - timedelta(days=LOOKBACK_DAYS)}..{end}", "number",
                         "--label", "tier: mechanical")
    lines = [f"## Reverts and follow-up fixes (candidates: read each one)",
             f"Mechanical PRs merged in the {LOOKBACK_DAYS} days up to {end}: {len(mechanical)}",
             "Cross-references to them in the window:"]
    found = []
    for pr in mechanical:
        for event in api_list(f"repos/{REPO}/issues/{pr['number']}/timeline"):
            if event.get("event") != "cross-referenced" or not since <= event["created_at"] <= until:
                continue
            source = event["source"]["issue"]
            kind = "PR" if source.get("pull_request") else "issue"
            found.append(f"  #{pr['number']} <- {kind} #{source['number']}: {source['title']}")
    lines += found or ["  none"]
    lines.append("Revert commits on main in the window:")
    found = []
    for c in api_list(f"repos/{REPO}/commits?sha=main&since={since}&until={until}"):
        message = c["commit"]["message"]
        if not REVERT.search(message):
            continue
        line = f"  {c['sha'][:7]} {message.splitlines()[0]}"
        for sha in REVERTED_SHA.findall(message):
            try:
                reverted = [p["number"] for p in api_list(f"repos/{REPO}/commits/{sha}/pulls")]
            except GhError:  # a commit that was never on GitHub, say
                line += f" (can't look up {sha[:7]}, the commit it reverts)"
                continue
            if reverted:
                line += f" (reverts a commit of {nums(reverted)})"
        found.append(line)
    lines += found or ["  none"]
    return lines


def report(start, end):
    window = f"{start}..{end}"
    merged = pr_list("merged", f"merged:{window}", "number,labels,mergedBy")
    unmerged = pr_list("closed", f"closed:{window} is:unmerged", "number")
    closed = [p["number"] for p in pr_list("closed", f"closed:{window}", "number")]
    open_ = [p["number"] for p in pr_list("open", None, "number")]
    merged_numbers = [p["number"] for p in merged]

    reviewed = closed + open_
    reviews = {n: api_list(f"repos/{REPO}/pulls/{n}/reviews") for n in sorted({*reviewed, *merged_numbers})}
    comments = {n: api_list(f"repos/{REPO}/issues/{n}/comments") for n in reviewed}
    commits = {n: api_list(f"repos/{REPO}/pulls/{n}/commits") for n in merged_numbers}

    sections = [[f"Tiering metrics, {start} to {end}"],
                merge_report(merged, unmerged),
                round_report(closed, open_, reviews),
                dispute_report(reviewed, reviews, comments),
                churn_report(merged_numbers, commits, reviews),
                follow_up_report(start, end)]
    return "\n\n".join("\n".join(s) for s in sections)


def iso_date(text):
    try:
        return date.fromisoformat(text)
    except ValueError:
        raise argparse.ArgumentTypeError(f"not a YYYY-MM-DD date: {text!r}") from None


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--from", dest="start", required=True, type=iso_date, metavar="YYYY-MM-DD",
                    help="first day of the window (the previous report's end date)")
    ap.add_argument("--to", dest="end", type=iso_date, metavar="YYYY-MM-DD",
                    help="last day of the window (default: today, UTC)")
    args = ap.parse_args(argv)
    args.end = args.end or datetime.now(timezone.utc).date()
    if args.start > args.end:
        ap.error(f"--from {args.start} is after --to {args.end}")
    return args


def main():
    args = parse_args()
    setup_stdout()
    refresh_token()
    print(report(args.start, args.end))


if __name__ == "__main__":
    try:
        main()
    except GhError as e:
        sys.exit(f"metrics: {e}")
