#!/usr/bin/env python3
"""Check a native body (src/native/, made by make_tables.py) against the
engine's translation it came from (fp2native.py): interpret both, the
translation with its register file, write masks and conditional writes, on
random inputs, constants and textures, and compare every target and the
kill. Texture fetches are a fixed function of unit and coordinate (a shadow
unit compares the reference against it), the same for both sides.

usage: fpcheck.py pipeN.ps.hlsl body.txt [trials]  (exit 1 when any differ)"""
import math, random, re, sys
sys.path.insert(0, __import__('os').path.dirname(__file__))
from fp2native import P, COMP, read_translation

class RegName:
    def get(self, k, d=None): return ('R',) + k

def fl(x):
    return [float(v) for v in x]
def bc(a, n):
    return a * n if len(a) == 1 else a
def lanes2(a, b):
    n = max(len(a), len(b)); return bc(a, n), bc(b, n)
def div(x, y):
    if y == 0.0:
        if x == 0.0 or x != x: return float('nan')
        return math.copysign(float('inf'), x) * math.copysign(1.0, y)
    try: return x / y
    except OverflowError: return float('inf')
def safe(f):
    def g(x):
        try: return f(x)
        except (ValueError, OverflowError): return float('nan')
    return g
def log2(x):
    if x != x or x < 0: return float('nan')
    if x == 0: return float('-inf')
    if x == float('inf'): return x
    return math.log2(x)
def exp2(x):
    try: return 2.0 ** x
    except OverflowError: return float('inf')
def sqrt(x):
    if x != x or x < 0: return float('nan')
    return math.sqrt(x)
def floor(x):
    if x != x or abs(x) == float('inf'): return x
    return float(math.floor(x))
def sat(x):
    if x != x: return 0.0
    return min(max(x, 0.0), 1.0)
def hmax(a, b):
    if a != a: return b
    if b != b: return a
    return max(a, b)
def hmin(a, b):
    if a != a: return b
    if b != b: return a
    return min(a, b)
def mul(a, b):
    try: return a * b
    except OverflowError: return float('nan')
def vmul(a, b):
    """NV40 vertex multiply: 0 times anything is 0."""
    if a == 0.0 or b == 0.0: return 0.0
    return mul(a, b)

def add(a, b):
    r = a + b
    return r

