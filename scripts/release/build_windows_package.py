#!/usr/bin/env python3
"""Assemble the Windows package the launcher runs from (packaging/launcher.py).

The same layout as the AppImage (app/, usr/bin, usr/share/battride), with
Windows tools: 7-Zip, FFmpeg and graphics-probe.exe. Like the AppImage it holds
no game code or assets: the disc manifest has only names, sizes and SHA-256 of
the files the import verifies.

With --bundle the package carries its own MSYS2 UCRT64 subset under
usr/toolchain/ucrt64: the compilers, CMake, Ninja, the SDK's libraries, and one
Python with GTK 4, libadwaita and PyGObject for the launcher and capstone and
pycryptodome for the SDK tools (the only modules of tools/requirements.txt they
import). The packages and every dependency come from the local pacman database.
Without it, usr/toolchain/toolchain.json points at the local installation and at
--python, and the package runs only on the computer that built it.

usage: build_windows_package.py --stage <new dir> --version 0.6.1 --sevenzip-dir <dir with 7z.exe and 7z.dll>
       (--bundle [--ffmpeg-dir <dir>] | --python <python> --ffmpeg-dir <dir with ffmpeg.exe and ffprobe.exe>)
       [--pgo <profiles from scripts/perf/pgo_train.py> ...] [--toolchain C:/msys64/ucrt64] [--sdk ../ps3recomp]

With --pgo the package carries GCC profiles that the player's build applies
(PORT_PGO=use). They fit only the GCC, SDK and EBOOT they were trained with;
one --pgo per edition, matched by its EBOOT.
"""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile

P = Path(__file__).resolve().parents[2]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--stage', type=Path, required=True)
ap.add_argument('--version', required=True, help='release version, e.g. 0.6.1 (package.json says <version>-windows)')
ap.add_argument('--sevenzip-dir', type=Path, required=True)
ap.add_argument('--ffmpeg-dir', type=Path, help='small static FFmpeg from scripts/release/build_ffmpeg.sh (with --bundle: instead of MSYS2\'s)')
ap.add_argument('--python', type=Path, help='Python with the SDK tools\' requirements (without --bundle)')
ap.add_argument('--bundle', action='store_true', help='copy the MSYS2 toolchain, GTK and Python into the package')
ap.add_argument('--pgo', type=Path, action='append',
                help='GCC profiles and profile.json from scripts/perf/pgo_train.py; once per edition')
ap.add_argument('--toolchain', type=Path, default=Path('C:/msys64/ucrt64'))
ap.add_argument('--sdk', type=Path, default=P.parent / 'ps3recomp')
args = ap.parse_args()
if args.bundle == bool(args.python):
    ap.error('give either --bundle or --python')
if args.python and not args.ffmpeg_dir:
    ap.error('--python needs --ffmpeg-dir')
# What the package needs from MSYS2 UCRT64; pacman adds their dependencies.
BUNDLE = ('gcc', 'clang', 'binutils', 'cmake', 'ninja', 'pkgconf', 'SDL2', 'vulkan-headers', 'glslang',
          'spirv-tools', 'python', 'python-capstone', 'python-pycryptodome', 'python-gobject', 'gtk4',
          'libadwaita', 'adwaita-icon-theme') + (() if args.ffmpeg_dir else ('ffmpeg',))
# With --ffmpeg-dir (scripts/release/build_ffmpeg.sh, run in UCRT64) the package takes that small static FFmpeg
# instead of MSYS2's, which pulls x265, aom, SVT-AV1 and the like into the bundle.
# Not needed to build or to show the launcher. Besides the space, the deep ones would put the package's
# longest path past Windows' 260 characters (docs/PLANO0.6.1.md, W1): libclang's and C++'s pb_ds headers, the
# CMake manual, the GObject XML (the typelibs in lib/girepository-1.0 are what PyGObject reads) and the legacy
# icon theme (every icon the launcher names is in Adwaita). Deepest path left: 112 characters below the package.
SKIP_DIRS = ('share/doc/', 'share/man/', 'share/info/', 'share/gtk-doc/', 'share/locale/',
             'include/clang/', 'include/clang-c/', 'share/cmake/Help/', 'share/gir-1.0/', 'share/icons/AdwaitaLegacy/')
