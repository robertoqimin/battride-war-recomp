#!/usr/bin/env python3
"""Transcribe the engine's translation of a guest fragment program (a
pipeN.ps.hlsl from RSX_ENGINE_SHADER_DUMP) into a body for the native
template in port/graphics/rsx_engine_bridge.c.

The translation is a register machine: each instruction writes some lanes
of r[n]/h[n]/cc0/cc1. Here every write becomes a value of its own, each
value keeps only the lanes something reads, values read once (or plain
moves) are folded into their reader, and the translator's forms become the
template's: C[i] the program's constants, T<u>(c) / TP<u>(c) a fetch and a
projective fetch on unit u (the template makes them shadow comparisons when
the unit holds a depth texture), SL<u>(uv, lod), CU<u>(dir) a cube fetch, IP(tcN) an input divided
by w, col the saturated colour. Nothing is reordered except by data flow,
so the result computes what the translation computes.

usage: fp2native.py pipeN.ps.hlsl -> body on stdout; "outputs N constants M" on stderr

Check every body with fpcheck.py before it goes into the table; the tests
(tests/test_fp2native.py) run both on a made-up program.
"""
import re, sys

COMP = 'xyzw'

# ---- expression parser ------------------------------------------------------
TOK = re.compile(r'\s*(\d+(?:\.\d*)?(?:e[-+]?\d+)?|[A-Za-z_]\w*|<=|>=|==|!=|[-+*/<>?:(),.\[\]])')

def tokenize(s):
    out, pos = [], 0
    while pos < len(s):
        m = TOK.match(s, pos)
        if not m:
            if s[pos:].strip() == '': break
            raise SyntaxError('at %r' % s[pos:pos+30])
        out.append(m.group(1)); pos = m.end()
    return out

class P:
    def __init__(self, s, regs):
        self.t = tokenize(s); self.i = 0; self.regs = regs
    def peek(self): return self.t[self.i] if self.i < len(self.t) else None
    def take(self, x=None):
        v = self.t[self.i]
        if x is not None and v != x: raise SyntaxError('want %s got %s in %s' % (x, v, ' '.join(self.t)))
        self.i += 1; return v
    def expr(self):
        c = self.binary(0)
        if self.peek() == '?':
            self.take(); a = self.expr(); self.take(':'); b = self.expr()
            return ('?', c, a, b)
        return c
    PREC = [('==', '!='), ('<', '>', '<=', '>='), ('+', '-'), ('*', '/')]
    def binary(self, lvl):
        if lvl == len(self.PREC): return self.unary()
        a = self.binary(lvl + 1)
        while self.peek() in self.PREC[lvl]:
            op = self.take(); b = self.binary(lvl + 1); a = ('bin', op, a, b)
        return a
    def unary(self):
        if self.peek() == '-':
            self.take(); return ('neg', self.unary())
        if self.peek() == '(' and self.t[self.i+1] in ('float4', 'float3', 'float2', 'float') and self.t[self.i+2] == ')':
            self.take(); ty = self.take(); self.take(')')
            return ('cast', ty, self.unary())
        return self.postfix()
    def postfix(self):
        n = self.primary()
        while True:
            if self.peek() == '.':
                self.take(); name = self.take()
                if re.fullmatch('[xyzw]{1,4}', name): n = ('swz', n, name)
                else: n = ('member', n, name)
            elif self.peek() == '[':
                self.take(); idx = self.expr(); self.take(']'); n = ('index', n, idx)
            elif self.peek() == '(':
                self.take(); args = []
                while self.peek() != ')':
                    args.append(self.expr())
                    if self.peek() == ',': self.take()
                self.take(')'); n = ('call', n, args)
            else:
                return n
    def primary(self):
        t = self.take()
        if t == '(':
            e = self.expr(); self.take(')'); return e
        if re.fullmatch(r'\d.*', t): return ('num', t)
        if t == 'v' and self.peek() == '[':
            self.take('['); n = int(self.take()); self.take(']')
            return ('vec', 'in%d' % n)
        if t in ('r', 'h', 'o', 'cc') and self.peek() == '[':
            self.take('['); n = int(self.take()); self.take(']')
            return ('reg', self.regs.get((t, n), default_lanes(t)))
        if t in ('cc0', 'cc1'):
            return ('reg', self.regs.get((t, 0), [None]*4))
        return ('id', t)

