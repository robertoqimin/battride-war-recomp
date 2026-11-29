#!/usr/bin/env python3
"""Benchmark heavy combat: the same scripted route as pgo_train.py, then measured fighting.

Each run boots the game, gets through the menus and the tutorial with scripted
presses, waits until the first fight is on screen (more than 550 draws a
frame), attacks for --seconds and records every guest frame (PORT_FRAME_TIMES)
and the CPU time of each thread. Runs are reported one by one and together:

  avg fps        frames / seconds over the measured window
  p95 / p99 ms   95th / 99th percentile frame interval
  >16.7 / >33 ms frames that missed 60 / 30 fps
  1% low         fps from the slowest 1% of frames
  worst 5 s      lowest fps over any 5-second span
  busy ms        mean frame interval without the game's frame limiter wait (0.6.1+); its
                 p95, and potential fps = 1000 / busy ms: what the build could reach uncapped
  threads        busiest threads, % of one CPU, over the window

usage: bench_combat.py --binary <game executable> [--runs 3] [--seconds 60]
                       [--label name] [--json out.json] [-- extra ENV=VALUE ...]
The game, firmware and save data come from the repository's game/, firmware/
and gamedata/ folders; the save is copied, never written.

Tutorial prompts pause the first fight while the scene keeps animating behind
them, so a steady draw count does not show them. With a reference image
(--tutorial-ref, made once from a frame of your own game with
--make-tutorial-ref; it stays local, in analysis/), every 2.5 s one frame of
the window is read and START is pressed when the prompt's START label is on
screen.

On Windows, run it from the MSYS2 UCRT64 shell (the game's DLLs) with ffmpeg on
PATH. There is no /proc there: no per-thread CPU, --pin or --stacks.
"""
import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import statistics
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
COMBAT_DRAWS = 550
WINDOWS = os.name == 'nt'
CLK_TCK = 100 if WINDOWS else os.sysconf('SC_CLK_TCK')
# The game in a process group of its own, so the whole group can be stopped.
NEW_GROUP = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP} if WINDOWS else {'start_new_session': True}


def kill_group(proc):
    if WINDOWS:
        proc.kill()
    else:
        os.killpg(proc.pid, signal.SIGKILL)


def thread_times(pid):
    """{tid: (name, utime+stime ticks)} for every thread of pid."""
    out = {}
    if WINDOWS:
        return out

    for task in Path('/proc/%d/task' % pid).iterdir():
        try:
            stat = (task / 'stat').read_text()
            name = stat[stat.index('(') + 1:stat.rindex(')')]
            fields = stat[stat.rindex(')') + 2:].split()
            out[int(task.name)] = (name, int(fields[11]) + int(fields[12]))
        except (OSError, ValueError):
            pass
    return out


# The START label of the tutorial prompt, as a 1280x720 frame of the window:
# the reference is a crop of this rectangle (the label with a margin, as it
# bobs a few pixels) from one frame with the prompt on screen.
TUT_RECT = (1032, 432, 1118, 493)          # x0, y0, x1, y1, with a margin for the bob
TUT_INNER = 8                              # the label itself is the rectangle less this margin


def read_ppm(path):
    data = path.read_bytes()
    head, rest = data.split(b'\n', 1)
    if head.strip() != b'P6':
        raise ValueError('not a binary PPM')
    dims, rest = rest.split(b'\n', 1)
    while dims.startswith(b'#'):
        dims, rest = rest.split(b'\n', 1)
    w, h = map(int, dims.split())
    _, pixels = rest.split(b'\n', 1)
    if len(pixels) < w * h * 3:
        raise EOFError('still being written')
    return w, h, pixels


def make_tutorial_ref(frame, out):
    w, h, px = read_ppm(frame)
    x0, y0, x1, y1 = TUT_RECT
    if (w, h) != (1280, 720):
        raise SystemExit('the frame must be 1280x720')
    rows = b''.join(px[(y * w + x0) * 3:(y * w + x1) * 3] for y in range(y0, y1))
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(b'P6\n%d %d\n255\n' % (x1 - x0, y1 - y0) + rows)


