"""The REPL at a real prompt, which needs a terminal (a pty, so not on Windows):
an error typed there names `<repl>`, and each entry's lines count from 1. Run by
ctest as `repl_prompt_test.py path/to/lyra`."""

import os
import pty
import re
import select
import signal
import sys
import time

# Each line, typed once the text before it has appeared since the last one: the
# prompt for it. Typing ahead would look like a paste, whose line breaks stay in
# the entry.
LINES = [
    (r"> ", "(car 5)"),
    (r"but got 5[^>]*> ", "(list 1"),
    (r"\.\.\. ", "  (car 6))"),
    (r"but got 6[^>]*> ", ")"),
    (r"to close[^>]*> ", "(exit 7)"),
]
EXPECTED = [
    "<repl>:1:1: panic: car expects a list, but got 5",
    "<repl>:2:3: panic: car expects a list, but got 6",
    "<repl>:1:1: syntax error: unmatched `)`: there is no open `(` for it to close",
]
SECONDS = 60


def run(lyra):
    pid, terminal = pty.fork()
    if pid == 0:
        os.environ["TERM"] = "xterm"
        os.execv(lyra, [lyra])
    output = ""
    seen = 0  # how much of `output` came before the last line typed
    lines = list(LINES)
    deadline = time.monotonic() + SECONDS
    while True:
        if time.monotonic() > deadline:
            os.kill(pid, signal.SIGKILL)
            break
        if not select.select([terminal], [], [], 1)[0]:
            continue
        try:
            chunk = os.read(terminal, 65536)
        except OSError:  # Linux: the other end is closed
            break
        if not chunk:
            break
        output += re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", chunk.decode("utf-8", "replace"))
        if lines and re.search(lines[0][0], output[seen:]):
            seen = len(output)
            os.write(terminal, lines.pop(0)[1].encode() + b"\r")
    status = os.waitpid(pid, 0)[1]
    return status, output


def main():
    status, output = run(sys.argv[1])
    missing = [line for line in EXPECTED if line not in output]
    if not (os.WIFEXITED(status) and os.WEXITSTATUS(status) == 7):
        missing.append(f"exit status 7 (wait status {status})")
    if missing:
        sys.exit("missing: " + "\n         ".join(missing) + "\noutput:\n" + output)


if __name__ == "__main__":
    main()
