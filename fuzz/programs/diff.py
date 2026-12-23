"""diff.py LYRA START COUNT [modes] : run generated programs against the model."""
import sys, os, subprocess, tempfile, time, re, collections
from model import *; from gen import *
L, start, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
modes = (sys.argv[4] if len(sys.argv) > 4 else 'script').split(',')
limit = float(sys.argv[5]) if len(sys.argv) > 5 else 55
tmp = tempfile.mkdtemp(prefix='qa362'); env = dict(os.environ, ASAN_OPTIONS='exitcode=99:detect_stack_use_after_return=0', UBSAN_OPTIONS='halt_on_error=1:exitcode=99')
def toks(s):
    return re.findall(r'"(?:\\.|[^"\\])*"|[()]|[^\s()"]+|\s+', s)
def canon(s):
    """sort dict/set entries in printed text, drop uninterned serials"""
    s = re.sub(r'<unique (\S+) \d+>', r'<unique \1>', s); s = re.sub(r'<unique G__\d+>', '<unique G>', s)
    if '(dict' not in s and '(set' not in s: return s
    t = toks(s); i = 0
    def seq(top):
        nonlocal i
        its = ['']
        while i < len(t):
            x = t[i]; i += 1
            if x == '(':
                its[-1] += '(' + seq(False) + ')'
            elif x == ')':
                if not top: break
                its[-1] += x
            elif x.isspace():
                if top: its[-1] += x
                else: its.append('')
            elif x[0] == '"' and len(x) > 1:
                y = x[1:-1].replace('\\\\', '\1').replace('\\"', '"'); z = canon(y.replace('\1', '\\'))
                its[-1] += '"' + z.replace('\\', '\\\\').replace('"', '\\"') + '"'
            else: its[-1] += x
        if not top and its[0] in ('dict', 'set'): its[1:] = sorted(its[1:])
        return ' '.join(its)
    return seq(True)
def write(name, src):
    p = os.path.join(tmp, name)
    with open(p, 'wb') as f: f.write(src.encode('latin-1'))
    return p
def runl(*args):
    p = subprocess.run([L, *args], capture_output=True, timeout=60, env=env, stdin=subprocess.DEVNULL)
    return p.returncode, p.stdout.decode('latin-1'), p.stderr.decode('latin-1')
def build(mode, defs, mains):
    T = lambda fs: '\n'.join(map(text, fs)) + '\n'
    if mode == 'script': return [write('p.lyra', T(defs + mains))]
    if mode == 'eval':
        s = '(define %e (%make-eval-env))\n' + ''.join("(%%eval '%s %%e)\n" % text(f) for f in defs + mains)
        return [write('p.lyra', s)]
    if mode == 'evalstr': return [write('p.lyra', '(%%eval-string %s)\n' % fmt_str(T(defs + mains).encode('latin-1')))]
    if mode == 'main': return [write('p.lyra', T(defs) + text((S('fn'), S('main%'), ()) + tuple(mains)) + '\n(define main main%)\n')]
    if mode == 'module':
        write('mod.lyra', T(defs) + text((S('fn'), S('main%'), ()) + tuple(mains)) + '\n(export main%)\n')
        return [write('p.lyra', '(define map 1)(define list 2)(define car 3)\n(import "mod.lyra" (main%))\n(main%)\n')]
    if mode == 'begin': return [write('p.lyra', text((S('begin'),) + tuple(defs + mains)) + '\n')]
    raise KeyError(mode)
t0 = time.time(); st = collections.Counter(); bad = []
for seed in range(start, start + count):
    if time.time() - t0 > limit: break
    try: defs, mains = gen_program(seed)
    except (RecursionError, ValueError): st['genfail'] += 1; continue
    I = Interp(); status, out, msg = I.run(defs + mains); st[status] += 1
    if status == 'fuel': continue
    # expansion-time panics come before any output of the enclosing unit; only script/eval/evalstr/begin split it form by form
    for m in modes:
        if status == 'panic' and m in ('main', 'module'): continue
        try: rc, o, e = runl(*build(m, defs, mains))
        except subprocess.TimeoutExpired: bad.append((seed, m, 'TIMEOUT')); print('SEED', seed, m, 'TIMEOUT', flush=True); continue
        st['runs'] += 1
        why = None
        if rc not in (0, 1): why = 'rc %d' % rc
        elif (rc == 1) != (status == 'panic'): why = 'status %s rc %d: %s' % (status, rc, e.strip()[:300])
        elif canon(o) != canon(out): why = 'output\n   lyra  %r\n   model %r' % (canon(o)[-300:], canon(out)[-300:])
        elif msg and msg != 'macro-as-value' and msg not in e: why = 'message %r vs %r' % (e.strip()[:200], msg)
        if why: bad.append((seed, m)); print('SEED', seed, m, why, flush=True)
        if len(bad) > 25: break
    if len(bad) > 25: break
print('done seeds', start, seed, dict(st), 'bad', len(bad), '%.0fs' % (time.time() - t0))
