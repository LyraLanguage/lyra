# Claude Code setup for Lyra

How agents working on Lyra act on GitHub, and how to set that up on a new machine. Background and the decisions behind it: issue #10.

## The bot identity

Agents act as **`lyra-agent-app[bot]`**, a GitHub App installed on this repo, so their issues, comments, PRs, pushes and commits are distinguishable from Ysanne's. Ysanne is identified by her own login, **`au-to-pi-lot`**, never as "whoever isn't the bot": the repo is public, so anyone else can comment, and their comments carry no authority. Installation tokens expire after an hour. `bin/bot_token.py` mints them from the App's private key and keeps a dedicated `gh` config dir holding a fresh one. A PreToolUse hook runs it before every shell command (a no-op unless the token has under 10 minutes left).

Git follows the same identity, via environment variables that apply only inside Claude sessions:
- pushes to `git@github.com:` are rewritten to HTTPS and authenticated with `gh auth git-credential`, i.e. the App token (Git Credential Manager is bypassed);
- commits are authored and committed as `lyra-agent-app[bot] <355583250+lyra-agent-app[bot]@users.noreply.github.com>`.

`main` is protected by a ruleset (PRs required, no force-push or deletion), and the App is not on the bypass list.

## Setting up a machine

1. Put the App's private key outside the repo, e.g. `~/.config/lyra-agent-app/<name>.private-key.pem`.
2. Create `.claude/settings.local.json` (gitignored), adjusting paths:

```json
{
  "env": {
    "LYRA_APP_ID": "5720800",
    "LYRA_APP_INSTALLATION_ID": "181072172",
    "LYRA_APP_KEY": "C:\\Users\\<you>\\.config\\lyra-agent-app\\<name>.private-key.pem",
    "GH_CONFIG_DIR": "C:\\Users\\<you>\\.config\\lyra-agent-app\\gh",
    "GIT_AUTHOR_NAME": "lyra-agent-app[bot]",
    "GIT_AUTHOR_EMAIL": "355583250+lyra-agent-app[bot]@users.noreply.github.com",
    "GIT_COMMITTER_NAME": "lyra-agent-app[bot]",
    "GIT_COMMITTER_EMAIL": "355583250+lyra-agent-app[bot]@users.noreply.github.com",
    "GIT_CONFIG_COUNT": "3",
    "GIT_CONFIG_KEY_0": "url.https://github.com/.pushInsteadOf",
    "GIT_CONFIG_VALUE_0": "git@github.com:",
    "GIT_CONFIG_KEY_1": "credential.https://github.com.helper",
    "GIT_CONFIG_VALUE_1": "",
    "GIT_CONFIG_KEY_2": "credential.https://github.com.helper",
    "GIT_CONFIG_VALUE_2": "!gh auth git-credential"
  },
  "hooks": {
    "PreToolUse": [
      {
        "matcher": "Bash|PowerShell",
        "hooks": [
          {
            "type": "command",
            "command": "python",
            "args": ["<absolute path to this repo>\\.claude\\bin\\bot_token.py"],
            "timeout": 30
          }
        ]
      }
    ]
  }
}
```

   The hook path is absolute so it still resolves from subagent worktrees.
3. Restart Claude Code, then check: `gh api graphql -f query='{ viewer { login } }'` should print `lyra-agent-app[bot]`, and `git remote get-url --push origin` should print an `https://` URL.

Requirements: Python 3 and an `openssl` binary (Git for Windows ships one). No pip packages.

### The main session is the coordinator

`claude` started anywhere in this repo runs as the **coordinator**, `agents/coordinator.md`, with nothing to remember: the tracked `.claude/settings.json` sets `"agent": "coordinator"`. That file's body becomes the session's system prompt, so its rules survive compaction, and CLAUDE.md loads alongside it as usual. It replaces Claude Code's default system prompt rather than adding to it, as a subagent's prompt does. `model` is left unset, so the session's own choice (`--model`, `/model`) applies, and `tools` is unset, so it has every tool. The same file denies `Agent(coordinator)`, so no session can spawn the coordinator as a subagent. `claude --agent <name>` overrides the setting for one session, for example to start a plain session with `--agent claude`.

## Pre-push check