class TutorialDetector:
    """The prompt's START label: its white pixels white and the dark box
    around them dark."""
    def __init__(self, ref_path):
        rw, rh, rpx = read_ppm(ref_path)
        m = TUT_INNER
        self.bright, self.dark = [], []
        for y in range(m, rh - m):
            for x in range(m, rw - m):
                i = (y * rw + x) * 3
                r, g, b = rpx[i], rpx[i + 1], rpx[i + 2]
                if r > 200 and g > 200 and b > 200:
                    self.bright.append((x - m, y - m))
                elif r + g + b < 120:
                    self.dark.append((x - m, y - m))
        if len(self.bright) < 50 or len(self.dark) < 200:
            raise SystemExit('%s does not look like the START label' % ref_path)

    def seen(self, frame):
        """Where the label is drawn, at any shift of up to TUT_INNER pixels
        (it bobs a few). By contrast, not brightness: the label fades in and
        out and the box over the scene is darker or lighter with what is
        behind it, but the label's pixels stay well above the box's."""
        w, h, px = frame
        if (w, h) != (1280, 720):
            return False
        m = TUT_INNER
        def lum(ox, oy, pts):
            out = []
            for bx, by in pts:
                i = ((oy + by) * w + ox + bx) * 3
                out.append(px[i] + px[i + 1] + px[i + 2])
            return out
        box = sorted(lum(TUT_RECT[0] + m, TUT_RECT[1] + m, self.dark))
        level = box[len(box) * 3 // 4] + 240       # above the box's lighter quarter
        miss_max = 0.15 * len(self.bright)
        for dy in range(0, 2 * m + 1):
            for dx in range(0, 2 * m + 1):
                ox, oy = TUT_RECT[0] + dx, TUT_RECT[1] + dy
                misses = 0
                for bx, by in self.bright:
                    i = ((oy + by) * w + ox + bx) * 3
                    if px[i] + px[i + 1] + px[i + 2] <= level:
                        misses += 1
                        if misses > miss_max:
                            break
                if misses <= miss_max:
                    return True
        return False


def run_once(binary, seconds, extra_env, work, stacks=0, pin=0, prefix=(), dump=None, tutorial=None):
    shutil.copytree(ROOT / 'gamedata', work / 'gamedata')
    pad = work / 'pad.txt'
    pad.touch()
    frames = work / 'frames.csv'
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(('PAD_', 'PORT_')) and k != 'LD_LIBRARY_PATH'}
    env.update(PS3_GAMEDATA_ROOT=str(work / 'gamedata'), PS3_VFS_ROOT=str(ROOT / 'game'),
               PS3_DEV_FLASH=str(ROOT / 'firmware/dev_flash'), PS3RECOMP_VK_WINDOW='1',
               PS3RECOMP_VK_GUEST_PROGRAMS='1', PORT_GCM_EXPAND_BUFFERS='0', PAD_FILE=str(pad),
               PAD_STICK='128,128,128,128', PAD_NO_KEYBOARD='1', PAD_ALWAYS_CHANGE='1',
               PORT_GCM_FRAME_STATS='30', PORT_FRAME_TIMES=str(frames))
    env.update(extra_env)
    window_ppm, trigger = work / 'window.ppm', work / 'dump-now'
    if dump or tutorial:
        env.update(PORT_WINDOW_DUMP=str(window_ppm), PORT_WINDOW_DUMP_TRIGGER=str(trigger))
    probe = {'pending': None, 'next': 0.0, 'dismissed': 0, 'seen_at': []}

    def look(now, dump_now=False):
        """Advance the window-frame reader: request a frame every 2.5 s (or
        for --dump), and when one is in, copy it for --dump or check it for
        the tutorial prompt. True when the prompt is on screen."""
        if probe['pending']:
            if trigger.exists() or not window_ppm.exists():
                return False
            kind = probe['pending']
            try:
                frame = read_ppm(window_ppm)
            except (EOFError, ValueError):
                return False                     # the game is still writing it
            except OSError:
                probe['pending'] = None
                return False
            probe['pending'] = None
            if kind == 'dump':
                shutil.copy2(window_ppm, dump)
                return False
            return bool(tutorial and tutorial.seen(frame))
        if dump_now or (tutorial and now >= probe['next']):
            window_ppm.unlink(missing_ok=True)
            trigger.touch()
            probe['pending'] = 'dump' if dump_now else 'look'
            probe['next'] = now + 2.5
        return False
    log_path = work / 'run.log'
    with log_path.open('w') as log:
        proc = subprocess.Popen([*prefix, str(binary), str(ROOT / 'game/EBOOT.ELF')], cwd=ROOT, env=env,
                                stdout=log, stderr=subprocess.STDOUT, **NEW_GROUP)
        try:
            start, next_press = time.monotonic(), time.monotonic() + 15
            while True:
                if proc.poll() is not None or time.monotonic() - start > 600:
                    raise RuntimeError('combat not reached; see ' + str(log_path))
                draws = re.findall(r'\[fstat\] flips=30.*?draws=(\d+)/frame', log_path.read_text(errors='replace'))
                if draws and int(draws[-1]) > COMBAT_DRAWS:
                    break
                if time.monotonic() >= next_press:      # CIRCLE: confirm menus and dialogue
                    pad.write_text('0x2000 60\n')
                    next_press = time.monotonic() + 7
                time.sleep(.5)
            # START dismisses the tutorial prompt that pauses the first fight.
            # It can appear after the draw count first passes the threshold, so
            # press until the scene moves: a paused frame repeats the same draw
            # count in every [fstat] line.
            for attempt in range(10):
                if tutorial:
                    # with the detector, press START only while the prompt shows
                    until = time.monotonic() + 8
                    while time.monotonic() < until:
                        if look(time.monotonic()):
                            pad.write_text('0x0008 40\n')
                            probe['dismissed'] += 1
                            until = time.monotonic() + 4
                        time.sleep(.1)
                    break
                pad.write_text('0x0008 40\n')
                time.sleep(4)
                recent = [int(d) for d in re.findall(r'\[fstat\] flips=30.*?draws=(\d+)/frame',
                                                     log_path.read_text(errors='replace'))[-5:]]
                if len(set(recent)) > 1:
                    break
            else:
                raise RuntimeError('the first fight stayed paused; see ' + str(log_path))
            if pin:
                pin_busiest(proc.pid, pin)
            t0_cpu, t0 = thread_times(proc.pid), time.monotonic()
            t0_ms = (t0 - start) * 1000.0
            print('combat measured from %.0f s after start' % (t0 - start), flush=True)
            next_press, samples, next_sample = 0, [], t0 + 5
            next_check, checked_at, unfreezes = t0 + 1, 0, 0
            dump_at = t0 + min(10.0, seconds / 2) if dump else None
            while time.monotonic() - t0 < seconds:
                # Diagnostics only: each eu-stack snapshot stops the game briefly.
                if stacks and len(samples) < stacks and time.monotonic() >= next_sample:
                    samples.append(subprocess.run(['eu-stack', '-p', str(proc.pid), '-n', '24'],
                                                  capture_output=True, text=True).stdout)
                    next_sample = time.monotonic() + max(1.0, (seconds - 10) / stacks)
                if proc.poll() is not None:
                    raise RuntimeError('the game exited during the benchmark; see ' + str(log_path))
                if dump_at and time.monotonic() >= dump_at and not probe['pending']:   # one fight frame to --dump
                    look(time.monotonic(), dump_now=True)
                    dump_at = None
                elif look(time.monotonic()):            # the tutorial prompt: START closes it
                    pad.write_text('0x0008 40\n')
                    probe['dismissed'] += 1
                    probe['seen_at'].append(round(time.monotonic() - t0, 1))
                    next_press = time.monotonic() + 1.5
                # Later tutorial prompts pause the fight too, 15-30 s into it,
                # and SQUARE does not close them: the window was then mostly a
                # still screen at the game's 60 fps cap. A pause shows as the
                # same draw count in four [fstat] lines in a row; START closes
                # a prompt (and the pause menu), CIRCLE a dialogue box.
                if time.monotonic() >= next_check:
                    next_check = time.monotonic() + 1.0
                    recent = re.findall(r'\[fstat\] flips=30.*?draws=(\d+)/frame',
                                        log_path.read_text(errors='replace'))
                    if len(recent) >= checked_at + 4 and len(set(recent[-4:])) == 1:
                        pad.write_text('0x0008 40\n' if unfreezes % 2 == 0 else '0x2000 40\n')
                        unfreezes += 1
                        checked_at = len(recent)
                        next_press = time.monotonic() + 1.5
                if time.monotonic() >= next_press:      # SQUARE: attack
                    pad.write_text('0x8000 18\n')
                    next_press = time.monotonic() + 1.5
                time.sleep(.05)
            t1_cpu, wall = thread_times(proc.pid), time.monotonic() - t0
        finally:
            if proc.poll() is None:
                kill_group(proc)
                proc.wait()
    # Frame log times are from the game's own start; the window is the last
    # `seconds` of what it wrote before the kill.
    # frame,elapsed_ms,interval_ms[,limiter_wait_ms,busy_ms]: busy_ms since 0.6.1.
    rows = [line.split(',') for line in frames.read_text().splitlines()[1:] if line.count(',') in (2, 4)]
    busy_by_frame = {int(r[0]): float(r[4]) for r in rows if len(r) == 5}
    elapsed = [float(r[1]) for r in rows]
    end = elapsed[-1]
    window = [(int(r[0]), float(r[1]), float(r[2])) for r in rows if float(r[1]) >= end - seconds * 1000.0]
    # Each [fstat] line covers 30 guest frames, from the first. Frames in a
    # run of four or more identical draw counts were a paused screen.
    all_draws = [int(d) for d in re.findall(r'\[fstat\] flips=30.*?draws=(\d+)/frame', log_path.read_text(errors='replace'))]
    paused = [False] * len(all_draws)
    i = 0
    while i < len(all_draws):
        j = i
        while j < len(all_draws) and all_draws[j] == all_draws[i]:
            j += 1
        if j - i >= 4:
            paused[i:j] = [True] * (j - i)
        i = j
    first_line = (window[0][0] - 1) // 30 if window else 0
    window = [(t, i, (f - 1) // 30 < len(paused) and paused[(f - 1) // 30], busy_by_frame.get(f, math.nan))
              for f, t, i in window]
    draws = [d for k, d in enumerate(all_draws[first_line:], first_line) if not paused[k]]
    # Guest PPU threads log their host thread id; name them after the guest's.
    text = log_path.read_text(errors='replace')
    guest = dict(re.findall(r'sys_ppu_thread_create tid=(\d+) name="([^"]*)"', text))
    names = {int(h): guest.get(t, 'ppu' + t) for t, h in
             re.findall(r'\[THREAD (\d+)\] host thread started, entry=\S+ hosttid=(\d+)', text)}
    names[proc.pid] = 'main'
    threads = {}
    for tid, (name, ticks) in t1_cpu.items():
        before = t0_cpu[tid][1] if tid in t0_cpu else 0
        threads['%s/%d' % (names.get(tid, name), tid)] = 100.0 * (ticks - before) / CLK_TCK / wall
    if samples:
        (work / 'stacks.txt').write_text('\n\n'.join(samples))
    return (window, threads, stack_summary(samples, names) if stacks else {}, draws, unfreezes,
            probe['dismissed'], probe['seen_at'])


def physical_cores():
    """[[logical cpus of one core], ...] in core order."""
    cores = {}
    for cpu in sorted(os.sched_getaffinity(0)):
        sib = Path('/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list' % cpu).read_text().strip()
        cores.setdefault(sib, []).append(cpu)
    return list(cores.values())


def pin_busiest(pid, count):
    """Experiment: the `count` busiest threads (over 3 s) each get a whole physical core,
    the other threads share the remaining cores."""
    a = thread_times(pid)
    time.sleep(3)
    b = thread_times(pid)
    busy = sorted(b, key=lambda t: -(b[t][1] - a.get(t, (0, 0))[1]))[:count]
    cores = physical_cores()
    rest = [c for core in cores[count:] for c in core]
    for tid in b:
        try:
            os.sched_setaffinity(tid, set(cores[busy.index(tid)]) if tid in busy else set(rest))
        except (OSError, ValueError):
            pass


def stack_summary(samples, names):
    """{tid: [(count, innermost frames)]}: what each thread was doing in the snapshots."""
    out = {}
    for text in samples:
        for block in re.split(r'\n(?=TID )', text):
            m = re.match(r'TID (\d+):', block)
            if not m:
                continue
            frames = re.findall(r'#\d+\s+0x[0-9a-f]+\s+(.*)', block)
            frames = [re.sub(r'\s+-\s+.*', '', f).strip() for f in frames]
            # Skip the C library's wait plumbing to show who waits.
            own = [f for f in frames if not re.match(r'(__|#\d|pthread_cond|clock_nanosleep|nanosleep|ioctl)', f)]
            lead = frames[0] if frames else ''
            out.setdefault(m[1], []).append(' < '.join(([lead] if own[:1] != frames[:1] else []) + own[:4]))
    summary = {}
    for key, tops in out.items():
        counts = {}
        for t in tops:
            counts[t] = counts.get(t, 0) + 1
        summary[key] = sorted(((c, t) for t, c in counts.items()), reverse=True)[:5]
    return summary


def summarise(window):
    """Statistics over the frames of `window` [(time, interval, paused, busy_ms)] that
    were not a paused screen; paused_s is how long the rest lasted. busy_ms is the
    interval without the game's frame limiter wait (nan for builds before 0.6.1)."""
    moving = [(t, i) for t, i, p, _ in window if not p]
    busy = sorted(b for _, i, p, b in window if not p and i > 0 and math.isfinite(b))
    paused_s = sum(i for _, i, p, _ in window if p) / 1000.0
    if len(moving) < 60:
        raise RuntimeError('the fight stayed paused for the whole window')
    intervals = sorted(i for _, i in moving if i > 0)
    n = len(intervals)
    # The worst 5 s within each stretch of uninterrupted fighting, so that a
    # removed pause does not count as missing frames.
    segments, cur = [], []
    for t, i, p, _ in window:
        if p:
            if cur: segments.append(cur)
            cur = []
        else:
            cur.append(t)
    if cur: segments.append(cur)
    worst5 = [sum(1 for u in seg if s <= u < s + 5000) / 5.0
              for seg in segments if seg[-1] - seg[0] > 5000 for s in seg if s <= seg[-1] - 5000]
    slow = intervals[-max(1, n // 100):]
    return {'frames': len(moving), 'avg_fps': round(1000.0 * n / sum(intervals), 1),
            'paused_s': round(paused_s, 1),
            'p95_ms': round(intervals[int(n * .95)], 1), 'p99_ms': round(intervals[int(n * .99)], 1),
            'over_16_7': sum(i > 16.7 for i in intervals), 'over_33': sum(i > 33.4 for i in intervals),
            'low1_fps': round(1000.0 / statistics.mean(slow), 1),
            'worst5_fps': round(min(worst5), 1) if worst5 else 0.0,
            # The frames' own work, without the limiter: what this build could reach.
            'busy_ms': round(statistics.mean(busy), 2) if busy else math.nan,
            'busy_p95_ms': round(busy[int(len(busy) * .95)], 2) if busy else math.nan,
            'busy_p99_ms': round(busy[int(len(busy) * .99)], 2) if busy else math.nan,
            'potential_fps': round(1000.0 / statistics.mean(busy), 1) if busy and statistics.mean(busy) > 0 else math.nan}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--binary', type=Path, required=True)
    ap.add_argument('--runs', type=int, default=3)
    ap.add_argument('--seconds', type=float, default=60)
    ap.add_argument('--label', default='')
    ap.add_argument('--json', type=Path)
    ap.add_argument('--dump', type=Path, help='write one fight frame (10 s in) to this PPM file')
    ap.add_argument('--keep-logs', type=Path, help='copy each run\'s game log here')
    ap.add_argument('--prefix', default='', help='command to start the game through, e.g. gamemoderun')
    ap.add_argument('--pin', type=int, default=0, help='experiment: give the N busiest threads a core each')
    ap.add_argument('--stacks', type=int, default=0, help='eu-stack snapshots per run (diagnostics; perturbs timing)')
    ap.add_argument('--tutorial-ref', type=Path, default=ROOT / 'analysis/bench/tutorial_start.ppm',
                    help='crop of the tutorial prompt\'s START label (see --make-tutorial-ref)')
    ap.add_argument('--make-tutorial-ref', type=Path, metavar='FRAME.ppm',
                    help='write --tutorial-ref from a 1280x720 window frame showing the prompt, and exit')
    ap.add_argument('env', nargs='*', help='extra ENV=VALUE for the game, one per argument')
    args = ap.parse_args()
    if args.make_tutorial_ref:
        make_tutorial_ref(args.make_tutorial_ref, args.tutorial_ref)
        print('wrote', args.tutorial_ref)
        return
    for e in args.env:
        # "A=1 B=2" as one argument would set A to "1 B=2"
        if '=' not in e or re.search(r'\s\w+=', e):
            ap.error('one ENV=VALUE per argument: %r' % e)
    extra = dict(e.split('=', 1) for e in args.env)
    tutorial = TutorialDetector(args.tutorial_ref) if args.tutorial_ref.exists() else None
    if not tutorial:
        print('no %s: tutorial prompts are only caught when they freeze the draw count' % args.tutorial_ref,
              flush=True)
    results = []
    for n in range(args.runs):
        # The scripted menu route sometimes stalls before the fight; that run
        # measured nothing, so start it again (twice at most).
        for attempt in range(3):
            with tempfile.TemporaryDirectory(prefix='bench-') as work:
                try:
                    try:
                        window, threads, stacks, draws, unfreezes, dismissed, seen_at = run_once(
                            args.binary.resolve(), args.seconds, extra, Path(work), args.stacks, args.pin,
                            args.prefix.split(), args.dump.resolve() if args.dump else None, tutorial)
                    finally:
                        if args.keep_logs and (Path(work) / 'run.log').exists():
                            args.keep_logs.mkdir(parents=True, exist_ok=True)
                            shutil.copy2(Path(work) / 'run.log', args.keep_logs / ('run%d.log' % (n + 1)))
                            if (Path(work) / 'stacks.txt').exists():
                                shutil.copy2(Path(work) / 'stacks.txt', args.keep_logs / ('stacks%d.txt' % (n + 1)))
                            if (Path(work) / 'frames.csv').exists():
                                shutil.copy2(Path(work) / 'frames.csv', args.keep_logs / ('frames%d.csv' % (n + 1)))
                    break
                except RuntimeError as e:
                    if attempt == 2 or not ('combat not reached' in str(e) or 'stayed paused' in str(e)):
                        raise
                    print('run %d: %s; retrying' % (n + 1, e), flush=True)
        s = summarise(window)
        s['unfreeze_presses'] = unfreezes
        s['tutorial_prompts'] = {'closed': dismissed, 'seconds_in': seen_at}
        s['draws'] = {'min': min(draws), 'mean': round(statistics.mean(draws)), 'max': max(draws),
                      'distinct': len(set(draws))} if draws else {}
        s['threads'] = {k: round(v, 1) for k, v in sorted(threads.items(), key=lambda kv: -kv[1])[:6]}
        if stacks:
            s['stacks'] = {k: stacks[k.rsplit('/', 1)[1]] for k in s['threads'] if k.rsplit('/', 1)[1] in stacks}
        results.append(s)
        print('run %d: %.1f fps, p95 %.1f ms, >16.7 ms %d, >33 ms %d, 1%% low %.1f, worst 5 s %.1f, busy %.2f ms '
              '(p95 %.2f, potential %.1f fps), paused %.1f s, tutorial prompts %d, draws %s | %s' % (
            n + 1, s['avg_fps'], s['p95_ms'], s['over_16_7'], s['over_33'], s['low1_fps'], s['worst5_fps'],
            s['busy_ms'], s['busy_p95_ms'], s['potential_fps'], s['paused_s'], dismissed,
            '%(min)d-%(max)d' % s['draws'] if s['draws'] else '?',
            ', '.join('%s %.0f%%' % kv for kv in list(s['threads'].items())[:4])), flush=True)
    keys = ('avg_fps', 'p95_ms', 'p99_ms', 'over_16_7', 'over_33', 'low1_fps', 'worst5_fps', 'busy_ms',
            'busy_p95_ms', 'busy_p99_ms', 'potential_fps', 'paused_s')
    mean = {k: round(statistics.mean(r[k] for r in results), 1) for k in keys}
    print('mean: ' + ', '.join('%s %s' % kv for kv in mean.items()))
    if args.json:
        args.json.write_text(json.dumps({'label': args.label, 'binary': str(args.binary), 'env': extra,
                                         'seconds': args.seconds, 'runs': results, 'mean': mean}, indent=2) + '\n')


if __name__ == '__main__':
    main()