class Machine:
    def __init__(self, inputs, consts, texseed):
        self.inp = inputs; self.C = consts; self.seed = texseed
        self.regs = {}; self.vars = {}
    def tex(self, unit, uv, z=None, lod=None):
        u, v = uv[0], uv[1]
        if any(t != t or abs(t) == float('inf') for t in (u, v)): return [0.25, 0.5, 0.75, 1.0]
        k = self.seed * 131 + unit
        base = [math.sin(u * (3.1 + k % 7) + v * 1.7 + k) * 0.5 + 0.5,
                math.cos(u * 2.3 - v * (4.1 + k % 5)) * 0.5 + 0.5,
                math.sin(u * v * 1.3 + k * 0.7) * 0.5 + 0.5,
                math.cos(u + v * 0.9 + k * 1.1) * 0.5 + 0.5]
        if lod is not None: base[0] = base[0] * 0.5 + 0.25 * math.sin(lod)
        if z is not None:                      # shadow comparison: 0 or 1 against base depth
            return [float(sat(z) > base[0])] * 4
        return base
    def cube(self, unit, c):
        return self.tex(unit, [c[0] + 1.9 * c[2], c[1] - 0.7 * c[2]])
    def ev(self, n):
        k = n[0]
        if k == 'num': return [float(n[1])]
        if k == 'reg':
            r = n[1]
            if r[0] == 'R':
                name = r[1] if r[1] in ('r', 'h') else r[1]
                return list(self.regs.get((r[1], r[2]), [0.0] * 4))
            raise ValueError(r)
        if k == 'vec':                         # v[k] of a vertex program
            return list(self.inp[n[1]])
        if k == 'id':
            nm = n[1]
            if nm in self.vars: return list(self.vars[nm])
            if re.fullmatch(r'in\d+', nm): return list(self.inp[nm])
            if nm == 'col': return [sat(x) for x in self.inp['col0']]
            if nm == 'input': return ('input',)
            if nm in ('fp_constants', 'rsx_tex', 'rsx_cube', 'rsx_samp'): return (nm,)
            raise ValueError('id ' + nm)
        if k == 'swz':
            v = self.ev(n[1])
            return [v[0] if len(v) == 1 else v[COMP.index(c)] for c in n[2]]
        if k == 'member':
            base = n[1]
            if base == ('id', 'input'): return list(self.inp[n[2]])
            raise ValueError(n)
        if k == 'index':
            b = n[1]
            if b == ('id', 'fp_constants') or b == ('id', 'C'): return list(self.C[int(n[2][1])])
            if b == ('id', 'vp_c'): return list(self.VC[int(n[2][1])])
            raise ValueError(n)
        if k == 'neg': return [-x for x in self.ev(n[1])]
        if k == 'cast':
            v = self.ev(n[2])
            w = {'float': 1, 'float2': 2, 'float3': 3, 'float4': 4}[n[1]]
            return bc(v, w) if len(v) == 1 else v[:w] if len(v) >= w else v
        if k == 'bin':
            a, b = lanes2(self.ev(n[2]), self.ev(n[3]))
            op = n[1]
            f = {'+': add, '-': lambda x, y: x - y, '*': mul, '/': div,
                 '<': lambda x, y: float(x < y), '>': lambda x, y: float(x > y),
                 '<=': lambda x, y: float(x <= y), '>=': lambda x, y: float(x >= y),
                 '==': lambda x, y: float(x == y), '!=': lambda x, y: float(not (x == y))}[op]
            out = []
            for x, y in zip(a, b):
                try: out.append(f(x, y))
                except (OverflowError, ValueError): out.append(float('nan'))
            return out
        if k == '?':
            c = self.ev(n[1]); a = self.ev(n[2]); b = self.ev(n[3])
            m = max(len(c), len(a), len(b)); c, a, b = bc(c, m), bc(a, m), bc(b, m)
            return [x if cc != 0.0 else y for cc, x, y in zip(c, a, b)]
        if k == 'call':
            fn = n[1]
            if fn[0] == 'member' and fn[1][0] == 'index' and fn[1][1] == ('id', 'rsx_tex'):
                unit = int(fn[1][2][1]); meth = fn[2]
                if meth == 'Sample': return self.tex(unit, self.ev(n[2][1]))
                if meth == 'SampleLevel': return self.tex(unit, self.ev(n[2][1]), lod=self.ev(n[2][2])[0])
                raise ValueError(meth)
            if fn[0] == 'member' and fn[1][0] == 'index' and fn[1][1] == ('id', 'rsx_cube') and fn[2] == 'Sample':
                return self.cube(int(fn[1][2][1]), self.ev(n[2][1]))
            if fn[0] == 'member' and fn[1][0] == 'id' and fn[1][1].startswith('rsx_vtex'):
                return self.tex(100 + int(fn[1][1][8:]), self.ev(n[2][1]), lod=0.0)
            name = fn[1]
            args = [self.ev(a) for a in n[2]]
            if re.fullmatch(r'VT\d+', name):
                return self.tex(100 + int(name[2:]), args[0][:2], lod=0.0)
            m = re.fullmatch(r'CU(\d+)', name)
            if m: return self.cube(int(m.group(1)), bc(args[0], 3))
            if name == 'vp_mul1': return [vmul(args[0][0], args[1][0])]
            if name == 'vp_mul':
                a, b = lanes2(*args); return [vmul(x, y) for x, y in zip(a, b)]
            if name in ('vp_dot3', 'vp_dot4'):
                w = 3 if name == 'vp_dot3' else 4
                a, b = bc(args[0], 4)[:w], bc(args[1], 4)[:w]
                t = 0.0
                for x, y in zip(a, b): t = t + vmul(x, y)
                return [t]
            m = re.fullmatch(r'(T|TP|SL|_rsx_shadow)(\d+)', name)
            if m:
                kind, unit = m.group(1), int(m.group(2))
                c = args[0]
                shadow = unit in self.shadow
                if kind == '_rsx_shadow': return self.tex(unit, c[:2], z=c[2])
                if kind == 'SL': return self.tex(unit, c[:2], lod=args[1][0])
                if kind == 'TP':
                    c = [div(c[0], c[3]), div(c[1], c[3]), div(c[2], c[3])]
                if shadow: return self.tex(unit, c[:2], z=c[2])
                return self.tex(unit, c[:2])
            if name == '_rsx_inv_w': return [div(1.0, args[0][3])]
            if name == 'IP':
                raise ValueError('IP')
            if name.startswith('float') and name[5:].isdigit():
                out = []
                for a in args: out += a
                return out
            if name == 'dot':
                a, b = args
                w = min(len(a), len(b)) if len(a) > 1 and len(b) > 1 else max(len(a), len(b))
                a, b = bc(a, w), bc(b, w)
                s = 0.0
                for x, y in zip(a, b): s = s + mul(x, y)
                return [s]
            if name == 'any': return [float(any(x != 0.0 for x in args[0]))]
            uni = {'sign': lambda x: x if x != x else float((x > 0) - (x < 0)), 'abs': abs, 'floor': floor, 'saturate': sat, 'sqrt': sqrt, 'log2': log2, 'exp2': exp2,
                   'rsqrt': lambda x: div(1.0, sqrt(x)), 'frac': lambda x: x - floor(x),
                   'sin': safe(math.sin), 'cos': safe(math.cos), 'trunc': lambda x: float(math.trunc(x)) if x == x and abs(x) != float('inf') else x}
            if name in uni: return [uni[name](x) for x in args[0]]
            if name in ('max', 'min'):
                a, b = lanes2(*args); f = hmax if name == 'max' else hmin
                return [f(x, y) for x, y in zip(a, b)]
            if name == 'lerp':
                m = max(len(x) for x in args); a, b, t = [bc(x, m) for x in args]
                return [x + (y - x) * s for x, y, s in zip(a, b, t)]
            raise ValueError('fn ' + name)
        raise ValueError(k)

