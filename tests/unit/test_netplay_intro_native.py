"""The fighters' intros before an online fight: which updates take no skip (src/hooks/netplay_intro_rules.h), compiled
natively and run against a small model of the title's state 3 (sub_000898E0, sub_000A2EA0, sub_00088970). The skip must
never cost a fighter its intro scene, and never hang the pre-fight. Needs MSVC (`cl` on PATH, e.g. after
scripts/env.ps1); skips without it."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = r'''
#include <stdio.h>
#include "netplay_intro_rules.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

/* The title's state 3 with `fighters` intros. The current scene is loaded from its update `load` on; `runs` 0: it never
 * sets its flag nor ends by itself. A press (edge) in update t: bit t % 32 of `presses`, or every update for ~0.
 * Returns the updates until the state ends (-1: not within `limit`); *shown: the scenes made. */
static int state3(int fighters, int load, int runs, unsigned presses, int fixed, int limit, int *shown)
{
    int t, age = 0, made = 1, playing = 1;
    uint32_t flags = 0, held = 0;
    for (t = 0; t < limit; t++, age++) {
        int loaded_before = age > load, loaded = age >= load, edge = (presses >> (t % 32)) & 1;
        if (fixed && intro_hold_press(&held, flags, loaded_before)) edge = 0;
        if (!loaded) continue;                      /* sub_000A3E80: the update ends here, the press is lost */
        if (runs) flags |= INTRO_SCENE_RAN;
        if (!edge) { if (made == playing && made < fighters) made++; continue; }     /* 00089938: line up the next */
        if (made == playing) { *shown = made; return t; }                           /* nothing left: state 4 */
        playing++; age = -1; flags = 0; held = 0;
    }
    *shown = made;
    return -1;
}

int main(void)
{
    uint32_t held = 0;
    int i, n, load, f, shown;
    unsigned p;
    /* the fault: a press in the first update costs the second fighter its scene */
    CHECK(state3(2, 0, 1, 1u, 0, 1000, &shown) == 0 && shown == 1);
    /* with the rule every fighter gets one, whenever the presses come and however long the loads take */
    for (f = 1; f <= 8; f++) for (load = 0; load < 40; load++) for (p = 1; p < 4096; p += 2) {
        n = state3(f, load, 1, p, 1, 4000, &shown);
        CHECK(n >= 0 && shown == f);
    }
    CHECK(state3(2, 0, 1, 0xFFFFFFFFu, 1, 1000, &shown) == 3 && shown == 2);
    /* a press anywhere but in a first update counts as before */
    CHECK(state3(2, 0, 1, 0xAAAAAAAAu, 1, 1000, &shown) == state3(2, 0, 1, 0xAAAAAAAAu, 0, 1000, &shown));
    /* a loaded scene that never says it ran: a second at most, then as before */
    n = state3(2, 0, 0, 0x55555555u, 1, 1000, &shown);
    CHECK(n >= 0 && n <= 2 * (int)INTRO_HOLD_MAX + 8 && shown == 2);
    for (f = 1; f <= 8; f++) CHECK(state3(f, 7, 0, 0x55555555u, 1, 1000, &shown) >= 0 && shown == f);
    /* the rule itself */
    for (i = 0; i < 1000; i++) CHECK(intro_hold_press(&held, 0, 0) == 1 && held == 0);      /* loading: no limit used up */
    for (i = 0; i < (int)INTRO_HOLD_MAX; i++) CHECK(intro_hold_press(&held, 0x9u, 1) == 1);
    for (i = 0; i < 1000; i++) CHECK(intro_hold_press(&held, 0x9u, 1) == 0);
    CHECK(intro_hold_press(&held, 0x9u | INTRO_SCENE_RAN, 1) == 0 && held == 0);
    printf("ok\n");
    return 0;
}
'''


def test_intro_hold(tmp_path):
    if not shutil.which("cl"):
        pytest.skip("needs MSVC (cl on PATH)")
    src = tmp_path / "intro.c"
    src.write_text(DRIVER)
    subprocess.run(["cl", "/nologo", "/W4", "/WX", f"/I{ROOT / 'src' / 'hooks'}", str(src), f"/Fe{tmp_path / 'intro.exe'}",
                    f"/Fo{tmp_path / 'intro.obj'}"], check=True, cwd=tmp_path, capture_output=True, text=True)
    r = subprocess.run([str(tmp_path / "intro.exe")], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout
