"""The REPL at a real prompt, which needs a terminal (a pty, so not on Windows):
errors name `<repl>` and each entry's lines count from 1, a paste is one piece,
the window's size is followed, and the terminal's settings are put back however
the REPL stops. What each key does is in test_line_editor.c. Run by ctest as
`repl_prompt_test.py path/to/lyra`."""

import fcntl
import os
import pty
import re
import select
import signal
import struct
import sys
import termios
import time

SECONDS = 30
CTRL_C, CTRL_D, CTRL_Z = "\x03", "\x04", "\x1a"
LYRA = sys.argv[1]
PROMPT = r"\n\r> "  # as it is first drawn, on a line of its own


class Repl:
    """A REPL in a terminal of its own, run as a shell would: a job in the
    foreground, whose parent (`job_control`) sees it stop and resumes it."""

    def __init__(self, term="xterm", columns=80):
        self.terminal, self.other_end = pty.openpty()
        self.resize(columns)
        self.settings = termios.tcgetattr(self.other_end)
        self.output = ""  # what hasn't been expected yet, without escape sequences
        self.deadline = time.monotonic() + SECONDS
        self.shell = os.fork()
        if self.shell == 0:
            try:
                os.close(self.terminal)  # so that it hangs up when the test ends
                os.setsid()
                fcntl.ioctl(self.other_end, termios.TIOCSCTTY, 0)
                for fd in range(3):
                    os.dup2(self.other_end, fd)
                os.environ["TERM"] = term
                self.job_control()
            finally:
                os._exit(99)

    def job_control(self):
        signal.signal(signal.SIGTTOU, signal.SIG_IGN)
        job = os.fork()
        if job == 0:
            os.setpgid(0, 0)
            os.tcsetpgrp(0, os.getpid())
            signal.signal(signal.SIGTTOU, signal.SIG_DFL)
            os.execv(LYRA, [LYRA])
        while True:
            _, status = os.waitpid(job, os.WUNTRACED)
            if not os.WIFSTOPPED(status):
                os._exit(os.WEXITSTATUS(status) if os.WIFEXITED(status) else 128 + os.WTERMSIG(status))
            os.tcsetpgrp(0, os.getpid())
            os.write(1, b"[stopped]")
            os.read(0, 100)  # a line, typed as `fg`
            os.tcsetpgrp(0, job)
            os.killpg(job, signal.SIGCONT)

    def job(self):
        return struct.unpack("i", fcntl.ioctl(self.terminal, termios.TIOCGPGRP, b"\0" * 4))[0]

    def resize(self, columns):
        fcntl.ioctl(self.terminal, termios.TIOCSWINSZ, struct.pack("HHHH", 24, columns, 0, 0))

    def type(self, text):
        os.write(self.terminal, text.encode())

    def expect(self, pattern):
        """Wait for `pattern`, and drop the output up to its end."""
        while not (match := re.search(pattern, self.output)):
            if time.monotonic() > self.deadline:
                raise AssertionError(f"missing: {pattern}\noutput:\n{self.output}")
            self.read()
        self.output = self.output[match.end():]

    def read(self):
        if select.select([self.terminal], [], [], 0.1)[0]:
            chunk = os.read(self.terminal, 65536).decode("utf-8", "replace")
            self.output += re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", chunk)

    def is_raw(self):
        return not termios.tcgetattr(self.other_end)[3] & termios.ICANON

    def ends(self, status):
        """The REPL exits with `status`, and the terminal is as it was."""
        while True:
            pid, got = os.waitpid(self.shell, os.WNOHANG)
            if pid:
                break
            if time.monotonic() > self.deadline:
                raise AssertionError(f"still running\noutput:\n{self.output}")
            self.read()  # a full terminal would block it
        self.shell = None
        assert os.WEXITSTATUS(got) == status, f"exit status {os.WEXITSTATUS(got)}, expected {status}"
        assert termios.tcgetattr(self.other_end) == self.settings, "the terminal's settings changed"

    def close(self):
        if self.shell:
            if self.job() > 0:  # 0 would be ourselves
                os.killpg(self.job(), signal.SIGKILL)
            os.kill(self.shell, signal.SIGKILL)
            os.waitpid(self.shell, 0)
        os.close(self.terminal)
        os.close(self.other_end)


def end(repl):
    # Not before the prompt: while a program runs, Ctrl-D is the terminal's own
    repl.expect(PROMPT)
    repl.type(CTRL_D)
    repl.ends(0)


