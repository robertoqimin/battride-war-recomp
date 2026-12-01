#!/usr/bin/env python3
"""Build the native shader tables from your own game's shader dumps.

The engine draws a guest program with a native shader when its hash is in
src/native/rsx_native_programs.inc (fragment) or
src/native/rsx_native_vertex_programs.inc (vertex). Those bodies are
transcriptions of the game's own programs, so they are generated locally,
like src/recomp/, and never published. Without them the build draws every
program by translation, as before.

  1. Run the game with RSX_ENGINE_SHADER_DUMP=<existing dir> (and
     PORT_NATIVE_SHADERS=0, so the dump holds translations) over the screens
     you want covered; several dumps can be combined.
  2. scripts/shaders/make_tables.py <dump dir> [<dump dir> ...]
  3. Rebuild.

Each program is transcribed by fp2native.py from every pipeline that uses
it (the bodies must agree) and checked against those translations by
fpcheck.py; a program that does not transcribe or check is left out (it
stays by translation) and reported. The fragment programs the engine
already has hand-written shaders for are skipped.
"""
import argparse, collections, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import fp2native  # noqa: E402
import fpcheck  # noqa: E402


def hand_written():
    src = (ROOT / 'port/graphics/rsx_engine_bridge.c').read_text()
    block = src[src.index('static const eng_native_program kEngNativePrograms[] = {'):]
    block = block[:block.index('#')]
    return set(re.findall(r'\{ 0x([0-9a-f]{16})ull, "', block))


def translated(path, marker):
    try:
        return marker in path.read_text()
    except OSError:
        return False


def transcribe(path):
    lines, n_out, n_const = fp2native.transcribe(str(path))
    return '\n'.join(fp2native.polish(lines)), n_out, n_const


def name_fragment(body, n_out):
    units = sorted(set(int(u) for u in re.findall(r'\bT(\d+)\(', body)))
    proj = sorted(set(int(u) for u in re.findall(r'\bTP(\d+)\(', body)))
    cube = sorted(set(int(u) for u in re.findall(r'\bCU(\d+)\(', body)))
    if not units and not proj and not cube:
        return 'scene: %d target%s, no textures' % (n_out, 's' if n_out > 1 else '')
    name = 'scene: %d target%s' % (n_out, 's' if n_out > 1 else '')
    if units: name += ', units ' + ' '.join(map(str, units))
    if proj: name += ', projected ' + ' '.join(map(str, proj))
    if cube: name += ', cube ' + ' '.join(map(str, cube))
    if 'discard' in body: name += ', alpha kill'
    return name


def name_vertex(body):
    ins = sorted(set(int(x) for x in re.findall(r'\bin(\d+)', body)))
    outs = sorted(set(int(x) for x in re.findall(r'^o\[(\d+)\]', body, re.M)))
    name = 'vp: in %s, out %s' % (' '.join(map(str, ins)) or '-', ' '.join(map(str, outs)))
    if 'VT' in body: name += ', skinned (vertex texture)'
    return name


def c_lines(body):
    lines = body.split('\n')
    out = []
    for i, l in enumerate(lines):
        if '"' in l or '\\' in l: raise ValueError('unexpected character in body: ' + l)
        out.append('      "%s%s%s"' % ('' if i == 0 else '    ', l, '\\n' if i < len(lines) - 1 else ''))
    return out


