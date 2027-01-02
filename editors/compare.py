"""Check that the generated TextMate grammar splits code as the reader does.

    python editors/compare.py PATH/TO/lyra

Reads a fixed set of hand-written and seeded random snippets, and every .lyra
file in the repo, with `read-many` in the given lyra, and with the grammar.
Where the reader reads the text, the grammar must give the same tokens and mark
no error. Where it can't, the grammar must mark an error, unless all that is
wrong is how the parentheses and prefixes nest, which it doesn't check.
Standard library only: `scan` runs the grammar, which has `match` rules and
`begin`/`end` regions.

This covers the grammar alone. The Vim and Emacs files say the same rules in
their own languages and are checked by hand (editors/README.md).
"""
import glob
import os
import random
import re
import subprocess
import sys
import tempfile

import generate

ROOT = os.path.dirname(generate.EDITORS)


# ------------------------------------------------------- running the grammar

def scan(grammar, line, stack=None):
    """(scope, text) for each stretch of `line` the grammar matches, the way a
    TextMate engine does: the match earliest in the line wins; on a tie the end
    of the region we are in, then the first rule. `stack` holds the regions that
    are open, the innermost last, and is carried from one line to the next."""
    stack = [] if stack is None else stack

    def rules(patterns):
        for p in patterns:
            if "include" in p:
                # One rule, or a list of them
                found = grammar["repository"][p["include"][1:]]
                yield from rules([found] if "match" in found or "begin" in found else found["patterns"])
            else:
                yield p

    def first(patterns, pos, end, region=None):
        """The (match, rule) that wins from `pos` on; the rule is None for the
        end of `region`, which alone may match nothing."""
        best = None
        if region:
            m = re.compile(region["end"]).search(line[:end], pos)
            if m:
                best = (m, None)
        for rule in rules(patterns):
            m = re.compile(rule.get("match") or rule["begin"]).search(line[:end], pos)
            if m and m.end() > m.start() and (best is None or m.start() < best[0].start()):
                best = (m, rule)
        return best

    def captured(captures, m):
        for group, capture in sorted(captures.items()):
            start, stop = m.span(int(group))
            if start == stop:  # a group that matched nothing, or not at all
                continue
            inner = list(run(capture["patterns"], start, stop)) if "patterns" in capture else []
            # An inner rule that only says "symbol" keeps the outer name
            if inner and inner[0][0] != "meta.symbol.lyra":
                yield from inner
            else:
                yield capture["name"], line[start:stop]

    def run(patterns, pos, end):
        """Inside a capture, where there are only `match` rules."""
        while pos < end:
            best = first(patterns, pos, end)
            if best is None:
                return
            m, rule = best
            if "name" in rule:
                # Captured escapes colour part of a token, not a token of their own
                yield rule["name"], m.group()
            else:
                yield from captured(rule["captures"], m)
            pos = m.end()

    found, pos = [], 0
    while True:
        region = stack[-1] if stack else None
        best = first((region or grammar)["patterns"], pos, len(line), region)
        if best is None:
            return found
        m, rule = best
        if rule is None:
            found += captured(region["endCaptures"], m)
            stack.pop()
        elif "begin" in rule:
            found += captured(rule["beginCaptures"], m)
            stack.append(rule)
        elif "name" in rule:
            found.append((rule["name"], m.group()))
        else:
            found += captured(rule["captures"], m)
        pos = m.end()


def grammar_tokens(grammar, text):
    """The reader-level kind of each token the grammar sees, or None if it marks
    an error anywhere."""
    tokens, stack = [], []
    for line in re.split("\r\n|\r|\n", text):
        for scope, found in scan(grammar, line, stack):
            if scope.startswith("invalid") or (scope.startswith(("string", "variable.other")) and
                                               bad_escape(found)):
                return None
            if scope.startswith("comment"):
                continue
            if scope.startswith("string"):
                tokens.append("string")
            elif scope.startswith("constant.numeric"):
                tokens.append("number")
            elif scope.startswith("constant.language.value"):
                tokens.append("symbol")  # a name the prelude binds, as `missing`
            elif scope.startswith("constant.language"):
                tokens.append({"true": "boolean", "false": "boolean", "nil": "nil"}.get(found, "number"))
            elif scope.startswith("punctuation"):
                if found == ")" and tokens and tokens[-1] == "(":
                    tokens[-1] = "nil"  # `()` reads as nil does
                else:
                    tokens.append(found)
            elif scope.startswith(("keyword.operator.quote", "keyword.operator.spread")):
                tokens.append("prefix")
            else:
                tokens.append("symbol")
    return tokens


