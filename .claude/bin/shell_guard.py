"""PreToolUse hook that refuses shell commands which wait the wrong way (#414).

Refused, with a reason the agent reads:
  - in a foreground command, a sleep of 20 seconds or more, or a loop around
    a sleep, also inside `bash -c '...'`;
  - a git command that waits for someone to type (`git add -p`, `rebase -i`).

It's a nudge, not a security boundary: it reads enough shell to tell a command
from a word in a string, heredoc or comment, and misses exotic spellings
(`eval`, `[Threading.Thread]::Sleep`). The Monitor tool may sleep and loop,
as it blocks nobody, but its git commands are checked too. It runs before every shell
command, so any error of its own lets the command through, and it imports
json and re only for a command that mentions sleep, or git and a flag that
could prompt: they cost more than the rest of its startup.

Input: the hook's JSON on stdin. Output: a deny decision, or nothing.
"""

import sys

LIMIT = 20  # seconds

SLEEP_MESSAGE = (
    "Don't sleep or poll in the foreground: start a long command (build, tests) with "
    "run_in_background, then end your turn or do other work, and you'll be woken when it "
    "exits. For CI, run `gh pr checks N --watch` that way. For a condition with no command "
    "of its own, pass run_in_background with a loop that has a time limit: "
    "`timeout 600 bash -c 'until [ -f FILE ]; do sleep 5; done'`."
)
GIT_MESSAGE = (
    "This git command waits for someone to type, and nobody will, so the shell would hang. "
    "Name the paths instead of picking hunks (`git add FILE`), and run a rebase without -i "
    "(or set GIT_SEQUENCE_EDITOR to a command that edits the list)."
)


class Scanner:
    """Splits a command into simple commands (lists of unquoted words).

    `found` gets (words, ending) in order, `ending` being the operator after
    the command: ';', '|', '&', '{', '}', '(', ')' or ''.
    """

    def __init__(self, text, powershell):
        self.text = text
        self.ps = powershell
        self.escape = "`" if powershell else "\\"
        self.i = 0
        self.found = []    # [words, ending]
        self.opens = []    # where each open group or loop starts in `found`
        self.closed = None  # where the group or loop just closed started

    def scan(self, closer=""):
        """Scan up to the end, or past the `)` that closes a `$(`."""
        text, words, word, heredocs, depth = self.text, [], None, [], 0

        def end_word():
            nonlocal word
            if word is not None:
                words.append(word)
                word = None

        def end_command(ending):
            nonlocal words
            end_word()
            if words or ending in ("{", "}"):
                start = len(self.found)
                self.found.append([words, ending])
                if not self.ps:
                    self.track_group(words, start)
                words = []
            if ending == "&" and not self.ps and self.closed is not None:
                for entry in self.found[self.closed:]:
                    entry[1] = "&"  # `(...) &`, `done &`: all of it is in the background

        while self.i < len(text):
            c, rest = text[self.i], text[self.i:self.i + 3]
            if c == self.escape:
                nxt = text[self.i + 1:self.i + 2]
                if nxt not in ("\n", "\r"):
                    word = (word or "") + nxt
                self.i += 2
            elif self.ps and rest[:2] in ("@'", '@"'):
                end = text.find("\n" + rest[1] + "@", self.i + 2)
                self.i = len(text) if end < 0 else end + 3
                word = word or ""
            elif c == "'":
                end = text.find("'", self.i + 1)
                end = len(text) if end < 0 else end
                word = (word or "") + text[self.i + 1:end]
                self.i = end + 1
            elif c == '"':
                word = (word or "") + self.double_quoted()
            elif rest[:2] == "$(":
                self.i += 2
                self.scan(")")
                word = (word or "") + "$()"
            elif rest[:2] == "${":
                end = text.find("}", self.i)
                end = len(text) if end < 0 else end + 1
                word = (word or "") + text[self.i:end]
                self.i = end
            elif self.ps and rest[:2] == "<#":
                end = text.find("#>", self.i + 2)
                self.i = len(text) if end < 0 else end + 2
            elif c == "#" and word is None:
                end = text.find("\n", self.i)
                self.i = len(text) if end < 0 else end
            elif not self.ps and rest == "<<<":
                end_word()
                words.append("<")  # input is supplied
                self.i += 3
            elif not self.ps and rest[:2] == "<<":
                m = re.compile(r"<<(-?)[ \t]*\\?(['\"]?)([A-Za-z_]\w*)\2").match(text, self.i)
                if m:
                    heredocs.append((m.group(3), m.group(1) == "-"))
                end_word()
                words.append("<")
                self.i = m.end() if m else self.i + 2
            elif c == "\n":
                end_command(";")
                self.i += 1
                for tag, strip_tabs in heredocs:
                    self.skip_heredoc(tag, strip_tabs)
                heredocs = []
            elif c in " \t\r":
                end_word()
                self.i += 1
            elif c == "&" and (text[self.i - 1:self.i] in (">", "<") or rest[1:2] == ">"):
                word = (word or "") + c  # part of a redirection, as in 2>&1
                self.i += 1
            elif c in ";&|":
                double = rest[1:2] == c
                end_command(";" if c == ";" or double else c)
                self.i += 2 if double else 1
            elif c == "(":
                depth += 1
                end_command(c)
                self.opens.append(len(self.found))
                self.i += 1
            elif c == ")":
                end_command(c)
                self.i += 1
                if depth == 0 and closer:
                    return
                if depth > 0:  # not a `case` pattern's
                    depth -= 1
                    self.closed = self.opens.pop() if self.opens else None
            elif self.ps and c in "{}":
                end_command(c)
                self.i += 1
            else:
                word = (word or "") + c
                self.i += 1
        end_command("")

    def track_group(self, words, start):
        """Follow bash's `{ }` and loops through the command at `found[start]`."""
        if words[0] in ("}", "done"):
            self.closed = self.opens.pop() if self.opens else None
            return
        if words[0][:1] not in "<>" and not words[0][1:2] == ">":  # not a redirection
            self.closed = None
        for word in words:
            if word in ("{", "while", "until", "for", "select"):
                self.opens.append(start)
            elif word not in PREFIXES:
                return

    def double_quoted(self):
        text, out = self.text, []
        self.i += 1
        while self.i < len(text) and text[self.i] != '"':
            if text[self.i] == self.escape:
                out.append(text[self.i + 1:self.i + 2])
                self.i += 2
            elif text.startswith("$(", self.i):
                self.i += 2
                self.scan(")")
            else:
                out.append(text[self.i])
                self.i += 1
        self.i += 1
        return "".join(out)

    def skip_heredoc(self, tag, strip_tabs):
        text = self.text
        while self.i < len(text):
            end = text.find("\n", self.i)
            end = len(text) if end < 0 else end
            line = text[self.i:end].rstrip("\r")
            self.i = end + 1
            if (line.lstrip("\t") if strip_tabs else line) == tag:
                return


