"""Count trouble in the agents' Claude Code logs, per agent type (#498).

    python .claude/bin/agent_trouble.py [--since YYYY-MM-DD]     (default: a week ago)

It prints ONLY counts, never any text from the logs: they hold private chats.
Keep it that way: agent type names come from a fixed list, and errors are
reported without their message.

Columns, all about Bash and PowerShell commands:
    runs         agent logs with a command in the period
    cut output   long output saved to a file, which bashOutputMaxChars limits
                 (in brackets: runs it hit)
    cut failed   a failed command's output cut in the middle; that setting doesn't help
    sandbox      refused by the worktree sandbox
    denied       refused by a permission rule, auto mode or the user
    our scripts  refused by shell_guard.py, or by open_pr.py, merge.py and the like
    waiting      time in foreground commands that sleep or watch CI

The counts are rough: they go by the wording of results, so a new wording in
Claude Code or in a script is missed until it is added here. Dates are UTC.
The logs are found from the repo's path. Stdlib only.
"""

import argparse
import collections
import datetime
import glob
import json
import os
import re
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
import shell_guard  # noqa: E402

BUILT_IN = ("claude", "general-purpose", "Explore", "Plan", "web-fetch", "claude-code-guide",
            "statusline-setup", "fork")
SHELLS = ("Bash", "PowerShell")
COLUMNS = ("cut", "cut failed", "sandbox", "denied", "scripts")
FAILED_CUT = re.compile(r"^\.\.\. \[\d+ characters truncated\] \.\.\.$", re.M)
HOOK = (shell_guard.SLEEP_MESSAGE[:30], shell_guard.GIT_MESSAGE[:30])
NAMES = r"(?:open_pr|merge|comment|board|relay|lang|bot_token)"
RAN = re.compile(r"\bpython[\w.]*[ \t]+(?:-\S+[ \t]+)*\S*\b" + NAMES + r"\.py\b")
SAID = re.compile("^" + NAMES + r"(?::|\.py:) ", re.M)
WAITS = re.compile(r"(?:^|[;&|({\n]|\bdo\b|\bthen\b)[ \t]*(?:timeout[ \t]+\S+[ \t]+)?"
                   r"(?:sleep|Start-Sleep)\b"
                   r"|\bgh[ \t]+(?:pr[ \t]+checks\b[^\n;&|]*--watch|run[ \t]+watch\b)", re.I)


def log_dirs(repo, config):
    """The log folders of the repo and of its worktrees."""
    name = os.path.normcase(re.sub(r"[^A-Za-z0-9]", "-", repo))
    base = os.path.join(config, "projects")
    return [os.path.join(base, d) for d in (os.listdir(base) if os.path.isdir(base) else [])
            if os.path.normcase(d) == name
            or os.path.normcase(d).startswith(name + os.path.normcase("--claude-worktrees-"))]


def seconds_between(start, end):
    a, b = (datetime.datetime.fromisoformat(t.replace("Z", "+00:00")) for t in (start, end))
    return max(0.0, (b - a).total_seconds())


def trouble(command, text, error, denial):
    """The columns one command's result counts in."""
    found = set()
    if text.startswith("<persisted-output>"):
        found.add("cut")
    elif error and FAILED_CUT.search(text):
        found.add("cut failed")
    if error and any(h in text for h in HOOK):
        found.add("scripts")
    elif error and "is isolated in the worktree" in text[:200]:
        found.add("sandbox")
    elif denial in ("permission-rule", "automode-blocked", "user-rejected"):
        found.add("denied")
    elif RAN.search(command) and SAID.search(text) and (error or "Nothing was " in text):
        found.add("scripts")
    return found


