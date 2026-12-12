"""Post or edit an issue or PR comment from a body file or stdin.

The worktree sandbox refuses `gh issue comment` calls with inline heredocs, and
an empty `--body-file` once wiped a PR description (#150), so comments go
through a file (or stdin) that this script checks first: an empty or
whitespace-only body is refused. The body is sent to the API as UTF-8 JSON, so
emoji and non-ASCII text survive Windows. Prints the comment's URL.

    comment.py FILE --on N          post a new comment on issue or PR N
    comment.py FILE --edit ID       replace the body of comment ID (the number
                                    after `issuecomment-` in its URL)

FILE is `-` for stdin. Put the file under a per-task temp directory
(`.claude/agents/implementer.md`, "Temp files"), or pipe the text in.

Needs `gh`, authenticated (the bot, in a session). Stdlib only.
"""

import argparse
import json
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin

import lyra_github as gh  # noqa: E402


def read_body(path):
    """The body text, or exit if it is empty or whitespace only."""
    if path == "-":
        text = sys.stdin.buffer.read().decode("utf-8-sig")
    else:
        try:
            with open(path, encoding="utf-8-sig") as f:
                text = f.read()
        except OSError as e:
            sys.exit(f"comment: can't read {path}: {e}")
    if not text.strip():
        sys.exit("comment: the body is empty (or only whitespace); nothing was posted or edited.")
    return text


def request(method, endpoint, body):
    """Send `body` as the JSON `body` field; return the comment's URL."""
    out = gh.run(["gh", "api", "-X", method, endpoint, "--input", "-", "--jq", ".html_url"],
                 input=json.dumps({"body": body}))
    return out.strip()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file", help="file holding the comment text, or - for stdin")
    which = ap.add_mutually_exclusive_group(required=True)
    which.add_argument("--on", type=int, metavar="N", help="post a new comment on issue or PR N")
    which.add_argument("--edit", type=int, metavar="ID", help="edit the existing comment with this id")
    a = ap.parse_args(argv)
    gh.setup_stdout()
    body = read_body(a.file)
    gh.refresh_token()
    try:
        if a.edit is not None:
            url = request("PATCH", f"repos/{gh.REPO}/issues/comments/{a.edit}", body)
        else:
            url = request("POST", f"repos/{gh.REPO}/issues/{a.on}/comments", body)
    except gh.GhError as e:
        sys.exit(f"comment: {e}")
    print(url)


if __name__ == "__main__":
    main()
