"""Open (or update) a Lyra PR from the current branch, with the house body layout.

Agents kept getting the PR description's layout slightly wrong, and a shared
fixed temp file once let one agent's body clobber another's (#187). This builds
the body from a skeleton plus the sections the agent supplies, validates them,
and hands the body to `gh` on stdin as UTF-8 bytes: no temp file to collide on,
and no Windows code-page round trip to mangle the footer's emoji.

The layout is the one in .claude/agents/implementer.md ("The PR description"):
the reviewer-summary block (open questions, placeholder for the reviewer), the
Summary, a collapsed implementer's write-up, `Closes #N` / `Refs #N`, and the
attribution footer. qa and custodian PRs use it unchanged.

Input is a Markdown file of `## Heading` sections (fenced code is not split):

    ## Questions        `None.`, or bullets `- **Q1. <topic>:** <question>`
    ## Summary          2-4 sentences plus a size line
    ## Tier             mechanical | specified | design, then why
    ## Judgment calls   `None.` if there are none
    ## Testing          what ran; for a bug fix, opens with **Regression test:**
    ## Concerns         optional
    ## Ergonomics       optional

Everything is checked before anything is pushed or created: all of the above
but the last two are required, the Q-IDs must be bold and increasing (they are
never renumbered, so the first may be Q3 and gaps are fine; `- **#198 Q1. ...`
is allowed for another thread's question; a trailing `**Answered:**` list is not
checked), and the tier must be one of the three. A new PR needs --closes or --refs.

--update edits an existing PR instead. The PR is --pr N if given, else the one whose
head is the local branch's name. If that branch has no PR, nothing is pushed or
edited: when its upstream has one, the message names it and says to rerun with
--pr N (a worktree branch named differently from the PR's needs --pr; git can't
tell it from `git checkout -b part2 origin/part1`, which must not update part1's PR).
It prints which PR it is updating.
Like a new PR it first pushes HEAD (to the PR's head branch, `git push origin
HEAD:<head>`, never forced) and checks with `git ls-remote` that origin's head is
local HEAD, failing loudly if not: it once reported success with the remote behind,
#268 (--no-push skips both). Without --closes/--refs it keeps the body's
existing closing-keyword lines (any GitHub keyword, kept as `Closes`) and `Refs #N`
lines, all of them; with either, the ones given
replace them, and the dropped ones are printed. A fork PR is refused (those are Ysanne's alone). It keeps the
reviewer's summary as it is on GitHub. Questions are only added, never
overwritten: the GitHub list, including the reviewer's rewordings and
additions and the coordinator's **Answered:** lines, stays verbatim, and only
Q-IDs not on GitHub yet are appended. To overwrite an open one on purpose, name
it with `--replace-question Q3` (repeatable); what was added and replaced is
printed. Without a `## Questions` section the list is left untouched.

Examples:
    open_pr.py pr.md --model "Sonnet 5.5" --title "Add foo" --closes 12
    open_pr.py pr.md --model Opus --title "Part 1" --refs 198 --label --board --lean "..."
    open_pr.py pr.md --update --model Opus              # after review fixes
    open_pr.py pr.md --update --model Opus --pr 198     # local branch isn't the PR's
    open_pr.py pr.md --model Opus --title t --closes 1 --dry-run   # print body

Needs `gh` (already authenticated as the bot) and git. Stdlib only.
"""

import argparse
import json
import re
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin

TIERS = ("mechanical", "specified", "design")
FOOTER = "\U0001F916 Generated with [Claude Code](https://claude.com/claude-code)"
START, END = "<!-- reviewer-summary -->", "<!-- /reviewer-summary -->"
PLACEHOLDER = "_awaiting review._"
SECTIONS = {  # key -> required
    "questions": True, "summary": True, "tier": True, "judgment calls": True,
    "testing": True, "concerns": False, "ergonomics": False,
}
ALIASES = {"open questions": "questions", "open questions for ysanne": "questions",
           "proposed tier": "tier"}
