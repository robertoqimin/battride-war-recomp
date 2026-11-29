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
"${CXX:-g++}" -std=c++20 -O1 -w -march=native -ffp-contract=off -fno-strict-aliasing -DVECTOR_LEAF_INC="\"$work/leaf.inc\"" \
    -DLIST="$list" -DSTUBS="$stubs" -DDECLS="$decls" -DROUNDS="${ROUNDS:-30}" -I"$root/include" -I"$root/src/recomp" -I"$sdk/include" \
    "$root/tests/test_vector_leaf.cpp" -o "$work/test"
"$work/test"
