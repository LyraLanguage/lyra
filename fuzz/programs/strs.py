"""strs.py LYRA SEED N : string functions, read/repr and evaluated repr of random values, against Python"""
import sys, random, subprocess, tempfile, os
from model import *; from gen import Gen, text, SYMS
L, seed, N = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]); r = random.Random(seed)
def lyr(b): return fmt_str(b)
def rb():
    k = r.random()
    if k < .5: return bytes(r.choice(b'ab\\"\n\0\xc3\xa9#;( ') for _ in range(r.randint(0, 9)))
    if k < .8: return ''.join(r.choice(['a', 'é', '漢', '😀', '\n', '"', 'ab']) for _ in range(r.randint(0, 6))).encode()
    return bytes(r.getrandbits(8) for _ in range(r.randint(0, 12)))
def bnd(s, i): return i >= len(s) or s[i] & 0xC0 != 0x80
def slic(s, a, b): return s[a:b] if 0 <= a <= b <= len(s) and bnd(s, a) and bnd(s, b) else MISSING
def find(s, t, i=0):
    if not 0 <= i <= len(s) or not bnd(s, i): return MISSING
    k = s.find(t, i); return MISSING if k < 0 else k
def pint(s):
    t = s[1:] if s[:1] in (b'-', b'+') else s
    if not t or any(c not in b'0123456789' for c in t): return MISSING
    v = int(s); return v if -2**31 <= v < 2**31 else MISSING
def symname():
    k = r.random()
    if k < .3: return r.choice(SYMS + ['true', 'false', 'nil', 'inf', '-inf', 'nan', 'missing', '', '1x', '-1', '-', '--1', '*', '**', '*x', '@', '@x', ',', "'", '<a', '<', '<1', '<-', '_', 'a\nb', '%spread', '.5', '+1', '0x1', '1e5', '-0', '-x', '_1', '"', '\\', 'quote', '\x7f', '\xa0', '\xef\xbb\xbf', 'a#', 'a;b', '-inf ', 'NaN', '@"', '`', 'a\'b', "a,b", 'a`', 'a@b', '[x]', '\x01', '\x0b', '\x0c', '\x85'])
    return ''.join(r.choice(['a', '1', '-', '*', '@', "'", '<', ' ', '.', '_', '#', '"', '\\', '\t', '\r', '\xff', ',', '`', '(', ')', 'e', 'x', '0', '\x0b', '\x0c']) for _ in range(r.randint(1, 5)))
def val(d):
    """(python value, lyra constructor expression that never uses the printer)"""
    k = r.random()
    if d > 0 and k < .45:
        its = [val(d - 1) for _ in range(r.randint(0, 4))]
        c = r.random()
        if c < .5: return tuple(v for v, _ in its), '(list %s)' % ' '.join(e for _, e in its)
        if c < .75:
            m = {}
            for v, _ in its: m.setdefault(key(v), v)
            return St(m), '(set %s)' % ' '.join(e for _, e in its)
        ks = [val(d - 1) for _ in its]; D_ = D()
        for (kv, _), (v, _) in zip(ks, its): D_ = assoc(D_, kv, v)
        return D_, '(dict %s)' % ' '.join('(%s %s)' % (a[1], b[1]) for a, b in zip(ks, its))
    if k < .6:
        n = r.choice([0, -1, 2**31 - 1, -2**31, r.randint(-2**31, 2**31 - 1)]); return n, str(n)
    if k < .72:
        import struct
        f = struct.unpack('<d', struct.pack('<Q', r.getrandbits(64)))[0]
        if f != f: f = -0.0
        return f, ('%.17g' % f if any(c in '%.17g' % f for c in '.einf') else '%.17g.0' % f).replace('+', '')
    if k < .82: b = rb(); return b, '(from-bytes (list %s))' % ' '.join(map(str, b))
    if k < .95:
        n = symname(); return Sym(n), '(symbol (from-bytes (list %s)))' % ' '.join(str(ord(c)) for c in n)
    return r.choice([(True, 'true'), (False, 'false'), ((), 'nil')])
