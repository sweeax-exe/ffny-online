"""The spectator overlay (src/hooks/spectate_rules.c), compiled natively: it stays clear of the game's own fight HUD in
every picture shape, shows the set as the watched fight started it, says when this PC came in the middle, and its two
keys. Plus the wiring: a watcher's PC only, drawing only, and nothing at all over the fight once hidden.
Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1) for the native part; skips without it."""
import itertools
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

# The fight HUD in 640x480 units (game runs): the panels from their outer end, the clock.
HUD_TOP = 37
PANEL = (51, 273)
CLOCK = (279, 366, 38, 76)

DRIVER = r'''
#include <stdio.h>
#include <string.h>
#include "spectate_rules.h"

static SpecSetNow set_now(int playing, int over, int game, int w0, int w1, int last, int games)
{
    SpecSetNow n;
    memset(&n, 0, sizeof(n));
    n.match = 41; n.playing = playing; n.over = over; n.best_of = 5; n.game = game;
    n.wins[0] = w0; n.wins[1] = w1; n.last_winner = last; n.games = games;
    return n;
}
static void show(const char *what, const SpecSet *s)
{
    printf("S|%s|%d|%d|%d|%d|%u|%d\n", what, s->have, s->game, s->wins[0], s->wins[1], s->seen_match, s->seen_game);
}
static void joined(const char *what, int late, unsigned match, int game, unsigned pm, int pg)
{
    char b[64];
    int r = spectate_joined(late, match, game, pm, pg, b, sizeof(b));
    printf("J|%s|%d|%s\n", what, r, b);
}

int main(void)
{
    float w, h, wide;
    int stretch, centred, fighters;
    char head[64], tiny[12];
    while (scanf("%f %f %f %d %d %d", &w, &h, &wide, &stretch, &centred, &fighters) == 6) {
        FightPicture pic;
        SpecPlan p;
        int ok;
        pic.w = w; pic.h = h; pic.wide = wide; pic.stretch = stretch; pic.hud_centred = centred;
        ok = spectate_plan(&pic, fighters, &p);
        printf("P|%d", ok);
        if (ok) printf("|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f", p.x0, p.x1, p.round, p.plate_x,
                       p.plate_w, p.side_l, p.side_r, p.side_w, p.avatar_l, p.avatar_r, p.avatar_y, p.avatar_rad, p.name_l,
                       p.name_r, p.name_w, p.score_l, p.score_r, p.score_y, p.score_w, p.score_h, p.note_y, p.chat_dy, p.hint_y);
        printf("\n");
    }
    {
        SpecSet s;
        SpecSetNow n;
        memset(&s, 0, sizeof(s));
        n = set_now(1, 0, 3, 1, 1, 1, 2);
        spectate_set(&s, 7, &n);                    show("start", &s);
        n = set_now(0, 0, 4, 2, 1, 0, 3);           /* the players are done with it: this PC is behind */
        spectate_set(&s, 7, &n);                    show("early result", &s);
        spectate_set(&s, 0, &n);                    show("between", &s);
        n = set_now(1, 0, 4, 2, 1, 0, 3);
        spectate_set(&s, 8, &n);                    show("next", &s);
        n = set_now(0, 1, 4, 3, 1, 0, 4);
        spectate_set(&s, 8, &n);                    show("over early", &s);
        memset(&s, 0, sizeof(s));                   /* came late, the game ended while this PC loaded */
        spectate_set(&s, 9, &n);                    show("late, over", &s);
        memset(&s, 0, sizeof(s));
        n = set_now(0, 0, 3, 1, 1, 1, 2);
        spectate_set(&s, 9, &n);                    show("late, ended", &s);
        memset(&s, 0, sizeof(s));
        n = set_now(0, 0, 3, 1, 0, -1, 2);
        spectate_set(&s, 9, &n);                    show("late, draw", &s);
        memset(&s, 0, sizeof(s));
        spectate_set(&s, 9, 0);                     show("no set", &s);
    }
    joined("room", 0, 0, 0, 0, 0);
    joined("room late", 1, 0, 0, 0, 0);
    joined("game 1", 0, 41, 1, 0, 0);
    joined("game 1 late", 1, 41, 1, 0, 0);
    joined("game 3", 0, 41, 3, 0, 0);
    joined("game 3 late", 1, 41, 3, 41, 2);
    joined("followed", 0, 41, 3, 41, 2);
    joined("replayed", 0, 41, 3, 41, 3);
    joined("missed one", 0, 41, 4, 41, 2);
    joined("another set", 0, 42, 2, 41, 1);
    spectate_headline("Winners round 1", 3, 2, head, sizeof(head));   printf("H|%s\n", head);
    spectate_headline("", 0, 0, head, sizeof(head));                  printf("H|%s\n", head);
    printf("T|%d|%s\n", spectate_headline("Winners round 1", 3, 2, tiny, sizeof(tiny)), tiny);
    printf("C|%s|%s|%s\n", spectate_chat_note(41, 0), spectate_chat_note(41, 1), spectate_chat_note(0, 0));
    printf("N|%d|%d|%d|%d\n", spectate_needed(0), spectate_needed(1), spectate_needed(3), spectate_needed(5));
    {
        SpecKeys k;
        int i;
        /* {hide, leave, busy, time} */
        static const int run[][4] = { { 0, 1, 0, 1000 }, { 0, 0, 0, 2000 }, { 0, 1, 0, 3900 },      /* twice: leave */
                                      { 0, 1, 0, 10000 }, { 0, 1, 0, 13000 }, { 0, 0, 0, 16000 },   /* too slow, armed again, gone */
                                      { 0, 1, 0, 20000 }, { 0, 0, 1, 20100 }, { 0, 1, 0, 20200 },   /* the chat was opened in between */
                                      { 1, 0, 1, 21000 }, { 1, 0, 0, 30000 }, { 0, 1, 0, 31000 },   /* busy: no hiding; hidden */
                                      { 0, 1, 0, 31500 }, { 0, 0, 0, 33000 }, { 1, 0, 0, 34000 } };
        memset(&k, 0, sizeof(k));
        for (i = 0; i < (int)(sizeof(run) / sizeof(run[0])); i++) {
            uint64_t now = (uint64_t)run[i][3];
            int r = spectate_keys(&k, run[i][0], run[i][1], run[i][2], now);
            printf("K|%d|%d|%d|%d\n", r, k.hidden, spectate_leave_armed(&k, now), spectate_note_up(&k, now));
        }
    }
    return 0;
}
'''

