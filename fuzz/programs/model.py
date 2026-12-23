"""Reference model of a Lyra subset, written from docs/reference, for differential testing."""
import sys, math
sys.setrecursionlimit(20000)

class Sym:
    __slots__ = ('n', 'uid')
    def __init__(s, n, uid=None): s.n, s.uid = n, uid
    def __eq__(a, b): return isinstance(b, Sym) and a.n == b.n and a.uid == b.uid
    def __hash__(s): return hash((s.n, s.uid))
    def __repr__(s): return s.n if s.uid is None else '%s#%d' % (s.n, s.uid)
class Panic(Exception):
    def __init__(s, msg=None): s.msg = msg; Exception.__init__(s, msg)
class Fuel(Exception): pass
class D:
    def __init__(s, m=None): s.m = m or {}     # key(k) -> (k, v)
class St:
    def __init__(s, m=None): s.m = m or {}     # key(k) -> k
class Fn:
    def __init__(s, params, body, env, locs): s.params, s.body, s.env, s.locs = params, body, env, locs
class Bi:
    def __init__(s, n, f): s.n, s.f = n, f
class Mac:
    def __init__(s, fn, name): s.fn, s.name = fn, name
class SF:
    def __init__(s, n): s.n = n
UNINIT = object()
import os
EMULATE_NIL_BUG = os.environ.get('EMULATE_NIL_BUG', '1') == '1'
def S(n): return Sym(n)
QUOTE, QQ, UNQ, UNQS, SPREAD, US = map(S, ['quote', 'quasiquote', 'unquote', 'unquote-splicing', '%spread', '_'])
MISSING = Sym('missing', -1)

def is_list(v): return isinstance(v, tuple)
def is_int(v): return type(v) is int
def is_float(v): return type(v) is float
def wrap(n):
    n &= 0xffffffff
    return n - (1 << 32) if n >> 31 else n
def truthy(v): return not (v is False or v == () and is_list(v))

def key(v):
    if v is True or v is False: return ('b', v)
    if is_int(v): return ('i', v)
    if is_float(v): return ('f', 0.0 if v == 0 else v)
    if isinstance(v, bytes): return ('s', v)
    if isinstance(v, Sym): return ('y', v.n, v.uid)
    if is_list(v): return ('l',) + tuple(key(x) for x in v)
    if isinstance(v, D): return ('d', frozenset((k, key(x[1])) for k, x in v.m.items()))
    if isinstance(v, St): return ('t', frozenset(v.m))
    return ('id', id(v))
def hashable(v):
    if is_list(v): return all(hashable(x) for x in v)
    if isinstance(v, D): return all(hashable(x[1]) for x in v.m.values())
    return not isinstance(v, (Fn, Bi, Mac, SF))
def equal(a, b): return key(a) == key(b)

def fmt_float(f):
    if math.isinf(f): return 'inf' if f > 0 else '-inf'
    s = '-' if math.copysign(1, f) < 0 else ''
    f = abs(f)
    if f == 0: return s + '0.0'
    r = repr(f)
    m, _, e = r.partition('e')
    ip, _, fp = m.partition('.')
    e = int(e or 0)
    if fp == '0': fp = ''
    ds = ip + fp; pt = len(ip) + e
    st = ds.lstrip('0'); pt -= len(ds) - len(st); ds = st.rstrip('0')
    n = len(ds)
    if pt > 21 or pt <= -6: return s + ds[0] + ('.' + ds[1:] if n > 1 else '') + 'e%d' % (pt - 1)
    if pt <= 0: return s + '0.' + '0' * -pt + ds
    if pt >= n: return s + ds + '0' * (pt - n) + '.0'
    return s + ds[:pt] + '.' + ds[pt:]
