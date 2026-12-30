"""The REPL at a real prompt, which needs a terminal (a pty, so not on Windows):
an error typed there names `<repl>`, and each entry's lines count from 1. Run by
ctest as `repl_prompt_test.py path/to/lyra`."""

import os
import pty
import re
import select
import sys
import time

ENTRIES = b"(car 5)\n(list 1\n  (car 6))\n)\n(exit 7)\n"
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
    output = b""
    typed = False
    deadline = time.monotonic() + SECONDS
    while time.monotonic() < deadline:
        if not select.select([terminal], [], [], 1)[0]:
            continue
        try:
            chunk = os.read(terminal, 65536)
        except OSError:  # Linux: the other end is closed
            chunk = b""
        if not chunk:
            break
        output += chunk
        if not typed and b"> " in output:
            os.write(terminal, ENTRIES)
            typed = True
    else:
        os.kill(pid, 9)
    status = os.waitpid(pid, 0)[1]
    return status, output.decode("utf-8", "replace")


def main():
    status, output = run(sys.argv[1])
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", output)
    missing = [line for line in EXPECTED if line not in text]
    if not (os.WIFEXITED(status) and os.WEXITSTATUS(status) == 7):
        missing.append(f"exit status 7 (wait status {status})")
    if missing:
        sys.exit("missing: " + "\n         ".join(missing) + "\noutput:\n" + output)


if __name__ == "__main__":
    main()