# `- **Q4. topic:** text`, or `- **#198 Q1. topic:** text` for a question on another thread
QUESTION = re.compile(r"^- \*\*(#\d+ )?Q(\d+)\. [^*\n]+?:\*\*\s*\S")
KEY = re.compile(r"^- \*\*(#\d+ )?(Q\d+)")
ANSWERED = "**Answered:**"
BOARD_STATUS = "In progress"  # not "Needs attention": that waits for the reviewer, not Ysanne yet


class Invalid(Exception):
    pass


def open_board():
    """board.py's Board (lazy import, so the script works without the network for --dry-run).

    Any failure (no network, expired auth, a changed board) becomes a clean error.
    """
    try:
        import board
        from lyra_github import refresh_token
        refresh_token()
        return board.Board()
    except Exception as e:  # GhError, CalledProcessError, KeyError from a changed schema, ...
        sys.exit(f"open_pr: can't reach the board: {e}\nNothing was pushed or created. "
                 "Retry, or leave out --board and run board.py afterwards.")


def parse_sections(text):
    """Split `## Heading` sections (outside code fences) into {key: text}."""
    out, key, buf, fence = {}, None, [], False
    for line in text.replace("\r\n", "\n").split("\n"):
        if re.match(r"^\s*(```|~~~)", line):
            fence = not fence
        m = None if fence else re.match(r"^## +(.+?)\s*$", line)
        if m:
            if key is not None:
                out[key] = "\n".join(buf).strip()
            name = m.group(1).strip().lower().rstrip(":")
            key = ALIASES.get(name, name)
            if key not in SECTIONS:
                raise Invalid(f"unknown section '## {m.group(1)}'; known: "
                              + ", ".join(f"## {k.title()}" for k in SECTIONS))
            if key in out:
                raise Invalid(f"section '## {m.group(1)}' appears twice")
            out[key] = ""  # reserve, so a repeat is caught
            buf = []
        elif key is not None:
            buf.append(line)
        elif line.strip():
            raise Invalid("text before the first '## ' heading: " + line.strip()[:60])
    if key is not None:
        out[key] = "\n".join(buf).strip()
    return out


def check_questions(text):
    """`None.`, or bold bullets `- **Qn. topic:**` with increasing IDs.

    A `**Answered:**` label ends the check: what follows is the coordinator's.
    """
    if text == "None.":
        return
    last, seen = 0, False
    for line in text.split("\n"):
        if not line.strip():
            continue
        if line.strip() == ANSWERED:
            return
        m = QUESTION.match(line)
        if m:
            if m.group(1):
                seen = True  # another thread's ID, not ours to order
                continue
            if int(m.group(2)) <= last:
                raise Invalid(f"questions: Q{m.group(2)} after Q{last} (IDs increase and are never reused)")
            last, seen = int(m.group(2)), True
        elif line.startswith("- "):
            raise Invalid("questions: bullet isn't '- **Q<n>. <topic>:** <text>' "
                          "(bold, with the period after the number and the colon inside the bold): "
                          + line[:70])
        elif not seen or not line.startswith((" ", "\t")):
            # unindented prose after a bullet would be read as part of it
            raise Invalid("questions: expected 'None.' or bullets starting '- **Q<n>. topic:**'; got: "
                          + line[:70])


def split_questions(text):
    """(open entries {key: bullet text}, Answered tail) of a questions block."""
    head, sep, tail = (text or "").partition(ANSWERED)
    entries, key, blanks = {}, None, 0
    for line in head.split("\n"):
        m = KEY.match(line)
        if m:
            key = (m.group(1) or "") + m.group(2)
            entries[key], blanks = line, 0
        elif key and line.strip():
            # a blank line between a bullet's paragraphs is kept (it is what makes them
            # paragraphs); trailing blanks, between bullets, are not part of the bullet
            entries[key] += "\n" * (blanks + 1) + line
            blanks = 0
        elif key:
            blanks += 1
    return entries, (ANSWERED + tail.rstrip()) if sep else ""