ESC = {10: '\\n', 9: '\\t', 13: '\\r', 92: '\\\\', 34: '\\"', 0: '\\0'}
def fmt_str(b): return '"' + ''.join(ESC.get(c) or chr(c) for c in b) + '"'   # latin-1 text
def rep(v):
    if v is True: return 'true'
    if v is False: return 'false'
    if is_int(v): return str(v)
    if is_float(v): return fmt_float(v)
    if isinstance(v, bytes): return fmt_str(v)
    if isinstance(v, Sym): return v.n if v.uid is None else '<unique %s>' % v.n
    if is_list(v): return '(' + ' '.join(map(rep, v)) + ')'
    def q(x): return ("'" if isinstance(x, Sym) or is_list(x) and x else '') + rep(x)
    if isinstance(v, D): return '(dict' + ''.join(sorted(' (%s %s)' % (q(k), q(x)) for k, x in v.m.values())) + ')'
    if isinstance(v, St): return '(set' + ''.join(sorted(' ' + q(k) for k in v.m.values())) + ')'
    if isinstance(v, Fn): return '<function>'
    if isinstance(v, Bi): return '<intrinsic>' if v.n not in LYRA_DEFINED else '<function>'
    if isinstance(v, Mac): return '<macro>'
    return '<intrinsic-macro>'
LYRA_DEFINED = {'map', 'filter', 'foldl', 'foldr', 'reverse'}
def strform(v): return v.decode('latin-1') if isinstance(v, bytes) else v.n if isinstance(v, Sym) and v.uid is None else rep(v)

class Env:
    __slots__ = ('v', 'up')
    def __init__(s, up=None): s.v, s.up = {}, up
    def look(s, k):
        e = s
        while e is not None:
            if k in e.v: return e.v[k]
            e = e.up
        return None

SPECIAL = ['lambda', 'if', 'define', 'define-macro', 'begin', 'match', 'and', 'or', 'dict']

