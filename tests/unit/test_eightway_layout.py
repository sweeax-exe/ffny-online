"""The 8 health panels of a fight with 5 to 8 fighters fit into every picture shape: src/hooks/eightway_layout.h
compiled and checked at every aspect the settings offer and at the usual screen sizes.

Boxes are measured in game runs (2026-12-23), as (from the panel's outer end, from its top)."""
import itertools
import os
from pathlib import Path
import re
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[2]
WANTED = 0.70
CLOCK = (279, 38, 366, 76)              # "44:44", the widest
LETTERING = (0, 190, 640, 290)          # FIGHT!, KO in the middle of the screen
# what a panel shows: x0, x1 from its outer end, y0, y1 from its top (a bottom panel is the mirror image)
PARTS = {'name': (0, 128, 0, 16), 'danger': (128, 222, 12, 44), 'ko word': (218 - 101 * 0.8, 218, 0, 16),
         'bars': (0, 222, 16, 52), 'score and points': (0, 136, 51, 71), 'combo, limb, taps': (0, 222, 72, 154)}

DRIVER = r'''
#include <stdio.h>
#include "eightway_layout.h"
int main(void)
{
    float k, reach, w; int i;
    while (scanf("%f %f", &k, &reach) == 2)
        for (i = 0; i < 8; i++) {
            EwPlace p = ew_layout_place(i, k, reach);
            printf("P %f %f %f %f\n", p.ax, p.bx, p.ay, p.by);
        }
    for (w = 10; w < 700; w += 10) printf("T %f %f %f %f\n", w, ew_layout_text(w, 0, 1), ew_layout_text(w, 0, 0), ew_layout_text(w, 90, 0));
    return 0;
}
'''

# window or screen sizes; the aspect setting "auto" makes 4:3, 16:10 or 16:9 of them, the others are chosen
SIZES = [(1280, 960), (1280, 720), (1280, 800), (1920, 1080), (2560, 1440),        # the settings' list
         (640, 480), (1280, 1024), (1600, 1200), (1920, 1200), (2560, 1600), (3840, 2160), (1366, 768),
         (2560, 1080), (3440, 1440), (3840, 1600), (3840, 1080), (5120, 1440)]


def picture(aspect):
    """k and the picture's half width in the game's units, as src/patches/widescreen.c has them"""
    aspect = max(aspect, 4 / 3)
    return (4 / 3) / aspect, 320 * aspect / (4 / 3)


def cases():
    source = (ROOT / 'src' / 'patches' / 'widescreen.c').read_text(encoding='utf-8')
    row = re.search(r'k_choice_aspect\[[^\]]*\]\s*=\s*\{([^}]*)\}', source).group(1)
    offered = [eval(re.sub(r'(?<=\d)f', '', v)) for v in row.split(',') if v.strip()]
    aspects = {a for a in offered if a > 0} | {w / h for w, h in SIZES} | {5 / 4, 4 / 3, 3 / 2, 5 / 3, 16 / 10, 16 / 9, 21 / 9, 32 / 9}
    for a in sorted(aspects):
        yield a, 1.0
        if a > 16 / 9:
            yield a, (16 / 9) / a       # the HUD setting "centered"


@pytest.fixture(scope='module')
def layout(tmp_path_factory):
    tmp = tmp_path_factory.mktemp('layout')
    compiler = next((c for c in (('cl',) if os.name == 'nt' else ('cc',)) + ('clang', 'gcc') if shutil.which(c)), None)
    if not compiler:
        pytest.skip('C compiler unavailable')
    (tmp / 'driver.c').write_text(DRIVER)
    exe = tmp / 'driver.exe'
    include = str(ROOT / 'src' / 'hooks')
    args = ([compiler, '/nologo', '/W3', '/I', include, 'driver.c', '/Fe:' + str(exe)] if compiler == 'cl' else
            [compiler, '-I', include, 'driver.c', '-o', str(exe)])
    subprocess.run(args, cwd=tmp, check=True, capture_output=True)
    shapes = list(cases())
    text = ''.join('%f %f\n' % (picture(a)[0], reach) for a, reach in shapes)
    out = subprocess.run([str(exe)], input=text, capture_output=True, text=True, check=True).stdout.splitlines()
    rows = [tuple(map(float, line.split()[1:])) for line in out if line.startswith('P')]
    texts = [tuple(map(float, line.split()[1:])) for line in out if line.startswith('T')]
    return {shape: rows[8 * i:8 * i + 8] for i, shape in enumerate(shapes)}, texts


