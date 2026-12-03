"""Local, transactional import of a supported user-supplied PS3 disc."""
import hashlib
import json
import os
import re
from pathlib import Path, PurePosixPath
import shutil
import signal
import ssl
import subprocess
import threading
import time
import urllib.error
import urllib.request
import uuid

WINDOWS = os.name == 'nt'
EXE = '.exe' if WINDOWS else ''
# Windows paths stop at 260 characters unless long paths are enabled system-wide,
# and the build nests about 155 more below the data folder (the SPU generator's
# stage directories carry a 64-character hash).
WINDOWS_DATA_PATH_MAX = 100
WINDOWS_PACKAGE_PATH_MAX = 130


def scratch_name(prefix):
    """A temporary directory name: short on Windows, where every character counts."""
    return prefix + (uuid.uuid4().hex[:8] if WINDOWS else uuid.uuid4().hex)


def check_data_path(data):
    if WINDOWS and len(str(data)) > WINDOWS_DATA_PATH_MAX:
        raise ImportError('The data folder path is too long for Windows (%d characters, at most %d): choose a '
                          'shorter one, for example C:\\Games\\Battride.' % (len(str(data)), WINDOWS_DATA_PATH_MAX))


def ascii_path(path):
    """path when it has only ASCII characters, else (Windows) an ASCII junction to it; None if neither.

    MSYS2's binutils (ar, ld) read the response files CMake writes in the ANSI code page, while the
    paths in them are UTF-8: a package or data folder below "C:\\Users\\João" broke the build at the
    first archive. 8.3 short names do not help, CMake turns them back into the long ones. A junction
    has a name of its own: %ProgramData%\\BattrideWarRecomp\\<hash of the path>, made without
    administrator rights and reused; removing it later leaves the folder it points to alone."""
    text = str(path)
    if text.isascii():
        return Path(text)
    if not WINDOWS:
        return None
    # One spelling per folder: MSYS2's Python joins paths with '/' when MSYSTEM is set (a launcher
    # started from an MSYS2 shell) and with '\' otherwise, and another hash would be another link,
    # other paths in the build directory and a full rebuild.
    def spelling(p):
        return p.removeprefix('\\\\?\\').replace('/', '\\').casefold()
    text = text.replace('/', '\\')
    base = Path(os.environ.get('ProgramData') or 'C:\\ProgramData') / 'BattrideWarRecomp'
    if not str(base).isascii():
        return None
    link = base / hashlib.sha256(spelling(text).encode()).hexdigest()[:12]
    try:
        if os.path.isjunction(link):
            if spelling(os.readlink(link)) == spelling(text):
                return link
            os.rmdir(link)                  # a junction to another folder: only the link goes
        base.mkdir(parents=True, exist_ok=True)
        import _winapi
        _winapi.CreateJunction(text, str(link))
    except OSError:
        return None
    return link


def build_path_key(path):
    """path as the build directory records it, one spelling per folder (separators and case on Windows)."""
    text = os.path.abspath(str(path))
    return text.replace('/', '\\').casefold() if WINDOWS else text


class ImportError(RuntimeError):
    pass


def digest(path):
    with Path(path).open('rb') as stream:
        value = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(chunk)
        return value.hexdigest()


# Where distributions keep the CA bundle; the bundled Python looks in Ubuntu's place.
CA_BUNDLES = ('/etc/ssl/certs/ca-certificates.crt', '/etc/pki/tls/certs/ca-bundle.crt',
              '/etc/ssl/ca-bundle.pem', '/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem', '/etc/ssl/cert.pem')


def download(url, dest, expected_sha256, expected_size, cancelled, status=lambda _: None):
    """Fetch url over verified TLS into dest; the SHA-256 must match."""
    cafile = os.environ.get('SSL_CERT_FILE') or next((c for c in CA_BUNDLES if Path(c).is_file()), None)
    context = ssl.create_default_context(cafile=cafile)
    value, done, shown = hashlib.sha256(), 0, 0.0
    try:
        with urllib.request.urlopen(url, context=context, timeout=60) as response, dest.open('wb') as out:
            while True:
                if cancelled.is_set():
                    raise ImportError('Operation cancelled')
                block = response.read(1024 * 1024)
                if not block:
                    break
                out.write(block)
                value.update(block)
                done += len(block)
                if time.monotonic() - shown > 1:
                    shown = time.monotonic()
                    status('Downloading the official RPCS3 build: %d / %d MB' % (done >> 20, expected_size >> 20))
    except (OSError, urllib.error.URLError) as e:
        raise ImportError('Could not download RPCS3 from GitHub (%s). Check the internet connection, or start '
                          'with --rpcs3 /path/to/%s.' % (e, url.rsplit('/', 1)[-1]))
    if done != expected_size or value.hexdigest() != expected_sha256:
        dest.unlink()
        raise ImportError('The downloaded RPCS3 file does not match the expected build; it was deleted.')


# Bump when the local build recipe changes, so existing runners are rebuilt:
# the configure options or steps in build_runner(), or what build_identity() records.
BUILD_RECIPE = 5
# The files of the port tree the game build reads (CMake, generate.py and the
# sources they compile), as paths relative to the tree; a trailing '/' takes a
# whole directory. Only these decide whether the game is rebuilt: docs, tests,
# the launcher and the package version do not. tests/test_importer.py checks
# that every file CMakeLists.txt and generate.py name is covered.
BUILD_INPUTS = ('CMakeLists.txt', 'recompile.json', 'app.rc', 'include/', 'port/', 'shaders/', 'third_party/',
                'scripts/build/', 'patches/ps3recomp/', 'packaging/linux/glslang-compat/')


def is_build_input(name):
    """name: a path relative to the port tree, with '/' separators."""
    return any(name.startswith(i) if i.endswith('/') else name == i for i in BUILD_INPUTS)


def tree_sha256(root, names):
    """SHA-256 over the given files below root (relative names and contents), in a stable order."""
    h = hashlib.sha256()
    for name in sorted(names):
        h.update(name.encode() + b'\0' + (root / name).read_bytes() + b'\0')
    return h.hexdigest()


def sync_tree(source, dest, keep=()):
    """Make dest a copy of source, rewriting only the files whose content differs.

    Ninja rebuilds what is newer than its outputs. A file copied with its packaged
    time could be older than objects built earlier and be skipped although it changed,
    and a file rewritten with the same content would be recompiled for nothing; so
    changed files get the current time and unchanged ones keep theirs. Files dest
    has and source does not are removed, except below the relative paths in keep."""
    source, dest = Path(source), Path(dest)
    wanted = set()
    for f in source.rglob('*'):
        if not f.is_file():
            continue
        name = f.relative_to(source).as_posix()
        wanted.add(name)
        target = dest / name
        data = f.read_bytes()
        if target.is_file() and not target.is_symlink() and target.read_bytes() == data:
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.is_symlink() or target.exists():
            target.unlink()
        target.write_bytes(data)
        shutil.copymode(f, target)
    for f in sorted(dest.rglob('*'), reverse=True) if dest.is_dir() else ():
        name = f.relative_to(dest).as_posix()
        if any(name == k or name.startswith(k + '/') for k in keep):
            continue
        if f.is_file() or f.is_symlink():
            if name not in wanted:
                f.unlink()
        elif f.is_dir() and not any(f.iterdir()):
            f.rmdir()


