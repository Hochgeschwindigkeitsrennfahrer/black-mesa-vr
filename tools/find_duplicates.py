#!/usr/bin/env python3
"""Find copy-pasted code in src/ (AGENTS.md: "Change behaviour in one place").

Slides a window of N meaningful lines over every source file (comments, blank
lines, braces and #includes skipped) and reports regions that occur twice.

  exact   lines equal after whitespace / comment / string-literal stripping
  ident   also every identifier and number replaced: finds copies whose
          variable names were changed (more hits, more noise)

    python3 -I tools/find_duplicates.py                 # exact, 8 lines
    python3 -I tools/find_duplicates.py --mode ident --lines 12
    python3 -I tools/find_duplicates.py --path src/vr.cpp --path src/hooks.cpp

Not every hit is a problem: render-state blocks, tables and cvar lists repeat
by design. Look for copies that make a *decision* (who loses a round, which
hand, which origin, which rect): a fix to one copy will miss the other.
Merge those into one helper.

The build runs `--new`: it warns about copies that are not in
tools/duplicates_baseline.txt (the ones already known). Editing a known copy
the same way in both places also warns: merge it instead. A copy that should
stay: `--update-baseline`, and say why in the commit message.

Run it before review on a change that copied
code, and compare the output before / after.
"""
import argparse
import collections
import hashlib
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Generated or data-only files: tables repeat by nature.
SKIP_FILES = ('vr_hud_font', 'vr_hud_icons', 'vr_clip_hand_poses', 'vr_xbow_cock', 'offsets')
BASELINE = os.path.join(REPO, 'tools', 'duplicates_baseline.txt')
SKIP_DIRS = ('sdk',)
KEYWORDS = set('if else for while return const auto static bool int float double void true false nullptr '
               'break continue switch case default do sizeof struct uint32_t uint64_t int64_t size_t'.split())
TRIVIAL = {'{', '}', '};', '});', 'else', 'break;', 'return;', 'continue;'}


def source_files(paths):
    for p in paths:
        if os.path.isfile(p):
            yield p
            continue
        for d, dirs, files in os.walk(p):
            dirs[:] = [x for x in dirs if x not in SKIP_DIRS]
            for f in sorted(files):
                if f.endswith(('.cpp', '.h', '.inc')) and not f.startswith(SKIP_FILES):
                    yield os.path.join(d, f)


def normalise(line, mode):
    line = re.sub(r'//.*', '', line).strip()
    line = re.sub(r'"(?:[^"\\]|\\.)*"', 'S', line)
    if mode == 'ident':
        line = re.sub(r'\b[A-Za-z_]\w*\b', lambda m: m.group(0) if m.group(0) in KEYWORDS else 'I', line)
        line = re.sub(r'\b\d+(\.\d+)?f?\b', 'N', line)
    return line


def meaningful_lines(path, mode):
    in_comment = False
    with open(path, encoding='utf-8', errors='replace') as fh:
        for no, raw in enumerate(fh, 1):
            s = raw
            if in_comment:
                if '*/' not in s:
                    continue
                in_comment = False
                s = s.split('*/', 1)[1]
            if '/*' in s and '*/' not in s:
                in_comment = True
                s = s.split('/*', 1)[0]
            n = normalise(s, mode)
            if not n or n.startswith('#') or len(n) < 4 or n in TRIVIAL:
                continue
            yield no, n


def read_baseline():
    """{window hash: times it may occur}"""
    if not os.path.exists(BASELINE):
        return {}
    with open(BASELINE, encoding='utf-8') as fh:
        rows = [l.split() for l in fh if l.strip() and not l.startswith('#')]
    return {r[0]: int(r[1]) for r in rows}