class Instr:
    def __init__(self, ast, mask, dest):
        self.ast, self.mask, self.dest = ast, mask, dest
        self.demand = set(); self.sites = 0
        self.idx = None; self.inline = False

# A vertex program's output registers start as (0, 0, 0, 1): the w lane of
# one never written reads as this constant.
ONE = Instr(('num', '1.0'), 'w', None)
ONE.inline = True

def default_lanes(reg):
    return [None, None, None, (ONE, 'w')] if reg == 'o' else [None] * 4

# ---- recognition of the translator's forms ----------------------------------
def key(n): return repr(n)

def recognise(n):
    """Rewrite a parsed tree into the template's vocabulary."""
    if not isinstance(n, tuple): return n
    n = tuple(recognise(c) if isinstance(c, tuple) else ([recognise(x) for x in c] if isinstance(c, list) else c) for c in n)
    k = n[0]
    if k == 'index' and n[1] == ('id', 'fp_constants'):
        return ('vec', 'C[%s]' % n[2][1])
    if k == 'index' and n[1] == ('id', 'vp_c'):
        return ('vec', 'vp_c[%s]' % n[2][1])
    if k == 'call' and n[1][0] == 'member' and n[1][1][0] == 'id' and n[1][1][1].startswith('rsx_vtex') \
            and n[1][2] == 'SampleLevel':
        c = n[2][1]
        if c[0] == 'swz' and c[2] == 'xy':
            return ('tex', 'VT' + n[1][1][1][len('rsx_vtex'):], [c[1]], 4)
        raise SyntaxError('vertex texture form %r' % (n,))
    if k == 'member' and n[1] == ('id', 'input'):
        return ('vec', 'input.' + n[2])
    if k == 'bin' and n[1] == '*' and n[2][0] == 'vec' and n[2][1].startswith('input.tc') \
            and n[3][0] == 'call' and n[3][1] == ('id', '_rsx_inv_w'):
        return ('vec', 'IP(%s)' % n[2][1][6:])
    if k == 'call' and n[1] == ('id', 'saturate') and n[2] == [('vec', 'input.col0')]:
        return ('vec', 'col')
    if k == 'call' and n[1][0] == 'member' and n[1][1][0] == 'index' and n[1][1][1] == ('id', 'rsx_tex'):
        unit = n[1][1][2][1]; fn = n[1][2]; args = n[2]
        c = args[1]
        if fn == 'Sample':
            if c[0] == 'bin' and c[1] == '/' and c[2][0] == 'swz' and c[2][2] == 'xy' and c[3][0] == 'swz' \
                    and c[3][2] == 'w' and key(c[2][1]) == key(c[3][1]):
                return ('tex', 'TP' + unit, [c[2][1]], 4)
            if c[0] == 'swz' and c[2] == 'xy':
                return ('tex', 'T' + unit, [c[1]], 4)
        if fn == 'SampleLevel':
            return ('tex', 'SL' + unit, [args[1], args[2]], 2)
        raise SyntaxError('texture form %r' % (n,))
    if k == 'call' and n[1][0] == 'member' and n[1][1][0] == 'index' and n[1][1][1] == ('id', 'rsx_cube'):
        c = n[2][1]
        if n[1][2] == 'Sample' and c[0] == 'swz' and c[2] == 'xyz':
            return ('tex', 'CU' + n[1][1][2][1], [c[1]], 3)
        raise SyntaxError('cube form %r' % (n,))
    if k == 'call' and n[1][0] == 'id' and n[1][1].startswith('_rsx_shadow'):
        unit = n[1][1][len('_rsx_shadow'):]
        c = n[2][0]
        if c[0] == 'bin' and c[1] == '/' and c[2][0] == 'swz' and c[2][2] == 'xyz' and c[3][0] == 'swz' \
                and c[3][2] == 'w' and key(c[2][1]) == key(c[3][1]):
            return ('tex', 'TP' + unit, [c[2][1]], 4)
        if c[0] == 'swz' and c[2] == 'xyz':
            return ('tex', 'T' + unit, [c[1]], 4)
        raise SyntaxError('shadow form %r' % (n,))
    return n

