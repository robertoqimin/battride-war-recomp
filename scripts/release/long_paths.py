#!/usr/bin/env python3
"""The longest paths in a package, against Windows' 260-character limit (docs/PLANO0.6.1.md, W1).

    scripts/release/long_paths.py <stage folder or .zip> [--top 20] [--at C:\\Users\\Name\\Downloads\\pkg]

Paths are counted from the package's own folder (for a zip, below its top folder), as Windows
spells them: the folder given with --at, a backslash, then the path. With --at, it also counts the
files that would pass 259 characters there (MAX_PATH is 260 with the terminating NUL) and the
deepest folders they sit in, which is what to cut first. Without it, it prints the deepest
folder the package fits in: 259 minus its longest path and the separator.
"""
import argparse
import collections
from pathlib import Path
import zipfile

MAX = 259


def paths(source):
    if source.suffix.lower() == '.zip':
        with zipfile.ZipFile(source) as z:
            names = [n for n in z.namelist() if not n.endswith('/')]
        tops = {n.split('/', 1)[0] for n in names}
        if len(tops) == 1 and all('/' in n for n in names):      # one folder at the top: count below it
            names = [n.split('/', 1)[1] for n in names]
        return names
    return [p.relative_to(source).as_posix() for p in source.rglob('*') if p.is_file()]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('source', type=Path)
    ap.add_argument('--top', type=int, default=20)
    ap.add_argument('--at', help='the folder the package would sit in, as Windows writes it')
    args = ap.parse_args()
    names = sorted(paths(args.source), key=len, reverse=True)
    print('%d files; longest %d characters below the package' % (len(names), len(names[0]) if names else 0))
    for n in names[:args.top]:
        print('%4d  %s' % (len(n), n))
    if not names:
        return
    if args.at is None:
        print('fits in a folder of up to %d characters' % (MAX - 1 - len(names[0])))
        return
    room = MAX - 1 - len(args.at.rstrip('\\/'))
    over = [n for n in names if len(n) > room]
    print('at %s (%d characters): %d files past %d' % (args.at, len(args.at), len(over), MAX))
    where = collections.Counter('/'.join(n.split('/')[:4]) for n in over)
    for folder, count in where.most_common(15):
        print('%6d  %s' % (count, folder))
    raise SystemExit(1 if over else 0)


if __name__ == '__main__':
    main()
