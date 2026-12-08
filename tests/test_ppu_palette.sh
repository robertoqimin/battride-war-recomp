#!/usr/bin/env bash
# Needs the generated sources (src/recomp); skipped without them.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${PS3RECOMP_DIR:-$root/../ps3recomp}"
work="$(mktemp -d /tmp/battride-palette.XXXXXX)"
trap 'rm -rf "$work"' EXIT
python3 - "$root" "$work/lifted_palette.inc" <<'PY'
import json, re, sys
from pathlib import Path
root, out = Path(sys.argv[1]), Path(sys.argv[2])
chunks = root / 'src/recomp/port_chunks.cmake'
m = re.search(r'PORT_TITLE_ID "(\w+)"', chunks.read_text()) if chunks.exists() else None
if not m:
    sys.exit(0)
edition = next(e for e in json.loads((root / 'recompile.json').read_text())['editions'] if e['title_id'] == m.group(1))
head, tail = ('loc_%08X:' % int(a, 16) for a in edition['palette_loop'])
for f in sorted((root / 'src/recomp').glob('ppu_recomp_*.cpp')):
    s = f.read_text()
    if head in s and tail in s:
        break
else:
    sys.exit('loop not found')
loop = s[s.index('\n' + head) + 1:s.index('\n' + tail) + 1]
helpers = ''.join(re.findall(r'^static inline u?int64_t ppc_(?!mul)\w+\(.*?^}\n', s, re.M | re.S))
out.write_text(helpers + 'static void lifted_palette(ppu_context* ctx) {\n' + loop + '}\n')
PY
[[ -s "$work/lifted_palette.inc" ]] || { echo "palette test: skipped (no generated sources)"; exit 0; }
"${CXX:-g++}" -std=c++20 -O2 -march=native -ffp-contract=off -fno-strict-aliasing ${SANITIZE:+-fsanitize=address,undefined} \
    -I"$work" -I"$root/include" -I"$root/src/recomp" -I"$sdk/include" "$root/tests/test_ppu_palette.cpp" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