SCALAR_FNS = {'dot', 'vp_dot3', 'vp_dot4'}
LANEWISE_FNS = {'abs', 'floor', 'frac', 'saturate', 'max', 'min', 'sqrt', 'rsqrt', 'exp2', 'log2', 'lerp',
                'sign', 'sin', 'cos', 'any', 'all', 'pow', 'ddx', 'ddy', 'clamp', 'step', 'round', 'trunc',
                'vp_mul'}

def width(n):
    k = n[0]
    if k == 'num': return 1
    if k == 'vec': return 4
    if k == 'reg':
        refs = n[1]
        if all(r == refs[0] for r in refs) and refs[0] is not None: return 1
        return 4
    if k == 'swz': return len(n[2])
    if k == 'neg': return width(n[1])
    if k == 'cast': return 4 if width(n[2]) > 1 or n[1] == 'float4' else 1
    if k == 'bin': return max(width(n[2]), width(n[3]))
    if k == '?': return max(width(n[1]), width(n[2]), width(n[3]))
    if k == 'tex': return 4
    if k == 'call':
        fn = n[1][1]
        if fn in SCALAR_FNS: return 1
        if fn in ('any', 'all'): return 1
        return max(width(a) for a in n[2])
    raise ValueError(k)

def read_translation(path):
    """The translation's text. A pipeline with a cube unit declares every
    texture by itself (rsx_texN); spell its fetches as the others do, the
    unit of a texture array, and the cube's own as rsx_cube[N]."""
    src = open(path).read()
    cubes = set(re.findall(r'^TextureCube +rsx_tex(\d+)\b', src, re.M))
    return re.sub(r'\brsx_tex(\d+)\.', lambda m: 'rsx_%s[%s].' % ('cube' if m.group(1) in cubes else 'tex', m.group(1)), src)

STORE = re.compile(r'([rho]|cc)(?:\[(\d+)\]|([01]))\.([xyzw]+) = _v\.([xyzw]+)')
STORE_P = re.compile(r'([rh])\[(\d+)\]\.([xyzw]+) = \(_p\.([xyzw]+) != 0\.0\) \? _v\.([xyzw]+) : ([rh])\[(\d+)\]\.([xyzw]+)')
STORE_IF = re.compile(r'if \((cc\[[01]\]\.[xyzw] (?:<|==|<=|>|!=|>=) 0\.0)\) ([ro]|cc)\[(\d+)\]\.([xyzw]) = _v\.([xyzw])')

def stores(rest):
    """The writes of a block, after its `_v`, in order: (register, mask,
    kind, condition), kind '' for a plain one, 'p' for lanes picked by the
    fragment condition vector, 'if' for a lane under a vertex condition.
    Anything else is refused."""
    out, pred = [], None
    for st in (x.strip() for x in rest.split(';')):
        if not st: continue
        m = re.fullmatch(r'float4 _p = (.*)', st)
        if m:
            pred = m.group(1); continue
        m = STORE.fullmatch(st)
        if m and m.group(4) == m.group(5) and (m.group(3) is None or m.group(1) == 'cc'):
            out.append(((m.group(1), int(m.group(2) or m.group(3))) if m.group(2) else (m.group(1) + m.group(3), 0), m.group(4), '', None))
            continue
        m = STORE_P.fullmatch(st)
        if m and pred is not None and m.group(3) == m.group(4) == m.group(5) == m.group(8) and m.group(1, 2) == m.group(6, 7):
            out.append(((m.group(1), int(m.group(2))), m.group(3), 'p', pred)); continue
        m = STORE_IF.fullmatch(st)
        if m and m.group(4) == m.group(5):
            out.append(((m.group(2), int(m.group(3))), m.group(4), 'if', m.group(1))); continue
        raise SyntaxError('store ' + st)
    if not out: raise SyntaxError('no store in ' + rest)
    return out

