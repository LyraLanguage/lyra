"""Watch the Lyra repo for activity by people that the coordinator should react to.

Prints one line per new event. The coordinator runs it as a background shell
command with --exit-on-event: it polls silently (costing no model tokens) and
exits as soon as something happens, which wakes the coordinator once; the
coordinator handles the events and starts it again. Events:
  - comments on issues and PR conversations
  - inline review comments on PR diffs
  - submitted reviews on open PRs
  - newly opened issues and PRs
  - merged PRs, PRs closed without merging, and closed issues
  - open PRs that the merge queue dropped, with GitHub's reason
    (failed_checks, for example)

Anything authored by a bot account (including our own App) is ignored, except
merges and queue drops: a PR merges some time after it is queued, so the
coordinator hears of its own merges here too, marked "[bot]".
Events by the owner (Ysanne, LYRA_OWNER) print as they are. Events by anyone
else, comments, reviews, new issues and closes or merges alike, start with
that person's role on the repo, e.g. "[write]" or "[read]" (role_name from
the collaborator-permission endpoint; on a public repo everyone has at least
"read"). "[none]" means GitHub doesn't know the login, and "[?]" means the
lookup failed. "[read]" usually means someone who isn't a collaborator at
all (on a public repo everyone has read). Roles are cached for the poller's lifetime (failures are not).
Authority comes from the owner's login alone, never from a role: an "[admin]"
event is still not a decision or an approval from Ysanne. Such events are
reported so that outside activity isn't hidden.

Progress is kept in a state file, so each restart picks up exactly where the
last run stopped. On the very first run there's no state, and it starts from
"now" rather than replaying history.

Only one poller may run per state file: it takes an OS lock on
`<state file>.lock` at startup and exits with a message if another instance
holds it (`--once` included, since it would consume events the same way).

Single failed polls (network blips) are only logged to stderr. After
FAILURE_LIMIT failures in a row it prints one "[poller] failing" line, and in
--exit-on-event mode exits, so a persistent problem doesn't go unnoticed.

Before each poll it runs bot_token.py, because a long-running poller makes no
tool calls of its own and would otherwise outlive the hourly App token.

Configuration from the environment:
  GH_CONFIG_DIR     gh config dir holding the bot token (see bot_token.py)
  LYRA_REPO         owner/repo to watch (default: LyraLanguage/lyra)
  LYRA_OWNER        Ysanne's GitHub login (default: au-to-pi-lot)
  LYRA_POLL_STATE   state file path (default: poll_state.json next to GH_CONFIG_DIR)

Usage: poll_github.py [--interval SECONDS] [--once | --exit-on-event]
"""

import argparse
import json
import os
import subprocess
import sys
import time
from datetime import datetime, timedelta, timezone

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from lyra_github import graphql  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
OVERLAP = timedelta(seconds=30)  # re-query a little history; `seen` dedupes it
SEEN_LIMIT = 2000
SNIPPET = 160
FAILURE_LIMIT = 5
# One request a poll: the latest time each open PR left the merge queue.
QUEUE_DROPS = """query($owner: String!, $name: String!) { repository(owner: $owner, name: $name) {
  pullRequests(states: OPEN, first: 100, orderBy: {field: UPDATED_AT, direction: DESC}) { nodes {
    number title url
    timelineItems(last: 1, itemTypes: [REMOVED_FROM_MERGE_QUEUE_EVENT]) { nodes {
      ... on RemovedFromMergeQueueEvent { id createdAt reason } } } } } } }"""
ROLES = {}  # login -> role_name, for the poller's lifetime