Implementers, qa and the custodian run `python .claude/bin/check.py` before every push or PR, instead of a hand-typed recipe. It runs these checks and prints one summary table, exiting non-zero if any fails:
- **branch**: after `git fetch origin main`, HEAD contains `origin/main`;
- **eol**: no tracked text file has CRLF in the index or the working tree (Python's text-mode writes produce it on Windows despite `.gitattributes`); binaries, `-text` files and ones that ask for `eol=crlf` are skipped. A checkout that predates `.gitattributes` may keep CRLF files: delete them and check them out again;
- **scripts**: the unit tests for these scripts (`.claude/bin/test_*.py`);
- **build**: CMake configure and build in `build-check/`, finding the vcpkg toolchain in the main checkout when run in a worktree;
- **tests**: `ctest`, the default tier;
- **docs**: `lyra doc --markdown` matches `docs/reference/`;
- **gc**: the default tier again under `LYRA_GC_STRESS`, in `build-check-gc/`.
- **sanitize**: only with `--sanitize`, the suite under UBSan and/or ASan ([Linux checks in WSL](#linux-checks-in-wsl), "Sanitizers").

`--skip gc,docs` skips checks, `--heavy` adds the heavy tier, and `--quick` limits the GC-stress run to the test files changed since `origin/main`, for iterating; the run before a push is the full one. A failing check prints the relevant part of its output and the path to its full log. The full check takes 5 to 10 minutes on a warm Windows Debug build on this machine, depending on how many other agents are building, most of it the GC-stress run of `test_eval`. CI runs the script tests too, in the Linux and Windows CMake jobs.

## Linux checks in WSL

Several PRs have passed `check.py` on Windows and then failed on Linux CI. On a Windows machine with WSL 2, `python .claude/bin/check.py --linux` runs the same checks on Linux, before the push (#298). It takes the other flags too (`--skip`, `--quick`, `--heavy`, `--jobs`), plus `--cc gcc|clang` for the compiler (gcc by default, as in CI) and `--sanitize` for sanitizer builds (below).

- **What it checks: the commit, not the working tree.** HEAD is cloned onto the Linux filesystem and `check.py` runs there, so commit first (a WIP commit will do); the summary warns about uncommitted changes it left out. The build is the Linux CI one: Unix Makefiles, Debug, `-DLYRA_HEAVY_TESTS=ON`, then the GC-stress build. The branch check compares against the `origin/main` the Windows side has just fetched.
- **Not CI's compilers.** The distro is Fedora, whose GCC and Clang are newer than the Ubuntu runner's, so a warning or a bug can show up in one and not the other. CI stays the authority; this catches Linux-only failures early.
- **Timing:** on this machine (a 4-core i5-8350U, shared with other agents), the first run took about 15 minutes, 5 of them vcpkg building the dependencies once into its binary cache; later runs take 5 to 10, depending on what else is running. Nearly all of that is the GC-stress run of `test_eval` (5 minutes of CPU alone; CI's runner does it in one), so it costs about what the Windows check does. `--skip gc` makes it about a minute. Before a push, `implementer.md` asks for `--linux --skip gc` when the change touches the C build, and nothing otherwise ([#315 Q1](https://github.com/LyraLanguage/lyra/pull/315#issuecomment-7758442653)); the full run is there for GC or platform work. Provisioning took 2 minutes.
- **Failures** print as on Windows. The run's directory is then kept, at the path printed, which is also reachable from Windows as `\\wsl.localhost\<distro>\...`, so the full logs can be read. Kept and stale runs are swept after two days; `python .claude/bin/wsl.py clean` removes them now, along with the vcpkg checkouts, skipping any that a running check is using.

**Sanitizers.** `check.py --linux --sanitize ubsan,address` (either or both) adds a `sanitize` check: a Debug build with UndefinedBehaviorSanitizer and AddressSanitizer with LeakSanitizer, in `build-check-san-<names>/`, and the test suite under it (plus the heavy tier with `--heavy`). Any report fails the test that hit it: a sanitizer that stops exits with status 99, which no test expects (its default, 1, is also Lyra's panic status), and `cli_process_test` also fails any case whose stderr holds a report. The failure shows each report's first line and frames, and the failing Check test or CLI case. With `--skip gc,docs` it is a sanitizer-only run.
- **What they catch** that the other checks don't: signed overflow and other undefined behaviour (Lyra's int wraparound must be done in unsigned arithmetic, so a signed overflow is a bug), out-of-bounds and use-after-free reads and writes, and leaks (each forked Check test is leak-checked when it exits, so a test that forgets `gc_free_all` fails too).
- **Both compilers:** gcc (the default) and `--cc clang` are green with both sanitizers, on both tiers. The constant-stack tests' budget is 8 times bigger in sanitizer builds, since instrumented frames are bigger (`TEST_STACK_BUDGET`, [ARCHITECTURE.md](../ARCHITECTURE.md#testing)). Without that, clang always failed them (#335), and GCC did once its frames grew.
- **Not with GC stress.** The sanitizer build is a plain Debug one, since GC stress under ASan would multiply two slowdowns; the `gc` check stays a separate build.
- **Cost**, on this machine: 2 to 7 minutes for both sanitizers on the default tier, depending on what other agents are building, and 9 to 12 for one sanitizer with `--heavy` under load. `--linux --skip gc` takes about 1. Most of it is the instrumented build and `test_eval`.
- **Building by hand:** `cmake -S . -B build-san -DLYRA_SANITIZE=undefined,address` on Linux, GCC or Clang; CMake refuses it under MSVC. CMake puts `UBSAN_OPTIONS`, `ASAN_OPTIONS` and `LSAN_OPTIONS` on every ctest entry. UBSan stops at the first report through `halt_on_error=1` rather than `-fno-sanitize-recover`, which would abort even on a suppressed report, so to run a binary outside ctest, set `UBSAN_OPTIONS=halt_on_error=1` yourself.
- **Suppressions** are in `tests/sanitizers/ubsan.supp` and `lsan.supp`, each entry with a comment saying why it isn't a bug. A real bug gets an issue, not a suppression.
- **Valgrind** is provisioned (`valgrind ./build/test_x` works in WSL) but not wired into `check.py`: ASan finds the same errors and leaks many times faster. TSan waits for green threads (#236).

**Setting up.** WSL 2 must be installed (`wsl --install`, by Ysanne: it needs admin and a reboot). The default distro is used; set `LYRA_WSL_DISTRO` to pick another, but not `docker-desktop`, Docker's internal one. Then, once per machine:

```
python .claude/bin/wsl.py provision
```

It installs the toolchain as root with `dnf` (`wsl_provision.sh`; root needs no password in WSL). Re-running it is safe and takes a second when nothing is missing; a later tool (AFL++) is one more line in its package list. It targets Fedora; another distro would need its own package list.

**When WSL isn't available**, `check.py --linux` fails at once with what to do: install WSL (`wsl.exe` not found), install a distro, provision it (names the missing tools), or restart WSL with `wsl --shutdown` if it doesn't answer within two minutes. It never hangs on a missing WSL. Then rely on `check.py` and Linux CI, and say in the PR that the Linux check didn't run.

**Performance.** `python bench/instr.py --linux --base origin/main` compares the instruction counts of HEAD and main under `perf stat` (#298). Instruction counts hold still while other agents build, so one run can judge a GC or evaluator change; wall time can't. Use it for a PR that might slow Lyra down, and put the table in the PR. Details and noise levels: [bench/README.md](../bench/README.md).

**Other commands in WSL.** `.claude/bin/wsl.sh run -- CMD...` runs any command in a fresh Linux-side clone of HEAD, with `VCPKG_ROOT` set to vcpkg at the submodule's commit, and exits with CMD's status (`--keep always` keeps the clone; `--no-tree` runs in the WSL home directory instead). Call `wsl.sh` from Git Bash rather than `python wsl.py`: Git Bash rewrites arguments that look like POSIX paths (`/usr/bin` becomes `C:/Program Files/Git/usr/bin`) when it starts a Windows program, and `wsl.sh` turns that off. `wsl.py` refuses arguments that look rewritten.

**How it works**, for whoever extends it (fuzzing is a later deliverable of #298). `wsl.py` runs `wsl_run.sh` in the distro, which keeps its state under `~/.cache/lyra-wsl/`:
- `mirror.git`, a bare repo that commits are fetched into from the Windows repo by SHA. Each keeps a ref, `refs/lyra-wsl/<sha>`, so later fetches negotiate against them and only new objects cross `/mnt/c`. Every fetch lands as one pack, the newest 200 refs are kept, and once there are more than 20 packs, `gc` repacks the mirror and drops what only pruned refs reached.
- `vcpkg/<commit>/`, shallow vcpkg checkouts per submodule commit, bootstrapped once.
- `runs/<worktree>-<commit>-<pid>-<random>/`, one clone per run.

vcpkg's binary cache (`~/.cache/vcpkg/archives`) keeps built packages across runs. Everything shared is guarded by `flock`: the mirror by one lock, each run directory by a lock its run holds for its whole life (on the directory itself), each vcpkg checkout by a lock file that runs share and its bootstrap holds exclusively. Lock files are never deleted. `clean` and the stale-run sweep remove only what they can lock, so concurrent runs from different worktrees never lose a tree. `test_wsl_run.py` tests the script under plain bash on Linux CI, with a stub `wslpath`.

## File references on GitHub

Ysanne reads agent text on GitHub and wants to click through to the code, so in anything an agent writes there (issue comments, PR bodies including the Reviewer's summary block, reviews, research findings), a reference to a file and line is a permalink pinned to a commit, with a line or range anchor: `https://github.com/LyraLanguage/lyra/blob/<commit_sha>/src/builtins/intrinsics.c#L785` (a range is `#L10-L15`). The link text can stay short: [`src/builtins/intrinsics.c:785`](https://github.com/LyraLanguage/lyra/blob/<commit_sha>/src/builtins/intrinsics.c#L785).

- **Which commit:** the one you read the line number from, since line numbers shift between commits. For code on a PR, the PR's head SHA (`gh pr view N --json headRefOid -q .headRefOid`); for code on `main`, main's SHA after a `git fetch` (`git rev-parse origin/main`); for your own unpushed work, push first, then `git rev-parse HEAD`. Take the line numbers from that same commit: a worktree that isn't on it gives a link that works but points at the wrong line. A branch name in the URL is not a permalink, since it moves.
- **Always a full SHA**, not a short one or a branch name.
- **Scope:** GitHub text only. Terminal output and reports back to the coordinator keep plain `path:line`.

Each agent file that writes on GitHub states this or points here (custodian and qa through `implementer.md`), so the recipe lives in one place.

## Opening PRs with `open_pr.py`

`bin/open_pr.py` opens (or, with `--update`, edits) a PR from the current branch with the house body layout from `agents/implementer.md`: the reviewer-summary block with the open questions, the Summary, the collapsed implementer's write-up, `Closes #N` / `Refs #N` and the attribution footer. It exists because agents kept getting the layout slightly wrong, and because a fixed shared temp file (`/tmp/b2.md`) let one agent's body overwrite another's (#187). The body goes to `gh` on stdin as UTF-8 bytes, so there is no temp file and the footer's emoji survives Windows.

The input is a Markdown file of `## Section` blocks: `Questions` (`None.`, or bullets `- **Q1. topic:** ...` with bold, increasing IDs; they continue the issue's, so the first needn't be Q1), `Summary`, `Tier` (starts with `mechanical`, `specified` or `design`), `Judgment calls`, `Testing`, and optional `Concerns` and `Ergonomics`. A missing required section, a malformed questions block or a bad tier stops it before anything is pushed. Keep the file in a per-PR subdirectory of your scratchpad (`<scratchpad>/pr<N>/`), not a fixed `/tmp` name.

```
python .claude/bin/open_pr.py <scratchpad>/pr<N>/pr.md --model "Opus" --title "..." --closes 12 --label
```
`--refs N` instead of `--closes N` for a PR that isn't the last of its issue; with `--update`, leave both out to keep the body's existing `Closes`/`Refs` lines (all of them, any GitHub closing keyword, kept as `Closes`), or give them to replace the lot (the dropped ones are printed); `--label` applies `tier: <tier>` from the proposal (normally leave it off: the coordinator labels once the reviewer has confirmed the tier); `--board` adds the PR to the decision board through `board.py` with Status "In progress" for a new PR (with `--update` the status is left alone if the PR is already on the board, so a "Needs attention" set later survives; not "Needs attention", which is for when it waits on Ysanne; `--board-status S` and `--lean TEXT` override, see "The decision board"); `--draft`, `--dry-run` (print the body) and `--no-push` are also there. `--update` finds the PR whose head is the local branch's name, or takes `--pr N`, which wins. A branch with no PR of its own is refused, naming the PR its upstream has: git can't tell a worktree branch named differently from the PR's (rerun with `--pr N`) from a `part2` cut from `origin/part1` (which must not update part1's PR), so the upstream is never used on its own; it prints which PR it is updating, and refuses a fork PR (those are Ysanne's alone); it pushes HEAD to the PR's head branch (`git push origin HEAD:<head>`, never forced), then checks with `git ls-remote` that origin's head is local HEAD and fails loudly if not (it once reported success with the remote behind, #268; `--no-push` skips both), keeps the reviewer's summary as it is on GitHub and only *adds* `## Questions` entries whose Q-ID isn't on GitHub yet, leaving the reviewer's rewordings and additions and the coordinator's **Answered:** lines as they are (`--replace-question Q3`, repeatable, overwrites an open one on purpose). Tests: `python .claude/bin/test_open_pr.py`.

## Review tiers and merging

Every agent PR carries one of three labels, `tier: mechanical`, `tier: specified` or `tier: design` (defined in `agents/reviewer.md`, applied by the coordinator once the reviewer has confirmed the tier). The bot merges `tier: mechanical` PRs itself with `bin/merge.py N --sha <reviewed SHA>` ("Coordinator scripts" below), which makes a merge commit, so the history keeps its "Merge pull request #N" shape. That needs the App to have write access to pull requests and contents. `<reviewed SHA>` is the head the reviewer passed: its **Ready** report names it, and so does every review (`agents/reviewer.md`). The merge is pinned (`--match-head-commit`) to the PR's head as `merge.py` checked it, which after any `update-branch` is a later commit than the reviewed SHA; the pin makes GitHub refuse the merge if the head moves after the check. `merge.py` accepts that later head only if every commit added since the reviewed SHA is a clean merge from `main` (its tree check, [#198 Q3](https://github.com/LyraLanguage/lyra/pull/205#issuecomment-7561750021)); anything else, including a conflict resolved by hand, needs a re-review. So the flow is: let any `update-branch` finish and CI go green on the current head, do the interaction re-check or skip it under the rule in "Keeping PRs current" below, then run `merge.py`.

**Signalling review state on the PR.** Ysanne has merged PRs that were still under review, so the PR itself says where it is. The reviewer's first action is a status comment, `⏳ Under review (round N, at <sha>). Please don't merge yet.`, plus the `under-review` label; when it finishes it edits that comment to `✅ Review done (...)` with the verdict and removes the label (`agents/reviewer.md`, "Mark the review as running"). When the review is finished and the PR is ready for Ysanne to merge or look at (the reviewer said Ready, or every finding is fixed and re-reviewed, and the branch is current with `main` and CI green), the coordinator adds the `ready-to-merge` label and comments `✅ Ready to merge`. It removes `ready-to-merge` as soon as the PR changes again (a push, an `update-branch` that needs an interaction re-check, a fix round) or a new review starts (the reviewer's first `gh pr edit` removes it then, so a stale one never survives a review), and `merge.py` removes both labels on merge. `ready-to-merge` is not `needs-attention`: `needs-attention` (the board's "Needs attention") says Ysanne's attention is wanted, and a PR can have it while a question is still open and it must not be merged yet; `ready-to-merge` says the review process is complete. A specified or design PR waiting on Ysanne typically has both; a mechanical PR the coordinator merges itself needs neither.

The `main` ruleset requires the CI jobs (Linux CMake, Linux CMake GC stress, Windows MSVC) to pass before any merge, so GitHub itself refuses a merge on red CI. A PR that touches no C-relevant file still gets all three checks, which pass in seconds with their steps skipped (`ARCHITECTURE.md`, "Continuous integration"); `merge.py` counts those as green. The coordinator still runs `gh pr checks N` before merging, as a courtesy, so it doesn't attempt a merge that would be refused. The reviewer posts its review as a plain comment review (`gh pr review N --comment`), because GitHub doesn't let an account approve or request changes on its own PR, and every agent PR is the bot's.

### Keeping PRs current with `main`

Merge-order hazards, such as #129/#152 (git reported no conflict, but a test written for the old `foldr` argument order silently stopped testing anything), are removed by requiring every PR to contain `main`'s tip before it merges. GitHub enforces that with **"Require branches to be up to date before merging"** in the `main-no-merge-without-pr` ruleset (Settings, Rules, Require status checks; `strict_required_status_checks_policy`). It is on (Ysanne enabled it), so a stale PR can't merge, and the coordinator's updates below keep PRs from piling up blocked:

1. **Update.** After every merge to `main` (the poller's `[#N PR merged]` line for Ysanne's merges, which it prints because she isn't a bot, and straight after the coordinator's own merges, which the poller ignores), run `gh pr update-branch M` on every other open PR. It merges `main` into the PR on GitHub's side, and CI reruns. `merge.py` runs these updates itself, after its own merge or, for Ysanne's, with `--after-merge`. Use merge commits, not `--rebase`: a rebase force-pushes over branches that implementers and reviewers have checked out. An implementer who gets a PR back after an update runs `git pull` (or fetches and merges) before pushing, and never `--force`.
2. **Conflicts.** If GitHub reports one, the PR goes back to its implementer through `SendMessage`.
3. **Re-review.** CI alone misses semantic hazards, so after an update the reviewer checks the PR against what just merged (`agents/reviewer.md`, "Interaction re-checks"). If the merged PR clearly doesn't touch the same area (say, a `.claude/`-only change against a C change), the coordinator may skip the re-review and say so in its report.

Updates cost O(n^2) CI runs in the number of open PRs, which is fine at two or three. Move to GitHub's merge queue once open PRs routinely exceed about four, or the custodian's counts (see "Tiering metrics") show update or re-review churn.

### Review rounds and escalation

The reviewer posts one review per round, and the PR thread carries the dialogue between rounds, since each round's reviewer is a fresh agent:
1. The coordinator relays the review to the implementer (below).
2. The implementer answers every finding on the PR, **Fixed in `<sha>`**, **Disagree** or **Question** (or **Deferred to #K** for a nit), and pushes its fixes (`agents/implementer.md`, "Answering a review").
3. The next round's reviewer reads those answers before the diff. It withdraws each disputed finding or upholds it with a counterargument, and answers questions (`agents/reviewer.md`, "Replies and disputes").
4. An upheld finding goes back to the implementer, which has the last word: it fixes it, or posts it on the PR as a question for Ysanne and reports **Questions**.

Three rounds at most, counted since Ysanne's (`au-to-pi-lot`) last comment or review on the PR: each reply from her resets the count. Disputes don't count: a round counts only when the implementer fixed at least one of its blocking findings, and a dispute that reaches Ysanne is settled by her answer, which resets the count. Each review names its round in its first line (`agents/reviewer.md`, "Rounds"). A round-3 review that still has blocking findings ends with **Reconsider the approach**, and the implementer leads and finishes the conversation (Ysanne on #322 Q2): the coordinator resumes it with the review, waits for its replies on the PR (and any fixes), and starts no further review round (if the reply pushed fixes, the board item says that the Reviewer's summary predates them). The coordinator then puts the PR on the decision board as Needs decision, with the reviewer's account of what kept going wrong, and the PR waits for Ysanne, even if the implementer fixed every finding: one more fix or review, a different approach, or closing it.

**The coordinator relays, it doesn't paraphrase.** Restated as instructions, findings reach the implementer as orders it can't question, and its reasoning never reaches GitHub. So:
- Send the implementer the review's link and a one-line summary of the verdict, and say that it may disagree with a finding on the PR.
- Never present a finding as your own instruction, or restate it as what to do: the review is the reviewer's, and the implementer answers it.
- Label any requirement of your own (scope, priorities, merge order) as yours, apart from the review.
- A review that ends in **Question for Ysanne**, and an implementer's **Questions** report on an upheld finding, go to her like any other question (board, the PR's open-questions list). The implementer fixes the review's other blocking findings meanwhile and leaves the code in question alone; the next round's reviewer checks those fixes and leaves the question to her.
- If the implementer reports back without replying on the PR, send it back to post the replies before starting the next reviewer.

**Each round gets a fresh reviewer, not a resumed one** (implementers are still resumed with `SendMessage`). Brief it with the link to the previous review, the commit that review reviewed and the implementer's reply to it, and, when the previous review was a **Question for Ysanne** or the implementer took a finding to her, with her answer. It is cheaper than resuming (the 2026-12-08 token numbers on #155) and avoids the "worktree could not be verified" resume failures (#150).

### Open questions for Ysanne

When the coordinator raises or relays a question, on an issue, a PR or the board, it gives it the next free ID on that thread (`agents/reviewer.md`, "Question IDs").

The Reviewer's summary block on each PR opens with a list of the questions awaiting Ysanne (format in `agents/reviewer.md`, "Open questions"). The implementer writes the first version when it opens the PR; the reviewer keeps and refreshes that list rather than replacing it. The coordinator keeps it current between reviews: whenever it relays an answer (or raises a question for the PR, including one on the linked issue that blocks it), it edits the block in the PR description, moving the question to `Answered:` with a link to her comment (for an answer given in session, to the comment the coordinator first posts on the issue recording it). The reviewer re-derives the list on every review, Changes needed included. Edit only the open-questions lines, even if the placeholder is still in place.

### Tiering metrics

The custodian measures each run whether tiering is working (`agents/custodian.md`). The window runs from the previous report's end date to today; the first report starts at 2026-12-06, when tier labels began (#125). In Git Bash, with `R=LyraLanguage/lyra` and `FROM=<YYYY-MM-DD>`:

**PRs that reached Ysanne, by tier.** Every PR merged in the window, with its tier label and who merged it:
```
gh pr list -R $R --state merged --search "merged:>=$FROM" --limit 200 --json number,labels,mergedBy \
  --jq '.[] | [.number, (.labels|map(.name|select(startswith("tier: ")))|join(",")), .mergedBy.login] | @tsv'
gh pr list -R $R --state closed --search "closed:>=$FROM is:unmerged" --limit 200 --json number,title
```
A PR merged by `au-to-pi-lot` reached Ysanne; one merged by `app/lyra-agent-app` merged without her. Count both groups by tier (`none` for an unlabelled PR), and count PRs closed unmerged separately. A merge by anyone else is an anomaly: count it in neither group, list it on its own, and flag it in the trend line.

**Review rounds per PR.** For each PR closed in the window, and each PR still open, count the reviewer's reviews (each starts `**reviewer ·`, except interaction re-checks, which are not rounds) and the escalations among them (first line ends `· reconsider the approach`):
```
for state in closed open; do
  search=$([ "$state" = closed ] && echo "closed:>=$FROM" || echo "is:open")
  for n in $(gh pr list -R $R --state $state --search "$search" --limit 200 --json number --jq '.[].number'); do
    printf '%s\t%s\t%s\n' "$state" "$n" "$(gh api repos/$R/pulls/$n/reviews --paginate \
      --jq '[.[] | select((.body|startswith("**reviewer")) and (.body|split("\n")[0]|contains("interaction re-check")|not))] | "\(length)\t\(map(select(.body|split("\n")[0]|contains("reconsider the approach")))|length)"')"
  done
done
```
These are raw totals, not reset by Ysanne's replies or adjusted for disputes. For closed PRs, report the median and maximum, and list every PR at three rounds or more. Report open PRs with two or more rounds separately, as currently looping. PRs with no reviewer review predate the reviewer agent, or haven't been reviewed yet; leave them out.

**Disputes.** For the same PRs, count the disputed findings the reviewer withdrew and those it upheld, and among the upheld ones those the implementer took to Ysanne rather than fixing (`agents/reviewer.md`, "Replies and disputes"). Many withdrawals suggest reviews that are too quick to block; many taken to Ysanne, disputes agents can't settle between themselves:
```
for n in <the PR numbers above>; do
  gh api repos/$R/pulls/$n/reviews --paginate \
    --jq '.[] | select(.body|startswith("**reviewer")) | .body | scan("(?m)^- \\*\\*(Withdrawn|Upheld)\\*\\*") | "'"$n"'\t\(.[0])"'
  gh api repos/$R/issues/$n/comments --paginate \
    --jq '.[] | select(.body|startswith("**implementer")) | .body | scan("(?m)^- \\*\\*B[0-9]+\\*\\* \\(.*\\): \\*\\*For Ysanne as") | "'"$n"'\tFor Ysanne"'
done | sort | uniq -c
```

**Update churn.** For each PR merged in the window, count the commits whose message starts "Merge branch" (what `gh pr update-branch` adds), and the interaction re-checks among its reviews (first line contains `interaction re-check`, `agents/reviewer.md`). Raw totals and the maximum, with PR numbers; they feed the merge-queue threshold above:
```
for n in $(gh pr list -R $R --state merged --search "merged:>=$FROM" --limit 200 --json number --jq '.[].number'); do
  printf '%s\t%s\t%s\n' "$n" \
    "$(gh api repos/$R/pulls/$n/commits --paginate --jq '[.[] | select(.commit.message|startswith("Merge branch"))] | length')" \
    "$(gh api repos/$R/pulls/$n/reviews --paginate --jq '[.[] | select(.body|split("\n")[0]|contains("interaction re-check"))] | length')"
done
```

**Reverts and follow-up fixes on mechanical merges.** A problem can surface weeks after a merge, so look back over every `tier: mechanical` PR merged in the last 60 days, and list what cross-referenced it during the window:
```
for n in $(gh pr list -R $R --state merged --label "tier: mechanical" --search "merged:>=<60 days ago>" --limit 200 --json number --jq '.[].number'); do
  gh api repos/$R/issues/$n/timeline --paginate --jq ".[] | select(.event==\"cross-referenced\" and .created_at >= \"$FROM\") \
    | [\"#$n\", .source.issue.number, (if .source.issue.pull_request then \"PR\" else \"issue\" end), .source.issue.title] | @tsv"
done
git log origin/main --since="$FROM" -i --grep='^revert' --format='%h %s'
```
Read each cross-reference and count it only if it reverts the mechanical PR or fixes something that PR broke (implementers write `Fixes a regression from #N` for those, `agents/implementer.md`). A revert through GitHub's button says `Reverts LyraLanguage/lyra#N` and so shows up as a cross-reference. A revert made with `git revert` says `This reverts commit <sha>`: find its PR with `gh api repos/$R/commits/<sha>/pulls --jq '.[].number'`. Bug issues that blame a mechanical PR without linking it are found only by reading; mention any you know of.

## The decision board

The [decision board](https://github.com/orgs/LyraLanguage/projects/1) is org project #1, linked to the repo. It lists the issues and PRs that need Ysanne. Its fields:
- **Status** (single select): Needs decision / Needs attention / Ready / In progress / Blocked / Shelved / Done.
- **Lean** (text): the coordinator's one-line recommendation for a Needs-decision item.

The labels `needs-decision` and `needs-attention` mirror the two waiting statuses, so the repo's issue lists show them too. Ysanne answers in the item's own thread, not on the board.

The bot maintains the board with `gh project`:
```
gh project item-add 1 --owner LyraLanguage --url <issue or PR URL>     # prints the item id
gh project field-list 1 --owner LyraLanguage                          # field ids and option ids
gh project item-edit --project-id <project id> --id <item id> --field-id <Status field id> --single-select-option-id <option id>
gh project item-edit --project-id <project id> --id <item id> --field-id <Lean field id> --text "<one-line lean>"
```
(`gh project view 1 --owner LyraLanguage --format json` gives the project id.) Keep the matching label in step whenever Status changes.

## Posting comments with `comment.py`

`bin/comment.py FILE --on N` posts a comment on issue or PR N from a file (`-` for stdin) and prints its URL; `comment.py FILE --edit ID` replaces the body of comment `ID` (the number after `issuecomment-`), which is how a reviewer updates its status comment. It refuses an empty or whitespace-only body and sends UTF-8 JSON, so it avoids the worktree sandbox's refusal of `gh issue comment` heredocs and the empty `--body-file` that wipes text. Tests: `python .claude/bin/test_comment.py`.

## Coordinator scripts

Three scripts in `bin/` replace the coordinator's longest `gh` incantations (#198). They act as whoever `gh` is logged in as (the bot, in a session), share helpers in `bin/lyra_github.py`, and print usage with `--help`.

- **`merge.py N --sha <reviewed SHA>`** merges a PR the way "Review tiers and merging" describes. It refuses, listing every reason, unless CI is all green, `mergeStateStatus` is `CLEAN`, the PR is labelled `tier: mechanical` (`--allow-tier specified|design` once Ysanne has approved it), it doesn't carry the `under-review` label (`--ignore-under-review` for a review that died without clearing it), the reviewed SHA is an ancestor of the head, and `git rev-list --no-merges <head> ^<sha> ^origin/main` prints nothing. Every merge commit since the reviewed SHA must also have exactly the tree `git merge-tree --write-tree` gives for its parents, so a hand-resolved conflict or an extra edit inside a merge is refused, whoever made it ([#198 Q3](https://github.com/LyraLanguage/lyra/pull/205#issuecomment-7561750021)). That needs git 2.38 or later, and an older git is a refusal. `--no-check-merge-trees` skips the check with a loud warning, for merges that were reviewed another way. It warns when no `**reviewer ·` review on the PR is on the given SHA or names it. It merges pinned to the head it checked (`--match-head-commit`), runs `gh pr update-branch` on every other open PR, and removes the `under-review` and `ready-to-merge` labels, and moves the PR, and any issue it closes that is on the board, to Done. The interaction re-check stays a judgment, made before running it. `--dry-run` checks and prints the plan. **After Ysanne merges a PR**, run `merge.py N --after-merge`, which does only the after-merge steps. git runs in the clone the script lives in, whose `origin` must be this repo. `bin/test_merge.py` unit-tests the gate.
- **`board.py N [--status S] [--lean TEXT]`** adds issue or PR #N to the board if it's missing and sets its fields, keeping the `needs-decision`/`needs-attention` labels in step with Status. `board.py --list [--status S]` lists the board. Status names come from the project, and matching ignores case and treats `-` as a space.
- **`relay.py --since 6h|<ISO time> [--full]`** prints Ysanne's comments, reviews, new issues and PRs, and issue or PR events (merges, closes, labels, ...) since then, oldest first, matched by her numeric user id (`LYRA_OWNER_ID`), never her login. It keeps no state, unlike the poller.

## Coordinator reports

The coordinator follows the temp-file rule in `agents/implementer.md` ("Temp files"): its scratch files go under a subdirectory named for the issue or PR, never a fixed name.

The coordinator's reports to Ysanne (what merged, what waits on her, research posted) live on the pinned issue #155, "Coordinator reports (running log)", so a session restart or context reset doesn't lose them. Each report is one comment, headed `**coordinator · report, <date>**`. Decisions are not made there: a question or PR that needs Ysanne is still answered in its own thread, and the report only links to it. The poller ignores bot comments, so these comments wake nobody; Ysanne reads them when she chooses, and her replies there are picked up by the poller like any other comment by a person. They wake the coordinator only while the poller is running (it runs while anything awaits her); otherwise the coordinator sees them when the poller next starts.

Each report also carries one line per task finished in the period: tokens, tool uses, the PR number and whether the PR is docs-only (from the subagent's completion notice). The custodian reads these lines for token outliers and repeated waste (`agents/custodian.md`), so a report without them leaves it nothing to measure.

Small edits to an existing PR (a body fix, a relink, a typo) go through `gh pr edit` directly or a fresh Haiku agent, never a resumed implementer or reviewer: resuming reloads that agent's whole context to change a line.

## Watching for replies

`bin/poll_github.py` prints one line per new event by a person (bot accounts, our App included, are ignored): comments on issues and PRs, inline review comments, reviews on open PRs, new issues or PRs, and merges and closures (merged PRs, PRs closed unmerged, closed issues), which are the cue to pull `main`, clean up worktrees and post the closing Decision comment. Ysanne's own events print as they are. Events by anyone else start with that person's role on the repo, from GitHub's collaborator-permission endpoint: `[admin]`, `[maintain]`, `[write]`, `[triage]` or `[read]` (on a public repo everyone has at least `read`), `[none]` if GitHub doesn't know the login, or `[?]` if the lookup failed. `[read]` usually means someone who isn't a collaborator at all (on a public repo everyone has read). They are worth knowing about, but never a decision or an approval: authority comes from Ysanne's login alone, not from any role, so even an `[admin]` event isn't hers. Her login comes from `LYRA_OWNER` (default `au-to-pi-lot`). The coordinator runs it as a **background shell command** (not under Monitor):

```
python .claude/bin/poll_github.py --interval 60 --exit-on-event
```

It polls silently and exits as soon as it reports something, which wakes the coordinator exactly once. The coordinator handles the events and starts it again. A quiet stretch therefore costs no model tokens at all, so it can run all day while Ysanne is away. (Monitor would also work, but Monitor expires every 30 minutes, and each re-arm is a model turn.) Single failed polls go only to stderr. Five failures in a row produce a `[poller] failing` line and an exit, so a persistent problem still surfaces.

Progress is saved in `poll_state.json` next to `GH_CONFIG_DIR`, so restarts neither drop nor repeat events. Only one poller can run per state file: it holds an OS lock on `poll_state.json.lock` and a second instance exits at once, naming the first one's pid (two instances split events between them, and one swallowed a merge on 2026-12-07, #150). The lock dies with its process, so a crash leaves nothing to clean up. The poller runs only while the Claude Code session is open. After a restart it reports everything since its last check.

## Other languages (`lang.py`)

Researchers cite how Clojure, Racket, Zig and others behave; `bin/lang.py` lets them run it instead of trusting docs (#297). It runs a snippet in a Docker image built from `tools/langs/Dockerfile`. Docker must be installed and running.

```
python .claude/bin/lang.py --build                 # once, 30 to 45 minutes, 19 GB on disk (4.4 GB compressed)
python .claude/bin/lang.py clojure '(println (/ 1 3))'
python .claude/bin/lang.py zig path/to/snippet.zig # a file, the source text itself, or - for stdin
python .claude/bin/lang.py --versions
python tools/langs/smoke.py                        # hello-world per language; local only, not CI
```

The output starts with `# ran it: <language and version>` and ends with `# exit N`, so a finding can cite "ran it (Clojure 1.12.3)". `--timeout S` (default 60) and `--memory` (default 2g) adjust the limits; `--quiet` drops the header and footer. A program is its own source: Go, Rust and Zig snippets need a `main`, Racket and Rhombus add `#lang racket` / `#lang rhombus` if there is no `#lang` line, and Gleam's `main` lives in `src/snippet.gleam` of a prepared project with `gleam_stdlib`. Aliases such as `clj`, `scheme` (Chez), `lisp` (SBCL) are in `lang.py`.

**Sandbox.** The container runs with `--network none`, a read-only root filesystem, a 1 GB tmpfs `/tmp` (the only writable place), a memory limit, 512 processes, 2 CPUs, all capabilities dropped and a timeout that kills it. The repo is not mounted, and nothing else from the host is: the source goes in on stdin. This guards against accidents, not a determined attacker, so don't run code you haven't read. The program is also killed by `timeout` inside the container, so it stops even if the client is killed first (the Bash tool's 2-minute default, Esc), and `lang.py` removes the container on the way out.

In Git Bash on Windows an inline argument that starts with `/` is rewritten before Python sees it (`//` comments, Zig's `/(6,3)`): give such source as a file or on stdin (`-`). An argument that looks like a path (a slash, or an extension, and no spaces) but isn't a file is an error rather than being run as source.

| Language | Version | From |
|---|---|---|
| Racket | 9.3 (CS) | upstream installer, sha256 pinned |
| Rhombus | 1.1 (`rhombus-lib`, checksum `d88ba1cd`), on Racket 9.3 | `raco pkg` from the pinned `releases/1.1` and Racket 9.3 catalogs |
| Clojure | 1.12.3, CLI 1.12.8.1686, on OpenJDK 21 | upstream installer, sha256 pinned; Clojure itself pre-fetched |
| Julia | 1.13.5 | upstream tarball, sha256 pinned |
| Zig | 0.17.1 | upstream tarball, sha256 pinned |
| SBCL | 2.5.2 | Debian trixie |
| Chez Scheme | 10.0.0 | Debian trixie |
| Go | 1.24.4 | Debian trixie |
| Rust | 1.85.1 (`rustc` only; no cargo at run time) | Debian trixie |
| OCaml | 5.3.0 | Debian trixie |
| Erlang/OTP | 27 | Debian trixie |
| Elixir | 1.18.3 | Debian trixie |
| Janet | 1.43.1 | built from the pinned source tarball |
| Gleam | 1.19.2 (compiles to Erlang) | upstream binary, sha256 pinned |
| C (`c`), C++ (`cpp`, C++23) | gcc / g++ 14.2 | Debian trixie |
| Python (`python`) | 3.13.5 | Debian trixie |
| Java | OpenJDK 21 (the source file is launched directly, so its first top-level class needs a `main`) | Debian trixie |
| Kotlin | 2.5.0 | upstream compiler zip, sha256 pinned |
| Scala | 3.10.1 | upstream tarball, sha256 pinned |
| C# (`csharp`), F# (`fsharp`) | .NET SDK 10.0.405 (LTS); F# runs as `dotnet fsi` | upstream tarball, sha256 pinned |
| Haskell | GHC 9.6.6 (`runghc`) | Debian trixie |
| Swift | 6.4.4 (`swiftc`, the Debian 13 toolchain) | upstream tarball, sha256 pinned |
| Nim | 2.4.4 | upstream tarball, sha256 pinned |
| Ruby | 3.3.14 | Debian trixie |
| Node.js (`node`), TypeScript (`typescript`) | Node 26.15.0 (LTS); TypeScript 5.9.3: `tsc` checks the types, then Node strips them and runs the file | upstream tarball, sha256 pinned; `tsc` from npm at the pinned version |
| Lean | 4.37.0, released 2026-12-14 (`lean --run` if there is a `def main`, else `lean`) | upstream tarball, sha256 pinned |
| Roc | 0.1.0, released 2026-11-30 (the new Zig-based compiler; an app needs a platform, and basic-cli 0.29.0 is cached) | upstream tarball, sha256 pinned |
| Fennel | 1.5.3 on Lua 5.4 | Debian trixie |
| Hy | 1.0.0 | Debian trixie |
| Crystal | 1.14.0 | Debian trixie |
| R | 4.5.0 (`Rscript`) | Debian trixie |
| Coalton | commit `a67e20f` (2026-12-21, tag `mine-v0.3.0`; Coalton has no releases of its own), on SBCL 2.5.2. Starts in package `coalton-user`, so Common Lisp symbols need `cl:` (`cl:format cl:t`). A non-exhaustive `match` is only a warning, and the run exits 0 | built into an SBCL core from the pinned commit; dependencies are archives of the Quicklisp dist 2026-11-29, sha256 pinned |
| Carp | 0.6.0 (compiled with gcc, not clang). A program needs `(defn main [] ...)` | built from the pinned source tarball with Stack (Stackage lts-20.12, GHC 9.2.6, snapshot pinned by `carp/stack.yaml.lock`); no 0.6.0 binary is released |

**Libraries.** Runs have no network, so a library is installed at build time at an exact version, and the `# ran it:` header names it. The set is small and chosen for what research keeps citing, which is mostly concurrency and async:

| Language | Libraries | How a snippet uses them |
|---|---|---|
| Python | Trio 0.29.0, anyio 4.8.0 | `import trio`, `import anyio` (Debian packages) |
| Rust | tokio 1.54.2 (full features), futures 0.3.34 | `use tokio::...`, edition 2021. The crates are built from `tools/langs/rust/Cargo.lock` and handed to `rustc` with `--extern`; there is no `cargo` at run time |
| Kotlin | kotlinx-coroutines 1.11.0 | `import kotlinx.coroutines.*` (a Coursier-resolved class path) |
| Scala | cats-effect 3.7.1, ZIO 2.1.28 | `import cats.effect.*`, `import zio.*` (the same) |
| Haskell | async 2.2.5; stm 2.5.1.0 ships with GHC | `import Control.Concurrent.Async`, `import Control.Concurrent.STM` |
| OCaml | Eio 1.3 (opam, on the system OCaml) | start the script with `#use "topfind";; #require "eio_main";;` |

A library a researcher needs that isn't here is no reason to work around it: say so in the findings, and the coordinator adds it (below).

The base image is pinned by digest, and `apt` reads the `snapshot.debian.org` date that image was built from (`DEBIAN_SNAPSHOT` in the Dockerfile, 2026-11-23), so a rebuild gets the same Debian packages. **Chez over Guile** for the Scheme: Racket CS is built on Chez, so it is the Scheme closest to the Racket one researchers will already be running, and the implementation compiler work on Lyra is most likely to learn from. Koka is not included (no static release binary, it wants Haskell to build): a follow-up. Lean, Roc, Swift and Node move fast, so they are pinned to the release current in December 2026. The `lang.py --versions` output is the authority on versions, since the image records each at build time (`/opt/lang/versions`); keep these tables in step.

**Adding a language** touches three files, all under `tools/langs/`: the `Dockerfile` (install it pinned, with a sha256 for any download, and pre-fetch any dependency, since runs have no network; anything it writes at run time must go to `/tmp`, e.g. a cache directory set by an `export` in `run.sh`), `run.sh` (a name in `LANGS`, a `version` line and a `run` branch that reads the program from stdin), and `smoke.py` (a hello-world). Then rebuild, run `smoke.py`, and add a row above. Use a multi-stage build when the language needs a compiler only to build, and put new `RUN` steps after the existing ones, so Docker's layer cache keeps the earlier languages.

**Adding a library** is the same recipe, in the library's language. Install it at an exact version at build time (a Debian package where one is current enough; otherwise `cs fetch --classpath` for JVM jars into `/opt/jvm-libs/<name>.cp`, opam for OCaml (its package list is an opam-repository commit pinned in the Dockerfile with a sha256), or a crate in `tools/langs/rust/Cargo.toml` with `Cargo.lock` regenerated by `cargo generate-lockfile` and committed). Make `run.sh` find it (a class path, `--extern`, `OCAMLPATH`). Add a `lang+library` snippet to `smoke.py`; it runs with the network off, so it proves the library works offline. Add a row to the library table, and say in the PR how much the image grew.
