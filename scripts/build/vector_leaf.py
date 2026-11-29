#!/usr/bin/env python3
"""Rewrite chosen lifted functions with their guest registers in host locals.

The lifted form works on ctx: each vector operation loads its registers, swaps
bytes, flushes, operates, swaps back and stores. For straight-line vector code
that is nearly all of its time (docs/PERFORMANCE.md). The rewritten form keeps
general, floating-point, condition and vector registers in C locals, the
vectors in host lane order (include/port_vector_leaf.h), and writes back what
it changed on the way out. Guest memory accesses stay one for one, in order.

Around a call the registers changed since the last one go back to ctx first
and all are read again after it, so the callee sees and leaves what it would.
VSCR[NJ] is taken once, at entry: nothing in the title writes it. A vector
statement this does not know is kept as lifted, on spilled registers; anything
else unknown leaves the function as it was. The lifted function stays beside
it, for PORT_PPU_VECTOR=0 and, when the function calls nothing,
PORT_PPU_NATIVE=check (port/core/vector_leaf.cpp).

generate.py runs it on the functions recompile.json names (vector_leaf). No
game code is in this file: it works on the player's own generated sources.
"""
import re

V = r'&ctx->vr\[(\d+)\]'
U32 = r'\(uint32_t\*\)'


class Unsupported(Exception):
    pass


FLUSHED = ('vmx_vmaddfp', 'vmx_vnmsubfp', 'vmx_vaddfp', 'vmx_vsubfp', 'vmx_vrefp', 'vmx_vrsqrtefp')
CMP = {'vmx_vcmpeqfp': '_mm_cmpeq_ps', 'vmx_vcmpgefp': '_mm_cmpge_ps', 'vmx_vcmpgtfp': '_mm_cmpgt_ps'}

