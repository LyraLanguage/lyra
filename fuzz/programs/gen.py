"""Typed random program generator. gen_program(seed) -> (defs, mains) lists of forms (model.py values)."""
import random
from model import *
s_ = S
INT, FLT, STR, SYM, BOOL, LI, LL, DCT, SET = 'int flt str sym bool li ll dct set'.split()
BASE = [INT, FLT, STR, SYM, BOOL, LI, LL, DCT, SET]
NAMES = 'a b c x y xs acc item'.split()
SHADOW = ['map', 'reverse', 'list', 'count', 'cons', 'car', 'foldl', 'let', 'fn', 'filter', 'm', 'k', 'swap', 'my-or', 'args', 'f', 'g', 'params', 'body', 'name', 'vars', 'vals', 'bindings', 'lst']
INTS = [0, 1, -1, 2, 3, 7, 255, 2147483647, -2147483648, 65536, -17]
FLTS = [0.0, -0.0, 1.0, 0.1, -2.5, 1e21, 1e-7, 123456789.125, 5e-324, 1.7976931348623157e308, float('inf'), float('-inf'), 2.0**53, 1/3]
STRS = [b'', b'a', b'ab\n', b'"q"', b'\\', b'caf\xc3\xa9', b'\0x', b'#;(', b'zz']
SYMS = ['p', 'q', 'foo', 'x', 'if', 'let', 'm', '*', '-', '<=', 'a->b']