def bad_escape(string):
    return any(e not in 'ntr\\"0' for e in re.findall(r"\\(.)", string))


def nests(tokens):
    """Whether the parentheses balance and every prefix has a form after it."""
    depth, waiting = 0, False
    for t in tokens:
        if t == ")":
            if depth == 0 or waiting:
                return False
            depth -= 1
        elif t == "(":
            depth, waiting = depth + 1, False
        else:
            waiting = t == "prefix"
    return depth == 0 and not waiting


def expand(tokens):
    """`tokens` with each prefix written out, as the reader reads it: `'x` is
    `(quote x)`. Only for tokens that `nests`."""
    out, closing = [], [0]  # how many prefixes each open list is waiting to close
    for t in tokens:
        if t == "prefix":
            out += ["(", "symbol"]
            closing[-1] += 1
            continue
        out.append(t)
        if t == "(":
            closing.append(0)
            continue
        if t == ")":
            closing.pop()
        out += [")"] * closing[-1]
        closing[-1] = 0
    return out


# -------------------------------------------------------- running the reader

# Prints one line for each text: "error", or its forms' tokens
PROGRAM = r"""
(define concat (lambda (lists)
  (foldr (lambda (front back) (foldr cons back front)) nil lists)))
(define tokens (lambda (x)
  (if (is-nil x) (list "nil")
  (if (is-list x) (concat (list (list "(") (concat (map tokens x)) (list ")")))
  (if (is-string x) (list "string")
  (if (is-symbol x) (list "symbol")
  (if (is-boolean x) (list "boolean")
      (list "number"))))))))
(define show (lambda (text)
  (let ((forms (read-many text)))
    (print (if (= forms missing) "error" (join (concat (map tokens forms)) " "))))))
"""


def lyra_string(text):
    for raw, escape in (("\\", "\\\\"), ('"', '\\"'), ("\n", "\\n"), ("\r", "\\r"), ("\t", "\\t")):
        text = text.replace(raw, escape)
    return f'"{text}"'


def reader_tokens(lyra, texts):
    """For each text, the reader's tokens, or None if it can't be read."""
    with tempfile.TemporaryDirectory() as scratch:
        program = os.path.join(scratch, "tokens.lyra")
        with open(program, "w", encoding="utf-8", newline="\n") as f:
            f.write(PROGRAM + "".join(f"(show {lyra_string(t)})\n" for t in texts))
        done = subprocess.run([lyra, program], capture_output=True, text=True, encoding="utf-8")
    lines = done.stdout.splitlines()
    if done.returncode != 0 or len(lines) != len(texts):
        raise SystemExit(f"{lyra} failed (status {done.returncode}):\n{done.stderr}")
    return [None if line == "error" else line.split() for line in lines]


# ----------------------------------------------------------------- the texts

