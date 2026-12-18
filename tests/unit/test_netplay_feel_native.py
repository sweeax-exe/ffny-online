"""Build 117's rules of rollback matches (src/hooks/netplay_feel_rules.c), compiled natively.

netfeel_same_input may call two entries alike only when the fight computes the same from both. The game's own reading
of the sticks (sub_001BAA00, sub_001BADC0, sub_001BADA0: float fields, 24-bit arithmetic, trunc) is written out again
below, and random pairs are held against it. NetSync: which PC gives back time, how much and how far apart, in a small
model of two clocks. Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1); skips without it."""
import math
import random
import shutil
import struct
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

DRIVER = r'''
#include <stdio.h>
#include <string.h>
#include "netplay_feel_rules.h"

int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    unsigned char rec[65];
    while (fread(rec, 1, 65, f) == 65) {
        float l[2], r[2];
        memcpy(l, rec + 8, 8);
        memcpy(r, rec + 16, 8);
        printf("same|%d|%d|%d\n", netfeel_same_input(rec, rec + 32, rec[64]), netfeel_left_class(l[0], l[1]),
               netfeel_right_class(r[0], r[1]));
    }
    fclose(f);
    /* two clocks: PC A `start` steps ahead, its clock `drift` steps faster per step, a path of `lag` steps each way;
     * `hitch`: B stands still for 12 steps at step 600 and catches up two at a time */
    {
        static const double runs[8][4] = { {4, 0, 2.1, 0}, {-4, 0, 2.1, 0}, {0, 0.001, 3.4, 0}, {0.5, 0, 5.3, 0},
                                          {0.4, 0, 1.7, 1}, {2.6, -0.001, 7.2, 0}, {0, 0.05, 2.0, 0}, {0, 0.02, 2.0, 0} };
        int r;
        for (r = 0; r < 8; r++) {
            NetSync sa, sb;
            double off = runs[r][0], worst_late = 0;
            int t, ga = 0, gb = 0, last = -1000, close = 100000;
            netsync_reset(&sa);
            netsync_reset(&sb);
            for (t = 0; t < 6000; t++) {
                double lag = runs[r][2], bump = runs[r][3] && t >= 600 && t < 624 ? (t < 612 ? t - 600 : 624 - t) : 0, x = off + bump;
                /* what each side can see: whole steps */
                int a_mine = (int)(x + lag + 1000) - 1000 + 1, b_mine = (int)(lag - x + 1000) - 1000 + 1;
                int a, b;
                a = netsync_step(&sa, 1, netfeel_ahead(5000 + a_mine, 5000, 9000 + b_mine, 9000));
                b = netsync_step(&sb, 1, netfeel_ahead(5000 + b_mine, 5000, 9000 + a_mine, 9000));
                if (a) { ga++; off -= 1; }
                if (b) { gb++; off += 1; }
                if (a || b) { if (t - last < close) close = t - last; last = t; }
                off += runs[r][1];
                if (t > 3000 && (off > worst_late || -off > worst_late)) worst_late = off > 0 ? off : -off;
            }
            printf("sync|%d|%d|%d|%.3f|%d\n", r, ga, gb, worst_late, close);
        }
    }
    {   /* nothing known: never */
        NetSync s;
        int t, n = 0;
        netsync_reset(&s);
        for (t = 0; t < 1000; t++) n += netsync_step(&s, 0, 9.0);
        printf("unknown|%d\n", n);
    }
    {   /* input delay: a clock 0.8% fast runs into the others' entries; now and then a late packet; a tick is 16.7 ms */
        WaitSync w = {0}, lone = {0};
        double margin = 5.0;
        int t, given = 0, waited = 0, spikes = 0;
        for (t = 0; t < 1200; t++) {
            double wait = margin < 0 ? -margin : 0;
            waited += wait >= 1.0;
            margin -= 0.133;     /* the next step comes with the clock, not with the wait */
            if (waitsync_step(&w, wait)) { given++; margin += 16.667; }
            spikes += waitsync_step(&lone, t % 5 == 0 ? 12.0 : 0.0);
        }
        printf("waitsync|%d|%d|%d\n", given, waited, spikes);
    }
    printf("ahead|%.2f|%.2f\n", netfeel_ahead(110, 100, 104, 102), netfeel_ahead(3, 0xFFFFFFFFu, 5, 5));
    return 0;
}
'''


def f32(v):
    return struct.unpack('<f', struct.pack('<f', v))[0]


def game_reads(x, y, count):
    """(above 0.4, the sector) as the game computes them from the pad row's floats"""
    ny = -y
    mag = f32(math.sqrt(f32(f32(x * x) + f32(ny * ny))))
    ang = f32(f32(math.atan2(x, ny)) * 57.2957763671875)
    if count == 8:
        v = f32(f32(f32(180.0 - ang) + 22.5) * 0.02222222276031971)
    else:
        v = f32(f32(f32(180.0 - ang) + 45.0) * 0.011111111380159855)
    return mag > 0.4000000059604645, int(v) % count


