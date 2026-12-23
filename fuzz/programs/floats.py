"""floats.py LYRA SEED N: float literals -> repr, against Python's correctly rounded float/repr"""
import sys, random, struct, subprocess, tempfile, os, math
from model import fmt_float
from fractions import Fraction
L, seed, N = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]); r = random.Random(seed)
def bits():
    k = r.random()
    if k < .5: b = r.getrandbits(64)
    elif k < .6: b = r.getrandbits(52) >> r.randint(0, 51)                      # subnormals
    elif k < .75: b = (r.randint(1, 2046) << 52) + r.choice([-1, 0, 1, 2])       # powers of two
    elif k < .85: return r.choice([1, -1]) * float('%de%d' % (r.randint(1, 10**r.randint(1, 17)), r.randint(-30, 30)))
    elif k < .92: return float(r.getrandbits(r.randint(1, 90)))
    else: return float(10) ** r.randint(-323, 308) * r.choice([1, 0.5, 3])
    f = struct.unpack('<d', struct.pack('<Q', b & (2**64 - 1)))[0]
    return f if f == f else 1.5
def lit(f):
    """a decimal literal and the double it must read as"""
    if math.isinf(f): return ('-inf' if f < 0 else 'inf'), f
    k = r.random()
    if k < .3: t = '%.*e' % (r.randint(0, 25), f)
    elif k < .5: t = fmt_float(f)
    elif k < .8 and f:                                                        # exact or near midpoint of f and its successor
        g = math.nextafter(f, math.inf)
        if math.isinf(g): return fmt_float(f), f
        m = (Fraction(f) + Fraction(g)) / 2; d = m.denominator; e = d.bit_length() - 1
        n = m.numerator * 5**e                                                 # m = n / 10^e
        if r.random() < .6: n = n * 10 + r.choice([-1, 1]); e += 1
        t = '%de-%d' % (n, e)
        if r.random() < .5 and e < 400:
            s = str(abs(n)).rjust(e + 1, '0'); t = ('-' if n < 0 else '') + s[:-e] + '.' + s[-e:] if e else t
        if len(t) > 3000: return fmt_float(f), f
    else: t = '%.*f' % (r.randint(1, 60), f)
    if not any(c in t for c in '.e'): t += '.0'
    if r.random() < .1:
        i = t.find('.')
        if i > 2 and t[i-1].isdigit() and t[i-2].isdigit(): t = t[:i-1] + '_' + t[i-1:]
    v = float(t.replace('_', ''))
    return t, v
cases = [lit(bits()) for _ in range(N)]
src = ''.join('(print (repr %s) " " (= %s (read (repr %s))))\n' % (t, t, t) for t, _ in cases)
fd, p = tempfile.mkstemp(suffix='.lyra'); os.write(fd, src.encode()); os.close(fd)
o = subprocess.run([L, p], capture_output=True, timeout=300); os.unlink(p)
lines = o.stdout.decode().split('\n'); bad = 0
for (t, v), got in zip(cases, lines):
    want = fmt_float(v) + ' true'
    if got.strip() != want:
        bad += 1
        if bad < 12: print('BAD', t[:80], 'want', want, 'got', got)
print('floats seed', seed, 'checked', min(len(cases), len(lines) - 1), 'of', N, 'bad', bad, 'rc', o.returncode, o.stderr[:200])
