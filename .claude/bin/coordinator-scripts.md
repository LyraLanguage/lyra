# The coordinator's scripts

Reference for the coordinator, to read when a script needs explaining. The rules for using them are in [coordinator.md](../agents/coordinator.md), which survives a compaction as this file doesn't, so no rule belongs here alone.

## `merge.py`, `board.py` and `relay.py`

Three scripts here replace the coordinator's longest `gh` incantations (#198). They act as whoever `gh` is logged in as (the bot, in a session), share helpers in `lyra_github.py`, and print usage with `--help`.

- **`merge.py N --sha <reviewed SHA>`** puts a PR in the merge queue the way `coordinator.md`, "Review tiers and merging", describes. It refuses, listing every reason, unless CI is all green (a check whose steps were skipped because no C-relevant file changed counts), nothing else blocks the PR (being behind `main` doesn't), the PR is labelled `tier: mechanical` (`--allow-tier specified|design` once Ysanne has approved it), it doesn't carry the `under-review` label (`--ignore-under-review` for a review that died without clearing it), the reviewed SHA is an ancestor of the head, and `git rev-list --no-merges <head> ^<sha> ^origin/main` prints nothing. Every merge commit since the reviewed SHA must also have exactly the tree `git merge-tree --write-tree` gives for its parents, so a hand-resolved conflict or an extra edit inside a merge is refused, whoever made it ([#198 Q3](https://github.com/LyraLanguage/lyra/pull/205#issuecomment-7561750021)). Queueing is pinned to the head it checked, so GitHub refuses if the head moves afterwards. `--no-check-merge-trees` skips the check with a loud warning, for merges that were reviewed another way. It warns when no `**reviewer ·` review on the PR is on the given SHA or names it. It also refuses over unsettled overlaps (`coordinator.md`, "The merge queue"); `--overlap-ok <PR>` settles one for that run only, so the lasting record is the re-check review or your report. `--dry-run` checks and prints the plan, and passes a PR that waits only for Ysanne's approval. **After any PR merges**, `merge.py N --after-merge` names the open PRs it affects, removes its review labels, and moves it, and any issue it closes that is on the board, to Done. git runs in the clone the script lives in, whose `origin` must be this repo. `test_merge.py` unit-tests the gate.
- **`board.py N [--status S] [--lean TEXT]`** adds issue or PR #N to the board if it's missing and sets its fields, keeping the `needs-decision`/`needs-attention` labels in step with Status. `board.py --list [--status S]` lists the board. Status names come from the project, and matching ignores case and treats `-` as a space.
- **`relay.py --since 6h|<ISO time> [--full]`** prints Ysanne's comments, reviews, new issues and PRs, and issue or PR events (merges, closes, labels, ...) since then, oldest first, matched by her numeric user id (`LYRA_OWNER_ID`), never her login. It keeps no state, unlike the poller.

## The decision board by hand

The bot maintains the board with `gh project`:
```
gh project item-add 1 --owner LyraLanguage --url <issue or PR URL>     # prints the item id
gh project field-list 1 --owner LyraLanguage                          # field ids and option ids
gh project item-edit --project-id <project id> --id <item id> --field-id <Status field id> --single-select-option-id <option id>
gh project item-edit --project-id <project id> --id <item id> --field-id <Lean field id> --text "<one-line lean>"
```
(`gh project view 1 --owner LyraLanguage --format json` gives the project id.)

## The poller's state

Progress is saved in `poll_state.json` next to `GH_CONFIG_DIR`, so restarts neither drop nor repeat events. Only one poller can run per state file: it holds an OS lock on `poll_state.json.lock` and a second instance exits at once, naming the first one's pid (two instances split events between them, and one swallowed a merge on 2026-12-07, #150). The lock dies with its process, so a crash leaves nothing to clean up. The poller runs only while the Claude Code session is open. After a restart it reports everything since its last check.
