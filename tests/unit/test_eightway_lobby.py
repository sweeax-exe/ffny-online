"""The 8-way room and versus screens: src/hooks/eightway_lobby.h compiled and checked for every size of room (5 to 8 in
a Free for All, 6 and 8 in teams): the cards stay inside the page and apart, the cursor reaches every seat, the computer's
seats come out as the relay wants them."""
import itertools
import os
from pathlib import Path
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[2]
ROOMS = [(n, 0) for n in (5, 6, 7, 8)] + [(6, 1), (8, 1)]
# what stands above and below the cards, in the menus' 640x480 space (draw_room and versus_page, online_screen.cpp)
HEADER_FOOT = {(0, 0): 87, (0, 1): 86, (1, 0): 60, (1, 1): 60}      # (page, team)
MESSAGE_TOP = {(0, 0): 372, (0, 1): 372, (1, 0): 420, (1, 1): 420}

DRIVER = r'''
#include <stdio.h>
#include "eightway_lobby.h"
static void box(const char *k, int a, int b, int c, int d, EwBox r) { printf("%s %d %d %d %d %f %f %f %f\n", k, a, b, c, d, r.x, r.y, r.w, r.h); }
int main(void)
{
    static const int rooms[6][2] = { {5,0}, {6,0}, {7,0}, {8,0}, {6,1}, {8,1} };
    int r, s, p, c; unsigned taken;
    for (r = 0; r < 6; r++) {
        int n = rooms[r][0], t = rooms[r][1];
        for (p = 0; p < 2; p++) for (s = 0; s < n; s++) box("card", p, n, t, s, ewr_card(p, s, n, t));
        if (t) for (s = 0; s < 2; s++) box("strip", 0, n, t, s, ewr_strip(s, n));
        for (s = 0; s < n; s++)
            printf("move %d %d %d %d %d %d %d\n", n, t, s, ewr_move(s, n, t, -1, 0), ewr_move(s, n, t, 1, 0),
                   ewr_move(s, n, t, 0, -1), ewr_move(s, n, t, 0, 1));
        for (taken = 0; taken < 1u << n; taken++)
            for (c = 0; c <= ewr_most_cpus(n, ewr_bits(taken)); c++)
                printf("cpus %d %d %d %u %u\n", n, t, c, taken, ewr_cpu_seats(n, t, c, taken));
        printf("most %d %d %d %d\n", n, t, ewr_most_cpus(n, 0), ewr_most_cpus(n, n));
    }
    for (p = 0; p < 2; p++) box("beside", 1, 0, 0, p, ewr_beside(p));
    box("venue", 1, 0, 0, 0, ewr_venue());
    for (s = 4; s <= 9; s++) for (r = 0; r < 2; r++)
        printf("fighters %d %d %d %d %d\n", s, r, ewr_fighters(s, r, -1), ewr_fighters(s, r, 0), ewr_fighters(s, r, 1));
    for (s = 0; s <= 8; s++) printf("stars %d %f\n", s, ewr_star_step(s, 135));
    return 0;
}
'''


