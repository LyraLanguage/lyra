"""Print what Ysanne did on the repo since a given time, oldest first.

  relay.py --since 6h | --since 2026-12-09T08:00Z  [--full]

Covers her issue and PR comments, inline review comments, submitted reviews,
the issues and PRs she opened, and her issue/PR events (merges, closes,
reopens, labels, renames, ...). Each line gives the time, the issue or PR
number, what it was, the URL and the first line of the text; --full prints
the whole text, indented, instead.

She is matched by numeric user id (LYRA_OWNER_ID, see lyra_github.py), never
by login, and nobody else's activity is shown: this is for relaying her
decisions, e.g. to a coordinator starting a new session or the night run.
Unlike poll_github.py it keeps no state, so it can be run any time.

--since takes a duration back from now (90m, 6h, 2d, 1w) or an ISO 8601 time;
a time without a zone is UTC.
"""

import argparse
import sys
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from lyra_github import GhError, OWNER_ID, REPO, api, api_list, fmt_ts, parse_since, parse_ts, refresh_token, setup_stdout

# Issue events worth relaying; the rest (subscribed, mentioned, referenced,
# head_ref_* ...) are noise or side effects of the ones listed.
EVENTS = {"closed", "merged", "reopened", "labeled", "unlabeled", "renamed", "assigned",
          "unassigned", "ready_for_review", "convert_to_draft", "review_requested",
          "milestoned", "demilestoned", "locked", "unlocked", "pinned", "unpinned", "transferred"}


def is_owner(obj, key="user"):
    return (obj.get(key) or {}).get("id") == OWNER_ID


def number_from_url(url):
    return url.rstrip("/").rsplit("/", 1)[-1] if url else "?"


def collect(since):
    """Yield (time, number, kind, url, text) for each of her actions since `since`."""
    s = fmt_ts(since)

    for c in api_list(f"repos/{REPO}/issues/comments?since={s}&sort=updated"):
        if is_owner(c):
            edited = " (edited)" if parse_ts(c["created_at"]) < since else ""
            yield c["updated_at"], number_from_url(c["issue_url"]), "comment" + edited, c["html_url"], c["body"]

    for c in api_list(f"repos/{REPO}/pulls/comments?since={s}&sort=updated"):
        if is_owner(c):
            edited = " (edited)" if parse_ts(c["created_at"]) < since else ""
            yield (c["updated_at"], number_from_url(c["pull_request_url"]),
                   f"review comment{edited} on {c.get('path')}", c["html_url"], c["body"])

    # `since` here filters by updated_at, which also catches PRs that got a review.
    prs = []
    for i in api_list(f"repos/{REPO}/issues?state=all&since={s}&sort=updated"):
        kind = "PR" if "pull_request" in i else "issue"
        if kind == "PR":
            prs.append(i["number"])
        if is_owner(i) and parse_ts(i["created_at"]) >= since:
            yield i["created_at"], i["number"], f"new {kind}: {i['title']}", i["html_url"], i["body"]

    # Reviews have no repo-wide endpoint, so check each PR updated since then,
    # several at a time (one gh call each is most of the run time).
    with ThreadPoolExecutor(max_workers=8) as pool:
        reviews = list(pool.map(lambda n: (n, api_list(f"repos/{REPO}/pulls/{n}/reviews")), prs))
    for n, rs in reviews:
        for r in rs:
            if not is_owner(r) or not r.get("submitted_at") or parse_ts(r["submitted_at"]) < since:
                continue
            if r["state"] == "COMMENTED" and not r.get("body"):
                continue  # just the wrapper of inline comments, listed above
            yield r["submitted_at"], n, f"review {r['state'].lower()}", r["html_url"], r.get("body")

    # The repo-wide event feed is newest first, so stop at the first older one.
    events = api_list(f"repos/{REPO}/issues/events", stop=lambda e: parse_ts(e["created_at"]) < since)
    merged = {e["issue"]["number"] for e in events if e["event"] == "merged" and is_owner(e, "actor")}
    for e in events:
        if not is_owner(e, "actor") or e["event"] not in EVENTS:
            continue
        n = e["issue"]["number"]
        if e["event"] == "closed" and n in merged:
            continue  # a merge also fires "closed" on the PR itself
        yield e["created_at"], n, event_text(e), e["issue"]["html_url"], None


def event_text(e):
    ev = e["event"]
    if ev in ("labeled", "unlabeled"):
        return f"{ev} {e['label']['name']!r}"
    if ev == "renamed":
        return f"renamed to {e['rename']['to']!r}"
    if ev in ("assigned", "unassigned"):
        return f"{ev} {(e.get('assignee') or {}).get('login', '?')}"
    if ev == "review_requested":
        who = (e.get("requested_reviewer") or {}).get("login") or (e.get("requested_team") or {}).get("name", "?")
        return f"review requested from {who}"
    if ev == "closed" and e["issue"].get("state_reason"):
        return f"closed ({e['issue']['state_reason']})"
    return ev.replace("_", " ")


def first_line(text):
    for line in (text or "").splitlines():
        if line.strip():
            return line.strip()
    return ""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--since", required=True, help="duration (90m, 6h, 2d, 1w) or ISO time (UTC if no zone)")
    ap.add_argument("--full", action="store_true", help="print each text in full")
    args = ap.parse_args()
    setup_stdout()
    try:
        since = parse_since(args.since)
    except ValueError as e:
        ap.error(str(e))

    refresh_token()
    found = sorted(collect(since), key=lambda x: parse_ts(x[0]))
    for when, n, kind, url, text in found:
        head = f"{fmt_ts(parse_ts(when))} #{n} {kind} {url}"
        if args.full:
            print(head)
            for line in (text or "").splitlines():
                print("    " + line)
            print()
        else:
            line = first_line(text)
            print(f"{head}{': ' + line if line else ''}")
    print(f"({len(found)} item{'s' if len(found) != 1 else ''} by user id {OWNER_ID} since {fmt_ts(since)})",
          file=sys.stderr)


if __name__ == "__main__":
    try:
        main()
    except GhError as e:
        sys.exit(f"relay: {e}")