# Run as `python -c UTF8_CONSOLE <program> <args>`: switches the (hidden) console to UTF-8, then runs
# the program in it (build_runner's CMake configure on Windows).
UTF8_CONSOLE = ('import ctypes, subprocess, sys; k = ctypes.windll.kernel32; k.SetConsoleCP(65001); '
                'k.SetConsoleOutputCP(65001); sys.exit(subprocess.call(sys.argv[1:]))')

# Peak memory of one compiler job on the largest generated PPU chunk, rounded up.
BUILD_JOB_MEMORY = 2 * 1024**3


def place_profiles(source, dest, sdk):
    """Copy the shipped GCC profiles for this build.

    Profiles are named after each object's path. Objects of sources inside the
    port tree are named relative to the build directory, but the few SDK
    sources compiled into the game keep the SDK's absolute path, which differs
    here: rename those from the training machine's SDK path to this one."""
    shutil.copytree(source, dest)
    trained = json.loads((dest / 'profile.json').read_text()).get('sdk_dir', '')
    if trained:
        old, new = profile_path_name(trained), profile_path_name(sdk)
        for f in dest.glob('*.gcda'):
            if old in f.name:
                try:
                    f.rename(f.with_name(f.name.replace(old, new)))
                except OSError:
                    # Past Windows' 260 characters: this file is built without its profile.
                    f.unlink()
    return dest


def profile_path_name(path):
    """How an absolute source path appears in a GCC profile name: CMake names
    the object after it (C: becomes C_ on Windows), and GCC turns '/' into '#'."""
    path = Path(path).as_posix() if WINDOWS else str(path)
    return path.replace(':', '_').replace('/', '#') if WINDOWS else path.replace('/', '#')


# Display settings the launcher offers, passed to the game's window
# (vulkan_bridge.c: PORT_DISPLAY_MODE, PORT_DISPLAY_SIZE, PORT_DISPLAY_FILTER,
# and PORT_RENDER_SCALE for the internal resolution).
DISPLAY_MODES = ('windowed', 'borderless', 'fullscreen')
DISPLAY_FILTERS = ('fsr', 'linear')
RENDER_SCALES = ('1', '2', '3', '4')
# Anisotropic filtering of slanted textures (vulkan_bridge.c, PORT_ANISO); 1 = off.
ANISO_LEVELS = ('1', '2', '4', '8', '16')


# Keyboard and mouse controls, in the order the launcher lists them, with
# the defaults input_bridge.c uses. Each value is a list of SDL key names or
# Mouse Left/Middle/Right/X1/X2; the launcher writes them to controls.cfg.
CONTROLS = (
    ('move_up', 'Move forward', 'W'), ('move_down', 'Move back', 'S'),
    ('move_left', 'Move left', 'A'), ('move_right', 'Move right', 'D'),
    ('square', '\u25a1 Square (normal attack)', 'Mouse Left, J'),
    ('triangle', '\u25b3 Triangle (special move)', 'Mouse Right, I'),
    ('circle', '\u25cb Circle (special move, confirm)', 'Mouse Middle, L, Return, Keypad Enter'),
    ('cross', '\u00d7 Cross (jump, back)', 'Space, K, Backspace'),
    ('l1', 'L1', 'Q'), ('r1', 'R1 (transform)', 'E'),
    ('l2', 'L2', 'Left Shift'), ('r2', 'R2 (super special)', 'R'),
    ('l3', 'L3', 'V'), ('r3', 'R3', 'C'),
    ('up', 'D-pad up', 'Up'), ('down', 'D-pad down', 'Down'),
    ('left', 'D-pad left', 'Left'), ('right', 'D-pad right', 'Right'),
    ('start', 'START (pause)', 'Escape'), ('select', 'SELECT', 'Tab'),
    ('camera_up', 'Camera up (keys)', ''), ('camera_down', 'Camera down (keys)', ''),
    ('camera_left', 'Camera left (keys)', ''), ('camera_right', 'Camera right (keys)', ''),
)
CONTROL_NAMES = {name for name, _, _ in CONTROLS}

# Controller buttons (input_bridge.c's names, SDL's positional layout) and the
# PS3 button each one is read as by default; '' leaves a PS3 button unbound.
PAD_BUTTONS = (
    ('A', 'A / Cross (bottom)'), ('B', 'B / Circle (right)'), ('X', 'X / Square (left)'),
    ('Y', 'Y / Triangle (top)'), ('LB', 'LB / L1'), ('RB', 'RB / R1'), ('LT', 'LT / L2'), ('RT', 'RT / R2'),
    ('L3', 'Left stick press'), ('R3', 'Right stick press'), ('Start', 'Start / Options'),
    ('Back', 'Back / Share / Select'), ('Guide', 'Guide / PS / Home'),
    ('Up', 'D-pad up'), ('Down', 'D-pad down'), ('Left', 'D-pad left'), ('Right', 'D-pad right'),
    ('Misc', 'Capture / Mute / Share (extra)'), ('Touchpad', 'Touchpad press'),
    ('Paddle1', 'Paddle 1'), ('Paddle2', 'Paddle 2'), ('Paddle3', 'Paddle 3'), ('Paddle4', 'Paddle 4'),
    ('', 'Not set'),
)
PAD_CONTROLS = (
    ('pad_cross', '\u00d7 Cross', 'A'), ('pad_circle', '\u25cb Circle', 'B'),
    ('pad_square', '\u25a1 Square', 'X'), ('pad_triangle', '\u25b3 Triangle', 'Y'),
    ('pad_l1', 'L1', 'LB'), ('pad_r1', 'R1', 'RB'), ('pad_l2', 'L2', 'LT'), ('pad_r2', 'R2', 'RT'),
    ('pad_l3', 'L3', 'L3'), ('pad_r3', 'R3', 'R3'), ('pad_start', 'START', 'Start'), ('pad_select', 'SELECT', 'Back'),
    ('pad_up', 'D-pad up', 'Up'), ('pad_down', 'D-pad down', 'Down'),
    ('pad_left', 'D-pad left', 'Left'), ('pad_right', 'D-pad right', 'Right'),
)
STICK_DEADZONE = 0.15


def binding_ok(key):
    """One key or mouse button name that controls.cfg can carry."""
    return 0 < len(key) <= 32 and not any(c in key for c in ',\n\r#') and key == key.strip()


def controls_text(controls):
    """controls.cfg for {'bindings': {name: [keys]}, 'mouse_sensitivity', 'invert_y',
    'pad': {name: button}, 'stick_deadzone'}."""
    bindings = controls.get('bindings', {})
    out = ['# Battride War Recomp keyboard and mouse controls, written by the launcher.']
    for name, _, default in CONTROLS:
        keys = bindings.get(name)
        keys = [k for k in keys if binding_ok(k)] if isinstance(keys, list) else [k.strip() for k in default.split(',') if k]
        out.append('%s = %s' % (name, ', '.join(keys)))
    try:
        sens = min(max(float(controls.get('mouse_sensitivity', 1.0)), 0.1), 10.0)
    except (TypeError, ValueError):
        sens = 1.0
    out.append('mouse_sensitivity = %.2f' % sens)
    out.append('invert_y = %d' % (1 if controls.get('invert_y') else 0))
    pad = controls.get('pad') if isinstance(controls.get('pad'), dict) else {}
    buttons = {key for key, _ in PAD_BUTTONS}
    for name, _, default in PAD_CONTROLS:
        out.append('%s = %s' % (name, pad[name] if pad.get(name) in buttons else default))
    try:
        deadzone = min(max(float(controls.get('stick_deadzone', STICK_DEADZONE)), 0.0), 0.5)
    except (TypeError, ValueError):
        deadzone = STICK_DEADZONE
    out.append('stick_deadzone = %.2f' % deadzone)
    return '\n'.join(out) + '\n'


