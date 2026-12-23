import sys, subprocess, time, collections
from model import *; from gen import *
L, start, lim = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]); t0=time.time(); c=collections.Counter(); seed=start
while time.time()-t0<lim:
    seed+=1; d,m=gen_program(seed); I=Interp(); st,out,msg=I.run(d+m)
    if st=='fuel' or '(dict' in out or '(set' in out: continue
    src='\n'.join(text(f).replace(' (','\n(',1) if '"' not in text(f) else text(f) for f in d+m)+'\n(print "END")\n'
    p=subprocess.run([L],input=src.encode('latin-1'),capture_output=True,timeout=60); o=p.stdout.decode('latin-1').split('\n'); c['n']+=1
    i=0
    for ln in out.split('\n')[:-1]:
        while i<len(o) and not o[i].endswith(ln): i+=1
        if i==len(o): print('MISS',seed,repr(ln)[:200],p.returncode); c['bad']+=1; break
        i+=1
    if not any(x.endswith('END') for x in o) or p.returncode<0: print('NOEND',seed,p.returncode,p.stderr[-200:]); c['bad']+=1
print('repl',dict(c))
