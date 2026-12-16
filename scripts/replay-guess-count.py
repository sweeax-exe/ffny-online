#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""How often rollback's guesses go wrong on recorded fights, with the old and the new comparison (build 117).

    python scripts/replay-guess-count.py [--late 1,2,3,4] FILE.ffr.gz [FILE ...]

Reads the relay's fight recordings (relay record.go: every fighter's 32-byte input entry of every step) and plays
rollback's bookkeeping over them, no game needed: the other PC's entry of a step arrives `late` steps after this PC ran
the step, a missing entry is guessed as the last one known with its poll-edge word 0, a wrong guess runs the steps from
there on again. "old" compares the 32 bytes; "new" is netfeel_same_input (src/hooks/netplay_feel_rules.c): stick values
that mean the same to the fight are no reason. Throws, which read the exact stick angle, cannot be seen in a recording,
so "new" is a lower bound (one step per throw at most is missing). Prints counts only, no names and no entries.
Standard library only, so it runs on a relay as it is: ssh <relay> python3 - FILES < scripts/replay-guess-count.py"""
import argparse
import gzip
import math
import struct
import sys
from collections import defaultdict


def sector(x, y, count):
    wide = 360.0 / count
    a = (180.0 - math.degrees(math.atan2(x, -y)) + wide / 2) / wide
    inside = (a - math.floor(a)) * wide
    return -1 if inside < 0.02 or inside > wide - 0.02 else int(math.floor(a)) % count


def left_class(x, y):
    m = math.hypot(x, y)
    if not math.isfinite(m) or abs(m - 0.4) < 0.0005:
        return -1
    if m < 0.4:
        return 0
    k = sector(x, y, 8)
    return -1 if k < 0 else 1 + k


def right_class(x, y):
    if x == 0 and y == 0:
        return -1 if math.copysign(1, x) < 0 or math.copysign(1, y) < 0 else 8
    m = math.hypot(x, y)
    if not math.isfinite(m) or m < 0.0005 or abs(m - 0.4) < 0.0005:
        return -1
    k = sector(x, y, 4)
    return -1 if k < 0 else k + (4 if m > 0.4 else 0)


def same(a, b):
    if a == b:
        return True
    if a[:8] != b[:8] or a[24:] != b[24:]:
        return False
    for at, cls in ((8, left_class), (16, right_class)):
        if a[at:at + 8] != b[at:at + 8]:
            c = cls(*struct.unpack_from('<2f', a, at))
            if c < 0 or c != cls(*struct.unpack_from('<2f', b, at)):
                return False
    return True


def fights(path):
    """{(slot, match): [entry by step]}"""
    out = defaultdict(dict)
    with gzip.open(path, 'rb') as f:
        data = b''
        try:
            while True:
                piece = f.read(1 << 20)
                if not piece:
                    break
                data += piece
        except EOFError:
            pass                    # still being recorded
    if not data.startswith(b'FFNYREC1'):
        raise ValueError('not a fight recording')
    at = data.index(b'\n') + 1
    while at < len(data):
        kind = data[at:at + 1]
        if kind == b'S' and at + 46 <= len(data):
            _ms, slot, match, step = struct.unpack_from('<IBII', data, at + 1)
            out[slot, match][step] = data[at + 14:at + 46]
            at += 46
        elif kind in (b'C', b'F'):
            at += 10
        elif kind == b'L' and at + 7 <= len(data):
            at += 7 + data[at + 6]
        else:
            break
    return out


def guess(e):
    return e[:4] + b'\0\0\0\0' + e[8:]


def play(steps, late, alike, why):
    """(steps, wrong guesses, steps run again) with each entry `late` steps behind"""
    first, last = min(steps), max(steps)
    ran = {}                        # step -> the guess it ran on
    wrong = again = count = 0
    for now in range(first + late + 1, last + 1):       # step `now` is about to run; entry now - late has come
        t = now - late
        if t not in steps or t - 1 not in steps:
            ran.clear()
            continue
        count += 1
        used = ran.pop(t, None)
        if used is not None and not alike(used, steps[t]):
            wrong += 1
            again += late
            for name, lo, hi in (('held', 0, 4), ('edge', 4, 8), ('stick', 8, 24)):
                why[name] += used[lo:hi] != steps[t][lo:hi]
            for u in range(t + 1, now):
                ran[u] = guess(steps[t])
        ran[now] = guess(steps[t])
    return count, wrong, again


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--late', default='1,2,3,4', help='steps an entry comes late (default 1,2,3,4)')
    ap.add_argument('--min-steps', type=int, default=600)
    ap.add_argument('files', nargs='+')
    a = ap.parse_args()
    lates = [int(x) for x in a.late.split(',')]
    total = {(g, r): [0, 0, 0, defaultdict(int)] for g in lates for r in ('old', 'new')}
    used = analog = 0
    for path in a.files:
        try:
            found = fights(path)
        except (OSError, ValueError, struct.error) as e:
            print('skipped one file: %s' % type(e).__name__, file=sys.stderr)
            continue
        for steps in found.values():
            if len(steps) < a.min_steps:
                continue
            used += 1
            analog += sum(1 for e in steps.values() if e[8:24] != b'\0' * 16) * 20 > len(steps)
            for g in lates:
                for rule, alike in (('old', lambda x, y: x == y), ('new', same)):
                    t = total[g, rule]
                    for k, v in enumerate(play(steps, g, alike, t[3])):
                        t[k] += v
    print('%d player-matches of %d steps or more, %d of them with a stick in use' % (used, a.min_steps, analog))
    for g in lates:
        for rule in ('old', 'new'):
            n, wrong, again, why = total[g, rule]
            if n:
                print('late %d, %s: %d steps, %.4f wrong guesses per step, %.4f steps run again per step; held %d, edge %d, stick %d'
                      % (g, rule, n, wrong / n, again / n, why['held'], why['edge'], why['stick']))


if __name__ == '__main__':
    main()