# Words that can stand before the command itself.
PREFIXES = {"do", "then", "else", "elif", "if", "while", "until", "!", "{", "time", "nohup",
            "command", "exec"}


def scan(text, powershell):
    scanner = Scanner(text, powershell)
    scanner.scan()
    return scanner.found


def split_command(words):
    """(leading keywords and assignments, the command's name, its arguments)."""
    i = 0
    while i < len(words):
        if words[i] in PREFIXES or re.match(r"[A-Za-z_]\w*=", words[i]):
            i += 1
            continue
        name = words[i].replace("\\", "/").rsplit("/", 1)[-1]
        if name.lower().endswith(".exe"):
            name = name[:-4]
        if name != "timeout":
            return words[:i], name, words[i + 1:]
        i += 1  # go on to the command that `timeout` runs
        while i < len(words) and words[i].startswith("-"):
            i += 2 if words[i] in ("-k", "-s", "--kill-after", "--signal") else 1
        i += 1  # the duration
    return words, "", []


def inner_script(name, args):
    """The script of a `bash -c SCRIPT`, or None."""
    if name not in ("bash", "sh", "zsh", "dash"):
        return None
    command_flag = value = False
    for arg in args:
        if value:
            value = False
        elif arg.startswith(("-", "+")):
            value = not arg.startswith("--") and arg.endswith("o")  # -o pipefail
            command_flag = command_flag or (not arg.startswith("--") and "c" in arg)
        else:
            return arg if command_flag else None
    return None


def seconds(args, powershell):
    """How long a sleep's arguments ask for; 0 if that can't be told."""
    total, scale = 0.0, 1.0
    for arg in args:
        if powershell and arg.startswith("-"):
            flag = arg[1:].lower()
            scale = 0.001 if flag == "ms" or (flag and "milliseconds".startswith(flag)) else 1.0
            continue
        m = re.fullmatch(r"(\d+(?:\.\d*)?|\.\d+)([smhd]?)", arg)
        if m:
            total += float(m.group(1)) * scale * {"m": 60, "h": 3600, "d": 86400}.get(m.group(2), 1)
    return total