def read_log(path, since, seen, known):
    """(agent type, Counter, lines that couldn't be read) for one log file."""
    counts, calls, skipped, kind = collections.Counter(), {}, 0, "no agent"
    meta = path[:-len(".jsonl")] + ".meta.json"
    if os.path.exists(meta):
        try:
            with open(meta, encoding="utf-8") as f:
                kind = json.load(f)["agentType"]
        except Exception:
            kind = "other"
    with open(path, "rb") as f:
        for line in f:
            # most of the bytes are request records, which aren't worth parsing
            if not (b'"tool_use"' in line or b'"tool_result"' in line or b'"agent-setting"' in line):
                continue
            try:
                entry = json.loads(line)
                if entry.get("type") == "agent-setting":
                    kind = entry["agentSetting"]
                    continue
                if entry.get("type") not in ("assistant", "user"):
                    continue  # request records repeat messages
                content = (entry.get("message") or {}).get("content")
                for block in content if isinstance(content, list) else []:
                    if block.get("type") == "tool_use" and block["name"] in SHELLS:
                        # a resumed or forked session repeats earlier calls
                        if entry["timestamp"][:10] >= since and block["id"] not in seen:
                            seen.add(block["id"])
                            calls[block["id"]] = (block["input"], entry["timestamp"])
                    elif block.get("type") == "tool_result" and block["tool_use_id"] in calls:
                        call, started = calls.pop(block["tool_use_id"])
                        text = block.get("content") or ""
                        if isinstance(text, list):
                            text = "".join(part.get("text", "") for part in text)
                        command = call.get("command", "")
                        denial = entry.get("toolDenialKind")
                        found = trouble(command, text, block.get("is_error"), denial)
                        counts.update(found)
                        counts["commands"] += 1
                        ran = not (denial or found & {"sandbox"}
                                   or any(h in text for h in HOOK))
                        if ran and not call.get("run_in_background") and WAITS.search(command):
                            counts["waiting"] += seconds_between(started, entry["timestamp"])
            except Exception:  # the message could quote the log
                skipped += 1
    return (kind if kind in known else "other"), counts, skipped


def count(dirs, since, known):
    """({agent type: Counter}, lines that couldn't be read)."""
    rows, seen, skipped = collections.defaultdict(collections.Counter), set(), 0
    oldest = datetime.datetime.fromisoformat(since).replace(tzinfo=datetime.timezone.utc).timestamp()
    paths = [p for d in dirs for p in glob.glob(os.path.join(glob.escape(d), "**", "*.jsonl"),
                                                 recursive=True)]
    for path in sorted(paths, key=os.path.getmtime):
        if os.path.getmtime(path) < oldest:
            continue
        kind, counts, bad = read_log(path, since, seen, known)
        skipped += bad
        if counts["commands"]:
            counts["runs"] = 1
            counts["cut runs"] = int(counts["cut"] > 0)
            rows[kind].update(counts)
    return rows, skipped


def table(rows):
    head = ("agent", "runs", "commands", "cut output", "cut failed", "sandbox", "denied", "our scripts", "waiting")
    total = collections.Counter()
    for c in rows.values():
        total.update(c)
    out = [head]
    for name, c in sorted(rows.items(), key=lambda r: -r[1]["commands"]) + [("total", total)]:
        minutes = round(c["waiting"] / 60)
        cells = [str(c[k]) for k in COLUMNS]
        cells[0] += f" ({c['cut runs']})"
        out.append((name, str(c["runs"]), str(c["commands"]), *cells,
                    f"{minutes // 60}h {minutes % 60:02}m"))
    widths = [max(len(row[i]) for row in out) for i in range(len(head))]
    return "\n".join("  ".join(cell.ljust(w) if i == 0 else cell.rjust(w)
                               for i, (cell, w) in enumerate(zip(row, widths))) for row in out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    week_ago = datetime.datetime.now(datetime.timezone.utc).date() - datetime.timedelta(days=7)
    ap.add_argument("--since", type=datetime.date.fromisoformat, default=week_ago,
                    metavar="YYYY-MM-DD")
    since = ap.parse_args().since.isoformat()
    here = os.path.dirname(os.path.abspath(__file__))
    git = subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                         cwd=here, capture_output=True, text=True, encoding="utf-8")
    if git.returncode:
        sys.exit("agent_trouble: not in a git checkout")
    config = os.environ.get("CLAUDE_CONFIG_DIR") or os.path.join(os.path.expanduser("~"), ".claude")
    dirs = log_dirs(os.path.dirname(os.path.normpath(git.stdout.strip())), config)
    if not dirs:
        sys.exit("agent_trouble: no logs found for this repo")
    agents = glob.glob(os.path.join(glob.escape(here), "..", "agents", "*.md"))
    known = set(BUILT_IN) | {os.path.basename(p)[:-3] for p in agents} | {"no agent"}
    try:
        rows, skipped = count(dirs, since, known)
    except Exception as e:  # never the message or a traceback: either could quote a log
        sys.exit(f"agent_trouble: failed with {type(e).__name__}")
    print(f"Since {since}:\n{table(rows)}")
    if skipped:
        print(f"{skipped} lines couldn't be read and aren't counted.")


if __name__ == "__main__":
    main()