def acquire_lock(state_path):
    """Hold an OS lock on `<state file>.lock` for this process's lifetime.

    Two pollers sharing one state file lose events: whichever polls first
    reports an event and records it as seen, so the other never prints it
    (this swallowed a merge on 2026-12-07, #150). Exits if another instance
    holds the lock. The OS drops the lock when the process dies, however it
    dies, so a crash leaves no stale lock to clean up. Returns the open file,
    which the caller must keep referenced.
    """
    path = state_path + ".lock"
    open(path, "ab").close()  # make sure it exists
    f = open(path, "r+b")
    try:
        if os.name == "nt":
            import msvcrt
            msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)  # byte 0
        else:
            import fcntl
            fcntl.flock(f.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        f.seek(1)  # byte 0 is locked on Windows, so the pid lives after it
        holder = f.read().decode("ascii", "replace").strip() or "unknown"
        f.close()
        sys.exit(f"poll_github: another poller (pid {holder}) is already running "
                 f"(lock: {path}). Not starting a second one: two instances split "
                 "the events between them. If it is left over from an earlier session, stop it; otherwise it is already watching.")
    f.seek(0)
    f.write(b"\n" + str(os.getpid()).encode("ascii"))
    f.truncate()
    f.flush()
    return f


def utcnow():
    return datetime.now(timezone.utc)


def parse_ts(s):
    return datetime.fromisoformat(s.replace("Z", "+00:00"))


def fmt_ts(dt):
    return dt.strftime("%Y-%m-%dT%H:%M:%SZ")


def gh_api(path):
    out = subprocess.run(
        ["gh", "api", "-H", "Accept: application/vnd.github+json", path],
        capture_output=True, text=True, encoding="utf-8",
    )
    if out.returncode != 0:
        raise RuntimeError(f"gh api {path}: {out.stderr.strip()}")
    return json.loads(out.stdout)


def is_human(obj):
    user = obj.get("user") or {}
    return user.get("type") != "Bot"


def role_of(repo, login):
    """`login`'s role on `repo` (admin, maintain, write, triage, read), "none" or "?"."""
    if login in ROLES:
        return ROLES[login]
    try:
        role = gh_api(f"repos/{repo}/collaborators/{login}/permission").get("role_name") or "?"
    except RuntimeError as e:
        if "HTTP 404" not in str(e):
            print(f"poll_github: role lookup for {login}: {e}", file=sys.stderr, flush=True)
            return "?"  # not cached, so the next event retries
        role = "none"
    ROLES[login] = role
    return role


def mark(repo, login, owner):
    """The prefix for an event by `login`: empty for the owner, the role for anyone else."""
    if login and login == owner:
        return ""
    return f"[{role_of(repo, login) if login else '?'}] "


def snippet(body):
    text = " ".join((body or "").split())
    return text if len(text) <= SNIPPET else text[:SNIPPET - 1] + "…"


def number_from_url(url):
    return url.rstrip("/").rsplit("/", 1)[-1] if url else "?"


def queue_drops(repo, since):
    """Yield an event for each open PR that the merge queue dropped since `since`."""
    org, name = repo.split("/", 1)
    data = graphql(QUEUE_DROPS, owner=org, name=name)
    for pr in data["repository"]["pullRequests"]["nodes"]:
        for e in pr["timelineItems"]["nodes"]:
            # A merge also removes the PR from the queue, moments before it shows as merged.
            if e["reason"] == "merged" or parse_ts(e["createdAt"]) < since:
                continue
            yield (f"mq:{e['id']}", e["createdAt"],
                   f"[#{pr['number']} PR dropped from the merge queue: {e['reason'] or 'no reason given'}] "
                   f"{pr['title']} {pr['url']}")


def collect(repo, owner, since):
    """Yield (key, timestamp, line) for every event since `since` that the coordinator should see."""
    s = fmt_ts(since)

    for c in gh_api(f"repos/{repo}/issues/comments?since={s}&sort=updated&per_page=100"):
        if not is_human(c):
            continue
        edited = " (edited)" if c["updated_at"] != c["created_at"] else ""
        n = number_from_url(c.get("issue_url"))
        yield (f"ic:{c['id']}:{c['updated_at']}", c["updated_at"],
               f"{mark(repo, c['user']['login'], owner)}[#{n} comment{edited}] {c['user']['login']}: {snippet(c['body'])} {c['html_url']}")

    for c in gh_api(f"repos/{repo}/pulls/comments?since={s}&sort=updated&per_page=100"):
        if not is_human(c):
            continue
        edited = " (edited)" if c["updated_at"] != c["created_at"] else ""
        n = number_from_url(c.get("pull_request_url"))
        yield (f"rc:{c['id']}:{c['updated_at']}", c["updated_at"],
               f"{mark(repo, c['user']['login'], owner)}[#{n} review comment{edited} on {c.get('path')}] "
               f"{c['user']['login']}: "
               f"{snippet(c['body'])} {c['html_url']}")

    # `since` on this endpoint filters by updated_at, so check what actually changed.
    for i in gh_api(f"repos/{repo}/issues?state=all&since={s}&sort=updated&per_page=100"):
        kind = "PR" if "pull_request" in i else "issue"
        if is_human(i) and parse_ts(i["created_at"]) >= since:
            yield (f"new:{i['id']}", i["created_at"],
                   f"{mark(repo, i['user']['login'], owner)}[#{i['number']} new {kind}] {i['user']['login']}: {i['title']} {i['html_url']}")

        if i.get("closed_at") and parse_ts(i["closed_at"]) >= since:
            # The list endpoint doesn't say who closed it; one extra call per closure.
            closer = gh_api(f"repos/{repo}/issues/{i['number']}").get("closed_by") or {}
            merged = (i.get("pull_request") or {}).get("merged_at")
            by_bot = closer.get("type") == "Bot"
            if by_bot and not merged:
                continue
            who = "[bot] " if by_bot else mark(repo, closer.get("login"), owner)
            what = "merged" if merged else ("closed unmerged" if kind == "PR" else "closed")
            reason = f" ({i['state_reason']})" if kind == "issue" and i.get("state_reason") else ""
            yield (f"closed:{i['id']}:{i['closed_at']}", i["closed_at"],
                   f"{who}[#{i['number']} {kind} {what}{reason}] "
                   f"by {closer.get('login', '?')}: "
                   f"{i['title']} {i['html_url']}")

    yield from queue_drops(repo, since)

    # Reviews have no repo-wide endpoint, so check each open PR.
    for pr in gh_api(f"repos/{repo}/pulls?state=open&per_page=100"):
        for r in gh_api(f"repos/{repo}/pulls/{pr['number']}/reviews?per_page=100"):
            submitted = r.get("submitted_at")
            if not submitted or not is_human(r) or parse_ts(submitted) < since:
                continue
            body = f": {snippet(r['body'])}" if r.get("body") else ""
            yield (f"rv:{r['id']}", submitted,
                   f"{mark(repo, r['user']['login'], owner)}[#{pr['number']} review {r['state']}] {r['user']['login']}{body} {r['html_url']}")


def load_state(path):
    try:
        with open(path, encoding="utf-8") as f:
            st = json.load(f)
        return parse_ts(st["checked_at"]), st.get("seen", [])
    except (OSError, ValueError, KeyError):
        return None, []


def save_state(path, checked_at, seen):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"checked_at": fmt_ts(checked_at), "seen": seen[-SEEN_LIMIT:]}, f)
    os.replace(tmp, path)


