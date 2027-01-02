# Scripts for agents

What the agents who write code or GitHub text need to know about the scripts here. Each script's `--help` or opening comment says more. In files of their own: [Linux checks in WSL](wsl.md) and [the coordinator's scripts](coordinator-scripts.md).

## Pre-push check

Implementers, qa and the custodian run `python .claude/bin/check.py` before every push or PR, instead of a hand-typed recipe. It runs these checks and prints one summary table, exiting non-zero if any fails:
- **branch**: after `git fetch origin main`, HEAD contains `origin/main`;
- **eol**: no tracked text file has CRLF in the index or the working tree (Python's text-mode writes produce it on Windows despite `.gitattributes`); binaries, `-text` files and ones that ask for `eol=crlf` are skipped. A checkout that predates `.gitattributes` may keep CRLF files: delete them and check them out again;
- **scripts**: the unit tests for these scripts (`.claude/bin/test_*.py`);
- **build**: CMake configure and build in `build-check/`, finding the vcpkg toolchain in the main checkout when run in a worktree;
- **tests**: `ctest`, the default tier;
- **docs**: `lyra doc --markdown` matches `docs/reference/`;
- **editors**: `editors/` is what `python editors/generate.py` writes, and `editors/compare.py` finds the generated grammar splitting code as the built `lyra` reads it;
- **gc**: the default tier again under `LYRA_GC_STRESS`, in `build-check-gc/`.
- **sanitize**: only with `--sanitize`, the suite under UBSan and/or ASan ([Linux checks in WSL](wsl.md), "Sanitizers").

`--skip gc,docs` skips checks, `--heavy` adds the heavy tier, and `--quick` limits the GC-stress run to the test files changed since `origin/main`, for iterating; the run before a push is the full one. A failing check prints the relevant part of its output and the path to its full log. The full check takes 5 to 10 minutes on a warm Windows Debug build on this machine, depending on how many other agents are building, most of it the GC-stress run of `test_eval`. CI runs the script tests too, in the Linux and Windows CMake jobs.

## Waiting on commands

A `PreToolUse` hook on every Bash, PowerShell and Monitor call (`.claude/settings.json`, `shell_guard.py`, #414) refuses a foreground command that sleeps 20 seconds or more or loops around a sleep, and any git command that waits for someone to type (`git add -p`, `git rebase -i`). Monitor commands get only the git check, since they block nobody. The refusal says what to do instead. It reads commands only roughly, and any error of its own lets the command through. It runs `python`, so it does nothing on a machine without one by that name.

## Trouble in the agents' logs

`python .claude/bin/agent_trouble.py --since YYYY-MM-DD` counts, per agent type, what got in the agents' way on this machine: cut output, refused commands, refusals by our own scripts and time spent waiting. It prints only counts, because the logs hold private chats. The custodian runs it (`custodian.md`).

## File references on GitHub

Ysanne reads agent text on GitHub and wants to click through to the code, so in anything an agent writes there (issue comments, PR bodies including the Reviewer's summary block, reviews, research findings), a reference to a file and line is a permalink pinned to a commit, with a line or range anchor: `https://github.com/LyraLanguage/lyra/blob/<commit_sha>/src/builtins/intrinsics.c#L785` (a range is `#L10-L15`). The link text can stay short: [`src/builtins/intrinsics.c:785`](https://github.com/LyraLanguage/lyra/blob/<commit_sha>/src/builtins/intrinsics.c#L785).

- **Which commit:** the one you read the line number from, since line numbers shift between commits. For code on a PR, the PR's head SHA (`gh pr view N --json headRefOid -q .headRefOid`); for code on `main`, main's SHA after a `git fetch` (`git rev-parse origin/main`); for your own unpushed work, push first, then `git rev-parse HEAD`. Take the line numbers from that same commit: a worktree that isn't on it gives a link that works but points at the wrong line. A branch name in the URL is not a permalink, since it moves.
- **Always a full SHA**, not a short one or a branch name.
- **Scope:** GitHub text only. Terminal output and reports back to the coordinator keep plain `path:line`.

Each agent file that writes on GitHub states this or points here (custodian and qa through `implementer.md`), so the recipe lives in one place.

## Opening PRs with `open_pr.py`

`open_pr.py` opens (or, with `--update`, edits) a PR from the current branch with the house body layout. `implementer.md`, "The PR description", says how to use it, and `python .claude/bin/open_pr.py --help` gives the input format and every flag.

## Posting comments with `comment.py`

`comment.py FILE --on N` posts a comment on issue or PR N from a file (`-` for stdin) and prints its URL; `comment.py FILE --edit ID` replaces the body of comment `ID` (the number after `issuecomment-`), which is how a reviewer updates its status comment. It refuses an empty or whitespace-only body and sends UTF-8 JSON, so it avoids the worktree sandbox's refusal of `gh issue comment` heredocs and the empty `--body-file` that wipes text. Tests: `python .claude/bin/test_comment.py`.