SKIP_PATTERN = re.compile(r'^include/c\+\+/[^/]+/ext/pb_ds/|^lib/python3\.\d+/(idlelib|ensurepip|tkinter|turtledemo)/')
# Tcl/Tk come only for Python's tkinter, which nothing imports.
SKIP_PACKAGES = {'tcl', 'tk'}
# Static and import libraries (lib/*.a, lib/*.dll.a) only from the packages the game's build links: the
# runtime and Windows import libraries (crt, GCC's), SDL2, glslang and SPIRV-Tools, and Vulkan's. Every other
# package is there for its DLLs or programs; its .a files would only link new programs against it (clang's
# libclang*.a and LLVM's, 300 MB; librsvg's, 172 MB). About 640 MB of the 833.
LINK_PACKAGES = {'crt', 'headers', 'gcc', 'libgcc', 'libstdc++', 'cc-libs', 'libwinpthread', 'winpthreads', 'zlib',
                 'SDL2', 'glslang', 'spirv-tools', 'vulkan-headers', 'vulkan-loader', 'windows-default-manifest'}
# Programs that come with a needed package and that nothing runs: the launcher, the importer, generate.py and the
# build call python, cmake, ninja, the compilers and binutils; the package's own build runs GTK's cache tools.
# The build runs clang for C and g++ for C++ (packaging/importer.py), and clang links with binutils' ld: so no
# other clang tool, no prefixed or second name of the GCC drivers, no gcov, and no cc1 (GCC's C) or lto1 (no
# -flto). libclang.dll is clang's C API, which no program here imports. Header files only from LINK_PACKAGES,
# and none of the Windows umbrella import libraries (onecore, windowsapp...), which the build never names.
# x86_64-w64-mingw32/bin holds second copies of binutils' programs: GCC falls back to the ones in bin/, which the
# build's PATH starts with. GStreamer's plugins would only play media, which the launcher never does.
SKIP_BIN = re.compile(r'^bin/(ctest|cpack|cstool|rsvg-convert|sqlite3|sqlite3_analyzer|sqldiff|dbhash|show(db|journal|'
                      r'stat4|wal)|gst-[a-z-]+-1\.0|gtk4-(demo|demo-application|widget-factory|node-editor|'
                      r'print-editor|rendernode-tool|image-tool|path-tool|builder-tool)|clang-[a-z-]+|clang\+\+|'
                      r'x86_64-w64-mingw32-(c\+\+|cc|g\+\+|gcc|gcc-[0-9.]+)|c\+\+|cc|gcov(-dump|-tool)?)\.exe$|'
                      r'^bin/(sqlite3_analyzer\.sh|git-clang-format(\.bat)?|libclang\.dll)$|'
                      r'^lib/gcc/x86_64-w64-mingw32/[^/]+/(cc1|lto1)\.exe$|'
                      r'^lib/lib(onecore|onecoreuap|windowsapp|windowscoreheadless|mincore|nanosrv|wsmsvc)[a-z0-9_]*\.a$|'
                      r'^share/vulkan/registry/|^(lib|share)/terminfo/|^x86_64-w64-mingw32/bin/|^lib/gstreamer-1\.0/')
S = args.stage.resolve()
if S.exists():
    raise SystemExit('Choose a new stage directory; existing files are preserved.')
tools = args.toolchain.resolve() / 'bin'
for exe in ('gcc.exe', 'clang.exe', 'g++.exe', 'cmake.exe', 'ninja.exe', 'objdump.exe', 'python.exe'):
    if not (tools / exe).is_file():
        raise SystemExit('MSYS2 UCRT64 tool missing: ' + str(tools / exe))