# ---- the program --------------------------------------------------------------

def parse_program(path):
    src = read_translation(path)
    vertex = ' main(VSInput' in src
    body = src[src.index(' main(VSInput' if vertex else ' main(PSInput'):]
    lines = [l.strip() for l in body.split('\n')]
    regs = {}
    instrs, kills, outs = [], [], []
    i = 0
    while i < len(lines):
        ln = lines[i]; i += 1
        if ln.startswith('{ float4 _v ='):
            block = [ln]
            while sum(b.count('{') - b.count('}') for b in block) > 0:
                block.append(lines[i]); i += 1
            text = ' '.join(block)
            m = re.match(r'\{ float4 _v = (.*?);( _v = saturate\(_v\);)? *(.*)\}$', text)
            ast = P(m.group(1), regs).expr()
            if m.group(2): ast = ('call', ('id', 'saturate'), [ast])
            def add(a, mask, rk):
                ins = Instr(recognise(a), mask, rk)
                ins.idx = len(instrs); instrs.append(ins)
                return ins
            writes = stores(m.group(3))
            # one value for the block when a second write or a vertex
            # condition reads it
            value = add(ast, 'xyzw', None) if len(writes) > 1 or writes[0][2] == 'if' else None
            if value: ast = ('reg', [(value, ch) for ch in COMP])
            for rk, mask, kind, cond in writes:
                old = list(regs.get(rk, default_lanes(rk[0])))
                if kind:
                    c = P(cond, regs).expr()
                    if kind == 'p': c = ('bin', '!=', c, ('num', '0.0'))
                    ins = add(('?', c, ast, ('reg', old)), mask, rk)
                else:
                    ins = value or add(ast, mask, rk)
                for ch in mask: old[COMP.index(ch)] = (ins, ch)
                regs[rk] = old
        elif ln.startswith('if (') and ln.endswith('discard;') and '_rsx_' not in ln:
            kills.append((len(instrs), recognise(P(ln[4:ln.rindex(') discard')], regs).expr())))
        elif ln.startswith('float4 _o'):
            m = re.match(r'float4 _o(\d?) = ([rh])\[(\d+)\];', ln)
            outs.append((int(m.group(1) or 0), ('reg', list(regs.get((m.group(2), int(m.group(3))), [None]*4)))))
    if vertex:
        # every output register written, whole (unwritten lanes at their start value)
        outs = [(k[1], ('reg', regs[k])) for k in sorted(regs, key=lambda k: k[1]) if k[0] == 'o']
    n_const = re.search(r'float4 fp_constants\[(\d+)\]', src)
    return instrs, kills, outs, int(n_const.group(1)) if n_const else 0, vertex

# ---- emission -----------------------------------------------------------------
PREC = {'?': 0, '==': 1, '!=': 1, '<': 2, '>': 2, '<=': 2, '>=': 2, '+': 3, '-': 3, '*': 4, '/': 4}

ATOMP = 9

def par(t, p, need):
    return '(%s)' % t if p < need else t