def run_translation(path, m):
    src = read_translation(path)
    vertex = ' main(VSInput' in src
    body = src[src.index(' main(VSInput' if vertex else ' main(PSInput'):]
    lines = [l.strip() for l in body.split('\n')]
    rn = RegName(); outs = {}; killed = False
    if vertex:
        for j in range(16): m.regs[('o', j)] = [0.0, 0.0, 0.0, 1.0]
    i = 0
    while i < len(lines):
        ln = lines[i]; i += 1
        if ln.startswith('{ float4 _v ='):
            block = [ln]
            while sum(b.count('{') - b.count('}') for b in block) > 0:
                block.append(lines[i]); i += 1
            text = ' '.join(block)
            mm = re.match(r'\{ float4 _v = (.*?);( _v = saturate\(_v\);)? *(.*)\}$', text)
            v = bc(m.ev(P(mm.group(1), rn).expr()), 4)
            if mm.group(2): v = [sat(x) for x in v]
            rest = mm.group(3)
            pm = re.search(r'float4 _p = (.*?); +([rh])\[(\d+)\]\.([xyzw]+) = ', rest)
            if pm:
                p = bc(m.ev(P(pm.group(1), rn).expr()), 4)
                key = (pm.group(2), int(pm.group(3)))
                cur = m.regs.setdefault(key, [0.0] * 4)
                for ch in pm.group(4):
                    j = COMP.index(ch)
                    if p[j] != 0.0: cur[j] = v[j]
                continue
            dm = re.match(r'([rho])\[(\d+)\]\.([xyzw]+) = _v\.[xyzw]+;', rest)
            cm = re.match(r'(cc[01])\.([xyzw]+) = _v\.[xyzw]+;', rest)
            key, mask = ((dm.group(1), int(dm.group(2))), dm.group(3)) if dm else ((cm.group(1), 0), cm.group(2))
            cur = m.regs.setdefault(key, [0.0] * 4)
            for ch in mask: cur[COMP.index(ch)] = v[COMP.index(ch)]
        elif ln.startswith('if (') and ln.endswith('discard;') and '_rsx_' not in ln:
            c = ln[4:ln.rindex(') discard')]
            if m.ev(P(c, rn).expr())[0] != 0.0: killed = True
        elif ln.startswith('float4 _o'):
            mm = re.match(r'float4 _o(\d?) = ([rh])\[(\d+)\];', ln)
            outs[int(mm.group(1) or 0)] = list(m.regs.get((mm.group(2), int(mm.group(3))), [0.0] * 4))
    if vertex:
        outs = {j: m.regs[('o', j)] for j in range(16)}
    return outs, killed