@pytest.fixture(scope='module')
def rows(tmp_path_factory):
    tmp = tmp_path_factory.mktemp('lobby')
    compiler = next((c for c in (('cl',) if os.name == 'nt' else ('cc',)) + ('clang', 'gcc') if shutil.which(c)), None)
    if not compiler:
        pytest.skip('C compiler unavailable')
    (tmp / 'driver.c').write_text(DRIVER)
    exe, include = tmp / 'driver.exe', str(ROOT / 'src' / 'hooks')
    args = ([compiler, '/nologo', '/W3', '/WX', '/I', include, 'driver.c', '/Fe:' + str(exe)] if compiler == 'cl' else
            [compiler, '-Wall', '-Werror', '-I', include, 'driver.c', '-o', str(exe), '-lm'])
    subprocess.run(args, cwd=tmp, check=True, capture_output=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
    return [line.split() for line in out.splitlines()]


def boxes(rows, kind, page, n=None, team=None):
    out = {}
    for r in rows:
        if r[0] == kind and int(r[1]) == page and (n is None or (int(r[2]), int(r[3])) == (n, team)):
            x, y, w, h = map(float, r[5:9])
            out[int(r[4])] = (x, y, x + w, y + h)
    return out


def apart(a, b, gap):
    return a[2] + gap <= b[0] or b[2] + gap <= a[0] or a[3] + gap <= b[1] or b[3] + gap <= a[1]


@pytest.mark.parametrize('page', [0, 1])
@pytest.mark.parametrize('n,team', ROOMS)
def test_cards_fit_and_never_touch(rows, page, n, team):
    cards = boxes(rows, 'card', page, n, team)
    assert sorted(cards) == list(range(n))
    every = list(cards.values())
    if page == 0 and team:
        every += boxes(rows, 'strip', 0, n, team).values()
    if page == 1:
        every += list(boxes(rows, 'beside', 1).values()) + list(boxes(rows, 'venue', 1).values())
    for b in every:
        assert b[0] >= 36 - 0.01 and b[2] <= 604.01
        assert b[1] >= HEADER_FOOT[page, team] and b[3] <= MESSAGE_TOP[page, team]
    for a, b in itertools.combinations(every, 2):
        assert apart(a, b, 2.9), (a, b)


@pytest.mark.parametrize('n,team', ROOMS)
def test_a_side_is_a_row(rows, n, team):
    tops = [round(b[1]) for _, b in sorted(boxes(rows, 'card', 0, n, team).items())]
    first = n // 2 if team else (n + 1) // 2
    assert len(set(tops[:first])) == len(set(tops[first:])) == 1 and tops[0] < tops[-1]


@pytest.mark.parametrize('n,team', ROOMS)
def test_cursor_reaches_every_seat_and_stays_inside(rows, n, team):
    moves = {int(r[3]): list(map(int, r[4:8])) for r in rows if r[0] == 'move' and (int(r[1]), int(r[2])) == (n, team)}
    assert all(0 <= t < n for m in moves.values() for t in m)
    for start in range(n):
        seen, todo = {start}, [start]
        while todo:
            for t in moves[todo.pop()]:
                if t not in seen:
                    seen.add(t)
                    todo.append(t)
        assert seen == set(range(n))
    for s, (left, right, up, down) in moves.items():        # the way back leads back in the row
        if left != s:
            assert moves[left][1] == s
        if right != s:
            assert moves[right][0] == s


def test_cpu_seats(rows):
    seen = 0
    for r in rows:
        if r[0] != 'cpus':
            continue
        n, team, count, taken, mask = map(int, r[1:])
        seen += 1
        assert mask < 1 << n and bin(mask).count('1') == count
        assert not mask & taken, 'a player lost the seat'
        if team and not taken:      # as even as it goes
            half = n // 2
            low = bin(mask & ((1 << half) - 1)).count('1')
            assert abs(count - 2 * low) <= 1
    assert seen > 1000
    for r in rows:
        if r[0] == 'most':
            assert int(r[3]) == int(r[1]) - 2 and int(r[4]) == 0


def test_fighters_setting(rows):
    got = {(int(r[1]), int(r[2])): tuple(map(int, r[3:6])) for r in rows if r[0] == 'fighters'}
    assert got[5, 0] == (5, 5, 6) and got[8, 0] == (7, 8, 8)
    assert got[6, 1] == (6, 6, 8) and got[8, 1] == (6, 8, 8) and got[7, 1][1] in (6, 8)


def test_vote_stars(rows):
    step = {int(r[1]): float(r[2]) for r in rows if r[0] == 'stars'}
    assert all(step[k] == 26 for k in range(5))              # up to four votes as ever
    assert all(step[k] * (k - 1) + 16 <= 135 for k in step if k)       # a star is about 16 wide
