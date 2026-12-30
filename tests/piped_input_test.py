"""The REPL fed through a pipe: every answer arrives before the next line is
sent, and the input is taken byte for byte. What a text file can hold is in
cli_process_test.cmake. Run by ctest as `piped_input_test.py path/to/lyra`."""

import subprocess
import sys
import threading

SECONDS = 60

# Input, standard output (without line breaks at its end), a part of standard
# error, exit status
CASES = {
    "CRLF": (b'(+ 1\r\n 2)\r\n(+ 3 4)\r\n', "3\n7", "", 0),
    "a lone CR": (b"(+ 1 2)\r(car 5)\r(+ 3 4)", "3\n7", "<stdin>:2:1: panic", 0),
    "blank lines count": (b"\r\n\r\n\n(car 5)\n", "", "<stdin>:4:1: panic", 0),
    "a NUL": (b"(+ 1 2)\n(+ 1 \0 2)\n(+ 3 4)\n", "3\n7", "<stdin>:2:6: syntax error: NUL byte", 0),
    "a NUL in a string": (b'(count "a\0b")\n', "3", "", 0),
    "Ctrl-Z isn't the end": (b'(count "a\x1ab")\n(+ 1 2)\n', "3\n3", "", 0),
    "a tab in a string": (b'(count "a\tb")', "3", "", 0),
    "a quote with nothing after it": (b"(+ 1 2)\n'", "3", "<stdin>:2:1: syntax error", 1),
    "nothing": (b"", "", "", 0),
}


def run_case(lyra, text, out, err, status):
    done = subprocess.run([lyra], input=text, capture_output=True, timeout=SECONDS)
    got_out = done.stdout.decode().replace("\r\n", "\n").rstrip("\n")
    got_err = done.stderr.decode()
    if got_out == out and err in got_err and (err or not got_err) and done.returncode == status:
        return None
    return f"stdout {got_out!r}, stderr {got_err!r}, status {done.returncode}"


def answers_line_by_line(lyra):
    """Send a line only once the answer to the one before it is there."""
    process = subprocess.Popen([lyra], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    timer = threading.Timer(SECONDS, process.kill)  # a missing answer would block readline
    timer.start()
    try:
        for n in range(3):
            process.stdin.write(b"(+ %d 10)\r\n" % n)
            process.stdin.flush()
            answer = process.stdout.readline().strip()
            if answer != b"%d" % (n + 10):
                return f"answer {n} was {answer!r}"
        process.stdin.close()
        return None if process.wait() == 0 else f"status {process.returncode}"
    finally:
        timer.cancel()
        process.kill()
        process.wait()


def main():
    lyra = sys.argv[1]
    problems = {name: run_case(lyra, *case) for name, case in CASES.items()}
    problems["answers line by line"] = answers_line_by_line(lyra)
    for name, problem in problems.items():
        print(f"FAIL: {name}: {problem}" if problem else f"ok: {name}")
    sys.exit(any(problems.values()))


if __name__ == "__main__":
    main()