def run_native(body, m, vertex=False):
    outs = {j: [0.0, 0.0, 0.0, 1.0] for j in range(16)} if vertex else {}
    killed = False
    for ln in body.strip().split('\n'):
        ln = ln.strip()
        ln2 = re.sub(r'IP\((tc\d)\)', r'(input.\1 * _rsx_inv_w(input.position))', ln)
        mm = re.match(r'const float\d? (v\d+) = (.*);$', ln2)
        if mm:
            m.vars[mm.group(1)] = m.ev(P(mm.group(2), {}).expr()); continue
        mm = re.match(r'if \((.*)\) discard;$', ln2)
        if mm:
            if m.ev(P(mm.group(1), {}).expr())[0] != 0.0: killed = True
            continue
        mm = re.match(r'o\.t(\d) = (.*);$', ln2) or re.match(r'o\[(\d+)\] = (.*);$', ln2)
        if mm:
            outs[int(mm.group(1))] = bc(m.ev(P(mm.group(2), {}).expr()), 4); continue
        raise ValueError(ln)
    return outs, killed

def same(a, b):
    if a != a and b != b: return True
    if a == b: return True
    if abs(a) == float('inf') or abs(b) == float('inf'): return False
    return abs(a - b) <= 1e-9 * max(1.0, abs(a), abs(b))

def check(path, body, trials=300, report=print):
    """How many of `trials` random runs differ between the translation in
    `path` and `body`."""
    src = open(path).read()
    nconst = int(re.search(r'fp_constants\[(\d+)\]', src).group(1)) if 'fp_constants[' in src else 1
    shadow = set(int(u) for u in re.findall(r'float4 _rsx_shadow(\d+)\(float3', src))
    vertex = ' main(VSInput' in src
    attrs = set(int(a) for a in re.findall(r'float4 a(\d+):ATTR', src))
    rng = random.Random(1)
    bad = 0
    for t in range(trials):
        def vec(lo=-2.0, hi=2.0):
            return [rng.choice([rng.uniform(lo, hi), 0.0, 1.0, rng.uniform(-0.2, 1.2)]) if t % 3 == 0 else rng.uniform(lo, hi) for _ in range(4)]
        inputs = {('tc%d' % k): vec() for k in range(10)}
        inputs['col0'] = vec(); inputs['col1'] = vec(); inputs['fog'] = vec()
        inputs['position'] = [rng.uniform(0, 1280), rng.uniform(0, 720), rng.uniform(0, 1), rng.uniform(0.25, 4.0)]
        for k in range(16):
            inputs['in%d' % k] = vec() if k in attrs else [0.0, 0.0, 0.0, 1.0]
        consts = [vec() for _ in range(max(nconst, 1))]
        vconsts = [vec() for _ in range(512)] if vertex else []
        seed = rng.randrange(1000)
        a = Machine(inputs, consts, seed); a.shadow = shadow; a.VC = vconsts
        b = Machine(inputs, consts, seed); b.shadow = shadow; b.VC = vconsts
        oa, ka = run_translation(path, a)
        ob, kb = run_native(body, b, vertex)
        ok = ka == kb and (ka or (sorted(oa) == sorted(ob) and all(same(x, y) for k in oa for x, y in zip(oa[k], ob[k]))))
        if not ok:
            bad += 1
            if bad <= 3 and report:
                report('trial %d: kill %s/%s' % (t, ka, kb))
                for k in sorted(set(oa) | set(ob)): report('  t%d %s\n     %s' % (k, oa.get(k), ob.get(k)))
    return bad

def main():
    path, bpath = sys.argv[1], sys.argv[2]
    trials = int(sys.argv[3]) if len(sys.argv) > 3 else 300
    bad = check(path, open(bpath).read(), trials)
    print('%s: %d/%d differ' % (bpath.split('/')[-1], bad, trials))
    sys.exit(1 if bad else 0)

if __name__ == '__main__':
    main()
