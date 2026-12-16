"""Build 115, STANDARD and COMMUNITY as two online modes (src/hooks/fighter_modes.c and the offer in
netplay_servers_rules.c, compiled natively; needs MSVC, e.g. after scripts/env.ps1, and skips without it), the same
numbers on the relay (server/relay/fighter_modes.go), and the wiring: QUICK's choice byte, the pools of the quick-match
search, the remembered picks, CHOOSE FIGHTER, CREATE A ROOM and the CPU fighters every PC must draw alike."""
import re
import shutil
import subprocess
from pathlib import Path

import pytest

from server_src import RELAY as RELAY_SRC, SKIP

ROOT = Path(__file__).resolve().parents[2]
HOOKS = ROOT / 'src/hooks'


def src(name):
    return (HOOKS / name).read_text(encoding='utf-8')


NETPLAY_H, NETPLAY_C, MODES_H = src('netplay.h'), src('netplay.c'), src('fighter_modes.h')
SERVERS_C, SCREEN, SETTINGS_C = src('netplay_servers.c'), src('online_screen.cpp'), src('pc_settings.c')

DRIVER = r'''
#include <stdio.h>
#include <string.h>
#include "fighter_modes.h"
#include "netplay_servers_rules.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static int gone_fighter, gone_skin;
static int have(int fighter, int skin) { return !(fighter == gone_fighter && skin == gone_skin); }
int main(void)
{
    int f, s, i;
    /* the kinds: a relay without rules bytes (-1) is ALL; FIGHTER RULES bits do not matter */
    CHECK(fmode_of_rules(-1) == FMODE_ALL && fmode_of_rules(0) == FMODE_ALL && fmode_of_rules(3) == FMODE_ALL);
    CHECK(fmode_of_rules(4) == FMODE_STANDARD && fmode_of_rules(7) == FMODE_STANDARD && fmode_of_rules(8) == FMODE_COMMUNITY);
    for (i = 0; i < 16; i++) {
        CHECK(fmode_of_rules(fmode_set_rules(i, FMODE_COMMUNITY)) == FMODE_COMMUNITY && fmode_set_rules(i, FMODE_COMMUNITY) == 8);
        CHECK(fmode_set_rules(i, FMODE_STANDARD) == ((i & 3) | 4) && fmode_set_rules(i, FMODE_ALL) == (i & 3));
    }
    /* picks: 100 and 127 are places, 1000 a number, 99 created, 0xFF none, -2 RANDOM */
    CHECK(fmode_is_community(100, 0) && fmode_is_community(127, 0) && fmode_is_community(1000, 0) && fmode_is_community(55, 1));
    CHECK(!fmode_is_community(55, 0) && !fmode_is_community(99, 0) && !fmode_is_community(99, 3) &&
          !fmode_is_community(0xFF, 0) && !fmode_is_community(-2, 0) && !fmode_is_community(-1, 2));
    CHECK(fmode_is_standard(55) && fmode_is_standard(99) && !fmode_is_standard(100) && !fmode_is_standard(1000) &&
          !fmode_is_standard(0xFF) && !fmode_is_standard(-1));
    {   /* the picks: one for each mode, switching back and forth loses none */
        FighterPicks p = { 55, 0, -1, -1, 0 };
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_CHOOSE && f == -1);
        CHECK(fmode_pick(&p, FMODE_STANDARD, NULL, &f, &s) == FMODE_PICK_OK && f == 55 && s == 0);
        fmode_remember(&p, FMODE_COMMUNITY, 100, 0);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_OK && f == 100 && s == 0);
        CHECK(fmode_pick(&p, FMODE_STANDARD, NULL, &f, &s) == FMODE_PICK_OK && f == 55);
        fmode_remember(&p, FMODE_STANDARD, 22, 0);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_OK && f == 100);
        fmode_remember(&p, FMODE_COMMUNITY, 9, 2);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_OK && f == 9 && s == 2);
        CHECK(fmode_pick(&p, FMODE_STANDARD, NULL, &f, &s) == FMODE_PICK_OK && f == 22 && s == 0);
        CHECK(fmode_pick(&p, FMODE_ALL, NULL, &f, &s) == FMODE_PICK_OK && f == 22);
        /* a pick in an all-fighters room: a skin plays in COMMUNITY, its fighter in its own look in STANDARD */
        fmode_remember(&p, FMODE_ALL, 31, 1);
        CHECK(fmode_pick(&p, FMODE_ALL, NULL, &f, &s) == FMODE_PICK_OK && f == 31 && s == 1);
        CHECK(fmode_pick(&p, FMODE_STANDARD, NULL, &f, &s) == FMODE_PICK_OWN_LOOK && f == 31 && s == 0);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_OK && f == 31 && s == 1);
        /* a community fighter there: STANDARD goes back to the last one that fits */
        fmode_remember(&p, FMODE_ALL, 1004, 0);
        CHECK(fmode_pick(&p, FMODE_STANDARD, NULL, &f, &s) == FMODE_PICK_OK && f == 22);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_OK && f == 1004);
        /* taken off this PC: the other one, or the player chooses */
        fmode_remember(&p, FMODE_COMMUNITY, 9, 2);
        gone_fighter = 9; gone_skin = 2;
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, have, &f, &s) == FMODE_PICK_OK && f == 1004);
        fmode_remember(&p, FMODE_STANDARD, 99, 0);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, have, &f, &s) == FMODE_PICK_CHOOSE && f == -1);
        CHECK(fmode_pick(&p, FMODE_STANDARD, have, &f, &s) == FMODE_PICK_OK && f == 99);
    }
    {   /* a build 114 settings file on a community fighter, nothing that fits STANDARD yet */
        FighterPicks p = { 104, 0, -1, -1, 0 };
        CHECK(fmode_pick(&p, FMODE_STANDARD, NULL, &f, &s) == FMODE_PICK_CHOOSE && f == -1);
        CHECK(fmode_pick(&p, FMODE_COMMUNITY, NULL, &f, &s) == FMODE_PICK_OK && f == 104);
    }
    {   /* the CPU roster: places alone, by ID, each once, whatever the order of the installed list */
        const int a[] = { 104, 1003, 100, 55, 127, 100, 99 }, b[] = { 100, 127, 104 };
        int x[8], y[8], n = fmode_cpu_roster(a, 7, x, 8), m = fmode_cpu_roster(b, 3, y, 8);
        CHECK(n == 3 && m == 3 && x[0] == 100 && x[1] == 104 && x[2] == 127 && !memcmp(x, y, 3 * sizeof(int)));
        CHECK(fmode_cpu_roster(a, 7, x, 2) == 2);
        {   int z[4] = { 104, 100, 127, 100 };      /* in place, as netplay.c calls it */
            CHECK(fmode_cpu_roster(z, 4, z, 4) == 3 && z[0] == 100 && z[1] == 104 && z[2] == 127); }
        CHECK(fmode_cpu_print(7, 1, x, 0) == 0 && fmode_cpu_print(7, 1, y, 3) != 0);
        CHECK(fmode_cpu_print(7, 1, y, 3) == fmode_cpu_print(7, 1, b[0] == 100 ? y : x, 3));
        CHECK(fmode_cpu_print(7, 1, y, 3) != fmode_cpu_print(8, 1, y, 3) && fmode_cpu_print(7, 1, y, 3) != fmode_cpu_print(7, 2, y, 3) &&
              fmode_cpu_print(7, 1, y, 3) != fmode_cpu_print(7, 1, y, 2));
    }
    {   /* all say the same, or everybody plays the game's own: each PC of a match comes to the same answer */
        const unsigned char all[3] = { 1, 1, 1 }, none[3] = { 0, 0, 0 };
        unsigned same[3] = { 5, 5, 5 }, one_off[3] = { 5, 0, 5 }, other[3] = { 5, 6, 5 }, zero[3] = { 0, 0, 0 };
        for (i = 0; i < 3; i++) CHECK(fmode_cpu_agree(5, 1, same, all, 3, i) == 1);
        CHECK(fmode_cpu_agree(5, 1, one_off, all, 3, 0) == 0 && fmode_cpu_agree(0, 1, one_off, all, 3, 1) == 0 &&
              fmode_cpu_agree(5, 0, one_off, all, 3, 1) == 0 && fmode_cpu_agree(5, 1, one_off, all, 3, 2) == 0);
        CHECK(fmode_cpu_agree(5, 1, other, all, 3, 0) == 0 && fmode_cpu_agree(6, 1, other, all, 3, 1) == 0);
        /* a spectator follows them, whatever its own ROOM said */
        CHECK(fmode_cpu_agree(5, 1, same, all, 3, -1) == 1 && fmode_cpu_agree(5, 0, same, all, 3, -1) == 1);
        CHECK(fmode_cpu_agree(5, 1, one_off, all, 3, -1) == 0 && fmode_cpu_agree(5, 1, zero, all, 3, -1) == 0);
        CHECK(fmode_cpu_agree(7, 1, same, all, 3, -1) == -1);
        CHECK(fmode_cpu_agree(5, 1, zero, none, 3, -1) == 1 && fmode_cpu_agree(5, 0, zero, none, 3, -1) == 0);
    }
    {   /* the offer of the other mode: at the waiting player's relay, within the longer wait's limit and both limits */
        NetQuickSeat me, them;
        memset(&me, 0, sizeof(me));
        memset(&them, 0, sizeof(them));
        me.relay = 0; them.relay = 1; me.age = them.age = 25;
        CHECK(netservers_offer_ok(&me, &them));             /* no pings listed: the relay decides */
        me.pings[0] = 20; me.pings[1] = 60; them.pings[0] = 70; them.pings[1] = 20;
        CHECK(netservers_offer_ok(&me, &them));
        me.pings[1] = 900;                                  /* near each other on relay 0 only, but it waits on 1 */
        CHECK(!netservers_offer_ok(&me, &them));
        me.pings[1] = 60; me.max_ping = 50;
        CHECK(!netservers_offer_ok(&me, &them));
        me.max_ping = 0; them.relay = -1;
        CHECK(!netservers_offer_ok(&me, &them));
    }
    if (!fails) printf("OK\n");
    return fails ? 1 : 0;
}
'''