def merge_questions(old, new, replace=()):
    """Merge the file's questions into GitHub's list. Returns (text, added, replaced).

    The GitHub text is kept verbatim (blank lines, paragraphs, the Answered
    tail), because the reviewer and coordinator edit it: a reviewer may have
    reworded a question or added a lean. Only Q-IDs that aren't on GitHub yet,
    open or answered, are appended. An existing open ID is overwritten only if
    it is named in `replace`.
    """
    head, sep, tail = old.partition(ANSWERED)
    tail = (ANSWERED + tail.rstrip()) if sep else ""
    lines = head.strip("\n").rstrip().split("\n")
    mine = split_questions(new)[0]
    present_open = {(m.group(1) or "") + m.group(2)
                    for m in re.finditer(r"^- \*\*(#\d+ )?(Q\d+)", head, re.M)}
    for key in replace:
        if key not in mine:
            raise Invalid(f"--replace-question {key}: not in the file's ## Questions section")
        if key not in present_open:
            raise Invalid(f"--replace-question {key}: not an open question on GitHub"
                          + (" (it is answered)" if key in old else "") + "; nothing to replace")

    def span(key):  # (start, end) of an open bullet and its continuation lines
        for i, line in enumerate(lines):
            m = KEY.match(line)
            if m and (m.group(1) or "") + m.group(2) == key:
                j = i + 1
                while j < len(lines):
                    k = j
                    while k < len(lines) and not lines[k].strip():
                        k += 1  # blank lines belong to the bullet only if an indented line follows
                    if k < len(lines) and lines[k].startswith((" ", "\t")):
                        j = k + 1
                    else:
                        break
                return i, j
        return None

    present = {(m.group(1) or "") + m.group(2)
               for m in re.finditer(r"^- \*\*(#\d+ )?(Q\d+)", old, re.M)}
    added, replaced = [], []
    for key, text in mine.items():
        at = span(key) if key in replace else None
        if at:
            lines[at[0]:at[1]] = text.split("\n")
            replaced.append(key)
        elif key not in present:
            lines += text.split("\n")
            added.append(key)
    if added and re.match(r"None\b", lines[0]):  # "None.", perhaps with a remark after it
        del lines[0]
    out = "\n".join(lines).strip("\n") or "None."
    return out + ("\n\n" + tail if tail else ""), added, replaced


def validate(sections, need_questions=True):
    missing = [f"## {k.title()}" for k, req in SECTIONS.items()
               if req and not sections.get(k)
               and not (k == "questions" and not need_questions)]
    if missing:
        raise Invalid("missing or empty required section(s): " + ", ".join(missing))
    if sections.get("questions"):
        check_questions(sections["questions"])
    words = sections["tier"].split(None, 1)
    tier = words[0].lower().strip(".,:;*`") if words else ""
    if tier not in TIERS:
        raise Invalid(f"## Tier must start with one of {', '.join(TIERS)}, then why; got '{tier}'")
    return tier


def build_body(sections, model, closes, refs, questions=None, reviewer=PLACEHOLDER):
    questions = questions or sections["questions"]
    parts = [
        START, "### Open questions for Ysanne", "", questions, "",
        "### Reviewer's summary", "", reviewer, END, "",
        "## Summary", sections["summary"], "",
        "<details>", f"<summary>Implementer's write-up ({model})</summary>", "",
        "### Proposed tier", "", sections["tier"], "",
        "### Judgment calls", "", sections["judgment calls"], "",
    ]
    for key, head in (("concerns", "Concerns"), ("ergonomics", "Ergonomics")):
        if sections.get(key):
            parts += [f"### {head}", "", sections[key], ""]
    parts += ["### Testing", "", sections["testing"], "", "</details>", ""]
    parts += [f"Closes #{n}" for n in closes] + [f"Refs #{n}" for n in refs]
    parts += ["", FOOTER, ""]
    return "\n".join(parts)