def write_baseline(windows, seq, w):
    rows = []
    for h, starts in windows.items():
        if len(starts) > 1:
            files = sorted({os.path.relpath(seq[k][0], REPO).replace(os.sep, '/') for k in starts})
            rows.append('%s %d %s' % (h, len(starts), ' '.join(files)))
    with open(BASELINE, 'w', encoding='utf-8', newline='\n') as fh:
        fh.write('# Known copies in src/: hash of %d equal lines, how often they occur, files.\n' % w)
        fh.write('# Written by tools/find_duplicates.py --update-baseline. Merge conflict: take either side, run it again.\n')
        fh.write('\n'.join(sorted(rows, key=lambda r: (r.split()[2:], r))) + '\n')
    print('wrote %s: %d windows' % (os.path.relpath(BASELINE, REPO), len(rows)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--mode', choices=('exact', 'ident'), default='exact')
    ap.add_argument('--lines', type=int, default=8, help='window size in meaningful lines (default 8)')
    ap.add_argument('--top', type=int, default=60, help='report at most this many regions (default 60)')
    ap.add_argument('--path', action='append', help='file or directory (default: src/)')
    ap.add_argument('--new', action='store_true', help='only copies that are not in the baseline (the build runs this)')
    ap.add_argument('--update-baseline', action='store_true', help='accept every copy there is now')
    args = ap.parse_args()
    if (args.new or args.update_baseline) and (args.path or args.mode != 'exact' or args.lines != 8):
        ap.error('the baseline is for the whole of src/, exact mode, 8 lines')
    paths = args.path or [os.path.join(REPO, 'src')]
    w = args.lines

    seq = []  # (file, line, normalised)
    for f in source_files(paths):
        seq.extend((f, no, n) for no, n in meaningful_lines(f, args.mode))

    windows = collections.defaultdict(list)
    for k in range(len(seq) - w + 1):
        if seq[k][0] != seq[k + w - 1][0]:
            continue
        h = hashlib.md5('\n'.join(x[2] for x in seq[k:k + w]).encode()).hexdigest()[:16]
        windows[h].append(k)

    if args.update_baseline:
        write_baseline(windows, seq, w)
        return 0
    if args.new:
        known = read_baseline()
        windows = {h: s for h, s in windows.items() if len(s) > known.get(h, 1)}
        if not any(s[-1] - s[0] >= w for s in windows.values()):  # overlapping repeats don't count
            return 0
        print('warning: new duplicate code in src/ (merge it into one helper, AGENTS.md rule 8; '
              'a copy that should stay: tools/find_duplicates.py --update-baseline)')

    # Pairs of window starts, grouped by distance so consecutive windows merge.
    by_delta = collections.defaultdict(set)
    for starts in windows.values():
        for i in range(len(starts)):
            for j in range(i + 1, len(starts)):
                if starts[j] - starts[i] >= w:
                    by_delta[starts[j] - starts[i]].add(starts[i])

    regions = []
    for delta, starts in by_delta.items():
        run = []
        for s in sorted(starts) + [None]:
            if s is not None and run and s - run[-1] == 1:
                run.append(s)
                continue
            if run:
                a0, a1 = run[0], run[-1] + w - 1
                regions.append((a1 - a0 + 1, seq[a0][0], seq[a0][1], seq[a1][1],
                                seq[a0 + delta][0], seq[a0 + delta][1], seq[a1 + delta][1]))
            run = [s] if s is not None else []

    regions.sort(key=lambda r: -r[0])
    kept = []
    for r in regions:
        n, fa, a0, a1, fb, b0, b1 = r
        # Drop regions contained in one already reported (repeated blocks).
        if any(fa == k[1] and fb == k[4] and k[2] <= a0 and a1 <= k[3] and k[5] <= b0 and b1 <= k[6]
               for k in kept):
            continue
        kept.append(r)
        rel = lambda p: os.path.relpath(p, REPO)
        print('%3d lines  %s:%d-%d  ==  %s:%d-%d' % (n, rel(fa), a0, a1, rel(fb), b0, b1))
        if len(kept) >= args.top:
            break
    if not kept:
        print('no duplicates of %d+ lines' % w)
    return 0


if __name__ == '__main__':
    sys.exit(main())
