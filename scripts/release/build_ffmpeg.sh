#!/usr/bin/env bash
# Build the small, static FFmpeg the packages ship for the game's movies (docs/PLANO0.6.1.md, S1).
#
#   scripts/release/build_ffmpeg.sh <ffmpeg-X.Y.Z.tar.xz> <output folder> [jobs]
#
# The port runs FFmpeg only for video (port/audio/sail_decoder.hpp): ffprobe -f mpeg to read the
# size and rate, and ffmpeg -f mpeg ... -pix_fmt <rgba|argb|uyvy422|yuyv422> -f rawvideo pipe:1.
# The disc's one movie is H.264 in MPEG-PS. So: the mpegps demuxer (and the raw h264 one, which it
# probes the private stream with: without it the stream's codec stays unknown), the h264 parser and decoder,
# swscale and the filters ffmpeg inserts for -pix_fmt, the rawvideo muxer, and the file and pipe
# protocols. LGPL (no --enable-gpl), static, so the binaries need only the C library.
#
# Run it where the package is built (the Ubuntu 22.04 image for the AppImage, MSYS2 UCRT64 for
# Windows). Take the tarball from https://ffmpeg.org/releases/ and check its signature first.
# Without nasm the decoder has no x86 assembly (slower, still well above the movie's 30 fps).
set -euo pipefail
src=$(realpath "$1"); out=$(realpath -m "$2"); jobs=${3:-2}
[ -e "$out" ] && { echo "$out exists; choose a new folder" >&2; exit 1; }
work=$(mktemp -d); trap 'rm -rf -- "$work"' EXIT
tar -xf "$src" -C "$work"
cd "$work"/ffmpeg-*
asm=--disable-x86asm
nasm -v >/dev/null 2>&1 && asm=           # installed and allowed to run (Smart App Control may block it)
# On MSYS2 configure is told it cross-compiles, so it never runs the test programs it builds:
# Smart App Control (Windows 11, enforcing) blocks every freshly built unsigned .exe, and
# configure then fails with "C compiler test failed". Nothing below runs ffmpeg.exe either.
cross=
[ -n "${MSYSTEM:-}" ] && cross="--enable-cross-compile --arch=x86_64 --target-os=mingw32"
./configure --prefix="$work/install" --disable-everything --disable-autodetect --disable-doc --disable-debug \
    --disable-shared --enable-static --disable-network --disable-avdevice --disable-swresample \
    --enable-ffmpeg --enable-ffprobe --disable-ffplay $asm $cross \
    --enable-protocol=file,pipe --enable-demuxer=mpegps,h264 --enable-parser=h264 --enable-decoder=h264 \
    --enable-muxer=rawvideo --enable-encoder=rawvideo --enable-swscale \
    --enable-filter=scale,format,null,buffer,buffersink \
    --extra-ldflags=-static-libgcc > "$work/configure.log" || { tail -20 ffbuild/config.log >&2; exit 1; }
bin2c=
if [ -n "$cross" ]; then
    # The build embeds fftools/resources with its own ffbuild/bin2c.exe, which Smart App Control blocks
    # too: the same output (ffbuild/bin2c.c) from the Python that MSYS2 already runs.
    cat > "$work/bin2c.py" <<'EOF'
import sys
data = open(sys.argv[1], 'rb').read()
with open(sys.argv[2], 'w', newline='\n') as out:
    out.write('const unsigned char ff_%s_data[] = { ' % sys.argv[3] + ''.join('0x%02x, ' % b for b in data) + '0x00 };\n')
    out.write('const unsigned int ff_%s_len = %u;\n' % (sys.argv[3], len(data)))
EOF
    bin2c="BIN2C=python $work/bin2c.py"
fi
make -j"$jobs" ${bin2c:+"$bin2c"} > "$work/make.log"
mkdir -p "$out"
exe=; [ -e ffmpeg.exe ] && exe=.exe          # MSYS2
for b in ffmpeg ffprobe; do cp "$b$exe" "$out/"; strip "$out/$b$exe"; done
cp COPYING.LGPLv2.1 "$out/LICENSE"
cp "$work/configure.log" "$out/"
# The configure line from config.h rather than from ffmpeg -buildconf, which would run the binary.
{ echo "source $(basename "$src") $(sha256sum "$src" | cut -d' ' -f1)"
  echo "version $(cat VERSION 2>/dev/null || cat RELEASE)"
  sed -n 's/^#define FFMPEG_CONFIGURATION "\(.*\)"$/configuration: \1/p' config.h; } > "$out/BUILDINFO"
echo "built FFmpeg $(cat VERSION 2>/dev/null || cat RELEASE) -> $out"