def pairs():
    rnd = random.Random(117)

    def stick(near=None):
        if near and rnd.random() < 0.7:
            return f32(near[0] + rnd.gauss(0, 0.02)), f32(near[1] + rnd.gauss(0, 0.02))
        kind = rnd.random()
        if kind < 0.1:
            return 0.0, 0.0
        if kind < 0.15:
            return rnd.choice([(0.0, -0.0), (-0.0, 0.0), (1.0, 0.0), (0.0, 1.0), (-1.0, 0.0), (0.0, -1.0), (0.4, 0.0)])
        if kind < 0.35:       # on a line between two sectors, or at the threshold, give or take a little
            a = math.radians(rnd.choice([22.5 + 45 * rnd.randrange(8), 45 + 90 * rnd.randrange(4)]) + rnd.gauss(0, 0.01))
            m = rnd.choice([0.4 + rnd.gauss(0, 0.0003), rnd.uniform(0.05, 1.0)])
            return f32(m * math.sin(a)), f32(m * math.cos(a))
        return f32(rnd.uniform(-1, 1)), f32(rnd.uniform(-1, 1))

    out = []
    for _ in range(60000):
        left, right = stick(), stick()
        a = (rnd.choice([0, 0x10, 0x2000]), rnd.choice([0, 0x10]), *left, *(right if rnd.random() < 0.5 else (0.0, 0.0)), 0, 0)
        b = list(a)
        b[2], b[3] = stick(left)
        if rnd.random() < 0.3:
            b[4], b[5] = stick(right)
        if rnd.random() < 0.05:
            b[rnd.choice([0, 1, 6, 7])] = 0x40
        out.append((a, tuple(b), int(rnd.random() < 0.1)))
    return out


@pytest.fixture(scope='module')
def result(tmp_path_factory):
    if not shutil.which('cl'):
        pytest.skip('MSVC not on PATH')
    folder = tmp_path_factory.mktemp('feel')
    cases = pairs()
    with open(folder / 'pairs.bin', 'wb') as f:
        for a, b, exact in cases:
            f.write(struct.pack('<II4fII', *a) + struct.pack('<II4fII', *b) + bytes([exact]))
    (folder / 'driver.c').write_text(DRIVER)
    subprocess.run(['cl', '/nologo', '/W3', '/WX', '/O2', f'/I{ROOT / "src/hooks"}', f'/Fo{folder}\\', f'/Fe{folder / "d.exe"}',
                    str(folder / 'driver.c'), str(ROOT / 'src/hooks/netplay_feel_rules.c')], check=True, cwd=folder,
                   capture_output=True)
    text = subprocess.run([str(folder / 'd.exe'), str(folder / 'pairs.bin')], check=True, capture_output=True, text=True).stdout
    return cases, [line.split('|') for line in text.splitlines()]


def test_same_input_never_hides_a_difference(result):
    cases, rows = result
    rows = [r for r in rows if r[0] == 'same']
    assert len(rows) == len(cases)
    alike = moved = 0
    for (a, b, exact), row in zip(cases, rows):
        pa, pb = struct.pack('<II4fII', *a), struct.pack('<II4fII', *b)
        if pa == pb:
            assert row[1] == '1'
            continue
        if row[1] == '0':
            continue
        alike += 1
        assert (a[0], a[1], a[6], a[7]) == (b[0], b[1], b[6], b[7])
        if struct.pack('<2f', *a[2:4]) != struct.pack('<2f', *b[2:4]):
            moved += 1
            assert not exact
            la, lb = game_reads(a[2], a[3], 8), game_reads(b[2], b[3], 8)
            assert la[0] == lb[0] and (not la[0] or la[1] == lb[1]), (a, b)
        ra, rb = game_reads(a[4], a[5], 4), game_reads(b[4], b[5], 4)
        assert ra == rb, (a, b)
    assert moved > 10000       # and it does find the harmless ones


def test_classes(result):
    cases, rows = result
    for (a, _b, _e), row in zip(cases, [r for r in rows if r[0] == 'same']):
        on, sector = game_reads(a[2], a[3], 8)
        if int(row[2]) >= 0:
            assert int(row[2]) == (1 + sector if on else 0)


def test_sync(result):
    _cases, rows = result
    s = {int(r[1]): (int(r[2]), int(r[3]), float(r[4]), int(r[5])) for r in rows if r[0] == 'sync'}
    assert s[0][0] in (3, 4) and s[0][1] == 0 and s[0][2] < 1.0      # ahead by 4: A gives it back, B nothing
    assert s[1][1] in (3, 4) and s[1][0] == 0 and s[1][2] < 1.0      # the other way round
    assert s[2][1] == 0 and 5 <= s[2][0] <= 7 and s[2][2] < 1.6      # 59.94 against 60 Hz: a tick every 1000 steps
    assert s[3][:2] == (0, 0)                                        # half a step: left alone
    assert s[4][:2] == (0, 0)                                        # the other one's hitch, made up for: left alone
    assert s[5][0] >= 2 and s[5][2] < 1.6
    assert s[6][0] > 250 and s[6][1] == 0 and s[6][2] < 8            # B holds only 57 a second: A keeps short of the limit
    assert s[7][0] > 100 and s[7][1] == 0 and s[7][2] < 5            # 58.8 a second
    assert all(v[3] >= 10 for v in s.values())                       # never two close together
    assert all(s[r][3] >= 20 for r in (2, 3, 4))                     # nor quicker than that without a far lead
    assert [r for r in rows if r[0] == 'unknown'] == [['unknown', '0']]
    assert [r for r in rows if r[0] == 'ahead'] == [['ahead', '4.00', '2.00']]


def test_input_delay_ahead_gives_ticks_back(result):
    row = next(r for r in result[1] if r[0] == 'waitsync')
    given, waited, spikes = map(int, row[1:])
    assert 7 <= given <= 12             # 1200 steps x 0.133 ms = 9.6 ticks
    assert waited <= 15 * given         # waits only until it has noticed, not all the way
    assert spikes == 0                  # every fifth step late is the connection, not this PC ahead
