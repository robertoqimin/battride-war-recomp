#!/usr/bin/env bash
# Needs the generated sources (src/recomp); skipped without them.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${PS3RECOMP_DIR:-$root/../ps3recomp}"
work="$(mktemp -d /tmp/battride-pair.XXXXXX)"
trap 'rm -rf "$work"' EXIT
python3 - "$root" "$work/lifted_pair.inc" <<'PY' || { [[ $? == 77 ]] && { echo "pair test: skipped (no generated sources)"; exit 0; }; exit 1; }
import re, sys
from pathlib import Path
root, out = Path(sys.argv[1]), Path(sys.argv[2])
chunks = root / 'src/recomp/port_chunks.cmake'
m = re.search(r'PORT_FN_PAIR_TEST "(\w+)"', chunks.read_text()) if chunks.exists() else None
if not m:
    sys.exit(77)
def body(name):
    for f in sorted((root / 'src/recomp').glob('ppu_recomp_*.cpp')):
        s = f.read_text()
        i = s.find('void %s(ppu_context* ctx) {' % name)
        if i >= 0:
            helpers = re.findall(r'^static inline u?int64_t ppc_(?!mul)\w+\(.*?^}\n', s, re.M | re.S)
            return s[i:s.index('\n}', i) + 3], helpers
    sys.exit('%s not found' % name)
pair, helpers = body(m.group(1))
calls = re.findall(r'(func_[0-9A-F]{8})\(ctx\)', pair)
mask, _ = body(calls[0])                     # the first call: the mask test
for name in set(calls[1:]) - {calls[0]}:    # the rest only mark that they were reached
    pair = pair.replace(name + '(ctx)', 'pair_stub(ctx)')
out.write_text(''.join(helpers) + mask + '\n' + pair + '\n#define PAIR_LIFTED ' + m.group(1) + '\n')
PY
[[ -s "$work/lifted_pair.inc" ]] || exit 0
checks=()
if [[ "${SANITIZE:-0}" == 1 ]]; then
    checks+=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
"${CXX:-g++}" -std=c++20 -O1 -fno-strict-aliasing -I"$work" -I"$root/include" -I"$root/src/recomp" -I"$sdk/include" \
    "${checks[@]}" "$root/tests/test_ppu_pair.cpp" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
