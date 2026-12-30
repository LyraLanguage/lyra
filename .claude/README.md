# Claude Code setup for Lyra

How agents working on Lyra act on GitHub, and how to set that up on a new machine. Background and the decisions behind it: issue #10.

## Where the rest is

Each agent's rules are in its own file, `agents/<type>.md`. This file covers the setup; other shared topics are next to what they describe, so that an agent loads only what it needs:

| Topic | Where | Mainly for |
|---|---|---|
| Pre-push check, waiting on commands, file references on GitHub, `open_pr.py`, `comment.py` | [bin/README.md](bin/README.md) | implementer, reviewer, qa, custodian, researcher |
| Linux checks in WSL, sanitizers, performance comparison | [bin/wsl.md](bin/wsl.md) | implementer, reviewer, qa |
| Review tiers and merging, the merge queue, review rounds, open questions, the decision board, reports, watching for replies | [agents/coordinator.md](agents/coordinator.md) | coordinator |
| `merge.py`, `board.py`, `relay.py`, the board by hand, the poller's state | [bin/coordinator-scripts.md](bin/coordinator-scripts.md) | coordinator |
| Tiering metrics | [agents/custodian.md](agents/custodian.md#tiering-metrics) | custodian |
| Running other languages (`lang.py`) | [tools/langs/README.md](../tools/langs/README.md) | researcher |

## The bot identity

Agents act as **`lyra-agent-app[bot]`**, a GitHub App installed on this repo, so their issues, comments, PRs, pushes and commits are distinguishable from Ysanne's. Ysanne is identified by her own login, **`au-to-pi-lot`**, never as "whoever isn't the bot": the repo is public, so anyone else can comment, and their comments carry no authority. Installation tokens expire after an hour. `bin/bot_token.py` mints them from the App's private key and keeps a dedicated `gh` config dir holding a fresh one. A PreToolUse hook runs it before every shell command (a no-op unless the token has under 10 minutes left).

Git follows the same identity, via environment variables that apply only inside Claude sessions:
- pushes to `git@github.com:` are rewritten to HTTPS and authenticated with `gh auth git-credential`, i.e. the App token (Git Credential Manager is bypassed);
- commits are authored and committed as `lyra-agent-app[bot] <355583250+lyra-agent-app[bot]@users.noreply.github.com>`.

`main` is protected by a ruleset (PRs required, no force-push or deletion), and the App is not on the bypass list.

The App's `Actions: write` permission (re-running flaky CI) and `Workflows: write` (editing CI) are deliberate. After changing the App's organization permissions, approve the change separately on its installation page.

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

`claude` started in the repo's root directory runs as the **coordinator**, `agents/coordinator.md`, with no flag: the tracked `.claude/settings.json` sets `"agent": "coordinator"`. Started in a subdirectory (`src/`, `docs/`), Claude Code doesn't apply those settings, so the session is a plain one; CLAUDE.md, which does load there, tells it to read `coordinator.md` before coordinating. Start in the root instead: a file the session only read doesn't survive compaction. `coordinator.md`'s body becomes the session's system prompt, so its rules survive compaction, and CLAUDE.md loads alongside it as usual. The body replaces Claude Code's default system prompt rather than adding to it, as a subagent's prompt does. The parts of the default that matter to a coordinator (confirming risky actions, privacy, faithful reporting, saving memories) are restated briefly at the end of the file; they don't follow later changes to Claude Code's own wording. `model` is left unset, so the session's own choice (`--model`, `/model`) applies, and `tools` is unset, so it has every tool. The settings file also denies `Agent(coordinator)`, so a session started in the root can't spawn the coordinator as a subagent. `claude --agent <name>` overrides the setting for one session, for example to start a plain session with `--agent claude`.
