#!/usr/bin/env python3
"""Make packaging/windows/battride-recomp.ico from packaging/battride-recomp.svg.

    scripts/release/make_windows_icon.py [--rsvg rsvg-convert]

The Windows installer, its shortcuts and its entry in "Installed apps" use the .ico;
the AppImage uses the SVG itself. Each size is drawn from the SVG by rsvg-convert
(librsvg; in MSYS2 UCRT64 and in the Windows package's toolchain) and stored as PNG,
which Windows reads in icons since Vista. The .ico is committed, so a release build
does not need rsvg-convert; run this again only when the SVG changes.
"""
import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

P = Path(__file__).resolve().parents[2]
SVG = P / 'packaging/battride-recomp.svg'
ICO = P / 'packaging/windows/battride-recomp.ico'
SIZES = (16, 20, 24, 32, 40, 48, 64, 128, 256)


def ico(pngs):
    """An ICO file holding each (size, PNG bytes) entry as is."""
    head = struct.pack('<HHH', 0, 1, len(pngs))
    offset = 6 + 16 * len(pngs)
    entries, data = b'', b''
    for size, png in pngs:
        side = 0 if size >= 256 else size          # 0 means 256 in the directory
        entries += struct.pack('<BBBBHHII', side, side, 0, 0, 1, 32, len(png), offset + len(data))
        data += png
    return head + entries + data


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--rsvg', default=shutil.which('rsvg-convert') or 'rsvg-convert')
    args = ap.parse_args()
    pngs = []
    with tempfile.TemporaryDirectory() as tmp:
        for size in SIZES:
            out = Path(tmp) / ('%d.png' % size)
            subprocess.run([args.rsvg, '-w', str(size), '-h', str(size), '-o', str(out), str(SVG)], check=True)
            png = out.read_bytes()
            if png[:8] != b'\x89PNG\r\n\x1a\n' or struct.unpack('>II', png[16:24]) != (size, size):
                raise SystemExit('rsvg-convert did not draw a %d x %d PNG' % (size, size))
            pngs.append((size, png))
    ICO.write_bytes(ico(pngs))
    print('%s: %d sizes, %d bytes' % (ICO.relative_to(P), len(pngs), ICO.stat().st_size))


if __name__ == '__main__':
    main()
