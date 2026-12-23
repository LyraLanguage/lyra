"""stk.py LYRA START SECONDS: generated programs on tiny stacks: right answer or a clean stack-overflow panic, never a crash"""
import sys, subprocess, tempfile, os, time, random, resource, collections
from model import *; from gen import *
L, start, lim = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]); t0 = time.time(); c = collections.Counter(); seed = start
EXTRA = ['(define nest (lambda (n a) (if (= n 0) a (nest (- n 1) (list a)))))\n(define deep (nest %d 1))\n(print (= deep (nest %d 1)) (count (repr deep)) (count (set deep)))\n',
 "(define-macro w (lambda (n b) (if (= n 0) b `(w ,(- n 1) (if true (let ((z 1)) ,b) 2)))))\n(print (w %d (+ 1 %d)))\n",
 "(define e (%%make-eval-env))\n(define nest (lambda (n a) (if (= n 0) a (nest (- n 1) (list 'quasiquote (list 'unquote a))))))\n(print (%%eval (nest %d 5) e) %d)\n",
 "(fn r (n) (if (< n 1) 0 (+ 1 (match n (,(+ 1 (r (- n 1))) 0) (_ (r (- n 1)))))))\n(define r2 (lambda (n) (if (< n 1) 0 (+ 1 (car (map r2 (list (- n 1))))))))\n(print (r2 %d) %d)\n",
 "(define d (lambda (n a) (if (= n 0) a (d (- n 1) (dict (a (set a)))))))\n(print (count (repr (d %d 1))) %d)\n"]
while time.time() - t0 < lim:
    seed += 1; r = random.Random(seed)
    if seed % 3:
        n = r.choice([5, 20, 100, 400, 1500]) if seed % 15 != 14 else r.randint(2, 11); src = r.choice(EXTRA[:4]) % (n, n) if seed % 15 != 14 else EXTRA[4] % (n, n)
    else:
        d, m = gen_program(seed); src = '\n'.join(map(text, d + m)) + '\n'
    with tempfile.NamedTemporaryFile('wb', suffix='.lyra', delete=False) as f: f.write(src.encode('latin-1'))
    def run(kb):
        k = kb * 1024
        p = subprocess.run([L, f.name], capture_output=True, timeout=60, preexec_fn=(lambda: resource.setrlimit(resource.RLIMIT_STACK, (k, resource.RLIM_INFINITY))) if kb else None)
        return p.returncode, p.stdout, p.stderr
    try:
        full = run(0)
        for _ in range(4):
            kb = r.choice([r.randint(160, 260), r.randint(160, 700)]); got = run(kb); c['runs'] += 1
            if got[0] not in (0, 1): print('CRASH seed', seed, 'kb', kb, 'rc', got[0], got[2][-200:], flush=True); c['crash'] += 1; continue
            if b'stack overflow' in got[2] or b'nesting too deep' in got[2]: c['overflow'] += 1; continue
            c['full'] += 1
            if got[0] != full[0]: print('DIFF', seed, kb, full[2][:200], got[2][:200], flush=True); c['diff'] += 1
    except subprocess.TimeoutExpired: c['timeout'] += 1; print('T/O', seed)
    os.unlink(f.name)
print('stk', start, seed, dict(c), '%.0fs' % (time.time() - t0))