spec = json.loads((P / 'recompile.json').read_text())
# The base edition (BLJS10220): its disc list ships whole, the others as deltas;
# the shipped profiles are trained on it (docs/PLANO0.6.1.md, E4).
edition = spec['editions'][0]


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for block in iter(lambda: f.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def copy(a, b):
    b.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(a, b)


# The launcher and the port's public sources, exactly PUBLIC_FILES.txt.
for n in ('launcher.py', 'importer.py'):
    copy(P / 'packaging' / n, S / 'app' / n)
copy(P / 'CREDITS.md', S / 'app/CREDITS.md')
# The launcher window's icon (launcher.py adds usr/share/icons to GTK's icon theme on Windows).
copy(P / 'packaging/battride-recomp.svg', S / 'usr/share/icons/hicolor/scalable/apps/battride-recomp.svg')
for n in (P / 'PUBLIC_FILES.txt').read_text().split():
    copy(P / n, S / 'usr/share/battride/port' / n)

# The pinned SDK with the port's patches, as a git export (no .git; generate.py reads the stamp).
print('Exporting the pinned ps3recomp SDK...', flush=True)
archive = subprocess.check_output(['git', '-C', str(args.sdk), '-c', 'core.autocrlf=false', 'archive',
                                   spec['sdk_commit']])
sdk = S / 'usr/share/battride/ps3recomp'
sdk.mkdir(parents=True)
with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
    tar.extractall(sdk, filter='data')
(sdk / '.ps3recomp-commit').write_text(spec['sdk_commit'] + '\n')
for patch in sorted((P / 'patches/ps3recomp').glob('*.patch')):
    # core.autocrlf=false: Git for Windows would otherwise write the patched files with CRLF.
    subprocess.run(['git', '-c', 'core.autocrlf=false', 'apply', str(patch)], cwd=sdk, check=True,
                   env={**os.environ, 'GIT_CEILING_DIRECTORIES': str(sdk.parent)})

# 7-Zip, FFmpeg, and the Vulkan/window check with the SDL2 DLLs it needs.
for n in ('7z.exe', '7z.dll'):
    copy(args.sevenzip_dir / n, S / 'usr/bin' / n)
copy(args.sevenzip_dir / 'License.txt', S / 'usr/share/licenses/7zip/License.txt')
if args.ffmpeg_dir:
    for n in ('ffmpeg.exe', 'ffprobe.exe'):
        copy(args.ffmpeg_dir / n, S / 'usr/bin' / n)
    for n in ('LICENSE', 'BUILDINFO', 'configure.log'):     # from scripts/release/build_ffmpeg.sh
        if (args.ffmpeg_dir / n).exists():
            copy(args.ffmpeg_dir / n, S / 'usr/share/licenses/ffmpeg' / n)
env = {**os.environ, 'PATH': os.pathsep.join([str(tools), os.environ.get('PATH', '')])}
subprocess.run([str(tools / 'gcc.exe'), '-O2', '-msse4.1', '-DSDL_MAIN_HANDLED', str(P / 'packaging/graphics_probe.c'),
                '-I' + str(args.toolchain / 'include/SDL2'), '-o', str(S / 'usr/bin/graphics-probe.exe'),
                '-lSDL2', '-lvulkan-1'], check=True, env=env)
found, todo = set(), [S / 'usr/bin/graphics-probe.exe']
while todo:
    text = subprocess.run([str(tools / 'objdump.exe'), '-p', str(todo.pop())], capture_output=True, text=True,
                          env=env).stdout
    for line in text.splitlines():
        name = line.split('DLL Name: ', 1)[1].strip() if 'DLL Name: ' in line else ''
        if name and name.lower() not in found and (tools / name).is_file() and not name.lower().startswith('vulkan-1'):
            found.add(name.lower())
            copy(tools / name, S / 'usr/bin' / name)
            todo.append(tools / name)

(S / 'usr/toolchain').mkdir(parents=True)
if args.bundle:
    # Every file of the packages and of their dependencies, at the same place
    # below usr/toolchain/ucrt64 as below the MSYS2 ucrt64 directory.
    pacman = Path(args.toolchain).resolve().parent / 'usr/bin/pacman.exe'
    msys_root = Path(args.toolchain).resolve().parent
    todo, seen, packages = ['mingw-w64-ucrt-x86_64-' + n for n in BUNDLE], set(), set()
    while todo:
        name = todo.pop()
        if name in seen:
            continue
        seen.add(name)
        info = subprocess.run([str(pacman), '-Qi', name], capture_output=True, text=True, check=True).stdout
        # A dependency may name what a package provides (fc-libs is fontconfig's): keep the package.
        packages.add(next(l.split(':', 1)[1].strip() for l in info.splitlines() if l.startswith('Name')))
        depends = next((l.split(':', 1)[1] for l in info.splitlines() if l.startswith('Depends On')), '')
        for dep in depends.split():
            dep = dep.split('>')[0].split('<')[0].split('=')[0]
            if dep.startswith('mingw-w64-ucrt-x86_64-') and dep not in seen:
                todo.append(dep)
    copied, size, left_out = 0, 0, 0
    for name in sorted(packages):
        listing = subprocess.run([str(pacman), '-Ql', name], capture_output=True, text=True, check=True).stdout
        links = name[len('mingw-w64-ucrt-x86_64-'):] in LINK_PACKAGES
        for line in listing.splitlines():
            rel = line.split(' ', 1)[1].lstrip('/')
            if not rel.startswith('ucrt64/') or rel.endswith('/'):
                continue
            inside = rel[len('ucrt64/'):]
            if (inside.startswith(SKIP_DIRS) or SKIP_PATTERN.match(inside) or '/__pycache__/' in inside
                    or '/site-packages/' not in inside and '/test/' in inside):
                continue
            if (SKIP_BIN.match(inside) or name[len('mingw-w64-ucrt-x86_64-'):] in SKIP_PACKAGES
                    or not links and inside.startswith('lib/') and inside.endswith('.a')
                    and not inside.startswith('lib/clang/') or not links and inside.startswith('include/')):
                left_out += (msys_root / rel).stat().st_size if (msys_root / rel).is_file() else 0
                continue
            src = msys_root / rel
            if src.is_file():
                copy(src, S / 'usr/toolchain/ucrt64' / inside)
                copied += 1
                size += src.stat().st_size
    # The caches pacman's install hooks generate, which no package lists: GTK's
    # file chooser aborts without the compiled GSettings schemas.
    u = S / 'usr/toolchain/ucrt64'
    hook_env = {**os.environ, 'PATH': os.pathsep.join([str(u / 'bin'), os.environ.get('PATH', '')])}
    for cmd in (['glib-compile-schemas', u / 'share/glib-2.0/schemas'],
                ['gdk-pixbuf-query-loaders', '--update-cache'],
                ['gtk4-update-icon-cache', '-q', '-f', '-t', u / 'share/icons/Adwaita'],
                ['gtk4-update-icon-cache', '-q', '-f', '-t', u / 'share/icons/hicolor'],
                ['update-mime-database', u / 'share/mime']):
        subprocess.run([str(u / 'bin' / (cmd[0] + '.exe')), *map(str, cmd[1:])], check=True, env=hook_env)
    # Name, version and source package of each, for scripts/release/collect_windows_sources.py.
    listed = []
    for name in sorted(packages):
        desc = next((msys_root / 'var/lib/pacman/local').glob(name + '-[0-9]*/desc'), None)
        fields = dict(re.findall(r'%([A-Z]+)%\n([^\n]*)', desc.read_text(encoding='utf-8'))) if desc else {}
        if fields.get('NAME') != name:
            raise SystemExit('pacman database entry not found for ' + name)
        listed.append({'name': name, 'version': fields['VERSION'], 'base': fields.get('BASE', name),
                       'license': fields.get('LICENSE', '')})
    (S / 'usr/toolchain/packages.json').write_text(json.dumps(listed, indent=1) + '\n')
    print('Toolchain: %d MSYS2 packages, %d files, %.0f MB (%.0f MB of libraries and programs left out)'
          % (len(packages), copied, size / 1e6, left_out / 1e6), flush=True)
    toolchain = {'bin': 'ucrt64/bin', 'python': 'ucrt64/bin/python.exe'}
else:
    # This computer's MSYS2 and the given Python.
    toolchain = {'bin': str(tools), 'python': str(args.python.resolve())}
(S / 'usr/toolchain/toolchain.json').write_text(json.dumps(toolchain, indent=2) + '\n')

pgo = False
gcc = subprocess.check_output([str(tools / 'g++.exe'), '-dumpfullversion'], text=True).strip()
for src in args.pgo or []:
    info = json.loads((src / 'profile.json').read_text())
    # One set per edition, matched by the EBOOT it was trained on: the base edition's in
    # usr/share/battride/pgo, another's in pgo-<title id> (importer.Package.profiles; E4).
    trained_on = next((e for e in spec['editions'] if e['eboot_sha256'] == info['eboot_sha256']), None)
    if trained_on is None:
        raise SystemExit('The profiles in %s were trained on an EBOOT no edition has.' % src)
    if (info['gcc'], info['sdk_commit']) != (gcc, spec['sdk_commit']):
        raise SystemExit('The profiles in %s were trained with GCC %s, SDK %s; this build uses GCC %s, SDK %s.'
                         % (src, info['gcc'], info['sdk_commit'], gcc, spec['sdk_commit']))
    dest = S / 'usr/share/battride' / ('pgo' if trained_on is edition else 'pgo-' + trained_on['title_id'])
    if dest.exists():
        raise SystemExit('Two --pgo sets for %s' % trained_on['title_id'])
    files = sorted(src.rglob('*.gcda'))
    if len(files) != info['files']:
        raise SystemExit('profile.json lists %d profiles, found %d' % (info['files'], len(files)))
    # As in build_appimage.py: SDK sources keep the training SDK path in their
    # names (C:/x/ps3recomp as C_#x#ps3recomp); ship them under a neutral one,
    # which the importer renames to the player's SDK copy.
    trained = info.get('sdk_dir', '').replace(':', '_').replace('/', '#')
    neutral = '/ps3recomp'
    for f in files:
        name = f.relative_to(src).as_posix()
        if '/' in name:
            raise SystemExit('Profile below a directory (trained before the CMake prefix fix?): ' + name)
        if trained:
            name = name.replace(trained, neutral.replace('/', '#'))
        copy(f, dest / name)
    (dest / 'profile.json').write_text(json.dumps(dict(info, sdk_dir=neutral), indent=2) + '\n')
    if any('Users#' in n.name for n in dest.iterdir()):
        raise SystemExit('A profile name still carries a user directory.')
    pgo = True

# What the import verifies on the player's disc: names, sizes and SHA-256 only.
manifest = {}
for p in sorted((P / 'game/PS3_GAME').rglob('*')):
    if p.is_file() and p.suffix.lower() != '.elf':
        manifest[p.relative_to(P / 'game').as_posix()] = {'size': p.stat().st_size, 'sha256': sha(p)}
p = P / 'game/PS3_DISC.SFB'
if p.exists():
    manifest['PS3_DISC.SFB'] = {'size': p.stat().st_size, 'sha256': sha(p)}
(S / 'app/disc-manifest.json').write_text(json.dumps(manifest, separators=(',', ':')))
# The other editions' discs, as deltas against this one (packaging/discs, made by
# scripts/release/disc_delta.py); the importer rebuilds their full lists (importer.apply_delta).
editions = [{'title_id': e['title_id'], 'name': e['name'], 'elf_sha256': e['eboot_sha256']} for e in spec['editions']]
base_sha256 = hashlib.sha256(json.dumps(manifest, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
(S / 'app/discs').mkdir(exist_ok=True)
for e in editions[1:]:
    delta = P / 'packaging/discs' / (e['title_id'] + '.json')
    if json.loads(delta.read_text())['base_sha256'] != base_sha256:
        raise SystemExit('%s was made from another %s disc list; run scripts/release/disc_delta.py again.'
                         % (delta, editions[0]['title_id']))
    shutil.copy2(delta, S / 'app/discs' / delta.name)
    e['delta'] = 'discs/' + delta.name
meta = {'version': args.version + '-windows', 'cpu': 'built on the player computer, -march=native',
        'elf_sha256': edition['eboot_sha256'], 'sdk_commit': spec['sdk_commit'],
        'rpcs3': json.loads((P / 'packaging/windows/rpcs3-windows.json').read_text()),
        'codecs': {p.name: sha(p) for p in (P / 'firmware/dev_flash/sys/external').glob('*.pic')},
        'game_libs': [], 'sevenzip_sha256': sha(S / 'usr/bin/7z.exe'), 'pgo': pgo, 'editions': editions}
(S / 'app/package.json').write_text(json.dumps(meta, indent=2))
for n in ('LICENSE', 'THIRD_PARTY_NOTICES.md'):
    copy(P / n, S / 'usr/share/licenses/port' / n)

# Start the launcher with the toolchain's Python and GTK, without a console window. Opened from inside the
# zip (Explorer copies just the .cmd to a temporary folder), Python and the launcher are not beside it: say
# so in a message box instead of failing without a word (docs/PLANO0.6.1.md, W1).
bindir = '%~dp0usr\\toolchain\\ucrt64\\bin' if args.bundle else str(tools)
(S / 'BattrideWarRecomp.cmd').write_bytes((
    '@echo off\r\n'
    'if not exist "{0}\\pythonw.exe" goto notextracted\r\n'
    'if not exist "%~dp0app\\launcher.py" goto notextracted\r\n'
    'set "PORT_APPDIR=%~dp0."\r\n'
    'set "PATH={0};%~dp0usr\\bin;%PATH%"\r\n'
    'start "" "{0}\\pythonw.exe" "%~dp0app\\launcher.py" %*\r\n'
    'exit /b 0\r\n'
    ':notextracted\r\n'
    'powershell -NoProfile -WindowStyle Hidden -Command "Add-Type -AssemblyName PresentationFramework; '
    '[System.Windows.MessageBox]::Show(\'Extract the whole zip first (right-click it, Extract All, or use 7-Zip), '
    'then open BattrideWarRecomp.cmd in the extracted folder. It cannot run from inside the zip.\', '
    '\'Battride War Recomp\') | Out-Null"\r\n'
    'exit /b 1\r\n').format(bindir).encode())
print('Package:', S, '(%d disc files in the manifest)' % len(manifest))