def test_native(tmp_path):
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('the native fighter modes test needs MSVC')
    (tmp_path / 'driver.c').write_text(DRIVER, encoding='utf-8')
    exe = tmp_path / 'fm.exe'
    r = subprocess.run([compiler, '/nologo', '/W4', '/WX', '/TC', '/I' + str(HOOKS), str(tmp_path / 'driver.c'),
                        str(HOOKS / 'fighter_modes.c'), str(HOOKS / 'netplay_lineup_rules.c'),
                        str(HOOKS / 'netplay_servers_rules.c'), '/Fe:' + str(exe)],
                       cwd=tmp_path, capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    assert run.returncode == 0 and run.stdout.strip() == 'OK', run.stdout


def c_define(text, name):
    m = re.search(r'^#define\s+%s\s+(0x[0-9A-Fa-f]+|\d+)u?\b' % re.escape(name), text, re.M)
    assert m, name
    return int(m.group(1), 0)


def body(text, head):
    return text.split(head, 1)[1].split('\n}\n', 1)[0]


def test_game_constants():
    assert c_define(NETPLAY_H, 'NETPLAY_RULES_STANDARD') == c_define(MODES_H, 'FMODE_RULE_STANDARD') == 4
    assert c_define(NETPLAY_H, 'NETPLAY_RULES_COMMUNITY') == c_define(MODES_H, 'FMODE_RULE_COMMUNITY') == 8
    assert c_define(NETPLAY_H, 'NETPLAY_RULES_MASK') == 15
    assert 'FMODE_ALL = 0, FMODE_STANDARD = 1, FMODE_COMMUNITY = 2' in MODES_H
    assert c_define(NETPLAY_C, 'EXT_MODES') == 8


@pytest.mark.skipif(RELAY_SRC is None, reason=SKIP)
def test_relay_agrees():
    f = RELAY_SRC / 'fighter_modes.go'
    if not f.is_file():
        pytest.skip('the relay source predates STANDARD and COMMUNITY (server branch feat/fighter-modes)')
    go = f.read_text(encoding='utf-8')
    assert re.search(r'RulesCommunity uint8 = 8\b', go) and re.search(r'QuickCommunity uint8 = 2\b', go)
    every = '\n'.join(p.read_text(encoding='utf-8') for p in RELAY_SRC.glob('*.go') if not p.name.endswith('_test.go'))
    assert re.search(r'CapExtModes\s+(uint32\s+)?= 1 << 3\b|CapExtModes\s+(uint32\s+)?= 8\b|ExtModes\s+(uint32\s+)?= 1 << 3\b', every)
    # the relay's own line for a READY that does not fit, and the game's, say the same
    note = re.search(r'ModeNote = "([^"]+)"', go).group(1)
    assert '"%s"' % note in SCREEN


def test_quick_sends_the_mode():
    quick = body(NETPLAY_C, 'void netplay_lobby_quick(int mode, int max)\n{')
    assert 'kind = netplay_quick_kind(mode)' in quick and 'b[n++] = (uint8_t)kind;' in quick
    kind = NETPLAY_C.rsplit('int netplay_quick_kind(int mode)\n{', 1)[1].split('\n}\n', 1)[0]
    assert 'if (NETPLAY_IS_RTS(mode)) return FMODE_ALL;' in kind        # Run the Streets stays as it was
    assert 'netplay_community_ready() ? FMODE_COMMUNITY : FMODE_STANDARD' in kind
    ready = NETPLAY_C.rsplit('int netplay_community_ready(void)\n{', 1)[1].split('\n}\n', 1)[0]
    # build 118: and not while the service says community fighters are off online
    assert 'netplay_modes() && pc_content_print() != 0 && !content_release_community_off(NULL, 0)' in ready
    assert '(N.relay_ext & EXT_MODES) != 0' in NETPLAY_C and 'getenv("RECOMP_TEST_NO_MODES") ? 0u : EXT_MODES' in NETPLAY_C


def test_settings():
    assert '"online", "fighter_mode", RECOMP_SETTING_INT, 0, 0, 1,' in SETTINGS_C       # default STANDARD
    assert '"online", "standard_fighter", RECOMP_SETTING_INT, -1, -1,' in SETTINGS_C
    assert '"online", "community_fighter", RECOMP_SETTING_INT, -1, -1,' in SETTINGS_C
    assert '"online", "community_skin", RECOMP_SETTING_INT, 0, 0,' in SETTINGS_C
    assert 'pc_settings_save()' in body(NETPLAY_C, 'void netplay_set_fighter_mode(int kind)\n{')


def test_searches_meet_their_own_kind_only():
    move = body(SERVERS_C, 'int netservers_quick_move(')
    # the pool every game pairs by, and the age rule: equality of kinds, by the listed rules byte alone
    assert move.count('if (fmode_of_rules(x->rules) != kind) continue;') == 2
    assert 'int kind = netplay_quick_kind(mode);' in move and 'original' not in move
    offer = body(SERVERS_C, 'int netservers_other_mode(int mode, int search_s, const char *code)\n{')
    assert 'NETPLAY_IS_HILL(mode)' in offer and 'kind == FMODE_ALL' in offer and 'x->players != 1' in offer
    assert 'fmode_of_rules(x->rules) != other' in offer and 'MOVE_FRESH' in offer and 'netservers_offer_ok(' in offer


def test_cpu_fighters_are_agreed():
    start = NETPLAY_C.rsplit('static void on_start_as(', 1)[1].split('\nstatic ', 1)[0]
    # both draws from the START seed; the stock one exactly as before
    assert 'mix32(seed ^ (0xC0FFEEu + (uint32_t)i))' in start
    assert 'roster[draw % (uint32_t)roster_count].id' in start and 'ids[draw % (uint32_t)com]' in start
    agree = body(NETPLAY_C, 'int netplay_lineup_agree(AutoMatch *m)\n{') if 'int netplay_lineup_agree(AutoMatch *m)\n{' in NETPLAY_C \
        else NETPLAY_C.split('netplay_lineup_agree(AutoMatch *m)\n{', 1)[1].split('\n}\n', 1)[0]
    assert 'fmode_cpu_agree(N.cpu_print, N.cpu_wanted, N.cpu_said, N.cpu_heard' in agree and 'N.watching ? -1 : N.pos' in agree
    assert 'if (N.cpu_wanted && N.cpu_print) { put32(p + 19, N.cpu_print); n = 23; }' in NETPLAY_C
    assert 'N.cpu_said[from] = len >= 23 ? get32(p + 19) : 0;' in NETPLAY_C


def test_community_venues_are_added_once():
    tick = body(NETPLAY_C, 'static void community_pool_tick(void)\n{')
    for guard in ('N.roomv.player_count != 1', 'N.roomv.you != N.roomv.host', 'N.pend_len',
                  '!memcmp(g_community_pool_room, N.roomv.code, 6)', '"Quick: "'):
        assert guard in tick, guard
    assert tick.index('memcpy(g_community_pool_room') < tick.index('netplay_lobby_settings(&want)')
    assert 'want.pool_count < 32' in tick


def test_hub_switch():
    assert 'if (S.hub_sel == 0 && pad.lb && mode_count)\n        search_kind_set(' in SCREEN
    assert '"COMMUNITY: community fighters and skins only. You meet players who chose the same."' in SCREEN
    switch = body(SCREEN, 'bool mode_switch(')
    assert 'mouse_click(f, px, y, w, h)' in switch and 'search_kind_set(kinds[i])' in switch
    assert 'mode_switch(dl, f, cx,' in src('hub_tiles.inc')
    assert 'search_original' not in src('hub_tiles.inc')


def test_create_a_room():
    page = SCREEN.split('case R_CONTENT: {', 1)[1].split('case R_PING', 1)[0]
    assert '{ FMODE_STANDARD, FMODE_COMMUNITY, FMODE_ALL }' in page and '!community_offered()' in page
    assert 'if (kind_fixed) break;' in page         # a quick room keeps the mode its players searched for
    assert 'if (rules_offered() && !community_only(s.fighter_rules)) rows_of.insert(rows_of.end() - 2, R_RULES);' in SCREEN
    assert 'if (content_switch_offered()) set_room_kind(s, search_kind());' in SCREEN
    assert '"FIGHTER RULES", "MAX PING", "FIGHTERS"' in SCREEN
    assert 'room_tag(dl, f, x + w - 8, y + 5, "COMMUNITY", 9);' in SCREEN


def test_choose_fighter():
    grid = body(SCREEN, 'const std::vector<OnlineFighter> &grid_fighters()\n{')
    assert 'const bool community = grid_kind(r) == FMODE_COMMUNITY;' in grid
    assert '!ONLINE_NEW_FIGHTER(o.id) && fighter_skins_count(o.id) <= 0' in grid and 'if (!community && cp_available()' in grid
    fighters = SCREEN.split('void draw_fighters(', 1)[1].split('// ---- the room ----', 1)[0]
    assert 'return community && t == FTAB_FFNY ? "SKINS" : FTAB_NAMES[t];' in fighters
    assert '&S.skin_sel, !community)' in fighters       # a skin has to be chosen
    assert 'S.pick_skin = 1 + online_random_below(' in fighters
    skins = src('skins_ui.inc')
    assert 'const int lo = own_look ? 0 : 1;' in skins and 'if (!lo) vis.push_back(0);' in skins
    ready = body(SCREEN, 'bool ready_for_room(const NetRoom &r, int fighter)\n{')
    assert ready.index('choose_for_room(r); return false;') < ready.index('netplay_lobby_ready(1, fighter)')
    assert 'netplay_remember_pick(pick_kind, fighter, S.pick_skin);' in SCREEN


def test_offer():
    room = SCREEN.split('void draw_room(', 1)[1].split('\n}\n', 1)[0]
    offer = room[room.index('int offer = -1;'):room.index('switch_mode_search(offer, other);')]
    assert 'OFFER_AFTER_S' in offer and '!pad.keys' in offer and 'alone &&' in offer and 'pad.lb_once' in offer
    assert 'const unsigned long long OFFER_AFTER_S = 20;' in SCREEN
    switch = body(SCREEN, 'void switch_mode_search(int server, int kind)\n{')
    assert switch.index('netplay_set_fighter_mode(kind)') < switch.index('netplay_lobby_leave()') < switch.index('netservers_quick_on(')


def test_gallery_pages():
    for page in ('hub-community', 'hub-koth-community', 'create-mode-standard', 'create-mode-community', 'create-mode-all',
                 'fighters-com-community', 'fighters-com-skins', 'fighters-com-look', 'fighters-com-looks', 'rooms-modes',
                 'room-mode-community', 'room-mode-choose', 'room-quick-community', 'room-quick-offer',
                 'room-quick-offer-community'):
        assert '"%s"' % page in SCREEN, page