class Interp:
    def __init__(s, fuel=60000):
        s.out = []; s.fuel = fuel; s.uid = 0; s.depth = 0
        s.root = Env(); s.G = Env(s.root)
        for n in SPECIAL: s.root.v[S(n)] = SF(n)
        for n, f in builtins(s).items(): s.root.v[S(n)] = Bi(n, f)
        s.root.v[S('let')] = Mac(Bi('let', s.m_let), 'let'); s.root.v[S('fn')] = Mac(Bi('fn', s.m_fn), 'fn')
        s.root.v[S('missing')] = MISSING
    def m_let(s, a):
        if not a: raise Panic()
        b, body = a[0], a[1:]
        if not is_list(b) or not all(is_list(x) and len(x) >= 2 for x in b): raise Panic()
        return ((S('lambda'), tuple(x[0] for x in b)) + body,) + tuple(x[1] for x in b)
    def m_fn(s, a):
        if len(a) < 2: raise Panic()
        n = a[0]; lam = (S('lambda'), a[1]) + a[2:]
        return (S('define'), n, ((S('lambda'), (), (S('define'), n, lam), n),))
    # ---- expansion to core
    def xp1(s, form, scope):
        """expand macro calls at the head; returns form, names used as macros"""
        used = []
        while is_list(form) and form and isinstance(form[0], Sym) and form[0] not in scope:
            if form[0] in (QUOTE, QQ): break
            v = s.G.look(form[0])
            if not isinstance(v, Mac) or v.name != form[0].n: break
            s.tick(5)
            used.append(form[0])
            form = s.apply(v.fn, form[1:])
        return form, used
    def tick(s, n=1):
        s.fuel -= n
        if s.fuel < 0: raise Fuel()
    def x(s, form, scope):
        s.tick()
        form, _ = s.xp1(form, scope)
        if isinstance(form, Sym): return ('var', form)
        if not is_list(form) or not form: return ('const', form)
        h = form[0]
        if h == QUOTE:
            if len(form) != 2: return ('panic', None)
            return ('const', form[1])
        if h == QQ:
            if len(form) != 2: return ('panic', None)
            return ('qq', s.xqq(form[1], 0, scope))
        if isinstance(h, Sym) and h not in scope:
            v = s.G.look(h)
            if isinstance(v, Mac): return ('panic', 'macro-as-value')
            if isinstance(v, SF):
                if v.n != h.n: return ('panic', None)
                return getattr(s, 'x_' + v.n.replace('-', '_'))(form, scope)
        elif not isinstance(h, (Sym, tuple)) or h == ():
            return ('panic', 'not callable: ' + rep(h))
        return ('call', s.x(h, scope), [s.xarg(a, scope) for a in form[1:]], h if isinstance(h, Sym) else None, form)
    def xarg(s, a, scope):
        if is_list(a) and a and a[0] == SPREAD: return (True, s.x(a[1], scope))
        return (False, s.x(a, scope))
    def x_if(s, f, sc):
        if len(f) not in (3, 4): return ('panic', None)
        return ('if', s.x(f[1], sc), s.x(f[2], sc), s.x(f[3], sc) if len(f) == 4 else ('const', ()))
    def x_and(s, f, sc): return ('and', [s.x(a, sc) for a in f[1:]])
    def x_or(s, f, sc): return ('or', [s.x(a, sc) for a in f[1:]])
    def x_begin(s, f, sc): return ('seq', [s.x(a, sc) for a in f[1:]])
    def x_define(s, f, sc): return ('panic', None)
    def x_define_macro(s, f, sc): raise Panic()
    def x_dict(s, f, sc):
        if not all(is_list(p) and len(p) == 2 for p in f[1:]): return ('panic', None)
        return ('dict', [(s.x(k, sc), s.x(v, sc)) for k, v in f[1:]])
    def pnames(s, p, out):
        for q in p:
            if is_list(q) and q and q[0] == SPREAD: q = q[1]
            if is_list(q): s.pnames(q, out)
            elif q != US: out.append(q)
        return out
    def x_lambda(s, f, sc):
        params = f[1]; names = s.pnames(params, [])
        if len(set(names)) != len(names): return ('panic', None)
        body, locs = s.xbody(f[2:], sc, names)
        return ('lambda', params, body, locs)
    def xbody(s, forms, outer, names):
        base = outer | frozenset(names); locs = []; used = set()
        def scan(f):
            f, u = s.xp1(f, base | frozenset(locs))
            used.update(u)
            if is_list(f) and f and isinstance(f[0], Sym) and f[0] not in base and f[0] not in locs:
                v = s.G.look(f[0])
                if isinstance(v, SF) and v.n == 'begin': return [y for g in f[1:] for y in scan(g)]
                if isinstance(v, SF) and v.n == 'define-macro': raise Panic()
                if isinstance(v, SF) and v.n == 'define':
                    if len(f) != 3 or not isinstance(f[1], Sym) or f[1] == US: raise Panic()
                    if f[1] in names or f[1] in used or f[1] in locs: raise Panic()
                    locs.append(f[1]); return [('D', f[1], f[2])]
            return [('E', f)]
        items = [y for f in forms for y in scan(f)]
        sc = base | frozenset(locs)
        return [('def', i[1], s.x(i[2], sc)) if i[0] == 'D' else s.x(i[1], sc) for i in items], locs
    def x_match(s, f, sc):
        if len(f) < 3: return ('panic', None)
        cl = []
        for c in f[2:]:
            if not is_list(c) or not c: return ('panic', None)
            names = []; pat = s.xpat(c[0], sc, names)
            if len(set(names)) != len(names): return ('panic', None)
            body, locs = s.xbody(c[1:], sc, names)
            cl.append((pat, body, locs))
        return ('match', s.x(f[1], sc), cl)
    def xpat(s, p, sc, names):
        if isinstance(p, Sym):
            if p != US: names.append(p)
            return ('any', None if p == US else p)
        if not is_list(p) or not p: return ('lit', p)
        if p[0] == UNQ and len(p) == 2: return ('val', s.x(p[1], sc))
        if p[0] == QUOTE and len(p) == 2: return ('lit', p[1], 'q')
        if p[0] == SPREAD: return ('list', [], s.xpat(p[1], sc, names)[1] or US)
        rest = None; items = []
        for i, q in enumerate(p):
            if is_list(q) and q and q[0] == SPREAD:
                assert i == len(p) - 1
                rest = s.xpat(q[1], sc, names)[1] or US
            else: items.append(s.xpat(q, sc, names))
        return ('list', items, rest)
    def xqq(s, t, d, sc):
        if not is_list(t) or not t: return ('k', t)
        if t[0] in (QQ, UNQ, UNQS) and len(t) == 2:
            if t[0] == QQ: return ('l', [(0, ('k', QQ)), (0, s.xqq(t[1], d + 1, sc))])
            if d == 0: return ('e', s.x(t[1], sc)) if t[0] == UNQ else ('bad',)
            return ('l', [(0, ('k', t[0])), (0, s.xqq(t[1], d - 1, sc))])
        items = []
        for q in t:
            if is_list(q) and len(q) == 2 and q[0] == UNQS and d == 0: items.append((1, s.x(q[1], sc)))
            elif d == 1 and is_list(q) and len(q) == 2 and q[0] in (UNQ, UNQS) and is_list(q[1]) and len(q[1]) == 2 and q[1][0] == UNQS:
                items.append((2, q[0], s.x(q[1][1], sc)))
            else: items.append((0, s.xqq(q, d, sc)))
        return ('l', items)
    # ---- evaluation
    def ev(s, c, env):
        s.tick(); s.depth += 1
        try:
            if s.depth > 1500: raise Fuel()
            return getattr(s, 'e_' + c[0])(c, env)
        finally: s.depth -= 1
    def e_const(s, c, env): return c[1]
    def e_panic(s, c, env): raise Panic(c[1])
    def e_var(s, c, env):
        if c[1] == US: raise Panic('`_` is a throwaway and cannot be read')
        v = env.look(c[1])
        if v is None: raise Panic('undefined variable: `%s`' % c[1].n)
        if v is UNINIT: raise Panic('`%s` is used before its definition' % c[1].n)
        return v
    def e_if(s, c, env): return s.ev(c[2] if truthy(s.ev(c[1], env)) else c[3], env)
    def e_and(s, c, env):
        v = True
        for a in c[1]:
            v = s.ev(a, env)
            if not truthy(v): return v
        return v
    def e_or(s, c, env):
        v = False
        for a in c[1]:
            v = s.ev(a, env)
            if truthy(v): return v
        return v
    def e_seq(s, c, env):
        v = ()
        for a in c[1]: v = s.ev(a, env)
        return v
    def e_dict(s, c, env):
        d = D()
        for k, v in c[1]:
            k = s.ev(k, env); v = s.ev(v, env)
            if not hashable(k): raise Panic()
            d = assoc(d, k, v)
        return d
    def e_lambda(s, c, env): return Fn(c[1], c[2], env, c[3])
    def e_qq(s, c, env): return s.qq(c[1], env)
    def qq(s, t, env):
        if t[0] == 'k': return t[1]
        if t[0] == 'e': return s.ev(t[1], env)
        if t[0] == 'bad': raise Panic()
        out = []
        for it in t[1]:
            if it[0] == 0: out.append(s.qq(it[1], env)); continue
            v = s.ev(it[-1], env)
            if not is_list(v): raise Panic()
            out.extend(v if it[0] == 1 else [(it[1], x) for x in v])
        return tuple(out)
    def e_call(s, c, env):
        if c[3] is not None:
            f = env.look(c[3])
            if c[3] == US: raise Panic('`_` is a throwaway and cannot be read')
            if f is None:
                if c[3] in (SPREAD, UNQ, UNQS): raise Panic()
                raise Panic('undefined variable used as function/macro: `%s`' % c[3].n)
            if f is UNINIT: raise Panic('`%s` is used before its definition' % c[3].n)
        else: f = s.ev(c[1], env)
        if isinstance(f, (Mac, SF)): raise Panic()
        if not isinstance(f, (Fn, Bi)): raise Panic('not callable: ' + rep(f) if not isinstance(f, (D, St)) else None)
        args = []
        for sp, a in c[2]:
            v = s.ev(a, env)
            if sp:
                if not is_list(v): raise Panic()
                args.extend(v)
            else: args.append(v)
        return s.apply(f, tuple(args))
    def bind(s, params, args, env):
        n = len(params); rest = n and is_list(params[-1]) and params[-1] and params[-1][0] == SPREAD
        fixed = n - 1 if rest else n
        # the message counts; destructuring may fail first
        for i in range(min(fixed, len(args))):
            p = params[i]
            if is_list(p):
                if not is_list(args[i]): raise Panic()
                s.bind(p, args[i], env)
            elif p != US: env.v[p] = args[i]
        if len(args) < fixed or len(args) > fixed and not rest:
            raise Panic('wrong number of arguments: expected %s%d, but got %d' % ('at least ' if rest else '', fixed, len(args)))
        if rest and params[-1][1] != US: env.v[params[-1][1]] = tuple(args[fixed:])
    def apply(s, f, args):
        s.tick()
        if isinstance(f, Bi): return f.f(args)
        if not isinstance(f, Fn): raise Panic()
        env = Env(f.env); s.bind(f.params, args, env)
        return s.body(f.body, f.locs, env)
    def body(s, body, locs, env):
        for l in locs: env.v[l] = UNINIT
        v = ()
        for b in body:
            if b[0] == 'def': v = s.ev(b[2], env); env.v[b[1]] = v
            else: v = s.ev(b, env)
        return v
    def e_match(s, c, env):
        v = s.ev(c[1], env)
        for pat, body, locs in c[2]:
            b = {}
            if s.pm(pat, v, b, env):
                e = Env(env); e.v.update(b)
                return s.body(body, locs, e)
        raise Panic()
    def pm(s, p, v, b, env):
        if p[0] == 'any':
            if p[1]: b[p[1]] = v
            return True
        if p[0] == 'lit': return equal(p[1], v)
        if p[0] == 'val': return equal(s.ev(p[1], env), v)
        if not is_list(v): return False
        items, rest = p[1], p[2]
        for i, q in enumerate(items):
            if i >= len(v):
                if EMULATE_NIL_BUG and q[0] == 'lit' and len(q) == 3 and q[1] == () and is_list(q[1]): continue
                return False
            if not s.pm(q, v[i], b, env): return False
        if rest is None: return len(v) <= len(items)
        if rest != US: b[rest] = v[len(items):]
        return True
    # ---- top level
    def top(s, form):
        form, _ = s.xp1(form, frozenset())
        if is_list(form) and form and isinstance(form[0], Sym):
            v = s.G.look(form[0])
            if isinstance(v, SF) and v.n == 'begin':
                r = ()
                for f in form[1:]: r = s.top(f)
                return r
            if isinstance(v, SF) and v.n in ('define', 'define-macro'):
                if len(form) != 3: raise Panic()
                val = s.ev(s.x(form[2], frozenset()), s.G)
                if v.n == 'define-macro':
                    if not isinstance(val, Fn): raise Panic()
                    val = Mac(val, form[1].n)
                s.G.v[form[1]] = val
                return val
        return s.ev(s.x(form, frozenset()), s.G)
    def run(s, forms):
        """-> (status, output text, panic message or None)"""
        try:
            for f in forms: s.top(f)
        except Panic as p: return ('panic', ''.join(s.out), p.msg)
        except (Fuel, RecursionError): return ('fuel', '', None)
        return ('ok', ''.join(s.out), None)