def existing_block(body):
    """(questions, reviewer part) of the description's reviewer-summary block, or None."""
    m = re.search(re.escape(START) + r"\s*(.*?)\s*" + re.escape(END), body, re.S)
    if not m:
        return None
    q, sep, rev = m.group(1).partition("### Reviewer's summary")
    q = q.replace("### Open questions for Ysanne", "", 1).strip()
    return (q or None), (rev.strip() if sep else PLACEHOLDER)


def push_and_verify(branch, local=None):
    """Push HEAD to origin's `branch`, then check with `git ls-remote` that it has HEAD, or exit.

    `local` is the local branch's name when it differs from `branch` (the PR's head):
    then HEAD is pushed explicitly to `branch`. Never forced.

    `--update` once reported success while the remote stayed at the old head
    (#268, #244), so the claim is checked rather than trusted: the PR page and
    its CI must show the commit the agent thinks it pushed.
    """
    if local in (None, branch):
        run(["git", "push", "-u", "origin", branch])
    else:
        run(["git", "push", "origin", f"HEAD:refs/heads/{branch}"])
    head = run(["git", "rev-parse", "HEAD"])
    remote = run(["git", "ls-remote", "origin", f"refs/heads/{branch}"]).split()
    if not remote or remote[0] != head:
        sys.exit(f"open_pr: pushed {branch}, but origin's {branch} is {remote[0] if remote else 'missing'}, "
                 f"not local HEAD {head}.\nThe PR was not touched. Push by hand and check "
                 f"`git ls-remote origin refs/heads/{branch}`, then run this again.")


CLOSING = re.compile(r"^(close[sd]?|fix(?:e[sd])?|resolve[sd]?|refs?)[ \t]*:?[ \t]+#(\d+)[ \t]*$",
                     re.I | re.M)


def head_refs(body):
    """(closes, refs) issue numbers from the body's closing-keyword and `Refs #N` lines.

    Any GitHub closing keyword counts (close/closes/closed, fix/fixes/fixed,
    resolve/resolves/resolved, any case) and is kept as `Closes`.
    """
    found = {True: [], False: []}
    for m in CLOSING.finditer(body.replace("\r\n", "\n")):
        n = int(m.group(2))
        if n not in found[not m.group(1).lower().startswith("ref")]:
            found[not m.group(1).lower().startswith("ref")].append(n)
    return found[True], found[False]


FIELDS = "number,body,headRefName,isCrossRepository,state"


def find_pr(pr, local):
    """The PR to update, as gh's JSON, and how it was found.

    --pr N wins. Else the PR whose head is the local branch's name, else the one whose
    head is the upstream branch's name. The latter is never used, only reported: a
    worktree branch named differently from the PR's looks, to git, just like
    `git checkout -b part2 origin/part1`, so it must be confirmed with --pr N.
    """
    target, how = (str(pr), "--pr") if pr else (local, "local branch")
    out = run_ok(["gh", "pr", "view", target, "--json", FIELDS]) if target else None
    if out:
        return json.loads(out), how
    hint = ""
    up = None if pr else run_ok(["git", "rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{upstream}"])
    if up and up.startswith("origin/") and up != "origin/main" and up[7:] != local:
        other = run_ok(["gh", "pr", "view", up[7:], "--json", FIELDS])
        if other:
            n = json.loads(other)["number"]
            hint = (f"\nIts upstream {up[7:]} has PR #{n}. If that is the PR to update (a worktree "
                    f"branch), rerun with --pr {n}; if this branch is a new part cut from it, open "
                    "its own PR instead.")
    sys.exit(f"open_pr: no PR for {'#' + str(pr) if pr else 'branch ' + repr(local)}.{hint}\n"
             "Nothing was pushed or changed.")


def run_ok(cmd):
    """Output of cmd, or None if it fails."""
    p = subprocess.run(cmd, capture_output=True)
    return p.stdout.decode("utf-8", "replace").strip() if p.returncode == 0 else None