class Emitter:
    """emit(n, lanes) -> (text, width, prec): n evaluated on lanes (a string
    like 'xz'); width 1 for a scalar that broadcasts, else len(lanes); prec
    the binding strength of the text's top operator (ATOMP for an atom)."""
    def __init__(self, collect):
        self.collect = collect

    def ref(self, ins, lanes):
        if self.collect:
            ins.demand |= set(lanes)
            return 'v', len(lanes), ATOMP
        if ins.inline:
            return self.emit(ins.ast, lanes)
        decl = sorted(ins.demand, key=COMP.index)
        name = 'v%d' % ins.idx
        if len(decl) == 1: return name, 1, ATOMP
        sw = ''.join(COMP[decl.index(l)] for l in lanes)
        full = sw == COMP[:len(decl)] and len(sw) == len(decl)
        return (name if full else '%s.%s' % (name, sw)), len(lanes), ATOMP

    def emit(self, n, lanes):
        if width(n) == 1 and n[0] != 'reg': lanes = 'x'
        k = n[0]
        if k == 'num': return n[1], 1, ATOMP
        if k == 'vec':
            return (n[1] if lanes == 'xyzw' else '%s.%s' % (n[1], lanes)), len(lanes), ATOMP
        if k == 'reg':
            refs = n[1]
            sel = [refs[COMP.index(l)] for l in lanes]
            if all(x == sel[0] for x in sel):
                if sel[0] is None: return '0.0', 1, ATOMP
                t, w, p = self.ref(sel[0][0], sel[0][1])
                return t, 1, p
            if all(x is not None and x[0] is sel[0][0] for x in sel):
                return self.ref(sel[0][0], ''.join(x[1] for x in sel))
            parts = []
            for x in sel:
                parts.append('0.0' if x is None else self.ref(x[0], x[1])[0])
            return 'float%d(%s)' % (len(sel), ', '.join(parts)), len(sel), ATOMP
        if k == 'swz':
            sw = n[2]
            if len(sw) == 1: return self.emit(n[1], sw)
            return self.emit(n[1], ''.join(sw[COMP.index(l)] for l in lanes))
        if k == 'neg':
            t, w, p = self.emit(n[1], lanes)
            return '-' + par(t, p, 6), w, 5
        if k == 'cast':
            inner = n[2]
            if inner[0] == 'bin' and inner[1] in ('<', '>', '<=', '>=', '==', '!='):
                t, w, p = self.emit(inner, lanes)
                return ('(float)(%s)' % t if w == 1 else '(float%d)(%s)' % (w, t)), w, 5
            return self.emit(inner, lanes)
        if k == 'bin':
            op = n[1]
            # (float)(a < b) != 0.0 is a < b
            rhs = n[3][2] if n[3][0] == 'cast' else n[3]
            if op == '!=' and rhs[0] == 'num' and float(rhs[1]) == 0.0 and n[2][0] == 'cast' \
                    and n[2][2][0] == 'bin' and n[2][2][1] in ('<', '>', '<=', '>=', '==', '!='):
                return self.emit(n[2][2], lanes)
            a, wa, pa = self.emit(n[2], lanes); b, wb, pb = self.emit(n[3], lanes)
            pr = PREC[op]
            # -a + b is b - a, a + -b is a - b: the same IEEE result
            if op == '+' and n[2][0] == 'neg' and a.startswith('-') and pa == 5 and pb >= pr:
                return '%s - %s' % (par(b, pb, pr), a[1:]), max(wa, wb), pr
            if op == '+' and b.startswith('-') and pb == 5:
                return '%s - %s' % (par(a, pa, pr), b[1:]), max(wa, wb), pr
            return '%s %s %s' % (par(a, pa, pr), op, par(b, pb, pr + (1 if op in '-/' else 0))), max(wa, wb), pr
        if k == '?':
            c, wc, pc = self.emit(n[1], lanes); a, wa, pa = self.emit(n[2], lanes); b, wb, pb = self.emit(n[3], lanes)
            return '%s ? %s : %s' % (par(c, pc, 1), par(a, pa, 1), par(b, pb, 1)), max(wc, wa, wb), 0
        if k == 'tex':
            args = []
            for j, a in enumerate(n[2]):
                args.append(self.emit(a, COMP[:n[3]] if j == 0 else 'x')[0])
            t = '%s(%s)' % (n[1], ', '.join(args))
            return (t if lanes == 'xyzw' else '%s.%s' % (t, lanes)), len(lanes), ATOMP
        if k == 'call':
            fn = n[1][1]
            if fn == 'dot':
                wa = width(n[2][0])
                a = self.emit(n[2][0], COMP[:wa])[0]; b = self.emit(n[2][1], COMP[:wa])[0]
                return 'dot(%s, %s)' % (a, b), 1, ATOMP
            if fn in ('vp_dot3', 'vp_dot4'):
                lanes2 = 'xyz' if fn == 'vp_dot3' else 'xyzw'
                a = self.bcast(n[2][0], lanes2); b = self.bcast(n[2][1], lanes2)
                return '%s(%s, %s)' % (fn, a, b), 1, ATOMP
            if fn == 'vp_mul':
                wa, wb = self.emit(n[2][0], lanes)[1], self.emit(n[2][1], lanes)[1]
                if wa == 1 and wb == 1:
                    return 'vp_mul1(%s, %s)' % (self.emit(n[2][0], lanes)[0], self.emit(n[2][1], lanes)[0]), 1, ATOMP
                return 'vp_mul(%s, %s)' % (self.bcast(n[2][0], lanes), self.bcast(n[2][1], lanes)), len(lanes), ATOMP
            if fn in ('any', 'all'):
                a, w, _ = self.emit(n[2][0], 'xyzw')
                return ('%s(%s)' % (fn, a), 1, ATOMP) if w > 1 else (a, 1, 1)
            if fn not in LANEWISE_FNS: raise ValueError('function ' + fn)
            parts = [self.emit(a, lanes) for a in n[2]]
            return '%s(%s)' % (fn, ', '.join(x[0] for x in parts)), max(x[1] for x in parts), ATOMP
        raise ValueError(k)