def display_env(display):
    """Environment for a {'mode', 'size', 'filter', 'scale', 'aniso'} choice; unknown values are dropped."""
    env = {}
    if display.get('mode') in DISPLAY_MODES:
        env['PORT_DISPLAY_MODE'] = display['mode']
    size = str(display.get('size', ''))
    if re.fullmatch(r'[1-9][0-9]{2,4}x[1-9][0-9]{2,4}', size):
        env['PORT_DISPLAY_SIZE'] = size
    if display.get('filter') in DISPLAY_FILTERS:
        env['PORT_DISPLAY_FILTER'] = display['filter']
    if str(display.get('scale', '')) in RENDER_SCALES:
        env['PORT_RENDER_SCALE'] = str(display['scale'])
    if str(display.get('aniso', '')) in ANISO_LEVELS:
        env['PORT_ANISO'] = str(display['aniso'])
    return env


def gpu_names(probe_output):
    """The GPUs graphics-probe listed, in Vulkan's order: the game's device numbers."""
    return [m[1] for m in re.finditer(r'^GPU: (.+) \(Vulkan [0-9.]+\)', probe_output, re.M)]


SOFTWARE_GPU = re.compile(r'llvmpipe|lavapipe|softpipe|swiftshader', re.I)


def hardware_gpus(names):
    """The names worth offering: software renderers (Mesa's llvmpipe, SwiftShader)
    run the game on the CPU at a few frames a second, so they are left out of
    the list. The game's device numbers stay those of the full list."""
    return [n for n in names if not SOFTWARE_GPU.search(n)]


def gpu_env(name, names):
    """PS3RECOMP_VK_DEVICE for a GPU chosen by name (the order can change with
    drivers); empty for Automatic or a GPU no longer present, and the game
    then takes the first discrete GPU (vulkan_bridge.c)."""
    return {'PS3RECOMP_VK_DEVICE': str(names.index(name))} if name and name in names else {}


def windows_cpu():
    """(model, feature flags) on Windows: no /proc/cpuinfo there."""
    import ctypes
    import winreg
    model = ''
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r'HARDWARE\DESCRIPTION\System\CentralProcessor\0') as key:
            model = winreg.QueryValueEx(key, 'ProcessorNameString')[0].strip()
    except OSError:
        pass
    present = ctypes.windll.kernel32.IsProcessorFeaturePresent
    return model, ' '.join(str(i) for i in range(64) if present(i))


def cpu_identity():
    """The runner is built with -march=native: rebuild it if the data folder moves to another CPU."""
    model, flags = '', ''
    if WINDOWS:
        model, flags = windows_cpu()
        return {'model': model, 'flags_sha256': hashlib.sha256(flags.encode()).hexdigest()}
    try:
        for line in Path('/proc/cpuinfo').read_text().splitlines():
            if line.startswith('model name') and not model:
                model = line.split(':', 1)[1].strip()
            elif line.startswith('flags') and not flags:
                flags = ' '.join(sorted(line.split(':', 1)[1].split()))
    except OSError:
        pass
    return {'model': model, 'flags_sha256': hashlib.sha256(flags.encode()).hexdigest()}


def windows_available_memory():
    import ctypes

    class MemoryStatus(ctypes.Structure):
        _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong), ('total', ctypes.c_ulonglong),
                    ('available', ctypes.c_ulonglong), ('total_page', ctypes.c_ulonglong),
                    ('available_page', ctypes.c_ulonglong), ('total_virtual', ctypes.c_ulonglong),
                    ('available_virtual', ctypes.c_ulonglong), ('available_extended', ctypes.c_ulonglong)]
    status = MemoryStatus(length=ctypes.sizeof(MemoryStatus))
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        raise OSError('GlobalMemoryStatusEx failed')
    return status.available