import os
REDEF = os.environ.get('REDEF') == '1'
class Gen:
    def __init__(g, seed, wild=0.03):
        g.r = random.Random(seed); g.wild = wild
        g.top = {}; g.n = 0; g.macros = {}; g.budget = 260
    def ch(g, *xs): return g.r.choice(xs)
    def p(g, q): return g.r.random() < q
    def name(g, avoid=()):
        for _ in range(30):
            n = g.r.choice(SHADOW) if g.p(0.2) else g.r.choice(NAMES)
            if n not in avoid: return n
        g.n += 1; return 'v%d' % g.n
    def vars(g, sc, t): return [n for n, ty in sc.items() if ty == t]
    def bi(g, sc, n): return sc.get(n) is None      # not shadowed: refers to the prelude
    def lit(g, t):
        r = g.r
        if t == INT: return r.choice(INTS) if g.p(.5) else r.randint(-20, 20)
        if t == FLT: return r.choice(FLTS) if g.p(.6) else r.uniform(-1e3, 1e3)
        if t == STR: return r.choice(STRS)
        if t == SYM: return (QUOTE, s_(r.choice(SYMS)))
        if t == BOOL: return r.random() < .5
        if t == LI: return (QUOTE, tuple(r.randint(-9, 9) for _ in range(r.randint(0, 5))))
        if t == LL: return (QUOTE, g.data(2, True))
        if t == DCT: return (s_('dict'),) + tuple((r.randint(0, 5), r.randint(-9, 9)) for _ in range(r.randint(0, 4)))
        if t == SET: return (s_('set'),) + tuple(r.randint(0, 9) for _ in range(r.randint(0, 4)))
        raise KeyError(t)
    def data(g, d, lst=False):
        if lst or d and g.p(.4): return tuple(g.data(d - 1) if d > 0 else 1 for _ in range(g.r.randint(0, 4)))
        k = g.r.random()
        if k < .4: return g.r.randint(-5, 5)
        if k < .6: return s_(g.r.choice(SYMS))
        if k < .75: return g.r.choice(STRS)
        if k < .85: return g.r.choice(FLTS)
        return g.ch(True, False, ())
    def e(g, t, sc, d):
        g.budget -= 1
        if g.p(g.wild) and d > 0: t = g.r.choice(BASE)
        if isinstance(t, tuple): return g.fn_expr(t, sc, d)
        vs = g.vars(sc, t)
        if d <= 0 or g.budget < 0:
            if vs and g.p(.75): return s_(g.r.choice(vs))
            l = g.lit(t)
            if t in (DCT, SET) and not g.bi(sc, 'dict' if t == DCT else 'set'): pass
            return l
        k = g.r.random()
        if vs and k < .15: return s_(g.r.choice(vs))
        if k < .19: return g.lit(t)
        if k < .30: return g.let(t, sc, d)
        if k < .38: return (s_('if'), g.e(BOOL, sc, d - 1), g.e(t, sc, d - 1), g.e(t, sc, d - 1))
        if k < .47: return g.match(t, sc, d)
        if k < .56: return g.call(t, sc, d)
        if k < .60: return g.localbody(t, sc, d)
        if k < .67: return g.macro_call(t, sc, d)
        if k < .69 and g.bi(sc, 'print'): return (s_('begin'), (s_('print'), (s_('repr'), g.e(g.r.choice(BASE), sc, d - 2))), g.e(t, sc, d - 1))
        if k < .71 and g.bi(sc, 'apply'):
            ts = [g.r.choice(BASE) for _ in range(g.r.randint(0, 3))]
            f = g.fn_expr(('fn', tuple(ts), t), sc, d - 1)
            if g.bi(sc, 'list'): return (s_('apply'), f, (s_('list'),) + tuple(g.e(x, sc, d - 1) for x in ts))
        return getattr(g, 'e_' + t)(sc, d)
    def op(g, sc, t, d, name, *ts):
        if name in sc: return g.lit(t)
        return (s_(name),) + tuple(g.e(x, sc, d - 1) for x in ts)
    def spread(g, sc, d, t, head):
        """(head e.. *xs ..) over ints, xs a variable of type LI"""
        vs = g.vars(sc, LI); a = []
        for _ in range(g.r.randint(0, 3)):
            if vs and g.p(.5): a.append((SPREAD, s_(g.r.choice(vs))))
            else: a.append(g.e(INT, sc, d - 1))
        return (s_(head),) + tuple(a) if head not in sc else g.lit(t)
    def e_int(g, sc, d):
        k = g.r.randint(0, 11); o = g.op
        if k < 3: return o(sc, INT, d, g.ch('+', '-', '*'), INT, INT)
        if k == 3: return g.spread(sc, d, INT, g.ch('+', '*'))
        if k == 4: return o(sc, INT, d, 'count', g.ch(LI, LL, DCT, SET, STR))
        if k == 5: return o(sc, INT, d, 'foldl', ('fn', (INT, INT), INT), INT, LI)
        if k == 6: return o(sc, INT, d, 'foldr', ('fn', (INT, INT), INT), INT, LI)
        if k == 7 and 'get' not in sc: return (s_('get'), g.e(DCT, sc, d - 1), g.e(INT, sc, d - 1), g.e(INT, sc, d - 1))
        if k == 8 and 'car' not in sc and 'cons' not in sc: return (s_('car'), (s_('cons'), g.e(INT, sc, d - 1), g.e(LI, sc, d - 1)))
        if k == 9: return o(sc, INT, d, g.ch('int', 'floor', 'round', 'ceiling'), FLT)
        if k == 10: return g.loop(sc, d)
        return o(sc, INT, d, '+', INT, INT, INT)
    def e_flt(g, sc, d):
        if g.p(.3): return g.op(sc, FLT, d, 'float', INT)
        if g.p(.2): return g.op(sc, FLT, d, '/', INT, INT)
        return g.op(sc, FLT, d, g.ch('+', '-', '*', '/'), FLT, FLT)
    def e_str(g, sc, d):
        if g.p(.5): return g.op(sc, STR, d, 'repr', g.r.choice(BASE))
        return g.op(sc, STR, d, 'string', g.r.choice(BASE), g.r.choice(BASE))
    def e_sym(g, sc, d): return g.lit(SYM)
    def e_bool(g, sc, d):
        k = g.r.randint(0, 6); o = g.op
        if k == 0: t = g.r.choice(BASE); return o(sc, BOOL, d, '=', t, t)
        if k == 1: t = g.ch(INT, FLT, STR); return o(sc, BOOL, d, g.ch('<', '<=', '>', '>='), t, t)
        if k == 2: return o(sc, BOOL, d, 'not', g.r.choice(BASE))
        if k == 3: return (s_(g.ch('and', 'or')),) + tuple(g.e(BOOL, sc, d - 1) for _ in range(g.r.randint(0, 3)))
        if k == 4: return o(sc, BOOL, d, 'contains', g.ch(DCT, SET), INT)
        if k == 5: return o(sc, BOOL, d, g.ch('is-nil', 'is-list', 'is-int', 'is-dict', 'is-function', 'is-string', 'is-symbol', 'is-float'), g.r.choice(BASE))
        return o(sc, BOOL, d, '=', g.r.choice(BASE), g.r.choice(BASE))
    def e_li(g, sc, d):
        k = g.r.randint(0, 9); o = g.op
        if k == 0: return o(sc, LI, d, 'cons', INT, LI)
        if k == 1: return o(sc, LI, d, 'cdr', LI)
        if k == 2: return o(sc, LI, d, 'reverse', LI)
        if k == 3: return o(sc, LI, d, 'map', ('fn', (INT,), INT), LI)
        if k == 4: return o(sc, LI, d, 'filter', ('fn', (INT,), BOOL), LI)
        if k == 5: return (QQ, g.tmpl(sc, d, INT, LI))
        if k == 6: return o(sc, LI, d, 'divmod', INT, INT)
        if k == 7: return o(sc, LI, d, 'list', INT, INT, INT)
        return g.spread(sc, d, LI, 'list')
    def tmpl(g, sc, d, t, lt):
        its = []
        for _ in range(g.r.randint(0, 4)):
            k = g.r.random()
            if k < .35: its.append((UNQ, g.e(t, sc, d - 1)))
            elif k < .55: its.append((UNQS, g.e(lt, sc, d - 1)))
            else: its.append(g.lit(INT) if t == INT else g.data(1))
        return tuple(its)
    def e_ll(g, sc, d):
        k = g.r.randint(0, 5)
        if k == 0: return g.e(LI, sc, d)
        if k == 1: return (QQ, g.tmpl(sc, d, g.r.choice(BASE), LL))
        if k == 2: return (QQ, g.nested(sc, d, 0))
        if k == 3 and 'list' not in sc: return (s_('list'),) + tuple(g.e(g.r.choice(BASE), sc, d - 1) for _ in range(g.r.randint(0, 4)))
        if k == 4: return g.op(sc, LL, d, 'cons', g.r.choice(BASE), LL)
        return g.op(sc, LL, d, 'map', ('fn', (INT,), g.r.choice(BASE)), LI)
    def nested(g, sc, d, q):
        its = []
        for _ in range(g.r.randint(1, 3)):
            k = g.r.random()
            if k < .25 and q < 2: its.append((QQ, g.nested(sc, d, q + 1)))
            elif k < .6:
                if q == 0: its.append((UNQ, g.e(INT, sc, d - 2)) if g.p(.6) else (UNQS, g.e(LI, sc, d - 2)))
                elif q == 1 and g.p(.6): its.append((g.ch(UNQ, UNQS), g.ch((UNQ, g.e(INT, sc, d - 2)), (UNQS, g.e(LI, sc, d - 2)))))
                else: its.append((UNQ, g.nested(sc, d, q - 1)))
            else: its.append(g.data(1))
        return tuple(its)
    def e_dct(g, sc, d):
        if g.p(.4): return (s_('dict'),) + tuple((g.e(INT, sc, d - 1), g.e(INT, sc, d - 1)) for _ in range(g.r.randint(0, 4)))
        return g.op(sc, DCT, d, 'dissoc', DCT, INT) if g.p(.4) else g.op(sc, DCT, d, 'assoc', DCT, INT, INT)
    def e_set(g, sc, d):
        k = g.r.randint(0, 4)
        if k == 0: return g.op(sc, SET, d, g.ch('union', 'intersection', 'difference'), SET, SET)
        if k == 1: return g.op(sc, SET, d, g.ch('set-add', 'set-remove'), SET, g.ch(INT, LL, SET, FLT, DCT))
        if k == 2 and not {'apply', 'set'} & set(sc): return (s_('apply'), s_('set'), g.op(sc, LI, d, g.ch('keys', 'values', 'entries'), DCT))
        return g.spread(sc, d, SET, 'set')
    # ---- binding forms
    def loop(g, sc, d):
        """a counted local loop: (begin-body (define go (lambda (n acc) (if (< n 1) acc (go (- n 1) e)))) (go k e))"""
        if {'<', '-'} & set(sc): return g.lit(INT)
        go = g.name(); n = g.name((go,)); a = g.name((go, n))
        s2 = dict(sc); s2[go] = 'rec'; s2[n] = INT; s2[a] = INT
        k = g.r.randint(0, 6)
        lam = (s_('lambda'), (s_(n), s_(a)), (s_('if'), (s_('<'), s_(n), 1), s_(a), (s_(go), (s_('-'), s_(n), 1), g.e(INT, s2, d - 2))))
        s3 = dict(sc); s3[go] = 'rec'
        return ((s_('lambda'), (), (s_('define'), s_(go), lam), (s_(go), k, g.e(INT, s3, d - 2))),)
    def let(g, t, sc, d):
        if 'let' in sc: return g.lit(t)
        s2 = dict(sc); bs = []; used = []
        for _ in range(g.r.randint(0, 3)):
            ty = g.r.choice(BASE) if g.p(.8) else ('fn', (INT,), g.r.choice(BASE))
            n = g.name(used); used.append(n); bs.append((s_(n), g.e(ty, sc, d - 1))); s2[n] = ty
        return (s_('let'), tuple(bs)) + g.bodyforms(t, s2, d - 1, used)
    def bodyforms(g, t, sc, d, params):
        """forms for a body: maybe local defines (letrec*), then an expression of type t"""
        fs = []; sc = dict(sc); used = list(params); called = set()
        nd = g.r.choice([0, 0, 0, 1, 2, 3])
        plan = []
        for _ in range(nd):
            n = g.name(used + ['let', 'fn', 'swap', 'my-or', 'm', 'k']); used.append(n)
            plan.append((n, g.r.choice(BASE) if g.p(.7) else ('fn', (INT,), g.r.choice(BASE))))
        for n, _ in plan: sc[n] = 'later'
        for n, ty in plan:
            v = g.e(ty, sc, d - 1)
            f = (s_('define'), s_(n), v)
            if g.p(.2): f = (s_('begin'), f)
            elif 'defm' in g.macros and 'defm' not in sc and g.p(.3): f = (s_('defm'), s_(n), v)
            fs.append(f); sc[n] = ty
        fs.append(g.e(t, sc, d - 1))
        return tuple(fs)
    def localbody(g, t, sc, d): return ((s_('lambda'), ()) + g.bodyforms(t, sc, d - 1, []),)
    def fn_expr(g, t, sc, d):
        _, ts, rt = t
        vs = g.vars(sc, t)
        if vs and g.p(.4): return s_(g.r.choice(vs))
        s2 = dict(sc); ps = []; used = []
        for ty in ts:
            if ty == LI and g.p(.3):
                n = g.name(used); used.append(n); ps.append(((SPREAD, s_(n)),)); s2[n] = LI; continue
            if g.p(.08): ps.append(US); continue
            n = g.name(used); used.append(n); ps.append(s_(n)); s2[n] = ty
        if g.p(.12):
            n = g.name(used); used.append(n); ps.append((SPREAD, s_(n))); s2[n] = LI if ts and all(x == INT for x in ts) else LL
        return (s_('lambda'), tuple(ps)) + g.bodyforms(rt, s2, d - 1, used)
    def call(g, t, sc, d):
        fs = [(n, ty) for n, ty in sc.items() if isinstance(ty, tuple) and ty[0] == 'fn' and ty[2] == t]
        if fs and g.p(.8):
            n, ty = g.r.choice(fs); return (s_(n),) + tuple(g.e(x, sc, d - 1) for x in ty[1])
        ts = tuple(g.r.choice(BASE) for _ in range(g.r.randint(0, 3)))
        return (g.fn_expr(('fn', ts, t), sc, d - 1),) + tuple(g.e(x, sc, d - 1) for x in ts)
    def pat(g, sc, d, used, s2):
        """a random pattern"""
        k = g.r.random()
        if k < .28:
            n = g.name(used); used.append(n); s2[n] = 'any'; return s_(n)
        if k < .36: return US
        if k < .5: return g.lit(INT)
        if k < .62: return (QUOTE, g.ch(s_(g.r.choice(SYMS)), g.data(1), ()))
        if k < .7: return (UNQ, g.e(g.ch(INT, SYM, LI), sc, d - 2))
        if k < .76: return g.ch(True, False, (), b'a', 0.0, 1.0)
        its = [g.pat(sc, d - 1, used, s2) for _ in range(g.r.randint(0, 3))]
        if g.p(.35):
            if g.p(.2): its.append((SPREAD, US))
            else:
                n = g.name(used); used.append(n); s2[n] = 'anyl'; its.append((SPREAD, s_(n)))
        return tuple(its)
    def inst(g, p):
        """code-free data likely to match pattern p"""
        if g.p(.12): return g.data(1)
        if isinstance(p, Sym): return g.data(1)
        if is_list(p) and p:
            if p[0] == QUOTE and len(p) == 2: return p[1]
            if p[0] == UNQ: return g.data(1)
            out = []
            for q in p:
                if is_list(q) and q and q[0] == SPREAD: out += [g.data(1) for _ in range(g.r.randint(0, 2))]
                else: out.append(g.inst(q))
            if out and g.p(.12): out.pop()
            return tuple(out)
        return p
    def match(g, t, sc, d):
        cl = []; pats = []
        for _ in range(g.r.randint(1, 3)):
            used = []; s2 = dict(sc); p = g.pat(sc, d, used, s2)
            if is_list(p) and p and p[0] == SPREAD: p = (p,)
            pats.append(p); cl.append((p,) + g.bodyforms(t, s2, d - 1, used))
        cl.append((US, g.e(t, sc, d - 1)))
        v = (QUOTE, g.inst(g.r.choice(pats))) if g.p(.8) else g.e(LL, sc, d - 1)
        return (s_('match'), v) + tuple(cl)
    # ---- macros
    def macro_call(g, t, sc, d):
        ms = [m for m in g.macros if m not in sc]
        if not ms: return g.call(t, sc, d)
        return g.macros[g.r.choice(ms)](t, sc, d)
    def add_macros(g):
        """definitions of a random subset of macros; g.macros[name](t, sc, d) makes a call of type t"""
        R = parse_all_text
        lib = []
        def m(name, src, use): lib.append((name, R(src), use))
        E = lambda t, sc, d: g.e(t, sc, d - 1)
        def multi(t, sc, d): return (s_('my-or'),) + tuple(g.e(BOOL, sc, d - 1) for _ in range(g.r.randint(0, 2))) + (g.e(t, sc, d - 1),)
        def as_t(t, sc, d, boolform): return (s_('if'), boolform, E(t, sc, d), E(t, sc, d))
        m('my-or', '(define-macro my-or (lambda (*es) (if (is-nil es) false (if (is-nil (cdr es)) (car es) (let ((g (gensym))) `(let ((,g ,(car es))) (if ,g ,g (my-or ,@(cdr es)))))))))',
          lambda t, sc, d: multi(t, sc, d) if t == BOOL else as_t(t, sc, d, multi(BOOL, sc, d)))
        m('swap', '(define-macro swap (lambda (a b f) `(,f ,b ,a)))', lambda t, sc, d: (s_('swap'), E(INT, sc, d), E(FLT, sc, d), g.fn_expr(('fn', (FLT, INT), t), sc, d - 1)))
        m('bind', '(define-macro bind (lambda ((n v) *body) `(let ((,n ,v)) ,@body)))', lambda t, sc, d: g.use_bind(t, sc, d))
        m('unless', '(define-macro unless (lambda (c a b) (list (quote if) c b a)))', lambda t, sc, d: (s_('unless'), E(BOOL, sc, d), E(t, sc, d), E(t, sc, d)))
        m('defm', '(define-macro defm (lambda (n v) `(begin (define ,n ,v))))', lambda t, sc, d: ((s_('lambda'), (), (s_('defm'), s_('zz'), E(t, sc, d)), s_('zz')),))
        m('mk', '(define-macro mk (lambda (nm extra) `(define-macro ,nm (lambda (x) `(let ((y ,x)) (if ,,extra y ,x))))))\n(mk k true)', lambda t, sc, d: (s_('k'), E(t, sc, d)))
        m('wild', '(define-macro twice (lambda (e) `(begin ,e ,e)))', lambda t, sc, d: (s_('twice'), E(t, sc, d)))
        m('cnd', "(define-macro cnd (lambda (*cl) (match cl (() '()) (((c e) *r) `(if ,c ,e (cnd ,@r))))))", lambda t, sc, d: (s_('cnd'),) + tuple((E(BOOL, sc, d), E(t, sc, d)) for _ in range(g.r.randint(0, 2))) + ((True, E(t, sc, d)),))
        m('m', '(define-macro m (lambda (x) (define h (lambda (f) (if (is-list f) (map h f) f))) (h x)))', lambda t, sc, d: (s_('m'), E(t, sc, d)))
        m('lets', '(define-macro lets (lambda (bs *body) (if (is-nil bs) `((lambda () ,@body)) `(let (,(car bs)) (lets ,(cdr bs) ,@body)))))', lambda t, sc, d: g.use_lets(t, sc, d))
        g.r.shuffle(lib)
        out = []
        for name, forms, use in lib[:g.r.randint(0, 6)]:
            out += forms; key_ = {'wild': 'twice', 'mk': 'k'}.get(name, name)
            g.macros[key_] = use
        return out
    def use_bind(g, t, sc, d):
        n = g.name(); ty = g.r.choice(BASE); s2 = dict(sc); s2[n] = ty
        return (s_('bind'), (s_(n), g.e(ty, sc, d - 1))) + g.bodyforms(t, s2, d - 1, [n])
    def use_lets(g, t, sc, d):
        bs = []; s2 = dict(sc)
        for _ in range(g.r.randint(0, 3)):
            n = g.name(); ty = g.r.choice(BASE); bs.append((s_(n), g.e(ty, s2, d - 1))); s2 = dict(s2); s2[n] = ty
        return (s_('lets'), tuple(bs)) + g.bodyforms(t, s2, d - 1, [n] if bs else [])
    def program(g):
        r = g.r; defs = g.add_macros(); sc = {}
        for i in range(r.randint(1, 5)):
            n = g.name(list(sc) + list(g.macros) + ['mk', 'let', 'fn']) if g.p(.6) else 'f%d' % i
            if n in sc or n in g.macros: continue
            g.budget = 60
            if g.p(.4):
                t = r.choice(BASE); v = g.e(t, dict(sc), 3); sc[n] = t; defs.append((s_('define'), s_(n), v))
            else:
                ts = tuple(r.choice(BASE) for _ in range(r.randint(0, 3))); rt = r.choice(BASE)
                lam = g.fn_expr2(('fn', ts, rt), sc, 4); sc[n] = ('fn', ts, rt)
                defs.append((s_('fn'), s_(n)) + lam[1:] if g.p(.7) else (s_('define'), s_(n), lam))
        if REDEF:
            VAR = {'swap': ["(define-macro swap (lambda (a b f) `(,f (begin ,b) (begin ,a))))", "(define-macro swap (lambda (a b f) `((lambda (p q) (,f q p)) ,a ,b)))"],
                   'unless': ["(define-macro unless (lambda (c a b) `(if (not ,c) ,b ,a)))", "(define-macro unless (lambda (c a b) `(if ,c ,b ,a)))"],
                   'twice': ["(define-macro twice (lambda (e) `(begin ,e ,e ,e)))", "(define-macro twice (lambda (e) e))"],
                   'm': ["(define-macro m (lambda (x) `(begin ,x)))"], 'k': ["(define-macro k (lambda (x) `(twice ,x)))", "(define-macro k (lambda (x) x))"]}
            out = list(defs)
            def show():
                g.budget = 40; out.append((s_('print'), (s_('repr'), g.e(r.choice(BASE), dict(sc), 4))))
            for _ in range(r.randint(2, 7)):
                k = r.random(); g.budget = 50
                if k < .4 and set(VAR) & set(g.macros):
                    n = r.choice(sorted(set(VAR) & set(g.macros)))
                    if n == 'k' and 'twice' not in g.macros: out += parse_all_text(VAR['k'][1])
                    else: out += parse_all_text(r.choice(VAR[n]))
                elif k < .55 and g.macros:                       # a macro becomes a function or a value
                    n = r.choice(sorted(g.macros)); t = r.choice([INT, ('fn', (INT,), r.choice(BASE))])
                    v = g.e(t, dict(sc), 3) if t == INT else g.fn_expr2(t, sc, 3)
                    del g.macros[n]; sc[n] = t; out.append((s_('define'), s_(n), v))
                elif sc:
                    n = r.choice(sorted(sc)); t = r.choice([sc[n], sc[n], r.choice(BASE)])
                    v = g.e(t, dict(sc), 3) if not isinstance(t, tuple) else g.fn_expr2(t, sc, 3)
                    sc[n] = t; out.append((s_('define'), s_(n), v))
                show(); show()
            return out, []
        mains = []
        for _ in range(r.randint(1, 4)):
            g.budget = 80
            e = g.e(r.choice(BASE), dict(sc), 5)
            mains.append((s_('print'), (s_('repr'), e)))
        return defs, mains
    def fn_expr2(g, t, sc, d):
        while True:
            f = g.fn_expr(t, {k: v for k, v in sc.items() if v != t}, d)
            if is_list(f): return f

