"""Shared helpers for the coordinator scripts in .claude/bin (merge.py, board.py, relay.py).

Everything goes through the `gh` CLI, so it acts as whoever gh is logged in
as: in a Claude session that's lyra-agent-app[bot], via the GH_CONFIG_DIR that
bot_token.py keeps fresh (see .claude/README.md). Stdlib only.

Configuration from the environment:
  LYRA_REPO       owner/repo (default: LyraLanguage/lyra)
  LYRA_OWNER_ID   Ysanne's numeric GitHub user id (default: 26685865, au-to-pi-lot)
"""

import json
import os
import subprocess
import sys
from datetime import datetime, timedelta, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.environ.get("LYRA_REPO", "LyraLanguage/lyra")
ORG, REPO_NAME = REPO.split("/", 1)
PROJECT_NUMBER = 1  # the decision board, an org project of ORG

# Ysanne is identified by her numeric user id, not her login: a login can be
# renamed and then registered by someone else, an id can't.
OWNER_ID = int(os.environ.get("LYRA_OWNER_ID", "26685865"))


class GhError(RuntimeError):
    pass


def setup_stdout():
    """Windows consoles default to cp1252; titles and comments are UTF-8."""
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")


def refresh_token():
    """Run bot_token.py so a long run doesn't outlive the hourly App token.

    A no-op outside a Claude session (no LYRA_APP_ID), where gh uses whatever
    login it already has.
    """
    if os.environ.get("LYRA_APP_ID"):
        subprocess.run([sys.executable, os.path.join(HERE, "bot_token.py")], check=True)


def run(args, input=None, check=True):
    """Run a command; return its stdout. Raises GhError with stderr on failure."""
    out = subprocess.run(args, input=input, capture_output=True, text=True, encoding="utf-8")
    if check and out.returncode != 0:
        raise GhError(f"{' '.join(args)}: {(out.stderr or out.stdout).strip()}")
    return out.stdout


_ROOT = []


def repo_root():
    """The top of the clone (or worktree) this script lives in, whatever the cwd."""
    if not _ROOT:
        _ROOT.append(run(["git", "-C", HERE, "rev-parse", "--show-toplevel"]).strip())
    return _ROOT[0]


def gh(*args, input=None):
    return run(["gh", *args], input=input)


def gh_json(*args):
    return json.loads(gh(*args))


def api(path, method="GET"):
    out = gh("api", "-X", method, "-H", "Accept: application/vnd.github+json", path)
    return json.loads(out) if out.strip() else None


def api_list(path, stop=None):
    """GET every page of a list endpoint. `stop(item)` true ends paging early."""
    sep = "&" if "?" in path else "?"
    items, page = [], 1
    while True:
        batch = api(f"{path}{sep}per_page=100&page={page}")
        for item in batch:
            if stop and stop(item):
                return items
            items.append(item)
        if len(batch) < 100:
            return items
        page += 1


def graphql(query, **variables):
    """Run a GraphQL query; return its `data`. Variables go in a JSON body, untyped-safe."""
    body = json.dumps({"query": query, "variables": variables})
    result = json.loads(gh("api", "graphql", "--input", "-", input=body))
    if result.get("errors"):
        raise GhError("graphql: " + "; ".join(e.get("message", "?") for e in result["errors"]))
    return result["data"]


def parse_ts(s):
    """An ISO 8601 time; a time without a zone is taken as UTC."""
    dt = datetime.fromisoformat(s.replace("Z", "+00:00"))
    return dt if dt.tzinfo else dt.replace(tzinfo=timezone.utc)


def fmt_ts(dt):
    return dt.astimezone(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def parse_since(text):
    """A duration back from now (`90m`, `6h`, `2d`, `1w`) or an ISO time (UTC if no zone)."""
    units = {"m": "minutes", "h": "hours", "d": "days", "w": "weeks"}
    t = text.strip()
    if t[:-1].isdigit() and t[-1:].lower() in units:
        return datetime.now(timezone.utc) - timedelta(**{units[t[-1].lower()]: int(t[:-1])})
    try:
        return parse_ts(t)
    except ValueError:
        raise ValueError(f"not a duration (30m, 6h, 2d, 1w) or an ISO time: {text!r}") from None
