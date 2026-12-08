#!/usr/bin/env bash
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${PS3RECOMP_DIR:-$root/../ps3recomp}"
work="$(mktemp -d /tmp/battride-lookup.XXXXXX)"
trap 'rm -rf "$work"' EXIT
checks=()
if [[ "${SANITIZE:-0}" == 1 ]]; then
    checks+=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
"${CXX:-g++}" -std=c++20 -O2 -fno-strict-aliasing -I"$root/include" -I"$root/src/recomp" -I"$sdk/include" \
    "${checks[@]}" "$root/tests/test_ppu_lookup.cpp" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
