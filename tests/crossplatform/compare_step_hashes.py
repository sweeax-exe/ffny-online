#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""Compare two RECOMP_TEST_STEP_HASH files (src/hooks/test_telemetry.c), step by step.

    python tests/crossplatform/compare_step_hashes.py A.txt B.txt [--match 1] [--steps 1800] [--json]

Each line is "match step net wide". `net` is the state the lockstep and rollback compare; `wide` adds
every byte of the fighter records. Prints the number of steps compared, the first step whose `net`
differs and the first whose `wide` differs (or "identical"), and the SHA-256 of each file's `net`
column over the compared steps, so a third platform can be checked against the same number.
Exit code 0 when `net` is identical over every compared step and both files cover them.
"""
import argparse
import hashlib
import json
import sys


def load(path, match):
    rows = {}
    seen = set()
    with open(path, encoding='ascii') as f:
        for line in f:
            parts = line.split()
            if line.startswith('#') or len(parts) != 4:
                continue
            m, step = int(parts[0]), int(parts[1])
            seen.add(m)
            if match is not None and m != match:
                continue
            rows.setdefault(m, {})[step] = (parts[2], parts[3])
    return rows, sorted(seen)


def head(path):
    """What a test fight's file (src/hooks/fight_check.c) says about itself: its '#' lines."""
    found = {'arithmetic': {}}
    with open(path, encoding='ascii') as f:
        for line in f:
            if not line.startswith('#'):
                continue
            name, _, value = line[1:].strip().partition(': ')
            if name == 'arithmetic':
                kind, _, digest = value.partition(' ')
                found['arithmetic'][kind] = digest
            elif value:
                found[name] = value
            elif name.startswith('FFNY test fight'):
                found['fight'] = name
    return found


def compare(a_path, b_path, match=None, steps=None):
    a, a_matches = load(a_path, match)
    b, b_matches = load(b_path, match)
    if match is None:
        common = sorted(set(a) & set(b))
        if not common:
            return dict(ok=False, detail='no match in both files', matches_a=a_matches, matches_b=b_matches)
        match = common[0]
    ra, rb = a.get(match, {}), b.get(match, {})
    last = min(max(ra) if ra else 0, max(rb) if rb else 0)
    if steps:
        last = min(last, steps)
    first_net = first_wide = None
    ha, hb = hashlib.sha256(), hashlib.sha256()
    compared = 0
    for s in range(1, last + 1):
        if s not in ra or s not in rb:
            return dict(ok=False, detail='step %d missing in %s' % (s, 'A' if s not in ra else 'B'), match=match)
        (na, wa), (nb, wb) = ra[s], rb[s]
        ha.update(('%d %s\n' % (s, na)).encode())
        hb.update(('%d %s\n' % (s, nb)).encode())
        compared += 1
        if first_net is None and na != nb:
            first_net = s
        if first_wide is None and wa != wb:
            first_wide = s
    ok = compared > 0 and first_net is None and (steps is None or compared >= steps)
    return dict(ok=ok, match=match, steps=compared, first_net_diff=first_net, first_wide_diff=first_wide,
                net_sha256_a=ha.hexdigest(), net_sha256_b=hb.hexdigest())


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('a')
    p.add_argument('b')
    p.add_argument('--match', type=int)
    p.add_argument('--steps', type=int, help='compare steps 1..N only, and require that many')
    p.add_argument('--json', action='store_true')
    args = p.parse_args(argv)
    r = compare(args.a, args.b, args.match, args.steps)
    a, b = head(args.a), head(args.b)
    if a.get('fight') != b.get('fight'):
        r = dict(ok=False, detail='two different test fights: %s, %s' % (a.get('fight'), b.get('fight')))
    for side, h in (('a', a), ('b', b)):
        r.update({'%s_%s' % (side, k.replace(' ', '_')): v for k, v in h.items() if k in ('system', 'invalid operations', 'end')})
    r['arithmetic_diff'] = sorted(k for k in set(a['arithmetic']) & set(b['arithmetic']) if a['arithmetic'][k] != b['arithmetic'][k])
    if args.json:
        print(json.dumps(r, indent=1))
    elif 'steps' not in r:
        print('not comparable: ' + r['detail'])
    else:
        print('match %d, %d steps: net %s, wide %s' % (
            r['match'], r['steps'],
            'identical' if r['first_net_diff'] is None else 'first differs at step %d' % r['first_net_diff'],
            'identical' if r['first_wide_diff'] is None else 'first differs at step %d' % r['first_wide_diff']))
        print('net sha256 A %s' % r['net_sha256_a'])
        print('net sha256 B %s' % r['net_sha256_b'])
        for side in 'ab':
            for k in ('system', 'end', 'invalid_operations'):
                if '%s_%s' % (side, k) in r:
                    print('%s %s: %s' % (side.upper(), k.replace('_', ' '), r['%s_%s' % (side, k)]))
        if r['arithmetic_diff']:
            print('arithmetic that differs: %s' % ', '.join(r['arithmetic_diff']))
    return 0 if r['ok'] else 1


if __name__ == '__main__':
    sys.exit(main())