def _bcast(self, n, lanes):
    t, w, p = self.emit(n, lanes)
    if w == 1 and len(lanes) > 1: return '(float%d)(%s)' % (len(lanes), t)
    return t
Emitter.bcast = _bcast

def size(n):
    if not isinstance(n, tuple): return 0
    if n[0] == 'reg': return 1
    return 1 + sum(size(c) if isinstance(c, tuple) else sum(size(x) for x in c) if isinstance(c, list) else 0 for c in n[1:])

def transcribe(path):
    instrs, kills, outs, n_const, vertex = parse_program(path)
    col = Emitter(True)
    # demand: outputs and kills, then backwards through the writes
    for _, r in outs: col.emit(r, 'xyzw')
    for _, c in kills: col.emit(c, 'xyzw')
    for ins in reversed(instrs):
        if ins.demand:
            lanes = ''.join(sorted(ins.demand, key=COMP.index))
            col.emit(ins.ast, lanes)
    # sites: how many readers each live value has
    def count(n):
        if not isinstance(n, tuple): return
        if n[0] == 'reg':
            seen = set()
            for s in n[1]:
                if s and id(s[0]) not in seen and s[0].demand: seen.add(id(s[0])); s[0].sites += 1
            return
        for c in n[1:]:
            if isinstance(c, tuple): count(c)
            elif isinstance(c, list):
                for x in c: count(x)
    live = [x for x in instrs if x.demand]
    for x in live: count(x.ast)
    for _, r in outs: count(r)
    for _, c in kills: count(c)
    for x in live:
        core = x.ast
        while core[0] in ('cast', 'swz'): core = core[2] if core[0] == 'cast' else core[1]
        mv = core[0] in ('vec', 'num', 'reg')
        x.inline = mv or (x.sites == 1 and size(x.ast) <= 7)
    em = Emitter(False)
    lines = []
    ki = 0
    for x in instrs:
        while ki < len(kills) and kills[ki][0] <= x.idx:
            lines.append('if (%s) discard;' % em.emit(kills[ki][1], 'xyzw')[0]); ki += 1
        if not x.demand or x.inline: continue
        decl = ''.join(sorted(x.demand, key=COMP.index))
        t, w, _ = em.emit(x.ast, decl)
        ty = 'float' if len(decl) == 1 else 'float%d' % len(decl)
        lines.append('const %s v%d = %s;' % (ty, x.idx, t))
    while ki < len(kills):
        lines.append('if (%s) discard;' % em.emit(kills[ki][1], 'xyzw')[0]); ki += 1
    for k, r in outs:
        t, w, _ = em.emit(r, 'xyzw')
        t = t if w == 4 else '(float4)(%s)' % t
        lines.append(('o[%d] = %s;' if vertex else 'o.t%d = %s;') % (k, t))
    return lines, len(outs), n_const