def errors(repl):
    repl.expect("> ")
    repl.type("(car 5)\r")
    repl.expect("<repl>:1:1: panic: car expects a list, but got 5")
    repl.expect(PROMPT)
    repl.type("(list 1\r")
    repl.expect(r"\.\.\. ")
    repl.type("  (car 6))\r")
    repl.expect("<repl>:2:3: panic: car expects a list, but got 6")
    repl.expect(PROMPT)
    repl.type(")\r")
    repl.expect("<repl>:1:1: syntax error: unmatched `\\)`: there is no open `\\(` for it to close")
    repl.expect(PROMPT)
    repl.type('(import "nowhere.lyra" (x))\r')
    repl.expect("panic: [^\n]*nowhere.lyra")
    repl.expect(PROMPT)
    repl.type("(exit 7)\r")
    repl.ends(7)


def paste(repl):
    repl.expect("> ")
    repl.type('\x1b[200~(define tabs "a\tb")\r\r(count\r\ttabs)\x1b[201~\r')  # terminals send CR
    repl.expect(r"\n3\r")
    repl.type('(count "a\tb")\r')  # without the marks
    repl.expect(r"\n3\r")
    repl.type("\x1b[A" + "\x1b[D" * 2 + "c\r")  # from the history, now "a\tbc"
    repl.expect(r"\n4\r")
    end(repl)


def split_keys(repl):
    repl.expect("> ")
    for byte in b"(+ 10 2)\x1b[D\x1b[D\xc3\xa9\x7f3":  # an arrow, then half a character
        os.write(repl.terminal, bytes([byte]))
        time.sleep(0.01)
    repl.type("\r")
    repl.expect(r"\n42\r")
    end(repl)


def ctrl_c(repl):
    repl.expect("> ")
    repl.type("(list 1\r")
    repl.expect(r"\.\.\. ")
    repl.type("2" + CTRL_C)
    repl.expect(r"\^C\r+\n")
    repl.type("(+ 1 2)\r")
    repl.expect(r"\n3\r")
    end(repl)


def interrupt_program(repl):
    """While a program runs, Ctrl-C is the terminal's own."""
    repl.expect("> ")
    repl.type("(begin (define loop (lambda () (loop))))\r(print \"going\") (loop)\r")
    repl.expect("\ngoing")
    repl.type(CTRL_C)
    repl.ends(128 + signal.SIGINT)


def terminated(repl, by=signal.SIGTERM):
    repl.expect("> ")
    repl.type("(list")
    repl.expect(r"\(list")
    assert repl.is_raw()
    os.kill(repl.job(), by)
    repl.ends(128 + by)


def aborted(repl):
    """As when memory runs out."""
    terminated(repl, signal.SIGABRT)


def ctrl_z(repl):
    repl.expect("> ")
    repl.type("(+ 1 2" + CTRL_Z)
    repl.expect(r"\[stopped\]")
    assert not repl.is_raw()
    repl.type("fg\n")
    repl.expect(r"> \(\+ 1 2")
    assert repl.is_raw()
    os.kill(repl.job(), signal.SIGTSTP)  # from elsewhere
    repl.expect(r"\[stopped\]")
    assert not repl.is_raw()
    repl.type("fg\n")
    repl.expect(r"> \(\+ 1 2")
    repl.type(")\r")
    repl.expect(r"\n3\r")
    end(repl)


def resize(repl):
    repl.expect("> ")
    repl.type('"123456789"')
    repl.expect('> "123456789"')
    repl.resize(10)
    repl.expect('> "1234567\r+\n89"')
    repl.resize(80)
    repl.expect('> "123456789"')
    repl.type("\r")
    end(repl)


def dumb_terminal(repl):
    repl.expect("> ")
    assert not repl.is_raw()
    repl.type("(+ 1\n")
    repl.expect(r"\.\.\. ")
    repl.type("2)\n")
    repl.expect(r"\n3\r\n> ")
    repl.type("(car 5)\n")  # still a prompt, so an error doesn't end it
    repl.expect(r"but got 5[^>]*> ")
    repl.type(CTRL_D)
    repl.ends(0)


def main():
    failed = False
    tests = [errors, paste, split_keys, ctrl_c, interrupt_program, terminated, aborted, ctrl_z, resize, dumb_terminal]
    for test in tests:
        repl = Repl(term="dumb" if test is dumb_terminal else "xterm")
        try:
            test(repl)
            print(f"ok: {test.__name__}", flush=True)
        except AssertionError as problem:
            failed = True
            print(f"FAIL: {test.__name__}: {problem}", flush=True)
        finally:
            repl.close()
    sys.exit(failed)


if __name__ == "__main__":
    main()
