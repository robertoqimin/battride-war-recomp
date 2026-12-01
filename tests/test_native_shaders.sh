#!/usr/bin/env bash
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${PS3RECOMP_DIR:-$root/../ps3recomp}"
command -v glslangValidator >/dev/null || { echo "native shaders: skipped (no glslangValidator)"; exit 0; }
dir="$(mktemp -d /tmp/battride-native.XXXXXX)"
trap 'rm -rf "$dir"' EXIT
mkdir "$dir/ps"
"${CC:-clang}" -std=gnu17 -O1 -w -ffunction-sections -fdata-sections -I"$sdk/include" -I"$sdk/libs/video" -I"$sdk/libs" \
    -I"$sdk/runtime" -I"$root/include" -I"$root/port/graphics" "$root/tests/test_native_shaders.c" -o "$dir/test" \
    -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -lm
"$dir/test" "$dir/ps"
for f in "$dir"/ps/*; do
    glslangValidator -D -V -e main -S "${f##*.}" --target-env vulkan1.0 "$f" -o "$dir/out.spv" > "$dir/log" 2>&1 \
        || { head -20 "$dir/log"; echo "native shaders: $(basename "$f") does not compile"; exit 1; }
done
echo "native shaders: ok"