def build_jobs():
    cpus = os.cpu_count() if WINDOWS else len(os.sched_getaffinity(0))
    try:
        if WINDOWS:
            available = windows_available_memory()
        else:
            available = int(re.search(r'MemAvailable:\s+(\d+) kB', Path('/proc/meminfo').read_text())[1]) * 1024
    except (OSError, TypeError, ValueError):
        available = 4 * 1024**3
    return max(1, min(cpus, (available - 1024**3) // BUILD_JOB_MEMORY))


# The editions the package supports, when its package.json predates the list.
DEFAULT_EDITION = {'title_id': 'BLJS10220', 'name': 'Kamen Rider Battride War'}


def disc_manifest(game):
    """name -> {size, sha256} of a disc's files: PS3_GAME without the decrypted
    EBOOT (*.elf), and PS3_DISC.SFB."""
    game = Path(game)
    manifest = {}
    for p in sorted((game / 'PS3_GAME').rglob('*')):
        if p.is_file() and p.suffix.lower() != '.elf':
            manifest[p.relative_to(game).as_posix()] = {'size': p.stat().st_size, 'sha256': digest(p)}
    p = game / 'PS3_DISC.SFB'
    if p.exists():
        manifest['PS3_DISC.SFB'] = {'size': p.stat().st_size, 'sha256': digest(p)}
    return manifest


def manifest_sha256(manifest):
    return hashlib.sha256(json.dumps(manifest, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def manifest_delta(base, other, title_id, base_title_id):
    """What another edition's disc changes from the base one (packaging/discs)."""
    return {'title_id': title_id, 'base': base_title_id, 'base_sha256': manifest_sha256(base),
            'changed': {n: v for n, v in other.items() if n in base and base[n] != v},
            'added': {n: v for n, v in other.items() if n not in base},
            'removed': sorted(n for n in base if n not in other)}


def apply_delta(base, delta):
    """The full manifest of an edition kept as a delta against the base disc's."""
    if delta['base_sha256'] != manifest_sha256(base):
        raise ImportError('The %s disc list does not match this package\'s %s list.' % (delta['title_id'], delta['base']))
    manifest = {n: v for n, v in base.items() if n not in set(delta['removed'])}
    manifest.update(delta['changed'])
    manifest.update(delta['added'])
    return manifest


def clear_interrupted_install(data, title_id='BLJS10220'):
    """Remove the game's data installation if it was stopped before finishing.

    On first boot the game copies its data to /dev_hdd0/game/<title>DATA
    (BLJS10220DATA, BLJS10219DATA for the Premium TV Sound Edition), writing
    nativePS/system/<title>DATA.start before and .installed after.
    A folder without .installed then makes it stop at the title screen with
    BROKEN_EXIT_GAMEDATA; without the folder it installs again. Saves are
    elsewhere (gamedata; both editions name them BLJS10220). Returns True if a
    folder was removed."""
    name = title_id + 'DATA'
    install = Path(data) / 'game/game' / name
    if not install.is_dir() or (install / 'USRDIR/nativePS/system' / (name + '.installed')).is_file():
        return False
    shutil.rmtree(install)
    return True


def safe_name(name):
    p = PurePosixPath(name)
    if not name or p.is_absolute() or '..' in p.parts or '\\' in name or '\n' in name or '\r' in name:
        raise ImportError('Unsafe path in disc image')
    return name


def disc_entries(text):
    entries = {}
    for block in text.replace('\r\n', '\n').split('\n\n'):
        fields = dict(line.split(' = ', 1) for line in block.splitlines() if ' = ' in line)
        if 'Path' not in fields:
            continue
        # 7-Zip on Windows lists with its own separator; a disc path never has one.
        name = safe_name(fields['Path'].replace('\\', '/') if WINDOWS else fields['Path'])
        if fields.get('Symbolic Link') or fields.get('Hard Link'):
            raise ImportError('Links in disc images are not supported')
        if name in entries:
            raise ImportError('Duplicate disc path: ' + name)
        entries[name] = fields
    return entries


class Runner:
    def __init__(self):
        self.cancelled = threading.Event()
        self.lock = threading.Lock()
        self.current = None

    def stop(self):
        self.cancelled.set()
        with self.lock:
            p = self.current
        if p and p.poll() is None and WINDOWS:
            # The whole tree (a build runs ninja and its compilers); no signals here.
            subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        elif p and p.poll() is None:
            try:
                os.killpg(p.pid, signal.SIGTERM)
                p.wait(timeout=2)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(p.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            except ProcessLookupError:
                pass

    def run(self, args, env=None, cwd=None, log=None, capture=False, on_line=None):
        """Run a tool in its own session; on_line receives each output line (also logged)."""
        if self.cancelled.is_set():
            raise ImportError('Operation cancelled')
        # A group of its own, and on Windows no console window for each tool.
        group = ({'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW}
                 if WINDOWS else {'start_new_session': True})
        p = subprocess.Popen([str(x) for x in args], env=env, cwd=cwd,
                             stdout=subprocess.PIPE if capture or on_line else (log or subprocess.DEVNULL),
                             stderr=subprocess.STDOUT, **group)
        with self.lock:
            self.current = p
        if self.cancelled.is_set():
            self.stop()
        try:
            output = None
            if on_line:
                for raw in p.stdout:
                    if log:
                        log.write(raw)
                    on_line(raw.decode('utf-8', errors='replace').rstrip())
                if log:
                    log.flush()
            elif capture:
                output = p.communicate()[0]
            code = p.wait()
        except BaseException:
            # Ctrl+C reaches only this process: the tool runs in a session of
            # its own and would go on writing into a folder being removed.
            self.stop()
            raise
        finally:
            with self.lock:
                if self.current is p:
                    self.current = None
        if self.cancelled.is_set():
            raise ImportError('Operation cancelled')
        return code, (output or b'').decode('utf-8', errors='replace')


class Package:
    def __init__(self, root):
        self.root = Path(root).resolve()
        self.meta = json.loads((self.root / 'app/package.json').read_text())
        # The base edition's disc list; the others are deltas against it (packaging/discs).
        self.manifest = json.loads((self.root / 'app/disc-manifest.json').read_text())
        self.editions = []
        for e in self.meta.get('editions') or [dict(DEFAULT_EDITION, elf_sha256=self.meta.get('elf_sha256'))]:
            e = dict(e)
            if e.get('delta'):
                e['manifest'] = apply_delta(self.manifest, json.loads((self.root / 'app' / e['delta']).read_text()))
            else:
                e['manifest'] = self.manifest
            self.editions.append(e)

    def edition(self, data=None):
        """The edition imported into this data folder (import.json), or the base one."""
        try:
            title = json.loads((Path(data) / 'import.json').read_text()).get('title_id') if data else None
        except (OSError, ValueError):
            title = None
        return next((e for e in self.editions if e['title_id'] == title), self.editions[0])

    def supported_text(self):
        return ' or '.join('%s (%s)' % (e['name'], e['title_id']) for e in self.editions)

    def disc_edition(self, entries):
        """The edition whose disc files are all in the ISO listing with their sizes,
        else ImportError naming the first difference from the closest one: the
        fewest differences, then the most files found (a Premium disc missing a
        song is still closer to the Premium list, which has its other songs)."""
        problems = []
        for e in self.editions:
            missing = [n for n in e['manifest'] if n not in entries]
            sizes = [n for n, i in e['manifest'].items() if n in entries and entries[n].get('Size') != str(i['size'])]
            if not missing and not sizes:
                return e
            found = len(e['manifest']) - len(missing) - len(sizes)
            problems.append(((len(missing) + len(sizes), -found), e, missing, sizes))
        _, e, missing, sizes = min(problems, key=lambda x: x[0])
        if missing:
            raise ImportError('Required disc file is missing from the ISO: ' + missing[0] + '. Expected the Japan disc of '
                              + self.supported_text() + '; see import.log.')
        name = sizes[0]
        raise ImportError('Disc file size differs from the supported Japan disc of %s (%s): %s (expected %s bytes, '
                          'found %s). See import.log.' % (e['name'], e['title_id'], name, e['manifest'][name]['size'],
                                                          entries[name].get('Size', 'unknown')))

    def tool(self, name, *args):
        return [self.root / 'usr/bin' / (name + EXE), *args]

    def list_gpus(self):
        """GPU names in the game's device order, from graphics-probe; [] if it cannot run."""
        env = os.environ.copy()
        if WINDOWS:
            env['PATH'] = os.pathsep.join([str(self.root / 'usr/bin'), env.get('PATH', '')])
        try:
            _, output = Runner().run(self.tool('graphics-probe'), env=env, capture=True)
        except OSError:
            return []
        return gpu_names(output)

    def windows_toolchain(self, root=None):
        """(bin directory, Python) of the MSYS2 UCRT64 toolchain named in usr/toolchain/toolchain.json,
        relative to the package or absolute. With root (build_root), by that name of the package:
        not resolved, which would turn an 8.3 short name back into the long one."""
        info = json.loads((self.root / 'usr/toolchain/toolchain.json').read_text())
        if root is not None:
            return tuple(Path(os.path.abspath(root / 'usr/toolchain' / info[k])) for k in ('bin', 'python'))
        return (self.root / 'usr/toolchain' / info['bin']).resolve(), (self.root / 'usr/toolchain' / info['python']).resolve()

    def media_tool(self, name):
        """ffmpeg or ffprobe: usr/bin, else (Windows) the bundled MSYS2 toolchain's."""
        path = self.root / 'usr/bin' / (name + EXE)
        if WINDOWS and not path.is_file():
            path = self.windows_toolchain()[0] / (name + EXE)
        return path

    def helper_env(self, stage):
        # RPCS3's own AppRun sets up its libraries (and its checkrt C++ runtime
        # on older hosts); nothing of this AppImage's environment may leak in.
        env = os.environ.copy()
        for key in list(env):
            if key.startswith(('APPIMAGE', 'PYTHON', 'GI_', 'GTK_', 'GDK_', 'QT_')) or key in (
                    'APPDIR', 'LD_LIBRARY_PATH', 'LD_PRELOAD', 'GIO_MODULE_DIR', 'GSETTINGS_SCHEMA_DIR', 'MANGOHUD'):
                env.pop(key, None)
        env.update(XDG_CONFIG_HOME=str(stage / 'rpcs3-config'),
                   XDG_CACHE_HOME=str(stage / 'rpcs3-cache'), XDG_DATA_HOME=str(stage / 'rpcs3-data'))
        return env

    def rpcs3_helper(self, data, runner, status=lambda _: None, local=None, log=None):
        """The official RPCS3 build pinned in rpcs3.json, extracted once into the data folder.

        RPCS3 is not redistributed with this AppImage: it is downloaded from the
        RPCS3 project's own release, or taken from a copy the user already has.
        """
        info = self.meta['rpcs3']
        base = Path(data) / 'tools' / ('rpcs3-' + info['version'])
        # Windows: the official .7z, which runs portable from where it is unpacked.
        apprun = base / ('bin/rpcs3.exe' if WINDOWS else 'squashfs-root/AppRun')
        if apprun.is_file() and (base / 'verified').is_file():
            return apprun
        shutil.rmtree(base, ignore_errors=True)
        base.mkdir(parents=True)
        image = base / info['file']
        candidates = [Path(local)] if local else []
        candidates += [Path(os.environ.get('XDG_DOWNLOAD_DIR', Path.home() / 'Downloads')) / info['file'],
                       Path.home() / 'Downloads' / info['file']]
        for candidate in candidates:
            if candidate.is_file() and candidate.stat().st_size == info['size'] and digest(candidate) == info['sha256']:
                status('Using your RPCS3 copy: ' + str(candidate))
                shutil.copy2(candidate, image)
                break
        else:
            if local:
                raise ImportError('The selected RPCS3 file is not the expected build ' + info['file'])
            status('Downloading the official RPCS3 build (%d MB) from GitHub...' % (info['size'] >> 20))
            download(info['url'], image, info['sha256'], info['size'], runner.cancelled, status)
        status('Unpacking RPCS3...')
        if WINDOWS:
            code, _ = runner.run(self.tool('7z', 'x', '-y', '-bd', '-o' + str(base / 'bin'), '--', image), log=log)
        else:
            image.chmod(0o755)
            # --appimage-extract needs no FUSE.
            code, _ = runner.run([image, '--appimage-extract'], cwd=base, log=log)
        image.unlink()
        if code or not apprun.is_file():
            raise ImportError('RPCS3 could not be unpacked. See import.log.')
        (base / 'verified').write_text(info['sha256'] + '\n')
        return apprun

    def rpcs3(self, apprun, *args):
        return [apprun, '--allow-any-location', '--headless', *args]

    def verify_game(self, game, status=lambda _: None, edition=None):
        edition = edition or self.editions[0]
        manifest = edition['manifest']
        for i, (name, info) in enumerate(manifest.items()):
            safe_name(name)
            p = game / name
            if p.is_symlink() or any(x.is_symlink() for x in p.parents if x != game.parent):
                raise ImportError('Imported game contains a link: ' + name)
            if not p.is_file() or p.stat().st_size != info['size'] or digest(p) != info['sha256']:
                raise ImportError('Disc data is incomplete, encrypted, or differs from %s: %s' % (edition['title_id'], name))
            if i % 500 == 0:
                status('Verifying game files: %d / %d' % (i + 1, len(manifest)))

    def import_iso(self, iso, data, runner, status=lambda _: None, log=None, rpcs3=None):
        iso, data = Path(iso).resolve(), Path(data).resolve()
        if not iso.is_file():
            raise ImportError('Select a readable ISO file')
        check_data_path(data)
        data.mkdir(parents=True, exist_ok=True)
        initial = iso.stat()
        identity = {'path': str(iso), 'bytes': initial.st_size, 'mtime_ns': initial.st_mtime_ns}
        marker = data / 'import.json'
        if marker.exists():
            old = json.loads(marker.read_text())
            game = data / 'game'
            codecs = data / 'firmware/dev_flash/sys/external'
            if (old.get('source') == identity and (game / 'EBOOT.ELF').is_file()
                    and digest(game / 'EBOOT.ELF') == self.edition(data)['elf_sha256']
                    and all((codecs / n).is_file() and digest(codecs / n) == h
                            for n, h in self.meta['codecs'].items())):
                status('Using previously imported game')
                return game
            raise ImportError('This data folder already contains another import. Choose a new data folder; existing data and saves were preserved.')
        if (data / 'game').exists() or (data / 'firmware').exists():
            raise ImportError('The data folder contains an incomplete import. Choose an empty data folder; existing files were preserved.')
        free = shutil.disk_usage(data).free
        required = max(sum(x['size'] for x in e['manifest'].values()) for e in self.editions) + 2 * 1024**3
        if free < required:
            raise ImportError('Not enough free space. Allow at least 5 GB for import and game data.')
        stage = data / scratch_name('.i-' if WINDOWS else '.import-')
        game = stage / 'game'
        game.mkdir(parents=True)
        committed = []
        try:
            status('Checking disc image...')
            code, listing = runner.run(self.tool('7z', 'l', '-slt', '-ba', '--', iso), capture=True, log=None)
            if log:
                log.write(('ISO listing (7-Zip exit %d):\n' % code + listing + '\n').encode('utf-8'))
                log.flush()
            if 'Codec Load Error' in listing:
                raise ImportError('The bundled ISO reader could not load its format support. Update the AppImage; see import.log for details.')
            entries = disc_entries(listing)
            if not entries:
                raise ImportError('Could not read the ISO filesystem. Check that the file is a complete ISO image. See import.log for the ISO reader output.')
            edition = self.disc_edition(entries)
            status('Disc: %s (%s)' % (edition['name'], edition['title_id']))
            if log:
                log.write(('Edition: %s (%s)\n' % (edition['name'], edition['title_id'])).encode('utf-8'))
            pup = 'PS3_UPDATE/PS3UPDAT.PUP'
            if pup not in entries:
                raise ImportError('The ISO must include PS3_UPDATE/PS3UPDAT.PUP for local audio codec setup.')
            # Only a disc that passed the listing checks is worth fetching RPCS3 for.
            apprun = self.rpcs3_helper(data, runner, status, rpcs3, log)
            selected = stage / 'selected-files.txt'
            selected.write_text('\n'.join([*edition['manifest'], pup]) + '\n')
            status('Extracting your ISO. This can take a few minutes...')
            code, _ = runner.run(self.tool('7z', 'x', '-y', '-bd', '-bb0', '-spd', '-scsUTF-8',
                                          '-i@' + str(selected), '-o' + str(game), '--', iso), log=log)
            # Some PS3 UDF images return a header warning/error. Accept output
            # only after every expected file passes a size and SHA-256 check.
            self.verify_game(game, status, edition)
            if code and log:
                log.write(b'Archive returned a nonzero status; every expected game file was verified.\n')
            status('Preparing EBOOT from your disc...')
            runner.run(self.rpcs3(apprun, '--decrypt', game / 'PS3_GAME/USRDIR/EBOOT.BIN'),
                       env=self.helper_env(stage), log=log)
            elf = game / 'PS3_GAME/USRDIR/EBOOT.elf'
            if not elf.is_file() or digest(elf) != edition['elf_sha256']:
                raise ImportError('EBOOT could not be prepared or does not match this port.')
            elf.rename(game / 'EBOOT.ELF')
            status('Extracting audio codecs from your disc firmware...')
            runner.run(self.rpcs3(apprun, '--installfw', game / pup), env=self.helper_env(stage), log=log)
            fw = stage / 'firmware/dev_flash/sys/external'
            fw.mkdir(parents=True)
            # The Windows build keeps its dev_flash next to the executable.
            source = (apprun.parent if WINDOWS else stage / 'rpcs3-config/rpcs3') / 'dev_flash/sys/external'
            for name, expected in self.meta['codecs'].items():
                p = source / name
                if not p.is_file() or digest(p) != expected:
                    raise ImportError('The disc firmware did not produce the supported audio codec: ' + name)
                shutil.copy2(p, fw / name)
            shutil.rmtree(game / 'PS3_UPDATE')
            end = iso.stat()
            if end.st_size != initial.st_size or end.st_mtime_ns != initial.st_mtime_ns:
                raise ImportError('The ISO changed during import. Please try again.')
            if runner.cancelled.is_set():
                raise ImportError('Operation cancelled')
            for name in ('game', 'firmware'):
                target = data / name
                if target.exists():
                    raise ImportError('Import destination appeared during setup; it was not overwritten.')
                (stage / name).rename(target)
                committed.append(target)
            tmp = data / 'import.json.tmp'
            tmp.write_text(json.dumps({'source': identity, 'title_id': edition['title_id'],
                                       'elf_sha256': edition['elf_sha256']}, indent=2))
            tmp.replace(marker)
            # RPCS3 was only needed for the EBOOT and the codecs.
            shutil.rmtree(apprun.parent.parent, ignore_errors=True)
            try:
                (data / 'tools').rmdir()
            except OSError:
                pass
            return data / 'game'
        except BaseException as e:
            for p in committed:
                shutil.rmtree(p)
            if runner.cancelled.is_set() or isinstance(e, KeyboardInterrupt):
                # Stopped by the user: no RPCS3 left behind either (it is
                # downloaded or copied again on the next import).
                shutil.rmtree(Path(data) / 'tools' / ('rpcs3-' + self.meta['rpcs3']['version']), ignore_errors=True)
                try:
                    (Path(data) / 'tools').rmdir()
                except OSError:
                    pass
            raise
        finally:
            shutil.rmtree(stage, ignore_errors=True)

    def build_root(self, data):
        """The package root the build uses.

        On Linux the AppImage is mounted at a new /tmp/.mount_* path on every start.
        The build directory is kept between builds (build_runner), and ninja records
        the headers each object read: the compilers name their own headers by their
        real path, which would be gone at the next start, so every object would be
        rebuilt, and CMake's cached compiler checks would point at the old mount.
        So the toolchain is copied once to <data>/.toolchain (again only when it
        changes), and the build goes through <data>/.appdir, whose usr/toolchain
        links to that copy and whose other folders link to the current mount.
        Windows packages stay in place, by an ASCII name (ascii_path)."""
        if WINDOWS:
            return ascii_path(self.root.resolve()) or self.root
        data = Path(data)
        copy, stamp = data / '.toolchain', data / '.toolchain' / '.package-toolchain'
        wanted = self.toolchain_sha256() or self.sources_sha256()
        if not (stamp.is_file() and stamp.read_text() == wanted):
            shutil.rmtree(copy, ignore_errors=True)
            shutil.copytree(self.root / 'usr/toolchain', copy, symlinks=True)
            stamp.write_text(wanted)
        appdir = data / '.appdir'
        if appdir.is_symlink() or appdir.is_file():
            appdir.unlink()                             # the single link of earlier versions
        (appdir / 'usr').mkdir(parents=True, exist_ok=True)
        links = {name: self.root / 'usr' / name for name in ('bin', 'lib', 'share')}
        links['toolchain'] = copy
        for name, target in links.items():
            link, tmp = appdir / 'usr' / name, appdir / 'usr' / (name + '.tmp')
            if tmp.is_symlink() or tmp.exists():
                tmp.unlink()
            os.symlink(target, tmp)
            os.replace(tmp, link)
        return appdir

    def build_env(self, data, root=None):
        """Environment for translating and compiling with the bundled toolchain only.

        No LD_LIBRARY_PATH: the bundled tools find their libraries through their
        own RPATH, and host programs the build starts (ninja runs /bin/sh) must
        keep using the host's libraries.
        """
        root = root or self.root
        env = os.environ.copy()
        for key in list(env):
            if key.startswith(('APPIMAGE', 'PYTHON', 'GI_', 'GTK_', 'GDK_', 'QT_', 'CMAKE_', 'PKG_CONFIG',
                               'NINJA', 'CCACHE', 'DISTCC')) or key in (
                    'APPDIR', 'LD_LIBRARY_PATH', 'LD_PRELOAD', 'LD_RUN_PATH', 'CC', 'CXX', 'CPP', 'CFLAGS',
                    'CXXFLAGS', 'CPPFLAGS', 'LDFLAGS', 'CPATH', 'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH',
                    'LIBRARY_PATH', 'GCC_EXEC_PREFIX', 'COMPILER_PATH', 'MAKEFLAGS', 'PS3_DEV_FLASH'):
                env.pop(key, None)
        if WINDOWS:
            # MSYS2 UCRT64 first, so cmake, ninja, clang and g++ are the toolchain's own.
            tools, _ = self.windows_toolchain(root)
            env['PATH'] = os.pathsep.join([str(tools), str(root / 'usr/bin'), env.get('PATH', '')])
            env.update(PYTHONDONTWRITEBYTECODE='1', PYTHONUTF8='1', PS3_DEV_FLASH=str(Path(data) / 'firmware/dev_flash'))
            return env
        toolchain = root / 'usr/toolchain'
        env['PATH'] = os.pathsep.join([str(toolchain / 'sysroot/usr/bin'), str(root / 'usr/bin'),
                                       env.get('PATH', '/usr/bin:/bin')])
        env.update(PYTHONHOME=str(root / 'usr'), PYTHONPLATLIBDIR='lib', PYTHONDONTWRITEBYTECODE='1',
                   LC_ALL='C.UTF-8', PS3_DEV_FLASH=str(Path(data) / 'firmware/dev_flash'))
        return env

    def profiles(self, elf_sha256=None):
        """GCC profiles shipped for this game and this toolchain, or None.

        They are execution counts recorded by running the translated code
        (scripts/perf/pgo_train.py), applied when compiling it on this computer,
        and fit only the EBOOT they were trained with (one edition): the base
        edition's in usr/share/battride/pgo, another edition's in pgo-<title id>
        (docs/PLANO0.6.1.md, E4)."""
        share = self.root / 'usr/share/battride'
        want = elf_sha256 or self.editions[0]['elf_sha256']
        for path in [share / 'pgo', *sorted(share.glob('pgo-*'))]:
            try:
                info = json.loads((path / 'profile.json').read_text())
            except (OSError, ValueError):
                continue
            if info.get('sdk_commit') == self.meta['sdk_commit'] and info.get('eboot_sha256') == want:
                return path
        return None

    def sources_sha256(self):
        """The port files the game build reads (BUILD_INPUTS), so a change to any of them rebuilds the game
        and a change to anything else (docs, tests, the launcher) does not."""
        if not hasattr(self, '_sources_sha256'):
            port = self.root / 'usr/share/battride/port'
            # as_posix: the same names from MSYS2's Python ('/') and Windows' ('\').
            names = [p.relative_to(port).as_posix() for p in port.rglob('*') if p.is_file()] if port.is_dir() else []
            self._sources_sha256 = tree_sha256(port, [n for n in names if is_build_input(n)])
        return self._sources_sha256

    def profiles_sha256(self, elf_sha256=None):
        """The shipped GCC profiles that apply, or None: retrained profiles rebuild the game, the same files
        shipped again do not."""
        path = self.profiles(elf_sha256)
        if path is None:
            return None
        return tree_sha256(path, [p.relative_to(path).as_posix() for p in path.rglob('*') if p.is_file()])

    def toolchain_sha256(self):
        """The bundled compilers and libraries the game is built and run with: the build image's package
        versions on Linux (app/build-packages.txt, also the source of game_libs), the MSYS2 package list
        on Windows (usr/toolchain/packages.json). None when the package has no such list."""
        for name in ('usr/toolchain/packages.json', 'app/build-packages.txt'):
            if (self.root / name).is_file():
                return tree_sha256(self.root, [name])
        return None

    def build_identity(self, data=None):
        # No package version: a release that changes none of these keeps the game the player built.
        elf = self.edition(data)['elf_sha256']
        return {'recipe': BUILD_RECIPE, 'sdk': self.meta['sdk_commit'], 'elf_sha256': elf,
                'sources': self.sources_sha256(), 'toolchain': self.toolchain_sha256(),
                'game_libs': self.meta.get('game_libs', []), 'cpu': cpu_identity(), 'pgo': self.profiles_sha256(elf)}

    def built_runner(self, data):
        """The game built on this computer, or None when it must be (re)built."""
        out = Path(data) / 'runner'
        try:
            if json.loads((out / 'build.json').read_text()) == self.build_identity(data) and (out / ('game-runner' + EXE)).is_file():
                return out / ('game-runner' + EXE)
        except (OSError, ValueError):
            pass
        return None

    def build_runner(self, data, runner, status=lambda _: None, log=None):
        """Translate the imported EBOOT and compile the game for this CPU.

        Nothing from the game is shipped: the PPU/SPU sources are generated
        from the user's own disc and compiled here with the bundled toolchain,
        guided by the shipped GCC profiles when they match.
        """
        data = Path(data).resolve()
        existing = self.built_runner(data)
        if existing:
            status('Using the game already built on this computer')
            return existing
        # The compilers read headers up to 124 characters below the package
        # (libstdc++'s pb_ds), and Windows stops at 260.
        if WINDOWS and len(str(self.root.resolve())) > WINDOWS_PACKAGE_PATH_MAX:
            raise ImportError('The game folder path is too long for Windows (%d characters, at most %d): move it '
                              'to a shorter one, for example C:\\Games\\BattrideWar.'
                              % (len(str(self.root.resolve())), WINDOWS_PACKAGE_PATH_MAX))
        if shutil.disk_usage(data).free < 4 * 1024**3:
            raise ImportError('Building the game needs about 4 GB of free space in the data folder.')
        jobs = build_jobs()
        check_data_path(data)
        if WINDOWS:
            # The build sees both folders by an ASCII name (ascii_path).
            for path, what in ((data, 'data folder'), (self.root.resolve(), 'game folder')):
                if ascii_path(path) is None:
                    raise ImportError('The %s path has letters the bundled linker cannot read, and no ASCII link '
                                      'to it could be made in ProgramData:\n%s\nMove it to a folder whose path has '
                                      'only English letters, for example C:\\Games.' % (what, path))
            data = ascii_path(data)
        root = self.build_root(data)
        python = self.windows_toolchain(root)[1] if WINDOWS else root / 'usr/bin/python3'
        sdk = root / 'usr/share/battride/ps3recomp'
        env = self.build_env(data, root)
        # The build directory stays between builds, so an update that changes a few of
        # the port's sources recompiles only those (ninja) instead of the whole game.
        # It starts over when anything else the objects depend on changed: the
        # recipe, the SDK, the EBOOT, the toolchain, the CPU or the profiles; and
        # when the data or package folder moved, because CMakeCache.txt holds both
        # paths and refuses to configure from another place.
        work = data / ('.b' if WINDOWS else '.build')
        for old in data.glob('.b-*' if WINDOWS else '.build-*'):
            shutil.rmtree(old, ignore_errors=True)      # random-named folders of 0.6.0 and earlier
        base = {k: v for k, v in self.build_identity(data).items() if k != 'sources'}
        base['paths'] = [build_path_key(data), build_path_key(root)]
        try:
            if json.loads((work / 'base.json').read_text()) != base:
                raise ValueError
        except (OSError, ValueError):
            shutil.rmtree(work, ignore_errors=True)
        work.mkdir(exist_ok=True)
        (work / 'base.json').write_text(json.dumps(base, indent=2))
        try:
            port = work / 'port'
            # The generated sources are put back by generate.py (from data/cache when it can).
            generated = ('src/recomp', 'spu', 'analysis/regeneration')
            for name in generated:
                shutil.rmtree(port / name, ignore_errors=True)
            sync_tree(self.root / 'usr/share/battride/port', port, keep=('game', 'src', 'analysis'))
            (port / 'game').mkdir(exist_ok=True)
            (port / 'game/EBOOT.ELF').unlink(missing_ok=True)
            try:
                os.link(data / 'game/EBOOT.ELF', port / 'game/EBOOT.ELF')
            except OSError:
                shutil.copy2(data / 'game/EBOOT.ELF', port / 'game/EBOOT.ELF')
            status('Step 1 of 2: translating the game code from your EBOOT. This takes a few minutes...')
            # data/cache keeps the translation, so an update that changes only the port's own
            # sources or the toolchain skips this step (generate.py checks what it depends on).
            code, _ = runner.run([python, port / 'scripts/build/generate.py', '--sdk', sdk, '--jobs', jobs,
                                  '--cache', data / 'cache'],
                                 cwd=port, env=env, log=log, on_line=lambda _: None)
            if code:
                raise ImportError('Translating the game code failed. See build.log.')
            build = work / 'build'
            profiles = self.profiles(self.edition(data)['elf_sha256'])
            if profiles:
                shutil.rmtree(work / 'pgo', ignore_errors=True)
                profiles = place_profiles(profiles, work / 'pgo', sdk)
            lines = []
            if WINDOWS:
                # The windows-vulkan preset's settings, with the toolchain's compilers on PATH.
                cmake = self.windows_toolchain(root)[0] / 'cmake.exe'
                # Through the console Python with the hidden console in UTF-8: MSYS2's GCC prints
                # its include directories in UTF-8 and CMake reads them in the console's code page
                # (850 or 437), so a package or data path with an accent ("C:\Users\João") was not
                # recognised as the compiler's own, came back as -isystem and broke #include_next.
                configure = [python, '-c', UTF8_CONSOLE, cmake, '-S', port, '-B', build, '-G', 'Ninja',
                             '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=g++']
            else:
                cmake = root / 'usr/toolchain/sysroot/usr/bin/cmake'
                configure = [cmake, '-S', port, '-B', build, '-G', 'Ninja',
                             '-DCMAKE_TOOLCHAIN_FILE=' + str(root / 'usr/toolchain/toolchain.cmake'),
                             '-DPORT_PORTABLE=ON', '-Dglslang_DIR=' + str(port / 'packaging/linux/glslang-compat')]
            code, _ = runner.run([*configure,
                                  '-DCMAKE_BUILD_TYPE=Debug', '-DCMAKE_C_FLAGS_DEBUG=-O2', '-DCMAKE_CXX_FLAGS_DEBUG=-O2',
                                  '-DPORT_ENABLE_SPU=ON', '-DPS3RECOMP_RSX_VULKAN=ON', '-DPORT_MARCH=native',
                                  '-DPS3RECOMP_DIR=' + str(sdk),
                                  '-DPython3_EXECUTABLE=' + str(python),
                                  *(['-DPORT_PGO=use', '-DPORT_PGO_DIR=' + str(profiles)] if profiles else [])],
                                 env=env, log=log, on_line=lines.append)
            if code:
                raise ImportError('Configuring the game build failed. See build.log.')
            if not any('guest programs available' in line for line in lines):
                raise ImportError('The bundled shader compiler was not found by the build. See build.log.')
            progress = re.compile(r'^\[(\d+)/(\d+)\]')
            shown = [0.0]
            def compiled(line):
                match = progress.match(line)
                if match and time.monotonic() - shown[0] > 1:
                    shown[0] = time.monotonic()
                    status('Step 2 of 2: compiling the game for this CPU (%d jobs): %s / %s files'
                           % (jobs, match[1], match[2]))
            status('Step 2 of 2: compiling the game for this CPU (%d jobs). This takes 15-60 minutes...' % jobs)
            code, _ = runner.run([cmake, '--build', build, '-j', jobs],
                                 env=env, log=log, on_line=compiled)
            if code:
                raise ImportError('Compiling the game failed. See build.log.')
            out = data / 'runner'
            if WINDOWS:
                # The game finds its DLLs beside it: copy the toolchain's ones it imports.
                (out / 'game-runner.exe').unlink(missing_ok=True)
                out.mkdir(parents=True, exist_ok=True)
                for dll in self.windows_dlls(build / 'kamenriderbattridewarsport.exe', env):
                    shutil.copy2(dll, out / dll.name)
                tmp = out / 'game-runner.tmp.exe'
                shutil.copy2(build / 'kamenriderbattridewarsport.exe', tmp)
                tmp.replace(out / 'game-runner.exe')
                (out / 'build.json').write_text(json.dumps(self.build_identity(data), indent=2))
                status('Game built for this computer.')
                return out / 'game-runner.exe'
            shutil.rmtree(out / 'lib', ignore_errors=True)
            (out / 'lib').mkdir(parents=True)
            for name in self.meta['game_libs']:
                shutil.copy2(self.root / 'usr/lib' / name, out / 'lib' / name)
            tmp = out / 'game-runner.tmp'
            shutil.copy2(build / 'kamenriderbattridewarsport', tmp)
            # The game finds SDL2 and its bundled libraries in lib/ next to it.
            # Set exactly this DT_RPATH (inherited by SDL2's own dependencies);
            # CMake's build RPATH would add an empty entry, i.e. the current directory.
            code, _ = runner.run([self.root / 'usr/toolchain/sysroot/usr/bin/patchelf', '--force-rpath',
                                  '--set-rpath', '$ORIGIN/lib', tmp], env=env, log=log)
            if code:
                raise ImportError('Could not finish the game executable. See build.log.')
            tmp.replace(out / 'game-runner')
            (out / 'build.json').write_text(json.dumps(self.build_identity(data), indent=2))
            status('Game built for this computer.')
            return out / 'game-runner'
        finally:
            # The objects stay for the next build; the generated sources (about 600 MB)
            # have a copy in data/cache and are put back from there.
            for name in ('src/recomp', 'spu', 'analysis/regeneration'):
                shutil.rmtree(work / 'port' / name, ignore_errors=True)

    def windows_dlls(self, exe, env):
        """The toolchain DLLs exe imports, directly or through each other (objdump -p)."""
        tools, _ = self.windows_toolchain()
        found, todo = {}, [Path(exe)]
        while todo:
            text = subprocess.run([str(tools / 'objdump.exe'), '-p', str(todo.pop())], capture_output=True,
                                  text=True, env=env, creationflags=subprocess.CREATE_NO_WINDOW).stdout
            for name in re.findall(r'DLL Name: (\S+)', text):
                path = tools / name
                # The Vulkan loader must be the GPU driver's, never a copy.
                if name.lower() not in found and path.is_file() and not name.lower().startswith('vulkan-1'):
                    found[name.lower()] = path
                    todo.append(path)
        return sorted(found.values())

    def game_env(self, data, logs, mangohud=False, display=None, controls=None):
        env = os.environ.copy()
        # Keep developer diagnostics and automated controller input out of the
        # portable player's launch, even if inherited from a build terminal.
        for k in list(env):
            if k.startswith(('PAD_', 'PORT_', 'PPU_', 'SPU_', 'YDKJ_', 'GCM_', 'RSX_')) or k in (
                    'LD_LIBRARY_PATH', 'LD_PRELOAD', 'PS3_VFS_ROOT', 'PS3_GAMEDATA_ROOT', 'PS3_DEV_FLASH'):
                env.pop(k, None)
        # The game finds its libraries through its RPATH (runner/lib); on Windows
        # beside it, and ffmpeg/ffprobe for the movies in usr/bin or, in a
        # package with the MSYS2 toolchain, with their DLLs in its bin.
        if WINDOWS:
            env['PATH'] = os.pathsep.join([str(self.root / 'usr/bin'), str(self.windows_toolchain()[0]),
                                           env.get('PATH', '')])
        env.setdefault('VK_LOADER_DEBUG', 'error,warn')
        path = Path.as_posix if WINDOWS else str       # the runner's VFS joins with '/'
        env.update(PS3_VFS_ROOT=path(Path(data) / 'game'), PS3_GAMEDATA_ROOT=path(Path(data) / 'gamedata'),
                   PS3_DEV_FLASH=path(Path(data) / 'firmware/dev_flash'), PS3RECOMP_VK_GUEST_PROGRAMS='1',
                   PS3RECOMP_VK_WINDOW='1', PORT_GCM_EXPAND_BUFFERS='0',
                   PORT_FRAME_TIMES=str(logs / 'frames.csv'))
        env.update(display_env(display or {}))
        if controls is not None:
            path = Path(data) / 'controls.cfg'
            path.write_text(controls_text(controls))
            env['PORT_CONTROLS'] = str(path)
        # Mappings for controllers newer than the bundled SDL.
        db = self.root / 'usr/share/battride/port/third_party/SDL_GameControllerDB/gamecontrollerdb.txt'
        if db.is_file():
            env['PORT_CONTROLLER_DB'] = str(db)
        if mangohud:
            env.update(MANGOHUD='1', MANGOHUD_CONFIG='fps,frametime,frame_timing,cpu_stats,gpu_stats,ram,vram')
        else:
            env.pop('MANGOHUD', None)
        return env