def build(groups, kind, checks, log):
    """{hash: [(pipe path, ctrl)]} -> [(hash, n, body, n_out, ctrl, n_const)]"""
    done = []
    for h, pipes in sorted(groups.items(), key=lambda x: (-len(x[1]), x[0])):
        bodies = {}
        try:
            for path, ctrl in pipes:
                bodies[path] = transcribe(path)
        except Exception as e:  # noqa: BLE001 - a form the tool does not know
            log('  %s %s: not transcribed (%s), stays by translation' % (kind, h, e))
            continue
        distinct = set(b[0] for b in bodies.values())
        if len(distinct) != 1:
            log('  %s %s: %d different bodies across its pipelines, stays by translation' % (kind, h, len(distinct)))
            continue
        body, n_out, n_const = next(iter(bodies.values()))
        ctrls = set(c for _, c in pipes)
        if len(ctrls) != 1:
            log('  %s %s: used with %d shader controls, stays by translation' % (kind, h, len(ctrls)))
            continue
        paths = [p for p, _ in pipes]
        sample = paths[:3] + paths[-2:] if len(paths) > 5 else paths
        bad = sum(fpcheck.check(str(p), body, checks, report=None) for p in sample)
        if bad:
            log('  %s %s: %d runs differ from the translation, stays by translation' % (kind, h, bad))
            continue
        done.append((h, len(pipes), body, n_out, next(iter(ctrls)), n_const))
    return done


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dumps', nargs='+', type=Path, help='RSX_ENGINE_SHADER_DUMP folders')
    ap.add_argument('--out', type=Path, default=ROOT / 'src/native')
    ap.add_argument('--checks', type=int, default=100, help='random runs per checked pipeline')
    args = ap.parse_args()

    skip = hand_written()
    frag, vert = collections.defaultdict(list), collections.defaultdict(list)
    for d in args.dumps:
        for txt in sorted(d.glob('pipe*.fp.txt')):
            meta = txt.read_text()
            fp = re.search(r'^fp ([0-9a-f]{16})', meta, re.M)
            vp = re.search(r'^vp ([0-9a-f]{16})', meta, re.M)
            ctrl = re.search(r'ctrl 0x([0-9A-Fa-f]+)', meta)
            base = txt.with_name(txt.name[:-len('.fp.txt')])
            ps, vs = base.with_suffix('.ps.hlsl'), base.with_suffix('.vs.hlsl')
            if fp and fp.group(1) not in skip and translated(ps, 'float4 r[48]'):
                frag[fp.group(1)].append((ps, int(ctrl.group(1), 16) & 0x4E if ctrl else 0))
            if vp and vp.group(1) != '0' * 16 and translated(vs, 'float4 r[32]'):
                vert[vp.group(1)].append((vs, 0))
    log = lambda s: print(s, file=sys.stderr)
    log('%d fragment and %d vertex programs in the dumps' % (len(frag), len(vert)))
    f_done = build(frag, 'fp', args.checks, log)
    v_done = build(vert, 'vp', args.checks, log)

    args.out.mkdir(parents=True, exist_ok=True)
    head = ('/* Generated by scripts/shaders/make_tables.py from this machine\'s shader\n'
            ' * dumps: the game\'s own programs, transcribed from the engine\'s translation\n'
            ' * and checked against it. Local only (src/ is generated): never publish.\n'
            ' * Fields: %s */\n')
    out = [head % 'hash, name, body, targets, SHADER_CONTROL & 0x4E, constant count.']
    for h, n, body, n_out, ctrl, n_const in f_done:
        out.append('    /* %d pipeline%s in the dumps */' % (n, 's' if n > 1 else ''))
        out.append('    { 0x%sull, "%s",' % (h, name_fragment(body, n_out)))
        out += c_lines(body)
        out.append('      , %d, 0x%02X, %d },' % (n_out, ctrl, n_const))
    (args.out / 'rsx_native_programs.inc').write_text('\n'.join(out) + '\n')
    out = [head % 'hash, name, body.']
    for h, n, body, _, _, _ in v_done:
        out.append('    /* %d pipeline%s in the dumps */' % (n, 's' if n > 1 else ''))
        out.append('    { 0x%sull, "%s",' % (h, name_vertex(body)))
        out += c_lines(body)
        out.append('    },')
    (args.out / 'rsx_native_vertex_programs.inc').write_text('\n'.join(out) + '\n')
    # The engine includes the tables only when they exist (__has_include), so
    # the build has no dependency on them yet: make it recompile the engine.
    (ROOT / 'port/graphics/rsx_engine_bridge.c').touch()
    log('wrote %d fragment and %d vertex programs to %s' % (len(f_done), len(v_done), args.out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