# ---- text
PFX = {'quote': "'", 'quasiquote': '`', 'unquote': ',', 'unquote-splicing': ',@'}
def text(v):
    if is_list(v):
        if len(v) == 2 and isinstance(v[0], Sym):
            n = v[0].n
            if n in PFX: return PFX[n] + text(v[1])
            if n == '%spread' and isinstance(v[1], Sym): return '*' + v[1].n
        return '(' + ' '.join(map(text, v)) + ')'
    return rep(v)
def parse_all_text(t):
    import re
    tok = re.findall(r"""\s+|,@|[()'`,]|"(?:\\.|[^"\\])*"|[^\s()'`,"]+""", t); tok = [x for x in tok if x.strip()]
    inv = {v: Sym(k) for k, v in PFX.items()}; i = 0
    def one():
        nonlocal i
        x = tok[i]; i += 1
        if x == '(':
            out = []
            while tok[i] != ')': out.append(one())
            i += 1; return tuple(out)
        if x in inv: return (inv[x], one())
        if x in ('true', 'false'): return x == 'true'
        if x == 'nil': return ()
        if re.fullmatch(r'-?\d+', x): return int(x)
        if len(x) > 1 and x[0] == '*': return (SPREAD, Sym(x[1:]))
        return Sym(x)
    out = []
    while i < len(tok): out.append(one())
    return out
def gen_program(seed, wild=0.03): return Gen(seed, wild).program()