def waits_on_sleep(commands, powershell, in_loop=False):
    loops = 0          # bash: open while/until/for
    blocks = []        # PowerShell: one entry per open brace, True for a loop's body
    pending = ""       # PowerShell: loop keyword still waiting for its brace
    closed_do = False  # PowerShell: the last brace closed a do { }
    for words, ending in commands:
        prefix, name, args = split_command(words)
        low = name.lower()
        is_sleep = low == "sleep" or (powershell and low == "start-sleep")
        if powershell:
            head = words[0].lower() if words else ""
            if head in ("while", "for", "foreach", "do", "foreach-object", "%"):
                if not (head == "while" and closed_do):  # the tail of do { } while (...)
                    pending = head
            if words:
                closed_do = False
        else:
            loops += sum(w in ("while", "until", "for") for w in prefix + [name])
        looping = in_loop or loops > 0 or "loop" in blocks or "do" in blocks
        script = inner_script(name, args)
        if ending == "&" and not powershell:
            pass  # backgrounded by the shell: nothing waits for it
        elif is_sleep:
            if looping or seconds(args, powershell) >= LIMIT:
                return True
        elif script is not None and waits_on_sleep(scan(script, False), False, looping):
            return True
        if powershell and ending == "{":
            blocks.append("do" if pending == "do" else "loop" if pending else "")
            pending = ""
        elif powershell and ending == "}" and blocks:
            closed_do = blocks.pop() == "do"
        elif name == "done":
            loops -= 1
    return False


# Per git subcommand: the options that prompt, and the short options that take a value.
PROMPTING = {
    "add": ("pi", ""),
    "checkout": ("p", "bB"),
    "commit": ("p", "mFCctSu"),
    "rebase": ("i", "xsXCS"),
    "reset": ("p", ""),
    "restore": ("p", "s"),
    "stash": ("p", "m"),
}


def git_prompts(prefix, args, commands_env, fed):
    """`fed`: input is piped or redirected to the command, so it can answer."""
    i = 0
    while i < len(args) and args[i].startswith("-"):
        if args[i] == "-c" and args[i + 1:i + 2] and args[i + 1].startswith("sequence.editor="):
            commands_env = True
        i += 2 if args[i] in ("-C", "-c", "--git-dir", "--work-tree", "--namespace") else 1
    if i >= len(args) or args[i] not in PROMPTING:
        return False
    sub, rest = args[i], args[i + 1:]
    letters, valued = PROMPTING[sub]
    if sub == "stash" and rest and not (rest[0].startswith("-") or rest[0] in ("push", "save")):
        return False  # `git stash show -p` is a diff
    if sub == "rebase" and (commands_env or any(w.startswith("GIT_SEQUENCE_EDITOR=")
                                                 for w in prefix)):
        return False
    if fed and sub != "rebase":  # rebase -i opens an editor, whatever stdin is
        return False
    skip = False
    for arg in rest:
        if skip:
            skip = False
        elif arg == "--":
            break
        elif arg in ("--patch", "--interactive"):
            return True
        elif arg.startswith("-") and not arg.startswith("--"):
            for n, letter in enumerate(arg[1:], 1):
                if letter in letters:
                    return True
                if letter in valued:
                    skip = n == len(arg) - 1
                    break
    return False


def prompting_git(text, powershell, editor_set=False):
    piped = False
    for words, ending in scan(text, powershell):
        prefix, name, args = split_command(words)
        if name == "export" and any(a.startswith("GIT_SEQUENCE_EDITOR=") for a in args):
            editor_set = True
        fed = piped or any(a.startswith("<") for a in args)
        if name == "git" and git_prompts(prefix, args, editor_set, fed):
            return True
        script = inner_script(name, args)
        if script is not None and prompting_git(script, False, editor_set):
            return True
        piped = ending == "|"
    return False


def refusal(tool_name, tool_input):
    """The reason to refuse the call, or None to let it through."""
    global re
    import re
    powershell = tool_name == "PowerShell"
    command = tool_input["command"]
    if prompting_git(command, powershell, powershell and "GIT_SEQUENCE_EDITOR" in command):
        return GIT_MESSAGE
    if tool_name == "Monitor" or tool_input.get("run_in_background"):
        return None
    if waits_on_sleep(scan(command, powershell), powershell):
        return SLEEP_MESSAGE
    return None


def may_refuse(data):
    """A cheap look at the raw input, to skip the imports for most commands."""
    low = data.lower()
    if b"sleep" in low:
        return True
    return b"git" in low and (
        b"--patch" in low or b"--interactive" in low
        # A short option cluster holding p or i: -p, -i, -up, -qp.
        or any(w[:1] == b"-" and w[1:2] != b"-" and (b"p" in w or b"i" in w)
               for w in low.split()))


def main():
    try:
        data = sys.stdin.buffer.read()
        if not may_refuse(data):
            return
        import json
        event = json.loads(data)
        reason = refusal(event["tool_name"], event["tool_input"])
        if reason:
            json.dump({"hookSpecificOutput": {"hookEventName": "PreToolUse",
                                              "permissionDecision": "deny",
                                              "permissionDecisionReason": reason}}, sys.stdout)
    except Exception:  # never block work by failing
        pass


if __name__ == "__main__":
    main()