PAT = [(name, re.compile(p)) for name, p in [
    ('ld', r'^\{ uint64_t ea = (.+) & ~0xFULL; vm_raw_ld16\(%s, ea\); \}$' % V),
    ('st', r'^\{ uint64_t ea = (.+) & ~0xFULL; vm_raw_st16\(ea, %s\); \}$' % V),
    ('f4', r'^(vmx_vmaddfp|vmx_vnmsubfp)\(%s, %s, %s, %s, ctx->vscr\);$' % (V, V, V, V)),
    ('f3', r'^(vmx_vaddfp|vmx_vsubfp)\(%s, %s, %s, ctx->vscr\);$' % (V, V, V)),
    ('f2', r'^(vmx_vrefp|vmx_vrsqrtefp)\(%s, %s, ctx->vscr\);$' % (V, V)),
    ('cmp', r'^\(void\)(vmx_vcmpeqfp|vmx_vcmpgefp|vmx_vcmpgtfp)\(%s, %s, %s\);$' % (V, V, V)),
    ('cmpr', r'^\{ uint32_t _c6 = (vmx_vcmpeqfp|vmx_vcmpgefp|vmx_vcmpgtfp)\(%s, %s, %s\); (ctx->cr = .+;) \}$' % (V, V, V)),
    ('cmpw', r'^\(void\)vmx_vcmpequw\(%s, %s, %s\);$' % (V, V, V)),
    ('splat', r'^\{ uint32_t\* d = \(uint32_t\*\)%s; uint32_t val = \(\(uint32_t\*\)%s\)\[(\d)\]; d\[0\] = d\[1\] = d\[2\] = d\[3\] = val; \}$' % (V, V)),
    ('logic', r'^\{ uint64_t\* d = \(uint64_t\*\)%s; uint64_t\* a = \(uint64_t\*\)%s; uint64_t\* b = \(uint64_t\*\)%s; '
              r'd\[0\] = a\[0\] ([&|^]) (~?)b\[0\]; d\[1\] = a\[1\] \4 \5b\[1\]; \}$' % (V, V, V)),
    ('logic2', r'^\{ uint64_t\* d=\(uint64_t\*\)%s; uint64_t\* a=\(uint64_t\*\)%s; uint64_t\* b=\(uint64_t\*\)%s; '
               r'for\(int i=0;i<2;i\+\+\) d\[i\]=a\[i\]([&|^])(~?)b\[i\]; \}$' % (V, V, V)),
    ('sel', r'^\{ uint64_t\* d=\(uint64_t\*\)%s; uint64_t\* a=\(uint64_t\*\)%s; uint64_t\* b=\(uint64_t\*\)%s; uint64_t\* c=\(uint64_t\*\)%s; '
            r'd\[0\]=\(a\[0\]&~c\[0\]\)\|\(b\[0\]&c\[0\]\); d\[1\]=\(a\[1\]&~c\[1\]\)\|\(b\[1\]&c\[1\]\); \}$' % (V, V, V, V)),
    ('sldoi', r'^\{ uint8_t tmp\[32\]; memcpy\(tmp, %s, 16\); memcpy\(tmp\+16, %s, 16\); memcpy\(%s, tmp \+ (\d+), 16\); \}$' % (V, V, V)),
    ('merge', r'^\{ uint32_t\* d=\(uint32_t\*\)%s; uint32_t\* a=\(uint32_t\*\)%s; uint32_t\* b=\(uint32_t\*\)%s; uint32_t t\[4\]; '
              r't\[0\]=a\[(\d)\]; t\[1\]=b\[(\d)\]; t\[2\]=a\[(\d)\]; t\[3\]=b\[(\d)\]; memcpy\(d, t, 16\); \}$' % (V, V, V)),
    ('perm', r'^\{ uint8_t\* a = \(uint8_t\*\)%s; uint8_t\* b = \(uint8_t\*\)%s; uint8_t\* c = \(uint8_t\*\)%s; uint8_t\* d = \(uint8_t\*\)%s; '
             r'uint8_t tmp\[16\]; for \(int i = 0; i < 16; i\+\+\) \{ uint8_t sel = c\[i\] & 0x1F; '
             r'tmp\[i\] = \(sel < 16\) \? a\[sel\] : b\[sel - 16\]; \} memcpy\(d, tmp, 16\); \}$' % (V, V, V, V)),
    ('spltisw', r'^\{ uint32_t v\[4\]; for\(int i=0;i<4;i\+\+\) v\[i\]=\(uint32_t\)\(int32_t\)(-?\d+); ppu_vstu4\(%s,v\); \}$' % V),
    ('lvewx', r'^\{ uint64_t ea = (.+); ea &= ~3ULL; memset\(%s, 0, 16\); \{ uint32_t _e = VM_RAW_LD\(uint32_t, ea\); '
              r'memcpy\(\(uint8_t\*\)&ctx->vr\[\2\] \+ \(ea & 15\), &_e, 4\); \} \}$' % V),
    ('stvewx', r'^\{ uint64_t ea = (.+); ea &= ~3ULL; \{ uint32_t _e; memcpy\(&_e, \(const uint8_t\*\)%s \+ \(ea & 15\), 4\); '
               r'VM_RAW_ST\(uint32_t, ea, _e\); \} \}$' % V),
    ('lvlx', r'^\{ uint64_t ea = (.+); uint32_t sh = \(uint32_t\)\(ea & 0xF\); uint8_t\* m = vm_base \+ \(uint32_t\)\(ea & ~0xFULL\); '
             r'uint8_t\* d = \(uint8_t\*\)%s; for \(int i = 0; i < 16; i\+\+\) d\[i\] = \(sh \+ \(uint32_t\)i < 16\) \? m\[sh \+ i\] : 0; \}$' % V),
]]
OP = {'&': '_mm_and_si128', '|': '_mm_or_si128', '^': '_mm_xor_si128'}


