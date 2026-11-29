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
list=""; stubs=""
for n in "${names[@]}"; do list+="{\"$n\", ${n}_lifted, ${n}_vec}, "; done
for t in $(grep -oE '\(void\(\*\)\(void\*\)\)func_[0-9A-F]+' "$work/leaf.inc" | grep -oE 'func_[0-9A-F]+' | sort -u); do
    [[ " ${names[*]} " == *" $t "* ]] || stubs+="void $t(ppu_context*) {} "
done
"${CXX:-g++}" -std=c++20 -O1 -w -march=native -ffp-contract=off -fno-strict-aliasing -DVECTOR_LEAF_INC="\"$work/leaf.inc\"" \
    -DLIST="$list" -DSTUBS="$stubs" -DROUNDS="${ROUNDS:-30}" -I"$root/include" -I"$root/src/recomp" -I"$sdk/include" \
    "$root/tests/test_vector_leaf.cpp" -o "$work/test"
"$work/test"