# One of each thing the grammar has a rule for, and the ways each can go wrong
CASES = [
    "(define x 1)", "(define (f) 1)", "(define-macro m (lambda (x) x))", "(fn f (x) x)", "(fn (x) x)",
    "(define nan 1)", "(define *(a) 1)", "(fn *(a) 1)", '(define *"a" 1)', "(define-macro **x 1)", "(define * 1)",
    "(define nanx 1)",
    "(define true 1)", "(define 5 1)", "(define *x 1)", '(define @"a b" 1)', "(define ,x 1)",
    "(*(f))", '(*"s")', "(* (f) 2)", "(* 2 3)", "(f *xs)", "(f *,x)", "*true", "a*b", "a*", "*", "**x", "** x",
    "true false nil inf -inf missing", "True -nil +inf -nan", "nan", "(nan)", "banana nan? annan",
    "0 -0 7 1_000 0x1F 0o17 0b1 1.5 1. 1e5 1.5E-3", "017", "08", "1__0", "1_", "0x", "0X1", "12abc", "1e",
    "-", "- 1", "-x", "-5x", ".5", "+5", "1'2", "1#c", "1;",
    "'a `b ,c ,@d", "a'b a`b a,b", "a'", "(a . b)",
    '"s" "a\\"b" "\\n\\t\\r\\\\\\0"', '"\\q"', '"unclosed', '"a\nb"', 'a"b"', '@"x" @x @ a@"x"', ',@"x"', '@"\\q"',
    "<function>", "<a", "< <= << <- a<b <1",
    "# (broken \"", "## doc", "a#b", "; no", "x ; no", '"#;"', "()", "( )", "(\n)", "[a] {b} a|b \\a",
    "a\rb", "a\r\nb", "# c\r1", "(if a b c)", "( if a)", "(missing)", "é λ-x?",
    "(type Shape (Circle radius) (Rect (width Float) height) (Unit) (deriving Eq Repr))",
    "(type T\n  (A (xs (List (Pair Int)))) # )\n  ;\n  (B))\n(car x)", "(type T (A x)\n(define y 1)",
    "`(type ,name ,@(f x) (,c (v ,t)) '(q) *more)", "(type)", "(type )", "(type (A) (B))", "(type T ())",
    "(type T (true) (nan) (5) (*(x)) (deriving))", "(type\n  T (A \")\"))", "(type*x (y))",
]

PIECES = [
    "(", ")", " ", " ", " ", "\n", "'", "`", ",", ",@", "*", "**", "@", '@"', '"', "\\", "\\n", "\\q", "#", ";",
    "a", "x?", "-", "+", "<", "=", ".", "_", "0", "1", "9", "0x", "0b", "e", "E", "F", "true", "false", "nil",
    "inf", "-inf", "nan", "if", "fn", "define", "car", "missing", "é", "[", "|", "(type ", "(deriving ", "\n(",
]


def snippets(count=3000, seed=7):
    rng = random.Random(seed)
    for _ in range(count):
        text = "".join(rng.choice(PIECES) for _ in range(rng.randint(1, 7)))
        # A number past 64 bits, which no grammar rule can tell, is left out
        if not re.search(r"[0-9a-fA-F_]{15}", text):
            yield text


def repo_files():
    found = glob.glob(os.path.join(ROOT, "**", "*.lyra"), recursive=True)
    texts = []
    for path in sorted(found):
        parts = os.path.relpath(path, ROOT).split(os.sep)
        if parts[0] == "external" or parts[0].startswith("build"):
            continue
        with open(path, "rb") as f:
            raw = f.read()
        # A NUL or a byte that isn't UTF-8 can't be handed to read-many this way
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError:
            continue
        if "\0" not in text:
            texts.append(text.removeprefix("\ufeff"))
    return texts


# ----------------------------------------------------------------------------

def differences(grammar, lyra, texts):
    """(text, reader's tokens, grammar's tokens) wherever they disagree."""
    for text, read in zip(texts, reader_tokens(lyra, texts)):
        seen = grammar_tokens(grammar, text)
        if read is not None:
            if seen is None or not nests(seen) or expand(seen) != read:
                yield text, read, seen
        elif seen is not None and nests(seen):
            yield text, read, seen


def main(argv):
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    grammar = generate.grammar(generate.read_names())
    texts = CASES + list(snippets()) + repo_files()
    wrong = list(differences(grammar, os.path.abspath(argv[0]), texts))
    for text, read, seen in wrong[:10]:
        # From a few tokens before the first difference
        same = len(os.path.commonprefix([read or [], seen or []]))
        start = max(0, same - 5)
        print(f"{text[:80]!r}, token {same + 1}\n"
              f"  reader:  {'error' if read is None else ' '.join(read[start:same + 10])}\n"
              f"  grammar: {'error' if seen is None else ' '.join(seen[start:same + 10])}")
    if wrong:
        print(f"the grammar and the reader disagree on {len(wrong)} of {len(texts)} texts: "
              "fix the grammar in editors/generate.py")
        return 1
    print(f"grammar and reader agree on {len(texts)} texts")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.exit(main(sys.argv[1:]))