def vector_statement(s, flushed, stats):
    """One statement that names vector registers, on locals v<n>; updates the
    set of registers known to hold flushed lanes."""
    def use(n):
        return 'v' + n if n in flushed else 'pv_flush(v%s, nj)' % n

    def put(d, ok):
        flushed.add(d) if ok else flushed.discard(d)

    for name, p in PAT:
        m = p.match(s)
        if not m:
            continue
        g = m.groups()
        stats[name] = stats.get(name, 0) + 1
        if name == 'ld':
            put(g[1], False); return 'v%s = pv_lvx(vm_base, %s);' % (g[1], g[0])
        if name == 'st':
            return 'pv_stvx(log, vm_base, %s, v%s);' % (g[0], g[1])
        if name == 'f4':
            fn = 'pv_madd' if g[0] == 'vmx_vmaddfp' else 'pv_nmsub'
            r = 'v%s = %s(%s, %s, %s, nj);' % (g[1], fn, use(g[2]), use(g[3]), use(g[4]))
            put(g[1], True); return r
        if name == 'f3':
            r = 'v%s = %s(%s, %s, nj);' % (g[1], 'pv_add' if g[0] == 'vmx_vaddfp' else 'pv_sub', use(g[2]), use(g[3]))
            put(g[1], True); return r
        if name == 'f2':
            r = 'v%s = %s(%s, nj);' % (g[1], 'pv_re' if g[0] == 'vmx_vrefp' else 'pv_rsqrte', use(g[2]))
            put(g[1], True); return r
        if name == 'cmp':
            put(g[1], False); return 'v%s = PV_CMP(%s, v%s, v%s);' % (g[1], CMP[g[0]], g[2], g[3])
        if name == 'cmpr':
            put(g[1], False)
            return '{ v%s = PV_CMP(%s, v%s, v%s); const uint32_t _c6 = pv_cr6(v%s); %s }' % (g[1], CMP[g[0]], g[2], g[3], g[1], g[4])
        if name == 'cmpw':
            put(g[0], False); return 'v%s = _mm_cmpeq_epi32(v%s, v%s);' % g
        if name == 'splat':
            put(g[0], g[1] in flushed); return 'v%s = _mm_shuffle_epi32(v%s, %d);' % (g[0], g[1], int(g[2]) * 0x55)
        if name in ('logic', 'logic2'):
            d, a, b, op, inv = g
            if op == '^' and a == b and not inv:
                put(d, True); return 'v%s = _mm_setzero_si128();' % d
            put(d, False)
            if inv and op == '&':
                return 'v%s = _mm_andnot_si128(v%s, v%s);' % (d, b, a)
            rhs = '_mm_xor_si128(v%s, _mm_set1_epi32(-1))' % b if inv else 'v' + b
            return 'v%s = %s(v%s, %s);' % (d, OP[op], a, rhs)
        if name == 'sel':
            put(g[0], False); return 'v%s = pv_sel(v%s, v%s, v%s);' % g
        if name == 'sldoi':
            a, b, d, n = g
            if int(n) % 4 or int(n) > 16:
                break
            ok = a in flushed and b in flushed
            put(d, ok); return 'v%s = _mm_alignr_epi8(v%s, v%s, %s);' % (d, b, a, n)
        if name == 'merge':
            d, a, b, i = g[0], g[1], g[2], g[3:]
            fn = {('0', '0', '1', '1'): '_mm_unpacklo_epi32', ('2', '2', '3', '3'): '_mm_unpackhi_epi32'}.get(i)
            if not fn:
                break
            ok = a in flushed and b in flushed
            put(d, ok); return 'v%s = %s(v%s, v%s);' % (d, fn, a, b)
        if name == 'perm':
            put(g[3], False); return 'v%s = pv_perm(v%s, v%s, v%s);' % (g[3], g[0], g[1], g[2])
        if name == 'spltisw':
            put(g[1], False); return 'v%s = _mm_set1_epi32(%s);' % (g[1], g[0])
        if name == 'lvewx':
            put(g[1], False); return 'v%s = pv_lvewx(vm_base, %s);' % (g[1], g[0])
        if name == 'stvewx':
            return 'pv_stvewx(log, vm_base, %s, v%s);' % (g[0], g[1])
        if name == 'lvlx':
            put(g[1], False); return 'v%s = pv_lvlx(vm_base, %s);' % (g[1], g[0])
    # Not a form with a host-order equivalent: as lifted, on spilled registers.
    regs = sorted(set(re.findall(r'ctx->vr\[(\d+)\]', s)), key=int)
    if not regs or re.search(r'&ctx->(?!vr\[|vscr\b)|vm_raw_st|VM_RAW_ST', s):
        raise Unsupported(s)
    stats['spilled'] = stats.get('spilled', 0) + 1
    body = re.sub(r'ctx->vr\[(\d+)\]', r's\1', s)
    out = '{ ' + ' '.join('ppu_vr s%s; vmx_st(&s%s, v%s);' % (n, n, n) for n in regs) + ' ' + body + ' '
    out += ' '.join('v%s = vmx_ld(&s%s);' % (n, n) for n in regs) + ' }'
    for n in regs:
        flushed.discard(n)
    return out


