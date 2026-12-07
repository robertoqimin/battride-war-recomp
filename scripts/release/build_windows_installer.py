#!/usr/bin/env python3
"""Build the Windows installer from a package stage (docs/ROADMAP.md, "Windows installer").

    scripts/release/build_windows_installer.py --stage <stage> --version 0.6.1 --out <folder> [--iscc ISCC.exe]

The stage is the one scripts/release/build_windows_package.py made (and the zip is made from), so
the player builds the same game either way. This fills in packaging/windows/installer.iss, checks
that the stage's longest path fits below the deepest folder the installer accepts, runs Inno
Setup's ISCC.exe (6.x; winget install JRSoftware.InnoSetup) and writes the .exe with its .sha256.
"""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

P = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(P / 'packaging'))
from importer import WINDOWS_PACKAGE_PATH_MAX  # noqa: E402

MAX_PATH = 259
ICON = P / 'packaging/windows/battride-recomp.ico'   # scripts/release/make_windows_icon.py
HIDDEN = 0x2   # FILE_ATTRIBUTE_HIDDEN


def unhide(stage):
    """ISCC leaves hidden files out of a wildcard Source, without a word: a stage on a
    WinBtrfs drive (or copied from one) marks every dotfile hidden, and the installer
    then lacked usr/share/battride/port/.gitignore. Clear the attribute first."""
    names = []
    for p in stage.rglob('*'):
        attrs = getattr(p.stat(), 'st_file_attributes', 0)
        if p.is_file() and attrs & HIDDEN:
            import ctypes
            if not ctypes.windll.kernel32.SetFileAttributesW(str(p), attrs & ~HIDDEN):
                raise SystemExit('Cannot clear the hidden attribute of %s' % p)
            names.append(p.relative_to(stage).as_posix())
    if names:
        print('Cleared the hidden attribute of %d files: %s' % (len(names), ', '.join(names[:5])))


def find_iscc():
    for c in (shutil.which('ISCC.exe'), shutil.which('iscc'),
              Path.home() / 'AppData/Local/Programs/Inno Setup 6/ISCC.exe',
              Path('C:/Program Files (x86)/Inno Setup 6/ISCC.exe'), Path('C:/Program Files/Inno Setup 6/ISCC.exe')):
        if c and Path(c).is_file():
            return Path(c)
    raise SystemExit('ISCC.exe not found: install Inno Setup 6 or pass --iscc')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--stage', type=Path, required=True)
    ap.add_argument('--version', required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--iscc', type=Path)
    args = ap.parse_args()
    stage = args.stage.resolve()
    for need in ('BattrideWarRecomp.cmd', 'app/package.json', 'app/launcher.py', 'usr/share/licenses/port/LICENSE'):
        if not (stage / need).is_file():
            raise SystemExit('%s is not a package stage: %s is missing' % (stage, need))
    longest = max((p for p in stage.rglob('*') if p.is_file()), key=lambda p: len(p.relative_to(stage).as_posix()))
    depth = len(longest.relative_to(stage).as_posix())
    if WINDOWS_PACKAGE_PATH_MAX + 1 + depth > MAX_PATH:
        raise SystemExit('%s is %d characters below the package: in a folder of %d it passes %d; cut the stage '
                         '(scripts/release/long_paths.py)' % (longest, depth, WINDOWS_PACKAGE_PATH_MAX, MAX_PATH))
    if not ICON.is_file():
        raise SystemExit('%s is missing: run scripts/release/make_windows_icon.py' % ICON)
    out = args.out.resolve()
    exe = out / ('BattrideWarRecomp-v%s-windows-setup.exe' % args.version)
    if exe.exists():
        raise SystemExit('%s exists; choose another --out' % exe)
    out.mkdir(parents=True, exist_ok=True)
    if os.name == 'nt':
        unhide(stage)
    script =(P / 'packaging/windows/installer.iss').read_text()
    script = (script.replace('@VERSION@', args.version).replace('@STAGE@', str(stage))
              .replace('@MAXPATH@', str(WINDOWS_PACKAGE_PATH_MAX)).replace('@ICON@', str(ICON)))
    with tempfile.TemporaryDirectory() as tmp:
        iss = Path(tmp) / 'installer.iss'
        iss.write_text(script, encoding='utf-8-sig')       # ISCC reads UTF-8 with a BOM
        subprocess.run([str(args.iscc or find_iscc()), '/Q', '/O' + str(out), str(iss)], check=True)
    h = hashlib.sha256()
    with exe.open('rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    (out / (exe.name + '.sha256')).write_text('%s  %s\n' % (h.hexdigest(), exe.name))
    print('Installer: %s (%.0f MB; longest path %d characters below the package)'
          % (exe, exe.stat().st_size / 1e6, depth))


if __name__ == '__main__':
    main()