# widescreen aspect in use (0: a 4:3 picture), stretched
SIZES = [(640, 480), (1280, 720), (1280, 960), (1366, 768), (1920, 1080), (1920, 1200), (2560, 1440), (3840, 2160),
         (2560, 1080), (3440, 1440), (3840, 1080), (5120, 1440), (1280, 1024), (900, 1000)]


def pictures():
    for (w, h), centred, fighters in itertools.product(SIZES, (0, 1), (2, 3, 4)):
        yield w, h, 0.0, 0, centred, fighters
        yield w, h, 0.0, 1, centred, fighters
        for wide in (16 / 10, 16 / 9, 21 / 9, 32 / 9):
            yield w, h, wide, 0, centred, fighters


@pytest.fixture(scope='module')
def rows(tmp_path_factory):
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('the native fixture needs MSVC')
    folder = tmp_path_factory.mktemp('spectate')
    (folder / 'driver.c').write_text(DRIVER, encoding='utf-8')
    exe = folder / 'spectate.exe'
    built = subprocess.run([compiler, '/nologo', '/O2', '/W4', '/WX', '/TC', '/D_CRT_SECURE_NO_WARNINGS',
                            '/I' + str(ROOT / 'src/hooks'), str(folder / 'driver.c'),
                            str(ROOT / 'src/hooks/spectate_rules.c'), '/Fe:' + str(exe)],
                           cwd=folder, capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr
    given = ''.join('%f %f %f %d %d %d\n' % p for p in pictures()) + '1280 720 1.777778 0 0 5\n0 0 0 0 0 2\n'
    out = subprocess.run([str(exe)], input=given.encode(), capture_output=True, check=True).stdout.decode('utf-8')
    return [line.split('|') for line in out.splitlines()]


def of(rows, letter):
    return [r[1:] for r in rows if r[0] == letter]


NAMES = ('x0 x1 round plate_x plate_w side_l side_r side_w avatar_l avatar_r avatar_y avatar_rad name_l name_r name_w '
         'score_l score_r score_y score_w score_h note_y chat_dy hint_y').split()


def test_the_bar_stays_above_the_fight_hud(rows):
    plans = of(rows, 'P')
    for given, row in zip(pictures(), plans):
        assert row[0] == '1', given
        p = dict(zip(NAMES, map(float, row[1:])))
        w, h, wide, stretch, centred, fighters = given
        shown = min(wide, 16 / 9) if centred and wide else wide
        half = 320 if not wide else 240 * shown
        assert p['x0'] == pytest.approx(320 - half, abs=0.01) and p['x1'] == pytest.approx(320 + half, abs=0.01)
        # inside the HUD's own width, in order: LIVE, the plate, the watchers
        assert p['x0'] < p['side_l'] and p['side_r'] < p['x1']
        assert p['side_l'] + p['side_w'] < p['plate_x'] and p['plate_x'] + p['plate_w'] < p['side_r'] - p['side_w']
        assert p['side_w'] > 100
        # the plate's own things do not run into each other
        rx = p['avatar_rad'] * p['round']
        assert p['plate_x'] < p['avatar_l'] - rx and p['avatar_l'] + rx < p['name_l']
        assert p['name_l'] + p['name_w'] < p['score_l'] and p['name_r'] - p['name_w'] > p['score_r'] + p['score_w']
        assert p['name_w'] > 90 and p['score_l'] + p['score_w'] < p['score_r']
        # above the game's names and the clock
        for bottom in (p['avatar_y'] + p['avatar_rad'], p['score_y'] + p['score_h'], 2 + 32):
            assert 0 < bottom < HUD_TOP
        assert p['avatar_y'] - p['avatar_rad'] > 0
        # the notice under the clock and the bars, the hints above the picture's end
        assert p['note_y'] > CLOCK[3] and p['note_y'] > 82 and p['hint_y'] + 11 < 480
        # the third fighter's panel (y 360 on) stands where the chat ends (y 440, its bar 457)
        assert (457 + p['chat_dy'] < 375) == (fighters > 2)


def test_no_bar_over_an_eight_way_fight_or_without_a_picture(rows):
    assert [r[0] for r in of(rows, 'P')[-2:]] == ['0', '0']


def test_the_set_is_the_one_the_fight_started_with(rows):
    s = {r[0]: [int(x) for x in r[1:]] for r in of(rows, 'S')}
    assert s['start'][:4] == [1, 3, 1, 1]
    assert s['early result'][:4] == [1, 3, 1, 1]        # neither the win nor game 4 shows while game 3 still runs here
    assert s['between'] == [0, 0, 0, 0, 41, 3]
    assert s['next'] == [1, 4, 2, 1, 41, 3]
    assert s['over early'][:4] == [1, 4, 2, 1]
    assert s['late, over'][:4] == [1, 4, 2, 1]
    assert s['late, ended'][:4] == [1, 2, 1, 0]
    assert s['late, draw'][:4] == [1, 2, 1, 0]
    assert s['no set'][0] == 0


def test_the_notice(rows):
    j = {r[0]: r[2] if r[1] == '1' else None for r in of(rows, 'J')}
    assert j == {'room': None, 'room late': 'You joined during the fight', 'game 1': None,
                 'game 1 late': 'You joined during game 1', 'game 3': 'You joined at game 3',
                 'game 3 late': 'You joined at game 3', 'followed': None, 'replayed': None,
                 'missed one': 'You joined at game 4', 'another set': 'You joined at game 2'}


def test_the_headline(rows):
    assert [r[0] for r in of(rows, 'H')] == ['WINNERS ROUND 1  -  BEST OF 3  -  GAME 2', 'TOURNAMENT']
    assert of(rows, 'T') == [['11', 'WINNERS ROU']]
    assert of(rows, 'N') == [['0', '1', '2', '3']]


def test_who_reads_a_watchers_line(rows):
    hidden, seen = 'The two players do not see this', 'The fighters see it too'
    assert of(rows, 'C') == [[hidden, seen, seen]]      # a set, a decided set, any other room
    assert 'FC.cursor, spec_chat_note());' in read('src/hooks/social_ui.inc')


def test_the_keys(rows):
    k = [[int(x) for x in r] for r in of(rows, 'K')]
    assert k[:3] == [[0, 0, 1, 0], [0, 0, 1, 0], [1, 0, 0, 0]]
    assert k[3:6] == [[0, 0, 1, 0], [0, 0, 1, 0], [0, 0, 0, 0]]
    assert k[6:9] == [[0, 0, 1, 0], [0, 0, 0, 0], [0, 0, 1, 0]]
    # hidden by one press, brought back by one; LEAVE does nothing in between; the note stands for a moment
    assert k[9:] == [[0, 0, 0, 0], [0, 1, 0, 1], [0, 1, 0, 1], [0, 1, 0, 1], [0, 1, 0, 0], [0, 0, 0, 0]]


def read(path):
    return (ROOT / path).read_text(encoding='utf-8')


def test_only_a_watcher_has_it():
    net = read('src/hooks/netplay.c')
    body = net[net.index('int netplay_watch_info(NetWatchInfo *out)\n{'):]
    body = body[:body.index('\n}\n')]
    assert 'N.watching && !N.hill_watch' in body
    ui = read('src/hooks/spectate_ui.inc')
    for word in ('MEM8', 'MEM16', 'MEM32', 'sendto', 'netplay_lobby_ready'):       # drawing only
        assert word not in ui


def test_hidden_leaves_the_games_picture_alone():
    ui = read('src/hooks/pc_ui.cpp')
    overlay = ui[ui.index('extern "C" void pc_ui_overlay('):]
    assert overlay.index('online_screen::spectate_wanted()') < overlay.index('online_screen::fight_chat_wanted()')
    assert 'if (spechide) fighthud = leavehud = false;' in overlay
    assert '&& !spechide) toast =' in overlay
    assert 'if (rtsworld || rec || spechide) talking = false;' in overlay
    assert 'if (!hidden || FC.typing) fight_lines_draw(' in read('src/hooks/social_ui.inc')
    assert 'if (FH.tags && !spec_up()) fh_tags(dl, display);' in read('src/hooks/fight_hud_ui.inc')