def box(place, p, part):
    x0, x1, y0, y1 = PARTS[part]
    xs = [51 + x0, 51 + x1] if not place & 1 else [589 - x1, 589 - x0]
    ys = [32 + y0, 32 + y1] if not place & 2 else [444 - y1, 444 - y0]
    ax, bx, ay, by = p
    return xs[0] * ax + bx, ys[0] * ay + by, xs[1] * ax + bx, ys[1] * ay + by


def apart(a, b, gap=0.0):
    return a[2] + gap <= b[0] + 1e-3 or b[2] + gap <= a[0] + 1e-3 or a[3] + gap <= b[1] + 1e-3 or b[3] + gap <= a[1] + 1e-3


def places(fighters, teams):
    if not teams:
        return list(range(fighters))
    top = (fighters + 1) // 2
    return [0, 1, 4, 5][:top] + [2, 3, 6, 7][:fighters - top]


def test_nothing_overlaps_and_all_is_on_the_screen(layout):
    for (aspect, reach), rows in layout[0].items():
        half = picture(aspect)[1]
        for fighters, teams in itertools.product((5, 6, 7, 8), (False, True)):
            used = places(fighters, teams)
            boxes = {i: {part: box(i, rows[i], part) for part in PARTS} for i in used}
            for i in used:
                for part, b in boxes[i].items():
                    where = (round(aspect, 3), round(reach, 3), fighters, i, part)
                    assert b[0] >= 320 - half + 4 and b[2] <= 320 + half - 4 and b[1] >= 4 and b[3] <= 476, where
                    assert apart((b[0], 0, b[2], 1), (CLOCK[0], 0, CLOCK[2], 1), 11.9) or i & 2, where
                    assert apart(b, CLOCK) and apart(b, LETTERING), where
            for i, j in itertools.combinations(used, 2):
                for (pa, a), (pb, b) in itertools.product(boxes[i].items(), boxes[j].items()):
                    assert apart(a, b, 4.0), (round(aspect, 3), fighters, i, pa, j, pb)


def test_the_wanted_size_is_the_limit_and_only_narrow_pictures_get_less(layout):
    for (aspect, reach), rows in layout[0].items():
        sizes = {round(r[0], 4) for r in rows} | {round(r[2], 4) for r in rows}
        assert len(sizes) == 1                                      # one size for all, not stretched
        size = sizes.pop()
        assert 0.5 < size <= WANTED
        if picture(aspect)[1] * reach >= 320 * 1.25:                # 5:3 and wider
            assert size == pytest.approx(WANTED)


def test_long_texts_are_shrunk_into_their_room(layout):
    for width, name, line, late in layout[1]:
        assert width * name <= 128.01 and width * line <= 222.01 and width * late <= 132.01
        if width <= 128:
            assert name == line == late == 1.0


def test_the_words_of_a_panel_leave_each_other_room():
    name, word, danger = PARTS['name'], PARTS['ko word'], PARTS['danger']
    assert name[1] <= danger[0] and name[1] <= word[0]
    hud = (ROOT / 'src' / 'hooks' / 'eightway_hud.c').read_text(encoding='utf-8')
    assert 'ew_layout_place(place, k, reach)' in hud and 'name_cut(names' in hud
    assert 'MEM32(at + P_SIGNS) &= ~7u;' in hud                     # out of the fight: the word instead of "DANGER!"