def assoc(d, k, v):
    m = dict(d.m); kk = key(k)
    m[kk] = (m[kk][0] if kk in m else k, v)
    return D(m)

def builtins(I):
    B = {}
    def d(name, n=None):
        def w(f):
            def g(a):
                if n is not None and len(a) not in (n if isinstance(n, tuple) else (n,)): raise Panic()
                return f(*a)
            B[name] = g
            return f
        return w
    def lst(v):
        if not is_list(v): raise Panic()
        return v
    def num(v):
        if not (is_int(v) or is_float(v)): raise Panic()
        return v
    def fold(a, op, start):
        for x in a: num(x)
        if any(type(x) is not type(a[0]) for x in a): raise Panic()
        r = start
        for x in a:
            r = op(r, x) if r is not None else x
            if is_int(r): r = wrap(r)
            elif r != r: raise Panic()
        return r
    B['+'] = lambda a: fold(a, lambda p, q: p + q, None) if a else 0
    def mul(p, q): return p * q
    B['*'] = lambda a: fold(a, mul, None) if a else 1
    def sub(a):
        if not a: raise Panic()
        if len(a) == 1: num(a[0]); return -a[0] if is_float(a[0]) else wrap(-a[0])
        return fold(a, lambda p, q: p - q, None)
    B['-'] = sub
    def div(a):
        if not a: raise Panic()
        for x in a: num(x)
        if any(type(x) is not type(a[0]) for x in a): raise Panic()
        if len(a) == 1: a = (type(a[0])(1), a[0])
        r = float(a[0])
        for x in a[1:]:
            if float(x) == 0: raise Panic('division by zero')
            r = r / float(x)
            if r != r: raise Panic()
        return r
    B['/'] = div
    @d('divmod', 2)
    def f(a, b):
        if not is_int(a) or not is_int(b): raise Panic()
        if b == 0: raise Panic('division by zero')
        q, r = divmod(a, b); return (wrap(q), r)
    def cmp(op):
        def g(a):
            if len(a) != 2: raise Panic()
            p, q = a
            if isinstance(p, bytes) and isinstance(q, bytes) or type(p) is type(q) and (is_int(p) or is_float(p)): return op(p, q)
            raise Panic()
        return g
    B['<'] = cmp(lambda p, q: p < q); B['<='] = cmp(lambda p, q: p <= q); B['>'] = cmp(lambda p, q: p > q); B['>='] = cmp(lambda p, q: p >= q)
    d('=', 2)(equal)
    d('not', 1)(lambda v: not truthy(v))
    d('car', 1)(lambda v: lst(v)[0] if lst(v) else ())
    d('cdr', 1)(lambda v: lst(v)[1:])
    d('cons', 2)(lambda x, l: (x,) + lst(l))
    d('list')(lambda *a: tuple(a))
    d('reverse', 1)(lambda l: lst(l)[::-1])
    @d('foldl', 3)
    def foldl(f, a, l):
        if not is_list(l): raise Panic()
        for x in l: a = I.apply(cal(f), (a, x))
        return a
    def cal(f):
        if isinstance(f, (Fn, Bi)): return f
        raise Panic()
    d('foldr', 3)(lambda f, a, l: foldl(Bi('', lambda p: I.apply(cal(f), (p[1], p[0]))), a, lst(l)[::-1]))
    @d('map', 2)
    def f(f, l):
        if not is_list(l): raise Panic()
        return tuple([I.apply(cal(f), (x,)) for x in l])
    @d('filter', 2)
    def f(f, l):
        if not is_list(l): raise Panic()
        return tuple([x for x in l if truthy(I.apply(cal(f), (x,)))])
    @d('apply', 2)
    def f(f, l): return I.apply(cal(f), lst(l))
    @d('count', 1)
    def f(v):
        if is_list(v) or isinstance(v, bytes): return len(v)
        if isinstance(v, (D, St)): return len(v.m)
        raise Panic()
    d('is-nil', 1)(lambda v: is_list(v) and not v)
    d('is-list', 1)(is_list); d('is-int', 1)(is_int); d('is-float', 1)(is_float)
    d('is-string', 1)(lambda v: isinstance(v, bytes)); d('is-symbol', 1)(lambda v: isinstance(v, Sym))
    d('is-function', 1)(lambda v: isinstance(v, (Fn, Bi)))
    d('is-dict', 1)(lambda v: isinstance(v, D)); d('is-set', 1)(lambda v: isinstance(v, St))
    d('repr', 1)(lambda v: rep(v).encode('latin-1'))
    d('string')(lambda *a: ''.join(map(strform, a)).encode('latin-1'))
    @d('print')
    def f(*a): I.out.append(''.join(map(strform, a)) + '\n'); return ()
    @d('write')
    def f(*a): I.out.append(''.join(map(strform, a))); return ()
    @d('gensym', 0)
    def f(): I.uid += 1; return Sym('G', I.uid)
    @d('set')
    def f(*a):
        m = {}
        for x in a:
            if not hashable(x): raise Panic()
            m.setdefault(key(x), x)
        return St(m)
    def hk(k):
        if not hashable(k): raise Panic()
        return key(k)
    @d('assoc')
    def f(*a):
        if len(a) != 3 or not isinstance(a[0], D): raise Panic()
        hk(a[1]); return assoc(*a)
    @d('dissoc', 2)
    def f(x, k):
        if not isinstance(x, D): raise Panic()
        m = dict(x.m); m.pop(hk(k), None); return D(m)
    @d('get', (2, 3))
    def f(x, k, *df):
        if not isinstance(x, D): raise Panic()
        kk = hk(k); return x.m[kk][1] if kk in x.m else (df[0] if df else MISSING)
    @d('contains', 2)
    def f(x, k):
        if not isinstance(x, (D, St)): raise Panic()
        return hk(k) in x.m
    def two(op):
        def g(x, y):
            if not isinstance(x, St) or not isinstance(y, St): raise Panic()
            return St(op(x.m, y.m))
        return g
    d('union', 2)(two(lambda a, b: {**b, **a}))
    d('intersection', 2)(two(lambda a, b: {k: v for k, v in a.items() if k in b}))
    d('difference', 2)(two(lambda a, b: {k: v for k, v in a.items() if k not in b}))
    @d('set-add', 2)
    def f(x, k):
        if not isinstance(x, St): raise Panic()
        m = dict(x.m); m.setdefault(hk(k), k); return St(m)
    @d('set-remove', 2)
    def f(x, k):
        if not isinstance(x, St): raise Panic()
        m = dict(x.m); m.pop(hk(k), None); return St(m)
    def need_d(x):
        if not isinstance(x, D): raise Panic()
        return x
    # order is unspecified: the generator only uses these through `apply set`
    d('keys', 1)(lambda x: tuple(k for k, _ in need_d(x).m.values()))
    d('values', 1)(lambda x: tuple(v for _, v in need_d(x).m.values()))
    d('entries', 1)(lambda x: tuple(kv for kv in need_d(x).m.values()))
    def rnd(op):
        def g(v):
            num(v)
            if is_int(v): return v
            if math.isinf(v): raise Panic()
            r = op(v)
            if not -2**31 <= r < 2**31: raise Panic()
            return r
        return g
    d('int', 1)(rnd(math.trunc)); d('floor', 1)(rnd(math.floor)); d('ceiling', 1)(rnd(math.ceil))
    d('round', 1)(rnd(lambda v: int(math.floor(abs(v) + 0.5)) * (1 if v > 0 else -1) if abs(v) < 2**51 else int(v)))
    d('float', 1)(lambda v: float(num(v)))
    return B
