#!/usr/bin/env bash
# Needs the generated sources (src/recomp); skipped without them.
# usage: test_vector_leaf.sh [function ...]   (default: recompile.json's list)
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${PS3RECOMP_DIR:-$root/../ps3recomp}"
work="$(mktemp -d /tmp/battride-vector.XXXXXX)"
trap 'rm -rf "$work"' EXIT
names=("$@")
if [[ ${#names[@]} == 0 ]]; then
    mapfile -t names < <(python3 - "$root" <<'PY'
import json, re, sys
from pathlib import Path
root = Path(sys.argv[1])
chunks = root / 'src/recomp/port_chunks.cmake'
m = re.search(r'PORT_TITLE_ID "(\w+)"', chunks.read_text()) if chunks.exists() else None
if m:
    e = next(e for e in json.loads((root / 'recompile.json').read_text())['editions'] if e['title_id'] == m.group(1))
    print('\n'.join(e['vector_leaf']))
PY
)
fi
[[ ${#names[@]} -gt 0 ]] || { echo "vector leaf test: skipped (no generated sources)"; exit 0; }
python3 "$root/scripts/build/vector_leaf.py" "$root/src/recomp" "${names[@]}" > "$work/leaf.inc"
list=""; stubs=""; decls=""
for n in "${names[@]}"; do
    # Switch cases, compared constants and tested bits of the lifted form.
    dict="$(awk -v f="static void ${n}_lifted(ppu_context* ctx) {" '$0==f{p=1} p{print} p&&/^}/{exit}' "$work/leaf.inc" \
        | grep -oE 'case 0x[0-9A-F]+u|b = \(u?int64_t\)-?(0x)?[0-9A-F]+' | grep -oE -- '-?(0x)?[0-9A-F]+u?$' | sed 's/u$//' | sort -u \
        | awk '{printf "(uint32_t)(%s), ", $0}')" || true
    list+="{\"$n\", ${n}_lifted, ${n}_vec, {$dict 1u, 2u, 4u, 0xFFFFFFFFu, 0x3F800000u}}, "
done
for t in $(grep -oE '\(void\(\*\)\(void\*\)\)func_[0-9A-F]+' "$work/leaf.inc" | grep -oE 'func_[0-9A-F]+' | sort -u); do
    [[ " ${names[*]} " == *" $t "* ]] || stubs+="void $t(ppu_context*) {} "
done
# What the functions call becomes a stand-in of the test.
sed -i -E 's/\b(func_[0-9A-F]{8})\(ctx\);/stub_\1(ctx);/g' "$work/leaf.inc"
for t in $(grep -oE 'stub_func_[0-9A-F]{8}' "$work/leaf.inc" | sort -u); do
    stubs+="STAND_IN(${t#stub_}, 0x${t#stub_func_}u) "; decls+="void $t(ppu_context* ctx); "
done
# The branches of both forms go through force_branch/force_case, and the
# lifted form marks each block of the guest function it enters.
python3 - "$work/leaf.inc" "$work/blocks" <<'PY'
import re, sys
path = sys.argv[1]
out, lifted, n, first, spans = [], None, 0, 0, []


def reachable(flow):
    """Of a lifted function's (kind, text) lines, the labels control can get to
    from its entry: code after a return that nothing jumps to does not count."""
    at = {t[:-1]: i for i, (k, t) in enumerate(flow) if k == 'label'}
    seen, todo = set(), [0]
    while todo:
        i = todo.pop()
        while i < len(flow) and i not in seen:
            seen.add(i)
            k, t = flow[i]
            todo += [at[x] for x in re.findall(r'goto (loc_[0-9A-F]+)', t) if x in at]
            if k == 'end':
                break
            i += 1
    return seen


def flow_of(text, name):
    body = text[text.index('static void %s_lifted(' % name):]
    flow = []
    for l in body[:body.index('\n}')].split('\n')[1:]:
        l = l.strip()
        if re.match(r'^loc_[0-9A-F]+:$', l):
            flow.append(('label', l))
        elif re.match(r'^(goto \w+|return);$', l) or l.startswith('switch') or l.endswith('return; }'):
            flow.append(('end', l))
        elif re.match(r'^if \(', l):
            flow.append(('branch', l))
    return flow


source = open(path).read()
body = None
for l in open(path).read().split('\n'):
    m = re.match(r'^static (?:inline __attribute__\(\(always_inline\)\) )?void (func_[0-9A-F]{8})_(lifted|body)\(', l)
    if m:
        body = m.group(1)
        lifted = body if m.group(2) == 'lifted' else None
        out.append(l)
        if lifted:
            first = n
            flow = flow_of(source, lifted)
            live, pos = reachable(flow), -1
            out.append('    BLOCK(%d);' % n); n += 1
        continue
    if body:
        if lifted:
            t = l.strip()
            if pos + 1 < len(flow) and t == flow[pos + 1][1]:
                pos += 1
        branch = re.match(r'^\s*if \((.*)\) (goto \w+|return);$', l)
        if branch:
            l = '    if (force_branch(%s)) %s;' % branch.groups()
        m = re.match(r'^(\s*switch \()(\(uint32_t\)\S+)(\) \{ )(.*)$', l)
        if m:
            cases = re.findall(r'case (0x[0-9A-Fa-f]+u):', m.group(4))
            l = '%sforce_case(%s, {%s})%s%s' % (m.group(1), m.group(2), ', '.join(cases), m.group(3), m.group(4))
        elif re.search(r'\bif \(.*goto loc_', l) and not branch and 'force_' not in l:
            sys.exit('branch not recognised: ' + l)
        out.append(l)
        if lifted and (branch or re.match(r'^loc_[0-9A-F]+:$', l)) and pos in live:
            out.append('    BLOCK(%d);' % n); n += 1
        if l == '}':
            if lifted:
                spans.append('{"%s", %d, %d}' % (lifted, first, n - first))
            body = lifted = None
        continue
    out.append(l)
open(path, 'w').write('\n'.join(out))
open(sys.argv[2], 'w').write('%d\n%s\n' % (n, ', '.join(spans)))
PY
blocks="$(sed -n 1p "$work/blocks")"; block_list="$(sed -n 2p "$work/blocks")"
"${CXX:-g++}" -std=c++20 -O1 -w -march=native -ffp-contract=off -fno-strict-aliasing -DVECTOR_LEAF_INC="\"$work/leaf.inc\"" \
    -DLIST="$list" -DSTUBS="$stubs" -DDECLS="$decls" -DBLOCKS="$blocks" -DBLOCK_LIST="$block_list" -DMIN_BLOCKS="${MIN_BLOCKS:-85}" -DMAX_ROUNDS="${MAX_ROUNDS:-500}" -DROUNDS="${ROUNDS:-30}" -I"$root/include" -I"$root/src/recomp" -I"$sdk/include" \
    "$root/tests/test_vector_leaf.cpp" -o "$work/test"
"$work/test"