def run(cmd, stdin=None):
    p = subprocess.run(cmd, input=stdin, capture_output=True)
    out, err = (s.decode("utf-8", "replace") for s in (p.stdout, p.stderr))
    if p.returncode != 0:
        sys.exit(f"open_pr: {' '.join(cmd[:3])} failed:\n{err.strip() or out.strip()}")
    return out.strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file", help="Markdown file of '## Section' blocks, or - for stdin")
    ap.add_argument("--model", required=True, help="your model, for the write-up's summary line")
    ap.add_argument("--title", help="PR title (required unless --update)")
    ap.add_argument("--closes", type=int, action="append", default=[], metavar="N")
    ap.add_argument("--refs", type=int, action="append", default=[], metavar="N")
    ap.add_argument("--update", action="store_true",
                    help="edit an existing PR (--pr N, else the PR for the local branch's name; "
                         "a differently named worktree branch needs --pr N); without --closes/--refs the body's are kept")
    ap.add_argument("--pr", type=int, metavar="N",
                    help="with --update, the PR to edit, whatever the local branch is called; "
                         "it is pushed to that PR's head branch")
    ap.add_argument("--replace-question", action="append", default=[], metavar="Qn",
                    help="with --update, overwrite GitHub's open question Qn with the file's "
                         "(repeatable; only with --update; by default existing IDs are never touched)")
    ap.add_argument("--base", default="main")
    ap.add_argument("--head", metavar="BRANCH",
                    help="for a new PR, the branch's name on GitHub, if it should differ from the local "
                         "one (later, --update needs --pr N)")
    ap.add_argument("--draft", action="store_true")
    ap.add_argument("--label", action="store_true", help="apply the 'tier: <tier>' label from the proposal; normally leave it off, since the "
                         "coordinator labels once the reviewer has confirmed the tier")
    ap.add_argument("--board", action="store_true",
                    help=f"add the PR to the decision board, a new PR at Status '{BOARD_STATUS}' "
                         "(with --update only if not yet on the board, so a 'Needs attention' set later "
                         "survives; that status is for when it waits on Ysanne) (board.py)")
    ap.add_argument("--board-status", metavar="S", help="Status to set instead (implies --board)")
    ap.add_argument("--lean", metavar="TEXT", help="Lean text for the board item (implies --board)")
    ap.add_argument("--no-push", action="store_true", help="don't push (or verify the push of) the branch first")
    ap.add_argument("--dry-run", action="store_true", help="validate and print the body only")
    a = ap.parse_args()
    a.board = a.board or a.board_status is not None or a.lean is not None

    if a.file == "-":
        text = sys.stdin.buffer.read().decode("utf-8-sig")
    else:
        with open(a.file, encoding="utf-8-sig") as f:
            text = f.read()
    try:
        sections = parse_sections(text)
        tier = validate(sections, need_questions=not a.update)
        if not (a.closes or a.refs or a.update):
            raise Invalid("need --closes N or --refs N")
        if a.pr and not a.update:
            raise Invalid("--pr only applies with --update")
        if a.head and a.update:
            raise Invalid("--head is for a new PR; with --update, pass --pr N")
        if a.head == "main":
            raise Invalid("--head can't be main")
        if not a.update and not a.title:
            raise Invalid("--title is required to open a PR")
        for key in a.replace_question:
            if not re.fullmatch(r"(#\d+ )?Q\d+", key):
                raise Invalid(f"--replace-question {key!r}: expected an ID like Q3")
        if a.replace_question and not a.update:
            raise Invalid("--replace-question only applies with --update")
        if a.replace_question and not sections.get("questions"):
            raise Invalid("--replace-question needs a ## Questions section in the file")
    except Invalid as e:
        sys.exit(f"open_pr: {e}\nNothing was pushed or created.")

    questions, reviewer, number, head, local = None, PLACEHOLDER, None, None, None
    closes, refs = a.closes, a.refs
    if a.update and not a.dry_run:
        local = run(["git", "branch", "--show-current"])
        if local == "main" or (local == "" and not a.pr):
            sys.exit("open_pr: not on a feature branch; --update pushes HEAD to the PR's branch.")
        info, how = find_pr(a.pr, local)
        number, head = str(info["number"]), info["headRefName"]
        if info.get("isCrossRepository"):
            sys.exit(f"open_pr: PR #{number} is from a fork; outside contributors' PRs are "
                     "Ysanne's alone, so agents never push to them or edit them.")
        if info["state"] != "OPEN":
            sys.exit(f"open_pr: PR #{number} (found by {how}) is {info['state'].lower()}; "
                     "open a new one instead.\nNothing was pushed or changed.")
        print(f"open_pr: updating PR #{number} (head {head}, found by {how})", file=sys.stderr)
        if head == "main":
            sys.exit("open_pr: that PR's head is main; refusing to push there.")
        old_closes, old_refs = head_refs(info["body"])
        if not (closes or refs):
            closes, refs = old_closes, old_refs
            if not (closes or refs):
                sys.exit("open_pr: the PR body has no 'Closes #N' / 'Refs #N' line to keep; "
                         "pass --closes N or --refs N.\nNothing was pushed or changed.")
        else:
            dropped = [f"Closes #{n}" for n in old_closes if n not in closes] + \
                      [f"Refs #{n}" for n in old_refs if n not in refs]
            if dropped:
                print("open_pr: dropping the body's " + ", ".join(dropped)
                      + " (the given --closes/--refs replace them)", file=sys.stderr)
        old = existing_block(info["body"])
        if old:
            questions, reviewer = old[0], old[1]
            if questions and sections.get("questions"):
                try:
                    questions, added, replaced = merge_questions(
                        questions, sections["questions"], a.replace_question)
                except Invalid as e:
                    sys.exit(f"open_pr: {e}\nNothing was changed.")
                print(f"open_pr: questions added: {', '.join(added) or 'none'}; "
                      f"replaced: {', '.join(replaced) or 'none'}; the rest left as on GitHub",
                      file=sys.stderr)
            elif sections.get("questions"):
                questions = None
    board = None
    if a.board and not a.dry_run:
        board = open_board()  # before anything is created, so a bad status stops it early
        # --update must not reset a status someone moved on (Needs attention, ...), so it sets the
        # default only when the PR isn't on the board yet (nothing to overwrite); an explicit
        # --board-status always wins. A new PR starts at BOARD_STATUS.
        wanted = a.board_status or BOARD_STATUS
        if a.update and not a.board_status and board.find_item(board.content(int(number))) is not None:
            wanted = None
        status = board.status_name(wanted) if wanted else None
    body = build_body(sections, a.model, closes, refs, questions, reviewer)
    if a.dry_run:
        sys.stdout.buffer.write(body.encode("utf-8"))
        return

    if a.update:
        if not a.no_push:
            push_and_verify(head, local)
        cmd = ["gh", "pr", "edit", number, "--body-file", "-"]
        if a.title:
            cmd += ["--title", a.title]
        run(cmd, body.encode("utf-8"))
        url = run(["gh", "pr", "view", number, "--json", "url", "--jq", ".url"])
    else:
        branch = run(["git", "branch", "--show-current"])
        if branch in ("", "main"):
            sys.exit("open_pr: not on a feature branch; never open a PR from main.")
        head = a.head or branch
        if not a.no_push:
            push_and_verify(head, branch)
        cmd = ["gh", "pr", "create", "--base", a.base, "--head", head,
               "--title", a.title, "--body-file", "-"] + (["--draft"] if a.draft else [])
        url = run(cmd, body.encode("utf-8")).splitlines()[-1]
    if a.label:
        run(["gh", "pr", "edit", url, "--add-label", f"tier: {tier}"])
    if board:
        try:
            print(board.set(int(url.rstrip("/").rsplit("/", 1)[1]), status=status, lean=a.lean),
                  file=sys.stderr)
        except (Exception, SystemExit) as e:
            fix = f"python .claude/bin/board.py {url.rsplit('/', 1)[1]}"
            if status:
                fix += f' --status "{status}"'
            if a.lean is not None:
                fix += f' --lean "{a.lean}"'
            print(f"open_pr: the PR is up but the board update failed: {e}\nRun: {fix}", file=sys.stderr)
    print(url)


if __name__ == "__main__":
    main()