def rewrite(name, text, stats=None):
    """The lifted function `text` ('void func_X(ppu_context* ctx) {' .. '}') as
    its rewritten form plus the lifted one. Raises Unsupported."""
    stats = {} if stats is None else stats
    lines = text.split('\n')
    if lines[0] != 'void %s(ppu_context* ctx) {' % name or lines[-1] != '}':
        raise Unsupported('not a lifted function: ' + lines[0])
    if re.search(r'lv2_|syscall|ctx->(fpscr|cia|thread_id|vrsave)', text):
        raise Unsupported('system state')
    CALL = re.compile(r'^(.*?)((?:func_[0-9A-F]{8}|ps3_indirect_call)\(ctx\);)( DRAIN_TRAMPOLINE\(ctx\);)$')
    SWITCH = re.compile(r'^(switch \(\(uint32_t\)ctx->ctr\) \{ (?:case 0x[0-9A-Fa-f]+u: goto loc_[0-9A-F]+; ?)+)default: ps3_indirect_call\(ctx\); return; \} return;$')
    calls, body, flushed = 0, [], set()

    def locals_of(t):
        t = re.sub(r'\breturn;', 'goto pv_out;', t)
        t = re.sub(r'ctx->gpr\[(\d+)\]', r'g\1', t)
        t = re.sub(r'ctx->fpr\[(\d+)\]', r'f\1_', t)
        t = re.sub(r'ctx->(cr|xer|lr|ctr)\b', r'\1_', t)
        t = re.sub(r'(?<!&)ctx->vscr\b', 'vscr_', t)
        t = re.sub(r'\bvm_write(8|16|32|64)\(', r'pv_write(log, \1, ', t)
        if re.search(r'vm_raw_st|VM_RAW_ST', t):
            raise Unsupported(t)
        if re.search(r'\bctx\b(?!->(reserve_addr|reserve_value|reserve_valid|vscr)\b)', t):
            raise Unsupported(t)
        return t

    # Statements on locals; a call is ('call', text before it, call, after).
    for raw in lines[1:-1]:
        s = raw.strip()
        if not s:
            continue
        if re.match(r'^loc_[0-9A-F]+:$', s):
            flushed.clear()
            body.append(('label', s))
            continue
        m = CALL.match(s)
        if m:
            calls += 1
            flushed.clear()
            if m.group(1).strip():
                body.append(('stmt', locals_of(m.group(1).strip())))
            body.append(('call', m.group(2) + m.group(3)))
            continue
        m = SWITCH.match(s)
        if m:
            calls += 1
            body.append(('switch', locals_of(m.group(1))))
            continue
        if re.search(r'\b(func_[0-9A-F]{8}|ps3_\w+)\(', s):
            raise Unsupported(s)
        if 'ctx->vr[' in s:
            s = vector_statement(s, flushed, stats)
        body.append(('stmt', locals_of(s)))
    joined = '\n'.join(t for k, t in body if k in ('stmt', 'switch'))
    gs = sorted(set(re.findall(r'\bg(\d+)\b', joined)), key=int)
    fs = sorted(set(re.findall(r'\bf(\d+)_\b', joined)), key=int)
    vs = sorted(set(re.findall(r'\bv(\d+)\b', joined)), key=int)
    special = [x for x in ('cr', 'xer', 'lr', 'ctr') if re.search(r'\b%s_\b' % x, joined)]
    kind = {'cr': 'uint32_t', 'xer': 'uint32_t', 'lr': 'uint64_t', 'ctr': 'uint64_t'}

    var = ['g' + n for n in gs] + ['f%s_' % n for n in fs] + ['v' + n for n in vs] + [x + '_' for x in special]
    put, get = {}, {}
    for n in gs:
        put['g' + n], get['g' + n] = 'ctx->gpr[%s] = g%s;' % (n, n), 'g%s = ctx->gpr[%s];' % (n, n)
    for n in fs:
        put['f%s_' % n], get['f%s_' % n] = 'ctx->fpr[%s] = f%s_;' % (n, n), 'f%s_ = ctx->fpr[%s];' % (n, n)
    for n in vs:
        put['v' + n], get['v' + n] = 'vmx_st(&ctx->vr[%s], v%s);' % (n, n), 'v%s = vmx_ld(&ctx->vr[%s]);' % (n, n)
    for x in special:
        put[x + '_'], get[x + '_'] = 'ctx->%s = %s_;' % (x, x), '%s_ = ctx->%s;' % (x, x)
    assign = re.compile(r'(?:\b(%s) (?:=|\+=|-=|\|=|&=)(?!=))|&(%s)\b' % ('|'.join(var) or '-', '|'.join(var) or '-'))

    def writes(t):
        return {x for m in assign.finditer(t) for x in m.groups() if x}
    written = writes(joined)

    def back(names):
        return ' '.join(put[x] for x in var if x in names)
    out = ['static inline __attribute__((always_inline)) void %s_body(ppu_context* ctx, const bool nj, const bool log) {' % name,
           '    const uint32_t vscr_ = ctx->vscr; (void)vscr_;']
    out += ['    uint64_t g%s = ctx->gpr[%s];' % (n, n) for n in gs]
    out += ['    double f%s_ = ctx->fpr[%s];' % (n, n) for n in fs]
    out += ['    __m128i v%s = vmx_ld(&ctx->vr[%s]);' % (n, n) for n in vs]
    out += ['    %s %s_ = ctx->%s;' % (kind[x], x, x) for x in special]
    reload = ' '.join(get[x] for x in var)
    # Registers that may differ from ctx: what was written since the last call,
    # or anything the function writes once control can come from elsewhere.
    dirty = set()
    for k, t in body:
        if k == 'label':
            out.append(t)
            dirty = set(written)
        elif k == 'stmt':
            out.append('    ' + t)
            dirty |= writes(t)
        elif k == 'call':
            out.append('    { %s %s %s }' % (back(dirty), t, reload))
            dirty = set()
        else:
            out.append('    %sdefault: { %s ps3_indirect_call(ctx); return; } }' % (t, back(dirty)))
    out.append('pv_out: __attribute__((unused));')
    out += ['    ' + put[x] for x in var if x in written]
    out.append('}')
    stats['calls'] = calls
    lifted = ['static void %s_lifted(ppu_context* ctx) {' % name] + lines[1:]
    check = [] if calls else [
        '__attribute__((cold)) static void %s_logged(ppu_context* ctx) { %s_body(ctx, (ctx->vscr & VMX_NJ) != 0, true); }'
        % (name, name)]
    run = ['    if (__builtin_expect(port_vector_leaf_mode == 1, 1)) { %s_vec(ctx); return; }' % name,
           '    if (port_vector_leaf_mode == 0) { %s_lifted(ctx); return; }' % name,
           '    port_vector_leaf_check("%s", %s_lifted, %s_logged, ctx);' % (name, name, name)]
    if calls:       # what the callees do cannot be undone: no check
        run = ['    if (__builtin_expect(port_vector_leaf_mode != 0, 1)) %s_vec(ctx); else %s_lifted(ctx);' % (name, name)]
    return '\n'.join(
        ['#ifdef PORT_VECTOR_LEAF'] + out +
        ['static void %s_vec(ppu_context* ctx) { if (ctx->vscr & VMX_NJ) %s_body(ctx, true, false); else %s_body(ctx, false, false); }'
         % (name, name, name)] + check + lifted +
        ['void %s(ppu_context* ctx) {' % name] + run + ['}', '#else', text, '#endif'])


