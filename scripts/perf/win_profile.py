"""Summarize a Windows PORT_PROFILE file (port/core/stubs.cpp) for runTaskMain.

usage: win_profile.py <samples> <nm -n output of the same executable> [last seconds]

The "# limiter" line names runTaskMain; samples outside the executable are
grouped by the caller found on the stack and by module. Shares of a thread
are of the sampler wakes ("# ticks"), not of CPU time."""
import bisect
import collections
import re
import sys

PREFERRED = 0x140000000
samples, nm = sys.argv[1], sys.argv[2]
last = int(sys.argv[3]) if len(sys.argv) > 3 else 0

addrs, names = [], []
for line in open(nm):
    p = line.split()
    if len(p) == 3 and p[1] in 'tT' and not p[2].startswith('.weak.'):
        addrs.append(int(p[0], 16)); names.append(p[2])

def clean(n):
    m = re.search(r'(func_[0-9A-F]{8})', n)
    if m:
        tail = '.cold' if '.cold' in n else ('_vec' if '_vec' in n else ('_lifted' if '_lifted' in n else ''))
        return m.group(1) + tail
    return re.sub(r'^_Z(?:L)?\d+', '', n)[:60] if n.startswith('_Z') else n

image = None
limiter = None
ticks = []
modules = {}
per_second = []          # list of lists of (tid, rip, tos)
cur = []
for line in open(samples):
    if line.startswith('# image'):
        image = int(line.split()[2], 16)
    elif line.startswith('# limiter'):
        limiter = int(line.split()[2])
    elif line.startswith('# ticks'):
        ticks.append(int(line.split()[2]))
    elif line.startswith('# module'):
        _, _, b, e, name = line.split(None, 4)
        modules[int(b, 16)] = (int(e, 16), name.strip())
    elif line.startswith('# second'):
        per_second.append(cur); cur = []
    elif line.strip():
        t, r, c = line.split()
        cur.append((int(t), int(r, 16), int(c, 16)))
per_second.append(cur)
secs = per_second[-last:] if last else per_second
rows = [s for sec in secs for s in sec]
delta = PREFERRED - image

def sym(a):
    if not a:
        return None
    a += delta
    i = bisect.bisect_right(addrs, a) - 1
    return clean(names[i]) if i >= 0 and a < addrs[i] + 0x400000 else None

text_hi = addrs[-1] + 0x100000
by_thread = collections.Counter(t for t, _, _ in rows)
nt = (ticks[-1] - ticks[-len(secs)]) if ticks and len(ticks) >= len(secs) else len(secs) * 1000
def module(a):
    for b, (e, name) in modules.items():
        if b <= a < e:
            return name
    return '?'
print('sampler wakes in the window: %d (%.0f a second)' % (nt, nt / max(1, len(secs) - 1)))
print('seconds used: %d of %d, samples %d, limiter (runTaskMain) tid %s' % (len(secs), len(per_second), len(rows), limiter))
for t, n in by_thread.most_common(8):
    print('  thread %6d: %6d samples (%.1f%% of the wakes)%s' % (t, n, 100.0 * n / nt, '  <- runTaskMain' if t == limiter else ''))

main = [(r, c) for t, r, c in rows if t == limiter]
self_c, outside, outmod = collections.Counter(), collections.Counter(), collections.Counter()
for r, c in main:
    a = r + delta
    if addrs[0] <= a < text_hi:
        self_c[sym(r)] += 1
    else:
        outside[sym(c) or '?'] += 1
        outmod[module(r)] += 1
n = len(main)
print('\nrunTaskMain: %d samples; outside the executable (DLLs, kernel): %d (%.1f%%)' % (n, sum(outside.values()), 100.0 * sum(outside.values()) / n))
groups = collections.Counter()
for k, v in self_c.items():
    g = ('game code func_*' if k.startswith('func_') else
         'vm_read*' if 'vm_read' in k else
         'vm_write*/stores' if ('vm_write' in k or 'store' in k or 'stwcx' in k) else
         'indirect calls' if 'indirect' in k or 'icall' in k else 'other port/SDK')
    groups[g] += v
groups['outside exe'] = sum(outside.values())
for g, v in groups.most_common():
    print('  %-20s %5.1f%%' % (g, 100.0 * v / n))
print('\ntop 40 self (runTaskMain):')
for k, v in self_c.most_common(40):
    print('  %5.2f%%  %s' % (100.0 * v / n, k))
print('\noutside the executable, by caller (top 15):')
for k, v in outside.most_common(15):
    print('  %5.2f%%  %s' % (100.0 * v / n, k))
funcs = [v for k, v in self_c.items() if k.startswith('func_')]
funcs.sort(reverse=True)
tot = sum(funcs)
print('\ngame functions: %d; top 10 %.0f%%, top 30 %.0f%%, top 100 %.0f%% of their samples' % (
    len(funcs), 100.0 * sum(funcs[:10]) / tot, 100.0 * sum(funcs[:30]) / tot, 100.0 * sum(funcs[:100]) / tot))
print('\noutside the executable, by module:')
for k, v in outmod.most_common(8):
    print('  %5.2f%%  %s' % (100.0 * v / n, k))
