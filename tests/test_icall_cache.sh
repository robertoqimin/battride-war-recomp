#!/usr/bin/env bash
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
work="$(mktemp -d /tmp/battride-icall.XXXXXX)"
trap 'rm -rf "$work"' EXIT
"${CXX:-g++}" -std=c++20 -O2 -pthread ${SANITIZE:+-fsanitize=thread} -I"$root/include" "$root/tests/test_icall_cache.cpp" -o "$work/test"
"$work/test"
