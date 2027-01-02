"""The REPL fed through a pipe: every answer arrives before the next line is
sent, and the input is taken byte for byte. What a text file can hold is in
cli_process_test.cmake. Run by ctest as `piped_input_test.py path/to/lyra`."""

import os
import subprocess
import sys
import tempfile
import threading

SECONDS = 60

# Input, standard output (without line breaks at its end), a part of standard
# error, exit status
CASES = {
    "CRLF": (b'(+ 1\r\n 2)\r\n(+ 3 4)\r\n', "3\n7", "", 0),
    "a lone CR": (b"(+ 1 2)\r(+ 3 4)\r(car 5)", "3\n7", "<stdin>:3:1: panic", 1),
    "blank lines count": (b"\r\n\r\n\n(car 5)\n", "", "<stdin>:4:1: panic", 1),
    "a NUL": (b"(+ 1 2)\n(+ 1 \0 2)\n(+ 3 4)\n", "3", "<stdin>:2:6: syntax error: NUL byte", 1),
    "a NUL in a string": (b'(count "a\0b")\n', "3", "", 0),
    "Ctrl-Z isn't the end": (b'(count "a\x1ab")\n(+ 1 2)\n', "3\n3", "", 0),
    "a tab in a string": (b'(count "a\tb")', "3", "", 0),
    "a quote with nothing after it": (b"(+ 1 2)\n'", "3", "<stdin>:2:1: syntax error", 1),
    "nothing": (b"", "", "", 0),
    "a byte order mark": (b"\xef\xbb\xbf(+ 1 2)\n(+ 3 4)\n", "3\n7", "", 0),
    "columns after a byte order mark": (b"\xef\xbb\xbf(car 5)\n", "", "<stdin>:1:1: panic: car", 1),
    "only a byte order mark": (b"\xef\xbb\xbf", "", "", 0),
    "a second byte order mark": (b"\xef\xbb\xbf" * 2 + b"(+ 1 2)\n", "", "<stdin>:1:1: panic: undefined variable", 1),
    "a byte order mark in the second line": (b"(+ 1 2)\n\xef\xbb\xbf(+ 3 4)\n", "3", "<stdin>:2:1: panic: undefined variable", 1),
    "the end in a string": (b'(print 1)\n(print "abc', "1\n()", "<stdin>:2:8: syntax error: unterminated string", 1),
    "the end in a string, after its line": (b'"abc\n\n# done\n', "", "<stdin>:1:1: syntax error: unterminated", 1),
    "the end in an escape": (b'"abc\\', "", "<stdin>:1:1: syntax error: unterminated", 1),
    "the end in an escaped symbol": (b'(print @"abc', "", "<stdin>:1:9: syntax error: unterminated", 1),
    "a string left open before the end": (b'"abc\n(+ 1 2)\n', "", "<stdin>:1:1: syntax error: unterminated", 1),
    "the end in a number": (b"(+ 1 1e-", "", "<stdin>:1:6: syntax error: malformed number", 1),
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


def stops_at_error(lyra):
    """At once, not when the feeder is done."""
    process = subprocess.Popen([lyra], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        process.stdin.write(b"(car 5)\n")
        process.stdin.flush()
        status = process.wait(SECONDS)
        return None if status == 1 else f"status {status}"
    except subprocess.TimeoutExpired:
        return "still running"
    finally:
        process.kill()
        process.wait()


def unreadable(lyra):
    """Input that can't be read isn't input that ends."""
    with tempfile.TemporaryDirectory() as folder, open(os.path.join(folder, "file"), "wb") as write_only:
        done = subprocess.run([lyra], stdin=write_only, capture_output=True, timeout=SECONDS)
    if done.returncode == 1 and b"Error: Could not read standard input" in done.stderr:
        return None
    return f"stderr {done.stderr!r}, status {done.returncode}"


def main():
    lyra = sys.argv[1]
    problems = {name: run_case(lyra, *case) for name, case in CASES.items()}
    problems["stops at an error"] = stops_at_error(lyra)
    problems["unreadable input"] = unreadable(lyra)
    problems["answers line by line"] = answers_line_by_line(lyra)
    for name, problem in problems.items():
        print(f"FAIL: {name}: {problem}" if problem else f"ok: {name}")
    sys.exit(any(problems.values()))


if __name__ == "__main__":
    main()