def has_coll(v): return isinstance(v, (D, St)) or is_list(v) and any(map(has_coll, v))
def nested_bad(z):
    if is_list(z): return has_coll(z)
    if isinstance(z, D): return any(nested_bad(y) for kv in z.m.values() for y in kv)
    if isinstance(z, St): return any(nested_bad(y) for y in z.m.values())
    return False
cases = []
for _ in range(N):
    k = r.randint(0, 9)
    if k == 0: s = rb(); a, b = r.randint(-1, 13), r.randint(-1, 13); cases.append(('(repr (slice %s %d %d))' % (lyr(s), a, b), rep(slic(s, a, b))))
    elif k == 1: s, t = rb(), rb()[:r.randint(0, 2)]; i = r.randint(-1, 10); cases.append(('(repr (list (find %s %s) (find %s %s %d)))' % (lyr(s), lyr(t), lyr(s), lyr(t), i), rep((find(s, t), find(s, t, i)))))
    elif k == 2: s, t = rb(), rb()[:3]; s = r.choice([s, t + s, s + t]); cases.append(('(repr (list (starts-with %s %s) (ends-with %s %s) (< %s %s) (<= %s %s)))' % ((lyr(s), lyr(t)) * 4), rep((s.startswith(t), s.endswith(t), s < t, s <= t))))
    elif k == 3: s = r.choice([str(r.randint(-2**33, 2**33)), '+5', '-', '', '007', '-0', ' 1', '1 ', '99999999999999999999999', '1_0', '2147483648', '-2147483648', '1\0']).encode(); cases.append(('(repr (parse-int %s))' % lyr(s), rep(pint(s))))
    elif k == 4: l = [rb() for _ in range(r.randint(0, 4))]; s = rb()[:2]; cases.append(('(repr (list (join (list %s) %s) (bytes %s)))' % (' '.join(map(lyr, l)), lyr(s), lyr(s)), rep((s.join(l), tuple(s)))))
    elif k == 5: s = rb(); i = r.randint(-2, 13); cases.append(('(repr (list (byte %s %d) (count %s)))' % (lyr(s), i, lyr(s)), rep((s[i] if 0 <= i < len(s) else MISSING, len(s)))))
    else:
        v, e = val(3)
        # every value: evaluating its repr rebuilds it, unless a collection sits in a quoted list; without collections read inverts repr
        if not has_coll(v): cases.append(('(let ((v %s)) (list (= v (read (repr v))) (= (count (set v (read (repr v)))) 1) (= (repr v) (repr (read (repr v)))) (= (read-many (string (repr v) " " (repr v))) (list v v))))' % e, '(true true true true)'))
        else:
            bad = nested_bad(v) or is_list(v)
            cases.append(('(let ((v %s) (w %s)) (list (= v w) (= (set v) (set w)) (count v)%s))' % (e, e, '' if bad else ' (= v (%eval (read (repr v)) E))'), '(true true %d%s)' % (len(v) if is_list(v) else len(v.m), '' if bad else ' true')))

src = '(define E (%make-eval-env))\n' + ''.join('(print %s)\n' % c for c, _ in cases)
fd, p = tempfile.mkstemp(suffix='.lyra'); os.write(fd, src.encode('latin-1')); os.close(fd)
o = subprocess.run([L, p], capture_output=True, timeout=500); os.unlink(p)
lines = o.stdout.decode('latin-1').split('\n'); bad = 0
import re
for (c, want), got in zip(cases, lines):
    if got.rstrip('\r') != want:
        bad += 1
        if bad < 10: print('BAD', c[:400], 'want', want[:200], 'got', got[:200])
print('strs seed', seed, 'checked', min(len(lines) - 1, len(cases)), 'of', N, 'bad', bad, 'rc', o.returncode, o.stderr[:300])