def poll_once(repo, owner, state_path):
    """Print any new events and return how many there were."""
    checked_at, seen = load_state(state_path)
    started = utcnow()
    if checked_at is None:
        save_state(state_path, started, [])
        print(f"[poller] first run; watching {repo} from {fmt_ts(started)}",
              file=sys.stderr, flush=True)
        return 0

    subprocess.run([sys.executable, os.path.join(HERE, "bot_token.py")], check=True)
    seen_set = set(seen)
    events = sorted(
        (e for e in collect(repo, owner, checked_at - OVERLAP) if e[0] not in seen_set),
        key=lambda e: e[1],
    )
    for key, _, line in events:
        print(line, flush=True)
        seen.append(key)
    save_state(state_path, started, seen)
    return len(events)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--interval", type=int, default=60)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--once", action="store_true", help="poll once and exit")
    mode.add_argument("--exit-on-event", action="store_true",
                      help="poll until something is reported, then exit")
    args = ap.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")  # Windows consoles default to cp1252

    repo = os.environ.get("LYRA_REPO", "LyraLanguage/lyra")
    owner = os.environ.get("LYRA_OWNER", "au-to-pi-lot")
    state_path = os.environ.get("LYRA_POLL_STATE") or os.path.join(
        os.path.dirname(os.environ["GH_CONFIG_DIR"].rstrip("\\/")), "poll_state.json")

    lock = acquire_lock(state_path)  # noqa: F841 - held until the process exits
    failures = 0
    while True:
        try:
            reported = poll_once(repo, owner, state_path)
            failures = 0
        except Exception as e:  # one failed poll shouldn't end the watch
            print(f"poll_github: {e}", file=sys.stderr, flush=True)
            failures += 1
            reported = 0
            if failures == FAILURE_LIMIT:
                print(f"[poller] failing: {failures} polls in a row, last error: {e}", flush=True)
                reported = 1
        if args.once or (args.exit_on_event and reported):
            return
        time.sleep(args.interval)


if __name__ == "__main__":
    main()