def apply(ppu, names, log=print):
    """Rewrite the named functions in the generated sources under `ppu`."""
    want, done = set(names), set()
    for path in sorted(ppu.glob('ppu_recomp_*.cpp')):
        with open(path, newline='') as f:
            text = f.read()
        here = [n for n in sorted(want) if '\nvoid %s(ppu_context* ctx) {\n' % n in text]
        if not here:
            continue
        for n in here:
            at = text.index('\nvoid %s(ppu_context* ctx) {\n' % n) + 1
            end = text.index('\n}', at) + 2
            stats = {}
            try:
                new = rewrite(n, text[at:end], stats)
            except Unsupported as e:
                log('vector leaf: %s left as lifted (%s)' % (n, str(e)[:160]))
                want.discard(n)
                continue
            text = text[:at] + new + text[end:]
            done.add(n)
            log('vector leaf: %s (%s)' % (n, ', '.join('%s %d' % x for x in sorted(stats.items()))))
        if '#include "port_vector_leaf.h"' not in text:
            text = '#include "port_vector_leaf.h"\n' + text
        with open(path, 'w', newline='') as f:
            f.write(text)
    missing = want - done
    if missing:
        raise RuntimeError('vector leaf functions not lifted: ' + ', '.join(sorted(missing)))
    return done


def main():
    """vector_leaf.py <generated chunk> <function> ...: print the chunk's head
    and the rewritten functions (tests/test_vector_leaf.sh)."""
    import sys
    from pathlib import Path
    ppu, names = Path(sys.argv[1]), sys.argv[2:]
    head, parts = None, []
    for n in names:
        for path in sorted(ppu.glob('ppu_recomp_*.cpp')):
            text = path.read_text()
            at = text.find('\nvoid %s(ppu_context* ctx) {\n' % n)
            lifted = text.find('\nstatic void %s_lifted(ppu_context* ctx) {\n' % n)
            if lifted >= 0:            # already rewritten: from its lifted form
                body = text[lifted + 1:text.index('\n}', lifted) + 2].replace('static void %s_lifted(' % n, 'void %s(' % n, 1)
            elif at >= 0:
                body = text[at + 1:text.index('\n}', at) + 2]
            else:
                continue
            head = head or text[:min(x for x in (text.find('\nvoid func_'), text.find('\n#ifdef PORT_VECTOR_LEAF')) if x >= 0)]
            parts.append(rewrite(n, body))
            break
        else:
            raise SystemExit(n + ' not found')
    print('#include "port_vector_leaf.h"\n' + head + '\n' + '\n'.join(parts))


if __name__ == '__main__':
    main()
