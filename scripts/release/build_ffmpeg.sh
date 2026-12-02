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
command -v nasm >/dev/null && asm=
./configure --prefix="$work/install" --disable-everything --disable-autodetect --disable-doc --disable-debug \
    --disable-shared --enable-static --disable-network --disable-avdevice --disable-swresample \
    --enable-ffmpeg --enable-ffprobe --disable-ffplay $asm \
    --enable-protocol=file,pipe --enable-demuxer=mpegps,h264 --enable-parser=h264 --enable-decoder=h264 \
    --enable-muxer=rawvideo --enable-encoder=rawvideo --enable-swscale \
    --enable-filter=scale,format,null,buffer,buffersink \
    --extra-ldflags=-static-libgcc > "$work/configure.log"
make -j"$jobs" > "$work/make.log"
mkdir -p "$out"
exe=; [ -e ffmpeg.exe ] && exe=.exe          # MSYS2
for b in ffmpeg ffprobe; do cp "$b$exe" "$out/"; strip "$out/$b$exe"; done
cp COPYING.LGPLv2.1 "$out/LICENSE"
cp "$work/configure.log" "$out/"
{ echo "source $(basename "$src") $(sha256sum "$src" | cut -d' ' -f1)"; "./ffmpeg$exe" -hide_banner -buildconf; } > "$out/BUILDINFO"
echo "built $("./ffmpeg$exe" -version | head -1) -> $out"
