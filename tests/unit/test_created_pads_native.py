"""A left fight of created fighters does not take the player's own profile away (src/hooks/created_fighter.c).

Crash b6e30a of build 130 (2026-12-28): a player watched a hill fight of two created fighters, left it with START and
played Story. The pads' links to the watched fighters' records are taken away when a match is finished, and that one never
was: it happened at the end of the Story fight instead, to the player's own pad. No milestones, and the next Story fight
ran without a profile. Compiled natively; needs MSVC (`cl` on PATH), skips without it."""
import shutil
import subprocess
from pathlib import Path

import pytest

from native_hooks_fixtures import STUB_TYPES
from test_created_list_native import STUB_HOST

ROOT = Path(__file__).resolve().parents[2]

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "created_fighter.h"
unsigned char memory[0x400000];
void cp_pick_setting_get(char *out, int size) { if (size) out[0] = 0; }
void cp_pick_setting_set(const char *key) { (void)key; }
void cp_names_setting_get(char *out, int size) { if (size) out[0] = 0; }
void cp_names_setting_set(const char *text) { (void)text; }
int automatch_queue_fe(const char *command) { (void)command; return 0; }
FILE *netplay_open_fight_file(const char *name, int *overridden) { (void)name; *overridden = 0; return NULL; }
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); return 1; } } while (0)
#define GS     0x10000u
#define BASE   0x20000u
#define PAD(n) MEM8(GS + 0x1ABDu + (n))
#define PHASE  MEM32(0x003B8F30u)
static uint8_t rec[CP_REC_LEN];
static void watch(void)     /* a fight of two created fighters runs: pads 0 and 1 lead to slots 15 and 14 */
{
    created_fighter_before_funccall("Game.StartBattleMode()");
    created_fighter_begin();
    created_fighter_inject(0, 0, rec);
    created_fighter_inject(1, 1, rec);
    PHASE = 1;
    created_fighter_on_step();
}
static int borrowed(void)
{
    int i, a, b;
    for (i = 0; i < 16; i++) MEM8(created_fighter_profile(i) + 0xCu) = 'A';    /* 16 user IDs: slots are borrowed */
    watch();
    a = PAD(0); b = PAD(1);
    CHECK(a < 16 && b < 16 && a != b);
    created_fighter_before_funccall("Control.GetScreenInfo(intMain/mainMenu.swf)");
    CHECK(PAD(0) == 0xFF && PAD(1) == 0xFF && MEM8(created_fighter_profile(a) + 0xCu) == 'A');
    PAD(0) = (uint8_t)a;                /* the player picks the very user ID whose slot was borrowed */
    created_fighter_before_funccall("Game.StartStoryMode( 0,0 )");
    PHASE = 3;
    created_fighter_on_step();
    created_fighter_before_rewards();
    CHECK(PAD(0) == a);
    watch();                            /* and the ordinary borrowed match with a rematch */
    PHASE = 3;
    created_fighter_on_step();
    CHECK(PAD(0) == 0xFF && PAD(1) == 0xFF);
    created_fighter_before_funccall("Game.UpdateMatchRewardsPoints(0)");
    created_fighter_before_funccall("Game.Rematch()");
    CHECK(PAD(0) < 16 && PAD(1) < 16 && PAD(0) != PAD(1));
    puts("OK");
    return 0;
}
int main(int argc, char **argv)
{
    MEM32(0x2FB148u + 4u * 0x18u) = GS; MEM32(GS + 4u) = BASE;
    memset(memory + GS + 0x1ABD, 0xFF, 4);
    if (argc > 1 && argv[1]) return borrowed();
    watch();
    CHECK(PAD(0) == 15 && PAD(1) == 14);
    PHASE = 3;                          /* the ordinary end: both unlinked, and again after a step back over it */
    created_fighter_on_step();
    CHECK(PAD(0) == 0xFF && PAD(1) == 0xFF);
    PAD(0) = 15; PAD(1) = 14;
    created_fighter_on_step();
    CHECK(PAD(0) == 0xFF && PAD(1) == 0xFF);
    created_fighter_before_funccall("Game.Rematch()");
    CHECK(PAD(0) == 15 && PAD(1) == 14);
    watch();                            /* left half way, then Story: the game links pad 0 to user ID 0 */
    created_fighter_before_funccall("Game.StartStoryMode( 0,0 )");
    CHECK(PAD(0) == 0xFF && PAD(1) == 0xFF);
    PAD(0) = 0;
    PHASE = 3;
    created_fighter_on_step();
    created_fighter_before_rewards();
    CHECK(PAD(0) == 0);
    watch();                            /* the game links the pads itself without a call this file knows */
    PAD(0) = 3;
    PHASE = 3;
    created_fighter_on_step();
    CHECK(PAD(0) == 3 && PAD(1) == 0xFF);
    PAD(1) = 2;
    created_fighter_before_rewards();
    CHECK(PAD(0) == 3 && PAD(1) == 2);
    puts("OK");
    return 0;
}
'''


@pytest.fixture(scope='module')
def exe(tmp_path_factory):
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('needs MSVC')
    tmp_path = tmp_path_factory.mktemp('pads')
    (tmp_path / 'recomp/gen').mkdir(parents=True)
    (tmp_path / 'recomp/gen/recomp_types.h').write_text(STUB_TYPES)
    (tmp_path / 'host.h').write_text(STUB_HOST)
    (tmp_path / 'driver.c').write_text(DRIVER, encoding='utf-8')
    exe = tmp_path / 'pads.exe'
    built = subprocess.run([compiler, '/nologo', '/O2', '/TC', '/I' + str(tmp_path), '/I' + str(ROOT / 'src/hooks'),
                            'driver.c', str(ROOT / 'src/hooks/created_fighter.c'), '/Fe:' + str(exe)], cwd=tmp_path,
                           capture_output=True, text=True, errors='replace')
    assert built.returncode == 0, built.stdout + built.stderr
    return exe


@pytest.mark.parametrize('args', [[], ['borrowed']], ids=['empty slots', '16 user IDs'])
def test_a_left_fight_does_not_unlink_the_players_own_pad(exe, args):
    run = subprocess.run([str(exe), *args], cwd=exe.parent, capture_output=True, text=True, errors='replace', timeout=60)
    assert run.returncode == 0 and run.stdout.strip() == 'OK', run.stdout + run.stderr
