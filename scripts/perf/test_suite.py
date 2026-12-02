#!/usr/bin/env python3
"""Run the port's tests with one command and write a report.

  offline   every tests/test_*.py and tests/test_*.sh (no game window)
  fight     one fight per tree in checking mode (PORT_PPU_NATIVE=check): the
            native and rewritten code against the lifted code, live
  stages    Free Mission entries in checking mode, one boot each: needs a save
            with Free Mission open (--save; it is copied, never written)
  shaders   the same missions, each writing the game's shaders to its own dump/
            folder (for scripts/shaders/make_tables.py), and which programs the
            native tables of the checkout do not have
  native    the same missions drawn by the native passes and shaders, and how
            many draws still went by translation
  ab        builds against each other: interleaved fights, and a verdict for
            each variant against the one before it

usage: test_suite.py --out <folder> [--parts offline,fight,stages,shaders,native,ab]
         [--tree <checkout> ...] [--save <savedata folder>] [--missions 1-12]
         [--variant name=<executable>[,ENV=VALUE...] ...] [--rounds 5]

Everything goes to --out: report.md, results.json and the logs of each run. A
run that already has its result there is not repeated, so the same command
continues an interrupted one. One game runs at a time, never beside a build, on
the integrated GPU unless PS3RECOMP_VK_DEVICE says otherwise. The window opens
and closes by itself: closing it marks that run "window closed", to be redone.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import signal
import statistics
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_combat import TutorialDetector, read_ppm  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
NAME = 'kamenriderbattridewarsport'
SAVE_ID = 'BLJS102200000'
MIN_FREE_MB = 2000
COUNTERS = re.compile(r'\[ppu-native\] (?:check )?([^:]+): (\d+) (?:calls|loops)\b.*?(\d+) mismatches')


# ---- reading results -------------------------------------------------------

def check_counts(log):
    """{what: (calls, mismatches)}, the last line of each counter, from a game
    log in checking mode."""
    out = {}
    for m in COUNTERS.finditer(log):
        out[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return out


def how_it_ended(log, alive):
    """ok, window closed, or crashed, for a run the suite did not stop itself."""
    if alive:
        return 'ok'
    return 'window closed' if 'window closed, exiting' in log[-4000:] else 'crashed'


def fstat_draws(log):
    return [int(d) for d in re.findall(r'\[fstat\] flips=30.*?draws=(\d+)/frame', log)]


def frozen(draws):
    """A prompt or a menu pauses the fight: the same draws, give or take 1, in
    four lines (30 frames each) in a row. Some menus animate a little: the
    special moves list stays at 154 and 155."""
    return len(draws) >= 4 and max(draws[-4:]) - min(draws[-4:]) <= 1


def paused_share(log):
    """How much of the fight (from its first busy line) stood still."""
    d = fstat_draws(log)
    start = next((i for i, x in enumerate(d) if x > 250), None)
    if start is None or len(d) - start < 8:
        return 0.0
    still = sum(frozen(d[:i + 1]) for i in range(start + 3, len(d)))
    return still / (len(d) - start - 3)


def check_result(log, ended='ok'):
    counts = check_counts(log)
    bad = log.count('MISMATCH')
    if bad or any(m for _, m in counts.values()):
        verdict = 'DIFFERS'
    elif ended == 'crashed':
        verdict = 'CRASHED'
    elif ended != 'ok':
        verdict = 'redo (%s)' % ended
    elif not counts:
        verdict = 'nothing checked'
    else:
        verdict = 'ok'
    return {'verdict': verdict, 'ended': ended, 'mismatch_lines': bad,
            'counts': {k: list(v) for k, v in counts.items()}}


def stages_of(log):
    """Stages by how many of their files the game opened: the one played first."""
    seen = {}
    for s in re.findall(r'data/stg/(STG\d+)', log):
        seen[s] = seen.get(s, 0) + 1
    return sorted(seen, key=lambda s: -seen[s])


def compare(before, after):
    """The adoption rule on the worst 5 s of interleaved runs: 'better' when
    every run of one beats every run of the other, 'mostly better' when the mean
    and at least four pairs in five agree, 'worse' the other way round, else
    'tie'. (verdict, gain of the means)"""
    n = min(len(before), len(after))
    if n < 3:
        return 'too few runs', 0.0
    b, a = before[:n], after[:n]
    gain = statistics.mean(a) - statistics.mean(b)
    up = sum(y > x for x, y in zip(b, a))
    down = sum(y < x for x, y in zip(b, a))
    if min(a) > max(b):
        return 'better', gain
    if max(a) < min(b):
        return 'worse', gain
    if gain > 0 and up >= 0.8 * n:
        return 'mostly better', gain
    if gain < 0 and down >= 0.8 * n:
        return 'mostly worse', gain
    return 'tie', gain


def adjusted_busy(runs):
    """Mean busy ms at 650 draws a frame: the fight's draws set much of it
    (docs/PERFORMANCE.md, about 0.95 ms per 100)."""
    return statistics.mean(r['busy_ms'] - (r['draws']['mean'] - 650) * 0.0095 for r in runs)


def usable(run):
    """A measured run counts when it closed the tutorial and fought."""
    return run['draws']['mean'] > 400 and run['frames'] > 500


# ---- running ---------------------------------------------------------------

class Stop(Exception):
    pass


def free_mb():
    try:
        for l in Path('/proc/meminfo').read_text().splitlines():
            if l.startswith('MemAvailable'):
                return int(l.split()[1]) // 1024
    except OSError:
        pass
    return MIN_FREE_MB


def busy_with():
    """A build or a game already running: it would spoil the measurement."""
    for p in Path('/proc').glob('[0-9]*/comm'):
        try:
            name = p.read_text().strip()
        except OSError:
            continue
        if name in ('ninja', 'cc1plus') or NAME.startswith(name) and len(name) >= 12:
            return '%s (pid %s)' % (name, p.parent.name)
    return None


def ready():
    for _ in range(30):                 # the previous game may still be closing
        other = busy_with()
        if not other:
            break
        time.sleep(1)
    if other:
        raise Stop('%s is running: wait for it, or stop it' % other)
    if free_mb() < MIN_FREE_MB:
        raise Stop('only %d MB of memory free' % free_mb())


def dumped_programs(folder):
    """(fragment, vertex) hashes of the guest programs in a shader dump."""
    frag, vert = set(), set()
    for f in sorted(Path(folder).glob('pipe*.fp.txt')):
        text = f.read_text(errors='replace')
        for out, name in ((frag, 'fp'), (vert, 'vp')):
            m = re.search(r'^%s ([0-9a-f]{16})$' % name, text, re.M)
            if m and m.group(1) != '0' * 16:
                out.add(m.group(1))
    return frag, vert


def table_programs(tree):
    """(fragment, vertex) hashes the checkout draws natively: the hand-written
    programs and the local tables (src/native/)."""
    def of(path):
        try:
            return set(re.findall(r'^\s*\{ 0x([0-9a-f]{16})ull, "', path.read_text(), re.M))
        except OSError:
            return set()
    return (of(tree / 'port/graphics/rsx_engine_bridge.c') | of(tree / 'src/native/rsx_native_programs.inc'),
            of(tree / 'src/native/rsx_native_vertex_programs.inc'))


def shaders_result(folder, tree, ended='ok'):
    frag, vert = dumped_programs(folder)
    have_f, have_v = table_programs(tree)
    new_f, new_v = sorted(frag - have_f), sorted(vert - have_v)
    verdict = 'CRASHED' if ended == 'crashed' else 'redo (%s)' % ended if ended != 'ok' else 'ok' if frag else 'nothing dumped'
    return {'verdict': verdict, 'ended': ended, 'counts': {}, 'programs': [len(frag), len(vert)], 'new': [new_f, new_v],
            'detail': '%d pixel and %d vertex programs, %d and %d not in the tables' % (len(frag), len(vert), len(new_f), len(new_v))}


NATIVE_LINE = re.compile(r'\[native-shaders\] (\d+) draws: vertex (\d+) native; pixel (\d+) native, (\d+) by translation(?: \(([^)]*)\))?')


NATIVE_VERTEX = re.compile(r'\[native-shaders\] vertex by translation: ([0-9a-f]{16}) (\d+)')
NATIVE_PROGRAMS = re.compile(r'\[native-shaders\] (pixel|vertex) by program: ([0-9a-f; ]+)')
NATIVE_FIRST = re.compile(r'\[native-shaders\] first draw: (pixel|vertex) ([0-9a-f]{16})')


def native_used(log):
    """Draws of each native program. 0: drawn, but only after the last count."""
    used = {'pixel': {}, 'vertex': {}}
    for m in NATIVE_FIRST.finditer(log):
        used[m.group(1)].setdefault(m.group(2), 0)
    for m in NATIVE_PROGRAMS.finditer(log):
        for h, n in re.findall(r'\b([0-9a-f]{16}) (\d+)', m.group(2)):
            used[m.group(1)][h] = used[m.group(1)].get(h, 0) + int(n)
    return used


def native_result(log, ended='ok'):
    """What PORT_NATIVE_DEBUG counted over the whole run."""
    draws = vertex = pixel = translated = 0
    programs = {}
    for m in NATIVE_LINE.finditer(log):
        draws += int(m.group(1)); vertex += int(m.group(2)); pixel += int(m.group(3)); translated += int(m.group(4))
        # The list is printed in pieces: another thread's message can land inside it.
        for h, n in re.findall(r'\b([0-9a-f]{16}) (\d+)', m.group(5) or ''):
            programs[h] = programs.get(h, 0) + int(n)
    for h, n in NATIVE_VERTEX.findall(log):
        programs['vp ' + h] = programs.get('vp ' + h, 0) + int(n)
    failed = log.count('did not build')
    if failed:
        verdict = 'SHADER FAILED TO BUILD'
    elif ended == 'crashed':
        verdict = 'CRASHED'
    elif ended != 'ok':
        verdict = 'redo (%s)' % ended
    elif not draws:
        verdict = 'nothing counted'
    else:
        verdict = 'ok' if not translated and vertex == draws else 'partly translated'
    return {'verdict': verdict, 'ended': ended, 'counts': {}, 'draws': draws, 'translated': translated,
            'vertex_translated': draws - vertex, 'programs': programs, 'used': native_used(log),
            'detail': '%s draws; by translation: pixel %s, vertex %s' % tuple(format(x, ',') for x in (draws, translated, draws - vertex))}


def base_env():
    env = dict(os.environ)
    env.setdefault('PS3RECOMP_VK_DEVICE', '0')
    return env


def offline_verdict(code, text):
    if code:
        return 'FAILED'
    last = text.strip().split('\n')[-1] if text.strip() else ''
    return 'skipped' if re.search(r': skipped \(', last) else 'ok'


def run_offline(trees, out, say):
    """The tests of each tree: some use its own generated sources."""
    results = {}
    for tree in trees:
        for t in sorted((tree / 'tests').glob('test_*')):
            if t.suffix not in ('.py', '.sh'):
                continue
            cmd = [sys.executable, str(t)] if t.suffix == '.py' else ['bash', str(t)]
            start = time.monotonic()
            try:
                p = subprocess.run(cmd, cwd=tree, capture_output=True, text=True, timeout=1800)
                text, code = p.stdout + p.stderr, p.returncode
            except subprocess.TimeoutExpired:
                text, code = 'timed out', 124
            key = '%s %s' % (tree.name, t.name)
            (out / (key.replace(' ', '-') + '.txt')).write_text(text)
            results[key] = {'verdict': offline_verdict(code, text), 'seconds': round(time.monotonic() - start, 1),
                            'last': text.strip().split('\n')[-1][:160] if text.strip() else ''}
            say('offline %s: %s' % (key, results[key]['verdict']))
    return results


def bench(tree, binary, out, seconds, env, tutorial):
    """One bench_combat run; its JSON run, or None."""
    out.mkdir(parents=True, exist_ok=True)
    result = out / 'r.json'
    if not result.exists():
        ready()
        cmd = [sys.executable, str(tree / 'scripts/perf/bench_combat.py'), '--binary', str(binary), '--runs', '1',
               '--seconds', str(seconds), '--json', str(result), '--keep-logs', str(out)]
        if tutorial.exists():
            cmd += ['--tutorial-ref', str(tutorial)]
        with open(out / 'out.txt', 'w') as f:
            p = subprocess.Popen(cmd + env, cwd=tree, env=base_env(), stdout=f, stderr=subprocess.STDOUT, start_new_session=True)
            try:
                p.wait(timeout=seconds + 700)
            except (subprocess.TimeoutExpired, KeyboardInterrupt) as e:
                # The benchmark's game is in a group of its own: ask, then insist.
                p.send_signal(signal.SIGINT)
                try:
                    p.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    p.kill()
                stop_game(binary)
                if isinstance(e, KeyboardInterrupt):
                    raise
    try:
        return json.loads(result.read_text())['runs'][0]
    except (OSError, ValueError, LookupError):
        return None


def stop_game(binary):
    """The games started from this executable, and no others."""
    target = str(Path(binary).resolve())
    for p in Path('/proc').glob('[0-9]*/exe'):
        try:
            if os.readlink(p) == target:
                os.kill(int(p.parent.name), signal.SIGKILL)
        except OSError:
            pass


def run_fight(trees, out, seconds, tutorial, say):
    results = {}
    for tree in trees:
        d = out / tree.name
        run = bench(tree, tree / 'build-vulkan' / NAME, d, seconds, ['PORT_PPU_NATIVE=check'], tutorial)
        logs = sorted(d.glob('run*.log'))
        log = logs[0].read_text(errors='replace') if logs else ''
        if run is None:
            # no result is kept, so the next call does this one again
            tail = (d / 'out.txt').read_text(errors='replace')[-300:] if (d / 'out.txt').exists() else ''
            results[tree.name] = {'verdict': 'redo (no result)', 'counts': {}, 'tail': tail}
        else:
            results[tree.name] = check_result(log)
            results[tree.name]['fps'] = run['avg_fps']
        say('fight %s: %s' % (tree.name, results[tree.name]['verdict']))
    return results


PAD = {'circle': '0x2000', 'cross': '0x4000', 'square': '0x8000', 'triangle': '0x1000', 'down': '0x0040', 'start': '0x0008'}


class Driver:
    """drive_game.sh on one boot of the game."""
    def __init__(self, tree, work, save, env):
        self.tree, self.work, self.unpauses = tree, work, 0
        self.stick = work / 'stick'
        self.env = base_env()
        self.env.update(DRIVE_DIR=str(work / 'drive'),
                        DRIVE_ENV=' '.join(env + ['PORT_GCM_FRAME_STATS=30', 'PAD_STICK=128,128,128,128', 'PAD_ALWAYS_CHANGE=1',
                                                  'PORT_PAD_STICK_FILE=%s' % self.stick]))
        self.save = save
        self.pid = None

    def call(self, *args):
        return subprocess.run(['bash', str(self.tree / 'scripts/perf/drive_game.sh'), *map(str, args)], cwd=self.tree,
                              env=self.env, capture_output=True, text=True).stdout

    def start(self):
        self.move(128, 128)
        self.call('start', self.save)
        self.pid = int((self.work / 'drive/pid').read_text())

    def move(self, x, y):
        self.stick.write_text('%d %d\n' % (x, y))

    def press(self, button, wait, polls=6):
        self.call('press', PAD[button], polls)
        time.sleep(wait)

    def alive(self):
        try:
            return (Path('/proc/%d/stat' % self.pid).read_text().rsplit(')', 1)[1].split()[0]) != 'Z'
        except (OSError, TypeError):
            return False

    def log(self):
        try:
            return (self.work / 'drive/game.log').read_text(errors='replace')
        except OSError:
            return ''

    def draws(self):
        d = fstat_draws(self.log())
        return d[-1] if d else 0

    def unpause(self, detector):
        """Close a START prompt (or a menu) that stopped the fight. By the
        window when there is a reference of the prompt, as the scene may go on
        behind it, else by the draws standing still. Returns the presses."""
        presses = 0
        # START closes a prompt and the pause menu, CIRCLE a dialogue, CROSS a
        # screen opened from the pause menu (the special moves list).
        order = ('start', 'start', 'start', 'circle', 'cross', 'start', 'circle', 'cross', 'start', 'start')
        for attempt, button in enumerate(order):
            prompt = False
            if detector and attempt == 0:
                self.call('shot', 'look')
                try:
                    prompt = detector.seen(read_ppm(self.work / 'drive/shot.ppm'))
                except (OSError, ValueError, EOFError):
                    pass
            if not self.alive() or not (prompt or frozen(fstat_draws(self.log()))):
                break
            if attempt == 2:
                self.call('shot', 'paused')         # not a plain prompt: keep what it was
            self.press(button, 4, 30)
            presses += 1
        return presses

    def stop(self):
        for sig in (signal.SIGTERM, signal.SIGKILL):
            if not self.alive():
                return
            os.kill(self.pid, sig)
            for _ in range(20):
                if not self.alive():
                    return
                time.sleep(0.5)


def play_mission(g, index, seconds, detector=None):
    """From boot into Free Mission entry `index`, with a rider that changes with
    it, then fight: forward, turning now and then, attacking."""
    time.sleep(22)
    for _ in range(6):
        g.press('circle', 5, 10)                        # video, title, notices
    g.press('down', 1, 4); g.press('down', 1, 4)
    g.press('circle', 4); g.press('circle', 4)          # Free Mission, normal
    for _ in range(index):
        g.press('down', 0.8, 4)
    g.press('circle', 4)
    for _ in range(index % 5):
        g.press('down', 0.8, 4)
    for wait in (4, 5, 4, 12):                          # rider, yes, start, yes
        g.press('circle', wait)
    for _ in range(25):
        if g.draws() > 250 or not g.alive():
            break
        g.press('circle', 3)
    g.press('circle', 3); g.press('circle', 3)
    g.unpauses += g.unpause(detector)
    end, k = time.monotonic() + seconds, 0
    while time.monotonic() < end and g.alive():
        if k % 4 == 3:
            started = time.monotonic()
            g.unpauses += g.unpause(detector)
            end += time.monotonic() - started       # the time is for fighting
        g.move(*((128, 10), (128, 10), (128, 10), (60, 30), (200, 40), (128, 128))[k % 6])
        if k % 4 == 1:
            time.sleep(1.5)
        g.press('square', 0.7); g.press('square', 0.5)
        if k % 6 == 0:
            g.press('triangle', 1)
        if k % 8 == 3:
            g.press('circle', 0.8)
        k += 1
        if k == 20:
            g.call('shot', 'fight')
    g.move(128, 128)


def mission_env(part, d):
    """The variables of a mission, by what is looked at."""
    if part == 'shaders':
        return ['PORT_NATIVE_SHADERS=0', 'RSX_ENGINE_SHADER_DUMP=%s' % (d / 'dump')]
    if part == 'native':        # PORT_NATIVE_DEBUG=0: the counts, without the solid colour
        return ['PORT_NATIVE_PASS=hud', 'PORT_NATIVE_3D=draw', 'PORT_NATIVE_SHADERS=1', 'PORT_NATIVE_DEBUG=0',
                'RSX_ENGINE_SHADER_DUMP=%s' % (d / 'dump')]     # only the programs the tables do not have
    return ['PORT_PPU_NATIVE=check']


def mission_result(part, tree, d, log, ended):
    if part == 'shaders':
        return shaders_result(d / 'dump', tree, ended)
    if part == 'native':
        r = native_result(log, ended)
        frag, vert = dumped_programs(d / 'dump')
        have_f, have_v = table_programs(tree)
        r['collected'] = [sorted(frag - have_f), sorted(vert - have_v)]
        return r
    return check_result(log, ended)


def run_missions(part, trees, out, save, missions, seconds, tutorial, say):
    results = {}
    detector = TutorialDetector(tutorial) if tutorial.exists() else None
    for tree in trees:
        for i in missions:
            key = '%s mission %d' % (tree.name, i)
            d = out / tree.name / ('m%d' % i)
            done = d / 'result.json'
            old = d / 'drive/game.log'
            if done.exists() and not (old.exists() and paused_share(old.read_text(errors='replace')) > 0.4):
                results[key] = json.loads(done.read_text())
                say('%s %s: %s (kept)' % (part, key, results[key]['verdict']))
                continue
            ready()
            d.mkdir(parents=True, exist_ok=True)
            if part in ('shaders', 'native'):
                # this boot's only: the names are pipeline numbers
                (d / 'dump').mkdir(exist_ok=True)
                for f in (d / 'dump').glob('pipe*'):
                    f.unlink()
            g = Driver(tree, d, save, mission_env(part, d))
            try:
                g.start()
                play_mission(g, i, seconds, detector)
                alive = g.alive()
            finally:
                g.stop()
            log = g.log()
            r = mission_result(part, tree, d, log, how_it_ended(log, alive))
            r['stage'] = (stages_of(log) or ['?'])[0]
            fine = r['verdict'] in ('ok', 'partly translated')
            if fine and r['stage'] == '?':
                r['verdict'] = 'redo (no stage reached)'
            r['paused'] = round(paused_share(log), 2)
            r['start_presses'] = g.unpauses
            if fine and r['paused'] > 0.4:
                r['verdict'] = 'redo (paused)'
            shot = d / 'drive/fight.png'
            if shot.exists():
                shutil.copy2(shot, d / 'fight.png')
            results[key] = r
            done.unlink(missing_ok=True)
            if not r['verdict'].startswith('redo'):
                done.write_text(json.dumps(r, indent=1))
            say('%s %s (%s): %s%s' % (part, key, r['stage'], r['verdict'], ', ' + r['detail'] if 'detail' in r else ''))
    return results


def run_stages(*args):
    return run_missions('stages', *args)


def missing_programs(results):
    """{hash: [runs]} of the programs no table has (shaders) or that went by
    translation (native), over every run."""
    out = {}
    for part in ('shaders', 'native'):
        for key, r in results.get(part, {}).items():
            found = r['new'][0] + ['vp ' + h for h in r['new'][1]] if part == 'shaders' else r.get('programs', {})
            for h in found:
                out.setdefault(h, set()).add('%s (%s)' % (key, r.get('stage', '?')))
    return {h: sorted(v) for h, v in sorted(out.items())}


def round_order(variants, i):
    """Round i (from 1): each order is followed by its reverse (A B, B A, ...),
    and the start moves on, so no variant keeps a place."""
    k = (i - 1) // 2 % len(variants)
    order = variants[k:] + variants[:k]
    return order[::-1] if i % 2 == 0 else order


def run_ab(variants, out, rounds, seconds, tutorial, say):
    runs = {name: [] for name, _, _ in variants}
    for i in range(1, rounds + 1):
        order = round_order(variants, i)
        for name, binary, env in order:
            r = bench(ROOT, binary, out / ('%s%d' % (name, i)), seconds, env, tutorial)
            if r and not usable(r):
                r = None
            runs[name].append(r)
            say('ab %s %d: %s' % (name, i, 'worst 5 s %.1f, %.1f fps' % (r['worst5_fps'], r['avg_fps']) if r else 'no result'))
    results, last = [], None
    for name, _, _ in variants:
        good = [r for r in runs[name] if r]
        row = {'name': name, 'runs': len(good), 'worst5': [r['worst5_fps'] if r else None for r in runs[name]]}
        if good:
            row['worst5_mean'] = round(statistics.mean(r['worst5_fps'] for r in good), 2)
            row['avg_fps'] = round(statistics.mean(r['avg_fps'] for r in good), 1)
            row['p99_ms'] = round(statistics.mean(r['p99_ms'] for r in good), 1)
            row['busy_at_650'] = round(adjusted_busy(good), 2)
        if last:
            pairs = [(a['worst5_fps'], b['worst5_fps']) for a, b in zip(runs[last], runs[name]) if a and b]
            row['against'] = last
            row['verdict'], gain = compare([p[0] for p in pairs], [p[1] for p in pairs])
            row['gain'] = round(gain, 2)
        results.append(row)
        last = name
    return results


# ---- report ----------------------------------------------------------------

def used_programs(results):
    """[((kind, hash), (draws, runs))] of the native part, fewest draws first."""
    total = {}
    for r in results.get('native', {}).values():
        for kind, programs in r.get('used', {}).items():
            for h, n in programs.items():
                draws, runs = total.get((kind, h), (0, 0))
                total[kind, h] = (draws + n, runs + 1)
    return sorted(total.items(), key=lambda x: (x[1][0], x[0]))


def report(results):
    out = ['# Test report', '']
    bad = []
    if 'offline' in results:
        out += ['## Offline tests', '', '| Test | Result | Seconds |', '|---|---|---|']
        for k, v in results['offline'].items():
            out.append('| %s | %s | %s |' % (k, v['verdict'], v['seconds']))
            if v['verdict'] == 'FAILED':
                bad.append('offline: %s failed (%s)' % (k, v['last']))
        out.append('')
    for part, title in (('fight', 'Fight in checking mode'), ('stages', 'Other stages in checking mode'),
                        ('shaders', 'Shader dumps'), ('native', 'Native passes and shaders')):
        if part not in results:
            continue
        out += ['## ' + title, '', '| Run | Stage | Result | Checked |', '|---|---|---|---|']
        for k, v in results[part].items():
            checked = ', '.join('%s %s' % (n, format(c[0], ',')) for n, c in v['counts'].items())
            out.append('| %s | %s | %s | %s |' % (k, v.get('stage', 'STG02'), v['verdict'], v.get('detail') or checked or '-'))
            if v['verdict'] != 'ok':
                bad.append('%s: %s: %s' % (part, k, v['verdict']))
        out.append('')
    missing = missing_programs(results)
    if missing:
        out += ['## Programs without a native shader', '', '| Program | Seen in |', '|---|---|']
        out += ['| %s | %s |' % (h, ', '.join(v[:4]) + (' and %d more' % (len(v) - 4) if len(v) > 4 else '')) for h, v in missing.items()]
        out.append('')
    used = used_programs(results)
    if used:
        out += ['## Native programs drawn', '', 'Fewest draws first. 0: drawn only after the last count of a run.', '',
                '| Program | Draws | Runs |', '|---|---|---|']
        out += ['| %s %s | %s | %d |' % (kind, h, format(n, ','), runs) for (kind, h), (n, runs) in used]
        out.append('')
    if 'ab' in results:
        out += ['## A/B', '', '| Variant | Worst 5 s (fps) | Runs | Average fps | p99 ms | Busy ms at 650 draws | Against | Verdict |',
                '|---|---|---|---|---|---|---|---|']
        for r in results['ab']:
            out.append('| %s | %s | %d | %s | %s | %s | %s | %s |' % (
                r['name'], r.get('worst5_mean', '-'), r['runs'], r.get('avg_fps', '-'), r.get('p99_ms', '-'),
                r.get('busy_at_650', '-'), r.get('against', '-'),
                '%s (%+.2f fps)' % (r['verdict'], r['gain']) if 'verdict' in r else '-'))
            if r.get('verdict') in ('worse', 'mostly worse', 'tie', 'too few runs'):
                bad.append('ab: %s against %s: %s' % (r['name'], r['against'], r['verdict']))
        out.append('')
    if results.get('stopped'):
        bad.insert(0, 'stopped early: ' + results['stopped'])
    out[2:2] = ['**Everything passed.**' if not bad else '**To look at:**', ''] + ['- ' + b for b in bad] + ([''] if bad else [])
    return '\n'.join(out) + '\n'


def parse_missions(text):
    out = []
    for part in text.split(','):
        a, _, b = part.partition('-')
        out += range(int(a), int(b or a) + 1)
    return out


def parse_variant(text):
    name, _, rest = text.partition('=')
    binary, *env = rest.split(',')
    if not re.fullmatch(r'[A-Za-z][\w-]*', name) or not binary or any('=' not in e for e in env):
        raise argparse.ArgumentTypeError('expected name=<executable>[,ENV=VALUE...]: ' + text)
    return name, Path(binary).resolve(), env


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--parts', default='offline,fight,stages,ab')
    ap.add_argument('--tree', type=Path, action='append', help='checkouts to test and play (default: this one)')
    ap.add_argument('--save', type=Path, help='savedata folder with Free Mission open')
    ap.add_argument('--missions', type=parse_missions, default=parse_missions('1-12'))
    ap.add_argument('--variant', type=parse_variant, action='append', default=[])
    ap.add_argument('--rounds', type=int, default=5)
    ap.add_argument('--fight-seconds', type=int, default=120)
    ap.add_argument('--stage-seconds', type=int, default=75)
    ap.add_argument('--ab-seconds', type=int, default=60)
    ap.add_argument('--tutorial-ref', type=Path, default=ROOT / 'analysis/bench/tutorial_start.ppm')
    args = ap.parse_args()
    parts = args.parts.split(',')
    if set(parts) - {'offline', 'fight', 'stages', 'shaders', 'native', 'ab'}:
        ap.error('unknown part in --parts')
    trees = [t.resolve() for t in args.tree or [ROOT]]
    missions = bool({'stages', 'shaders', 'native'} & set(parts))
    if missions and not (args.save and (args.save / 'SAVEDATA.DAT').is_file()):
        ap.error('stages, shaders and native need --save <folder with SAVEDATA.DAT>')
    if missions and args.save.name != SAVE_ID:
        ap.error('--save: the folder must be named ' + SAVE_ID)
    if 'ab' in parts and len(args.variant) < 2:
        ap.error('ab needs at least two --variant')
    for name, binary, _ in args.variant:
        if not os.access(binary, os.X_OK):
            ap.error('--variant %s: %s is not executable' % (name, binary))
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    results = {}

    def say(text):
        print('%s  %s' % (time.strftime('%H:%M:%S'), text), flush=True)

    def write():
        (out / 'results.json').write_text(json.dumps(results, indent=1))
        (out / 'report.md').write_text(report(results))
    try:
        for part in parts:
            (out / part).mkdir(exist_ok=True)
            if part == 'offline':
                results[part] = run_offline(trees, out / part, say)
            elif part == 'fight':
                results[part] = run_fight(trees, out / part, args.fight_seconds, args.tutorial_ref, say)
            elif part in ('stages', 'shaders', 'native'):
                results[part] = run_missions(part, trees, out / part, args.save.resolve(), args.missions, args.stage_seconds, args.tutorial_ref, say)
            else:
                results[part] = run_ab(args.variant, out / part, args.rounds, args.ab_seconds, args.tutorial_ref, say)
            write()
    except (Stop, KeyboardInterrupt) as e:
        results['stopped'] = str(e) or 'interrupted'
        say('stopped: %s (the same command continues)' % results['stopped'])
    write()
    print('\n' + (out / 'report.md').read_text())
    text = (out / 'report.md').read_text()
    return 0 if '**Everything passed.**' in text else 1


if __name__ == '__main__':
    sys.exit(main())