ATOM_RE = r'(?:[A-Za-z_]\w*(?:\[\d+\])?(?:\.[xyzw]+)?|\d+\.\d*)'

def polish(lines):
    """Text-level folds that keep the result bit for bit: values read once
    with a short definition go into their reader, and the translation's
    x >= 0 ? floor(x) : -floor(-x) is trunc(x)."""
    changed = True
    while changed:
        changed = False
        for i, ln in enumerate(lines):
            m = re.match(r'const float\d? (v\d+) = (.*);$', ln)
            if not m: continue
            name, expr = m.group(1), m.group(2)
            rest = '\n'.join(lines[i+1:])
            n = len(re.findall(r'\b%s\b(?!\.)' % name, rest)) + len(re.findall(r'\b%s\.' % name, rest))
            atom = re.fullmatch(ATOM_RE, expr) is not None
            if n == 0 or (n > 1 and not atom) or (len(expr) > 40 and not atom): continue
            if re.search(r'\b%s\.[xyzw]' % name, rest) and not (atom or re.fullmatch(r'[\w\[\]().]+', expr)):
                continue
            sub = expr if atom or re.fullmatch(r'[\w\[\].]+\(.*\)', expr) and expr.count('(') == 1 else '(%s)' % expr
            if sub.startswith('-') and not atom: sub = '(%s)' % expr
            new = [re.sub(r'\b%s\b' % name, sub.replace('\\', r'\\'), l) for l in lines[i+1:]]
            lines = lines[:i] + new
            changed = True
            break
    out = []
    for ln in lines:
        prev = None
        while prev != ln:
            prev = ln
            ln = re.sub(r'\b(%s) >= 0\.0 \? floor\(\1\) : -floor\(-\1\)' % ATOM_RE, r'trunc(\1)', ln)
            ln = re.sub(r'\b(%s) >= 0\.0 \? floor\(\1\) : -\(floor\(-\1\)\)' % ATOM_RE, r'trunc(\1)', ln)
            ln = re.sub(r'\(\((%s)\)\)' % ATOM_RE, r'(\1)', ln)
            ln = re.sub(r'--(%s)' % ATOM_RE, r'\1', ln)
            ln = re.sub(r'\((-floor\(-%s\))\)' % ATOM_RE, r'\1', ln)
            ln = re.sub(r'\((T\w*\([^()]*\)\.[xyzw]+)\)', r'\1', ln)
            ln = re.sub(r'\((trunc\(%s\))\)' % ATOM_RE, r'\1', ln)
            m = re.fullmatch(r'if \(\(\(float\)\((.*)\)\) != 0\) discard;', ln)
            if m and m.group(1).count('(') == m.group(1).count(')'): ln = 'if (%s) discard;' % m.group(1)
        out.append(ln)
    return out

if __name__ == '__main__':
    lines, n_out, n_const = transcribe(sys.argv[1])
    lines = polish(lines)
    print('\n'.join(lines))
    sys.stderr.write('outputs %d constants %d lines %d\n' % (n_out, n_const, len(lines)))
