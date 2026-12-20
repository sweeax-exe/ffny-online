"""Towers (T0): the seeded order of opponents and venues, the difficulty curve, the health rule between fights and
the run file (src/hooks/towers_rules.c, compiled natively), plus the wiring the game side needs (the hooks in
openworld.c, automatch.c and pc_ui.cpp, the hub entry). Needs MSVC (`cl` on PATH) for the native part."""
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
HOOKS = ROOT / 'src/hooks'

DRIVER = r'''
#include <stdio.h>
#include <string.h>
#include "towers_rules.h"

static TowerRun a, b;
static char text[65536];

static void print_run(const char *tag, const TowerRun *r)
{
    int i;
    printf("%s|%d|%u|%d|%d|%u|", tag, r->tower, r->seed, r->floors, r->venue_n, r->roster_hash);
    for (i = 0; i < r->floors; i++) printf("%s%d", i ? "," : "", r->roster[i]);
    printf("|");
    for (i = 1; i <= r->floors; i++) printf("%s%d", i > 1 ? "," : "", towers_venue(r, i));
    printf("\n");
}

int main(void)
{
    int pool[80], venues[40], n = 0, vn = 0, i, f, t;
    for (i = 0; i < 60; i++) pool[n++] = i * 3 + 1;       /* 60 stock-like IDs */
    pool[n++] = 55;                                       /* the climber's own pick */
    pool[n++] = 4;                                        /* a duplicate */
    for (i = 1; i <= 27; i++) venues[vn++] = i;           /* standard venues */
    venues[vn++] = 30; venues[vn++] = 41;                 /* two community venues */
    towers_new_run(&a, TOWER_UPTOWN, 1234u, 55, 0, pool, n, venues, vn);
    print_run("run", &a);
    towers_new_run(&b, TOWER_UPTOWN, 1234u, 55, 0, pool, n, venues, vn);
    print_run("same", &b);
    towers_new_run(&b, TOWER_UPTOWN, 99u, 55, 0, pool, n, venues, vn);
    print_run("other", &b);
    {   /* the pool in another order: the same run */
        int rev[80];
        for (i = 0; i < n; i++) rev[i] = pool[n - 1 - i];
        towers_new_run(&b, TOWER_UPTOWN, 1234u, 55, 0, rev, n, venues, vn);
        print_run("reversed", &b);
    }
    towers_new_run(&b, TOWER_FIVE_BOROUGHS, 1234u, 55, 0, pool, n, venues, vn);
    print_run("t2", &b);
    printf("empty|%d|%d\n", towers_new_run(&b, TOWER_UPTOWN, 1u, 55, 0, pool, 0, venues, vn),
           towers_new_run(&b, TOWER_UPTOWN, 1u, 55, 0, pool, n, venues, 0));
    for (t = 1; t <= 2; t++)
        for (f = 1; f <= 130; f++) {
            TowerFloorRules r;
            int floors = t == 1 ? 60 : 130;
            if (t == 1 && f > floors) break;
            towers_floor_rules(t, f, floors, &r);
            printf("curve|%d|%d|%d|%.4f|%.4f|%.4f|%d|%d\n", t, f, r.cpu_level, r.cpu_damage, r.cpu_momentum,
                   r.cpu_health, r.boss, towers_is_save_point(t, f, floors, TOWER_CHAPTER));
        }
    printf("climber|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d\n", towers_climber_ok(TOWER_UPTOWN, 55, 0), towers_climber_ok(TOWER_UPTOWN, 0, 0),
           towers_climber_ok(TOWER_UPTOWN, 98, 0), towers_climber_ok(TOWER_UPTOWN, TOWER_CREATED_FIGHTER, 0),
           towers_climber_ok(TOWER_UPTOWN, 100, 1), towers_climber_ok(TOWER_UPTOWN, 80, 1), towers_climber_ok(TOWER_UPTOWN, 1000, 0),
           towers_climber_ok(TOWER_UPTOWN, 65168, 0), towers_climber_ok(TOWER_FIVE_BOROUGHS, TOWER_CREATED_FIGHTER, 0),
           towers_climber_ok(TOWER_FIVE_BOROUGHS, 1000, 0) + towers_climber_ok(TOWER_FIVE_BOROUGHS, 100, 1));
    printf("health|%d|%d|%d|%d|%d|%d\n", towers_health_after_win(TOWER_HEALTH_FULL, 30, 12),
           towers_health_after_win(TOWER_HEALTH_CARRY, 30, 12), towers_health_after_win(TOWER_HEALTH_REFILL, 30, 12),
           towers_health_after_win(TOWER_HEALTH_REFILL, 30, 90), towers_health_after_win(TOWER_HEALTH_CARRY, 0, 0),
           towers_health_after_win(7, 30, 40));
    {   /* save and restore */
        const TowerRun *runs[TOWER_COUNT] = { &a, NULL, NULL };
        TowerRun back[TOWER_COUNT];
        int have[TOWER_COUNT], best[TOWER_COUNT] = { 17, 3, 0 }, best2[TOWER_COUNT], len, ok;
        a.floor = 13; a.health_pct = 64; a.climb_ms = 777000u; a.interrupted = 1; a.in_fight = 13; a.draws = 2; a.skipped = 1;
        a.started = 1795000000LL; a.skin = 2;
        len = towers_file_write(runs, best, text, (int)sizeof text);
        {   /* one line for the test: the file's line breaks as spaces */
            static char flat[65536];
            for (i = 0; text[i]; i++) flat[i] = text[i] == '\n' ? ' ' : text[i];
            flat[i] = 0;
            printf("file|%d|%s\n", len, flat);
        }
        ok = towers_file_read(text, back, have, best2);
        printf("read|%d|%d|%d|%d|%d|%d|%d|%d|%d|%u|%d|%d|%d|%lld|%d|%d\n", ok, have[0], have[1], have[2], best2[0], best2[1],
               back[0].floor, back[0].health_pct, back[0].skin, back[0].climb_ms, back[0].interrupted, back[0].draws,
               back[0].skipped, back[0].started, memcmp(back[0].roster, a.roster, sizeof(int) * (size_t)a.floors) == 0,
               back[0].in_fight);
        print_run("back", &back[0]);
        /* a damaged roster (one ID changed: the hash no longer matches) is dropped */
        {
            char *p = strstr(text, "\"roster\":[");
            p += 10;
            *p = *p == '9' ? '8' : '9';
            ok = towers_file_read(text, back, have, best2);
            printf("damaged|%d|%d|%d\n", ok, have[0], best2[0]);
        }
        printf("notafile|%d\n", towers_file_read("hello", back, have, best2));
        len = towers_file_write(runs, best, text, 20);
        printf("small|%d\n", len);
    }
    {
        uint32_t s = 7u, x = towers_next32(&s), y = towers_next32(&s);
        printf("gen|%u|%u|%u\n", x, y, s);
    }
    {   /* T1: the account service's vectors (server relay/accounts/towers_test.go): the same run on both sides */
        int p10[10], v5[5] = { 1, 3, 5, 8, 30 };
        uint32_t s = 0x4F2A91C3u, x = towers_next32(&s), y = towers_next32(&s);
        for (i = 0; i < 10; i++) p10[i] = i + 1;
        towers_new_run(&b, TOWER_UPTOWN, 0x4F2A91C3u, 3, 0, p10, 10, v5, 5);
        printf("srvgen|%08X|%08X|%08X\n", x, y, b.roster_hash);
        printf("srvorder|");
        for (i = 0; i < b.floors; i++) printf("%s%d", i ? "," : "", b.roster[i]);
        printf("|");
        for (i = 1; i <= 5; i++) printf("%s%d", i > 1 ? "," : "", towers_venue(&b, i));
        printf("|");
        for (i = 1; i <= 9; i++) { TowerFloorRules r; towers_floor_rules(TOWER_UPTOWN, i, 9, &r); printf("%s%d", i > 1 ? "," : "", r.cpu_level); }
        printf("\n");
    }
    {   /* T1: a draw is fought again once per floor; a fight left open is a loss at the next start */
        int beaten = -1, open;
        printf("refight|%d|%d|%d\n", towers_draw_refights(0), towers_draw_refights(1), towers_draw_refights(2));
        a.in_fight = 13;
        open = towers_pending_is_loss(&a, &beaten);
        printf("pending|%d|%d|", open, beaten);
        a.in_fight = 0;
        printf("%d\n", towers_pending_is_loss(&a, &beaten));
    }
    {   /* T1: the server's run id, the board flag and the floor's refights survive the file */
        const TowerRun *runs[TOWER_COUNT] = { &a, NULL, NULL };
        TowerRun back[TOWER_COUNT];
        int have[TOWER_COUNT], best[TOWER_COUNT] = { 1, 0, 0 };
        snprintf(a.run_id, sizeof a.run_id, "9f3c0a17be42d6e1");
        a.board = 1;
        a.refights = 1;
        towers_file_write(runs, best, text, (int)sizeof text);
        towers_file_read(text, back, have, best);
        printf("net|%d|%s|%d|%d\n", have[0], back[0].run_id, back[0].board, back[0].refights);
        snprintf(a.run_id, sizeof a.run_id, "bad\"id");     /* a quote cannot break the file */
        towers_file_write(runs, best, text, (int)sizeof text);
        printf("netbad|%d\n", towers_file_read(text, back, have, best) && have[0]);
    }
    {   /* build 106: the team towers (2 vs 2, two opponents a floor, boss pairs) */
        static TowerRun tr, tb;
        const TowerRun *runs[TOWER_COUNT] = { NULL, NULL, NULL, &tr, NULL };
        TowerRun back[TOWER_COUNT];
        int tp[90], tn = 0, have[TOWER_COUNT], best[TOWER_COUNT] = { 1, 2, 0, 9, 4 }, best2[TOWER_COUNT];
        for (i = 0; i < 90; i++) tp[tn++] = i;
        printf("team|%d|%d|%d", towers_new_team_run(&tr, TOWER_TEAM, 4321u, 55, 0, 22, 1, tp, tn, venues, vn), tr.roster_n, tr.venue_n);
        printf("|%d|%d|%d\n", towers_place_bosses(&tr), towers_roster_hash(tr.roster, tr.roster_n) == tr.roster_hash, tr.floors);
        printf("teamvenues|");
        for (i = 0; i < tr.venue_n; i++) printf("%s%d", i ? "," : "", tr.venues[i]);
        printf("\n");
        for (f = 1; f <= tr.floors; f++) {
            TowerFloorRules r;
            towers_floor_rules(TOWER_TEAM, f, tr.floors, &r);
            printf("tfloor|%d|%d|%d|%d|%d\n", f, towers_opponent(&tr, f), towers_opponent2(&tr, f), r.boss, r.cpu_level);
        }
        tr.floor = 5;
        towers_file_write(runs, best, text, (int)sizeof text);
        printf("tread|%d|%d|%d|%d|%d|%d|%d|%d\n", towers_file_read(text, back, have, best2), have[3], back[3].fighter2,
               back[3].skin2, back[3].roster_n, back[3].floor, best2[3], best2[4]);
        printf("tplayer|%d|", back[3].ai2);      /* build 124: the A.I. partner stays with the saved climb */
        tr.ai2 = 1;
        towers_file_write(runs, best, text, (int)sizeof text);
        towers_file_read(text, back, have, best2);
        printf("%d|%d\n", back[3].ai2, back[3].fighter2);
        tr.ai2 = 0;
        for (f = 1; f <= 80; f++) {     /* build 124: a created fighter's climb against the normal one */
            TowerFloorRules a1, c1;
            TowerRun rr;
            memset(&rr, 0, sizeof rr);
            rr.tower = TOWER_FIVE_BOROUGHS; rr.floors = 80; rr.cc = 1;
            towers_floor_rules(TOWER_FIVE_BOROUGHS, f, 80, &a1);
            towers_run_floor_rules(&rr, f, &c1);
            printf("cc|%d|%d|%d|%.3f|%.3f|%.3f|%.3f|%d|%d|%.3f\n", f, a1.cpu_level, c1.cpu_level, a1.cpu_damage, c1.cpu_damage, a1.cpu_health,
                   c1.cpu_health, a1.boss, c1.boss, c1.cpu_momentum);
        }
        { int okr = towers_file_read("{\"version\":1,\"best\":[5,6,0],\"runs\":[]}", back, have, best2); printf("told|%d|%d\n", okr, best2[0] + best2[1]); }
        printf("tclimber|%d|%d|%d\n", towers_climber_ok(TOWER_TEAM, TOWER_CREATED_FIGHTER, 0), towers_climber_ok(TOWER_TEAM_COMMUNITY,
               1000, 0), towers_opponent2(&a, 1));
        {   /* the account service's vector (server towers_team_test.go): pool 1..10, players 3 and 7 */
            int p10[10], v5[5] = { 1, 3, 5, 8, 30 };
            for (i = 0; i < 10; i++) p10[i] = i + 1;
            towers_new_team_run(&tb, TOWER_TEAM, 0x4F2A91C3u, 3, 0, 7, 0, p10, 10, v5, 5);
            printf("tsrv|%08X|", tb.roster_hash);
            for (i = 0; i < tb.roster_n; i++) printf("%s%d", i ? "," : "", tb.roster[i]);
            printf("|");
            for (i = 0; i < tb.venue_n; i++) printf("%s%d", i ? "," : "", tb.venues[i]);
            printf("\n");
        }
    }
    {   /* ticket #330: which created fighter each climber is, through the run file */
        static TowerRun cr, sr;
        const TowerRun *runs[TOWER_COUNT] = { NULL, &sr, NULL, NULL, &cr };
        TowerRun back[TOWER_COUNT];
        int have[TOWER_COUNT], best[TOWER_COUNT] = { 0 }, k;
        char *p;
        const char *odd = "1A3F/a \"b\"\\{c}%41;=\xE4";
        towers_new_team_run(&cr, TOWER_TEAM_COMMUNITY, 7u, 99, 0, 99, 0, pool, n, venues, vn);
        towers_new_run(&sr, TOWER_FIVE_BOROUGHS, 7u, 99, 0, pool, n, venues, vn);
        printf("cpnew|%d|%d\n", cr.cp[0].key[0], cr.cp[1].key[0]);
        snprintf(cr.cp[0].key, sizeof cr.cp[0].key, "0041004D0050/AMP"); cr.cp[0].crc = 0xFEDCBA98u;
        snprintf(cr.cp[1].key, sizeof cr.cp[1].key, "%s", odd); cr.cp[1].crc = 5u;
        memset(sr.cp[0].key, '%', sizeof sr.cp[0].key - 1);     /* the longest key, every byte escaped */
        snprintf(sr.cp[1].key, sizeof sr.cp[1].key, "nobody");  /* a solo run has no player 2 */
        k = towers_file_write(runs, best, text, (int)sizeof text) > 0 && towers_file_read(text, back, have, best);
        printf("cp|%d|%d|%d|%s|%08X|%d|%u\n", k, have[4], have[1], back[4].cp[0].key, back[4].cp[0].crc,
               strcmp(back[4].cp[1].key, odd), back[4].cp[1].crc);
        printf("cplong|%d|%d|%d\n", (int)strlen(back[1].cp[0].key), strcmp(back[1].cp[0].key, sr.cp[0].key), back[1].cp[1].key[0]);
        if ((p = strstr(text, "\"cp2\":\"1A")) != NULL) p[10] = '%';     /* a damaged key: that one only is not said */
        k = towers_file_read(text, back, have, best);
        printf("cpbad|%d|%d|%s|%d|%u\n", k, have[4], back[4].cp[0].key, back[4].cp[1].key[0], back[4].cp[1].crc);
        while ((p = strstr(text, "\"cp")) != NULL) {     /* a file of a build before the field */
            char *e = strchr(p, ',') + 1;
            memmove(p, e, strlen(e) + 1);
        }
        k = towers_file_read(text, back, have, best);
        printf("cpold|%d|%d|%d|%d|%d|%d|%d|%d\n", k, have[4], have[1], back[4].fighter, back[4].fighter2, back[4].cp[0].key[0],
               back[4].cp[1].key[0], back[1].cp[0].key[0]);
        cr.fighter = 55;                                /* another fighter: nothing written for player 1 */
        towers_file_write(runs, best, text, (int)sizeof text);
        printf("cpstock|%d|%d\n", strstr(strstr(text, "\"tower\":5"), "\"cp1") != NULL, strstr(text, "\"cp2") != NULL);
    }
    return 0;
}
'''


@pytest.fixture(scope='module')
def out():
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('the native fixture needs MSVC')
    folder = Path(tempfile.mkdtemp(prefix='towers'))
    (folder / 'driver.c').write_text(DRIVER, encoding='utf-8')
    exe = folder / 'towers.exe'
    built = subprocess.run([compiler, '/nologo', '/O2', '/W4', '/WX', '/TC', '/I' + str(HOOKS),
                            str(folder / 'driver.c'), str(HOOKS / 'towers_rules.c'), '/Fe:' + str(exe)],
                           cwd=folder, capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr
    return subprocess.run([str(exe)], capture_output=True, check=True).stdout.decode('utf-8').splitlines()


def row(out, tag):
    return next(line.split('|')[1:] for line in out if line.startswith(tag + '|'))


def rows(out, tag):
    return [line.split('|')[1:] for line in out if line.startswith(tag + '|')]


def ids(s):
    return [int(x) for x in s.split(',')] if s else []


def test_the_order_is_a_seeded_shuffle_of_the_roster(out):
    tower, seed, floors, venue_n, h, roster, venues = row(out, 'run')
    roster = ids(roster)
    expected = sorted(set(i * 3 + 1 for i in range(60)) | {4})
    expected.remove(55)                                  # the climber never meets himself
    assert int(floors) == len(roster) == len(expected)
    assert sorted(roster) == expected                    # every fighter once, the duplicate once
    assert roster != expected                            # shuffled
    assert int(venue_n) == 27                            # Uptown: standard venues only
    assert all(1 <= v <= 27 for v in ids(venues))
    assert row(out, 'same') == row(out, 'run')           # the same seed: the same run, floor by floor
    assert row(out, 'reversed') == row(out, 'run')       # the pool's order does not matter
    other = row(out, 'other')
    assert ids(other[5]) != roster and sorted(ids(other[5])) == expected and other[4] == h   # same roster, new order


def test_venues_change_every_floor(out):
    venues = ids(row(out, 'run')[6])
    assert all(a != b for a, b in zip(venues, venues[1:]))   # never the same venue twice in a row
    assert len(set(venues)) > 10                              # spread over the pool


def test_five_boroughs_takes_community_venues(out):
    t2 = row(out, 't2')
    assert int(t2[3]) == 29
    assert set(ids(t2[6])) & {30, 41}
    assert row(out, 'empty') == ['0', '0']               # no opponents or no venues: no run


def test_the_curve_climbs_by_the_absolute_floor(out):
    # build 98 (owner's retune): floors 1-2 Easy, 3-6 Normal, 7 on Hard in both towers, whatever the tower's height;
    # build 101 (a steeper top): from floor 7 to 40 damage 1.00 -> 1.60, momentum 0 -> 0.75, health 1.00 -> 1.75,
    # then the same; a boss adds +0.10 damage, +0.25 momentum (at most 0.75 in all) and x1.25 health
    curve = rows(out, 'curve')
    t1 = [c for c in curve if c[0] == '1']
    t2 = [c for c in curve if c[0] == '2']
    for t in (t1, t2):
        levels = [int(c[2]) for c in t]
        assert levels == sorted(levels)                   # never easier further up
        assert levels[:7] == [0, 0, 1, 1, 1, 1, 2] and set(levels[6:]) == {2}     # never past 2 (Hard)
    knobs = {(c[0], int(c[1])): (float(c[3]), float(c[4]), float(c[5])) for c in curve}
    ramp = lambda f: min(max((f - 7) / 33, 0), 1)       # noqa: E731
    for t in ('1', '2'):
        assert knobs[(t, 1)] == knobs[(t, 6)] == (1.0, 0.0, 1.0)
        assert knobs[(t, 7)] == pytest.approx((1.0, 0.0, 1.0))
        for f in (8, 20, 33, 39, 45, 59):
            if (t, f) != ('2', 20):                     # floor 20 of Five Boroughs is a boss
                r = ramp(f)
                assert knobs[(t, f)] == pytest.approx((1 + 0.6 * r, 0.75 * r, 1 + 0.75 * r), abs=1e-4)
    assert knobs[('1', 40)] == knobs[('1', 59)] == pytest.approx((1.60, 0.75, 1.75))   # the top from floor 40
    assert knobs[('2', 41)] == knobs[('2', 129)] == pytest.approx((1.60, 0.75, 1.75))
    for c in t1:
        f, dmg, mom, hp, boss = int(c[1]), float(c[3]), float(c[4]), float(c[5]), c[6] == '1'
        assert 1.0 <= dmg <= 1.7001 and 0 <= mom <= 0.7501 and 1.0 <= hp <= 2.1876
        assert boss == (f == 60)                          # Uptown: the top floor is the boss
        if not boss:
            assert dmg <= 1.6001 and mom <= 0.7501 and hp <= 1.7501
        assert c[7] == '1'                                # Uptown saves after every floor
    top = t1[-1]
    assert (float(top[3]), float(top[4]), float(top[5])) == pytest.approx((1.70, 0.75, 2.1875))   # + the boss's extra
    r = ramp(10)
    assert knobs[('2', 10)] == pytest.approx((1 + 0.6 * r + 0.10, 0.75 * r + 0.25, (1 + 0.75 * r) * 1.25), abs=1e-4)
    assert knobs[('2', 30)][1] == pytest.approx(0.75)   # a boss's momentum stays at most 0.75 (0.52 + 0.25)
    assert [int(c[1]) for c in t2 if c[6] == '1'] == list(range(10, 131, 10))   # a boss closes each chapter
    assert all(c[7] == '1' for c in t2)                                     # every floor saves (build 104)
    endless = [c for c in t2 if 40 <= int(c[1]) and c[6] == '0']
    assert endless and all(c[3:6] == endless[0][3:6] for c in endless)      # past floor 40 the top row stays


def test_uptown_takes_standard_fighters_only(out):
    # build 98 (owner): a new Uptown climb only with a stock fighter (0..98); never the created fighter 99, a new
    # fighter's place (also those below 98) or a numbered community / own fighter. Five Boroughs takes them all.
    assert row(out, 'climber') == ['1', '1', '1', '0', '0', '0', '0', '0', '1', '2']


def test_health_rules(out):
    assert row(out, 'health') == ['100', '12', '42', '100', '1', '100']


def test_the_run_file_round_trips(out):
    file_row = next(line for line in out if line.startswith('file|'))
    text = file_row.split('|', 2)[2]
    data = json.loads(text)                               # real JSON
    assert data['version'] == 1 and data['best'] == [17, 3, 0, 0, 0]
    run = data['runs'][0]
    assert run['tower'] == 1 and run['floor'] == 13 and len(run['roster']) == run['floors']
    r = row(out, 'read')
    assert r == ['1', '1', '0', '0', '17', '3', '13', '64', '2', '777000', '1', '2', '1', '1795000000', '1', '13']
    assert row(out, 'back')[:6] == row(out, 'run')[:6] or row(out, 'back')[4] == row(out, 'run')[4]
    assert row(out, 'damaged') == ['1', '0', '17']        # the run is dropped, the best floors stay
    assert row(out, 'notafile') == ['0']
    assert row(out, 'small') == ['0']


def test_generator_is_splitmix32(out):
    def mix(state):
        state = (state + 0x9E3779B9) & 0xFFFFFFFF
        z = state
        z = ((z ^ (z >> 16)) * 0x85EBCA6B) & 0xFFFFFFFF
        z = ((z ^ (z >> 13)) * 0xC2B2AE35) & 0xFFFFFFFF
        return state, z ^ (z >> 16)
    s, x = mix(7)
    s, y = mix(s)
    assert row(out, 'gen') == [str(x), str(y), str(s)]


def test_the_server_computes_the_same_run(out):
    # the vectors the account service's tests pin (server relay/accounts/towers_test.go): seed 0x4F2A91C3, pool 1..10,
    # climber 3, venues 1,3,5,8,30 in Uptown (30 is a community venue: dropped)
    assert row(out, 'srvgen') == ['AFAAAE8E', '4365412F', '68BD538D']
    order, venues, levels = row(out, 'srvorder')
    assert ids(order) == [8, 6, 5, 7, 4, 2, 1, 10, 9]
    assert ids(venues) == [3, 8, 1, 1, 3]       # floors 3 and 4: the rule looks at the floor below's own draw
    assert ids(levels) == [0, 0, 1, 1, 1, 1, 2, 2, 2]  # build 98: by the absolute floor (TowerCPULevel the same)


def test_draws_and_fights_left_open(out):
    assert row(out, 'refight') == ['1', '0', '0']   # one refight per floor, then a draw is a loss
    assert row(out, 'pending') == ['1', '12', '0']  # left in floor 13's fight: 12 beaten, the run is over


def test_the_server_run_survives_the_file(out):
    assert row(out, 'net') == ['1', '9f3c0a17be42d6e1', '1', '1']
    assert row(out, 'netbad') == ['1']


def test_the_game_side_is_wired():
    ow = (HOOKS / 'openworld.c').read_text(encoding='utf-8')
    assert 'towers_match_start();' in ow and 'towers_step();' in ow and 'towers_health_change();' in ow
    am = (HOOKS / 'automatch.c').read_text(encoding='utf-8')
    assert 'towers_on_funccall(text);' in am and 'towers_rematch_request()' in am
    tw = (HOOKS / 'towers.c').read_text(encoding='utf-8')     # no Rematch prompt in a run: answered as No by itself
    assert 'MemCard.Save( battle/rewardun' in tw and 'defjam_menu_call("Game.Rematch()")' in tw
    # report #204: the answer comes from the game's update (it runs while the prompt waits for input), never only
    # from the next front-end call; a loss opens the rewards screen on the prompt (UpdateMatchRewardsPoints)
    upd = tw[tw.index('void towers_on_update(void)'):]
    upd = upd[:upd.index('\n}\n')]
    assert 'defjam_menu_call("Game.Rematch()")' in upd and 'netplay_active()' in upd and 'sm + 0x24u' in upd
    assert '"Game.UpdateMatchRewardsPoints()"' in tw
    # build 103 (crash reports of builds 100-102): one Game.Quit() per results; a second Rematch (the player's YES on
    # the prompt that stays up while the game leaves) is dropped, and none is sent while a screen loads
    req = tw[tw.index('int towers_rematch_request(void)'):]
    req = req[:req.index('\n}\n')]
    assert req.index('if (g_results_left || screen_loading())') < req.index('defjam_fe_call("Game.Quit()")')
    assert 'g_results_left = 1;' in req and '!g_results_left' in upd
    net = (HOOKS / 'netplay.c').read_text(encoding='utf-8')
    assert net.count('towers_on_update();') == 2         # netplay_on_update and its no-netplay stub
    ui = (HOOKS / 'pc_ui.cpp').read_text(encoding='utf-8')
    assert 'take_towers_request' in ui and 'towers_card_wanted' in ui
    hub = (HOOKS / 'online_screen.cpp').read_text(encoding='utf-8')
    assert '#include "towers_ui.inc"' in hub and 'HUB_TOWERS' in hub
    towers = (HOOKS / 'towers.c').read_text(encoding='utf-8')
    assert 'netplay_active()' in towers      # never online
    # T1: Five Boroughs keeps the service's community list; a PC whose content is behind is refused, not diverged
    assert 'kv(reply, "community", community' in towers and 'towers_start_error' in towers
    assert '/api/towers/check?format=text' in towers
    cloud = (HOOKS / 'pc_launcher_cloud.cpp').read_text(encoding='utf-8')
    assert cloud.count('files=ffny') == 3        # list, upload, download: the service sends ffny/towers.json


def test_the_board_page_signs_in_as_the_runs_post():
    # build 99: the board's "your place" and the page's SIGNED IN follow the rule runs are posted by (towers.c net_on)
    towers = (HOOKS / 'towers.c').read_text(encoding='utf-8')
    assert 'int towers_signed_in(void) { return net_on(); }' in towers
    ui = (HOOKS / 'towers_ui.inc').read_text(encoding='utf-8')
    assert 'account_state() == ACCOUNT_IN' not in ui
    assert ui.count('bool signed_now = gallery_on() || towers_signed_in();') == 2
    # a board asked without the session has no me= line: it is asked again once signed in, never shown as 'not on it'
    assert 'b.with_session = ok && with_session;' in ui and '!TWB.b[which].with_session && towers_signed_in()' in ui
    assert 'Loading your place...' in ui


def test_the_team_towers(out):
    floors, roster_n, venue_n, placed, hash_ok, floors2 = (int(x) for x in row(out, 'team'))
    assert floors == 44 and roster_n == 88 and floors2 == 44 and hash_ok == 1      # 90 IDs less the two players
    assert placed == 8
    venues = ids(row(out, 'teamvenues')[0])
    assert venues and all(v < 28 and v not in (17, 19, 24, 26) for v in venues)
    fl = {int(r[0]): [int(x) for x in r[1:]] for r in rows(out, 'tfloor')}
    assert len(fl) == 44
    assert fl[44][:2] == [58, 82] and fl[10][:2] == [59, 57] and fl[20][:2] == [56, 83] and fl[30][:2] == [80, 81]
    assert [f for f in fl if fl[f][2]] == [10, 20, 30, 40, 44]
    seen = [x for f in fl for x in fl[f][:2]]
    assert len(set(seen)) == 88 and 55 not in seen and 22 not in seen
    assert fl[1][3] == 0 and fl[3][3] == 1 and fl[7][3] == 2
    assert row(out, 'tread') == ['1', '1', '22', '1', '88', '5', '9', '4']
    assert row(out, 'tplayer') == ['0', '1', '22']
    cc = {int(r[0]): [float(x) for x in r[1:]] for r in rows(out, 'cc')}        # build 124: created fighters, harder
    assert [cc[f][1] for f in (1, 3, 4, 80)] == [1, 1, 2, 2]
    for f, (lv, clv, dmg, cdmg, hp, chp, boss, cboss, mom) in cc.items():
        assert clv >= lv and cdmg >= dmg and chp >= hp and boss == cboss == (f % 10 == 0) and mom <= 0.75
    assert cc[21][3] > 1.6 and cc[19][3] < 1.6 and abs(cc[61][3] - 2.0) < 1e-3 and abs(cc[61][5] - 2.5) < 1e-3
    assert cc[60][3:6:2] == cc[80][3:6:2]       # no further after floor 60
    assert row(out, 'told') == ['1', '11']      # a file of three towers still reads
    assert row(out, 'tclimber') == ['0', '1', '-1']


def test_each_climbers_created_fighter_is_kept(out):
    """Ticket #330: both players' created fighters were one global pick. The run file names each climber's save."""
    assert row(out, 'cpnew') == ['0', '0']
    assert row(out, 'cp') == ['1', '1', '1', '0041004D0050/AMP', 'FEDCBA98', '0', '5']     # odd names survive
    assert row(out, 'cplong') == ['259', '0', '0']
    assert row(out, 'cpbad') == ['1', '1', '0041004D0050/AMP', '0', '0']
    assert row(out, 'cpold') == ['1', '1', '1', '99', '99', '0', '0', '0']      # older files load, nothing said
    assert row(out, 'cpstock') == ['0', '1']


def test_player_two_never_changes_the_own_pick():
    """Player 2's pick in a Team Tower must not become player 1's online fighter; the fight takes each slot's record."""
    grid = (HOOKS / 'online_screen.cpp').read_text(encoding='utf-8')
    assert 'if (pick_cp >= 0 && !(S.towers_pick && towers_ui_player2_picks())) cp_choose(pick_cp);' in grid
    towers = (HOOKS / 'towers.c').read_text(encoding='utf-8')
    arm = towers[towers.index('static int arm_fight(void)'):towers.index('static uint32_t new_seed')]
    assert arm.index('arm_created(&am, 1, 1);') < arm.index('automatch_request(&am);')
    assert arm.index('arm_created(&am, 0, 0);') < arm.index('automatch_request(&am);')
    auto = (HOOKS / 'automatch.c').read_text(encoding='utf-8')
    assert 'if (netplay_active()) have = netplay_created_record(i, rec);' in auto       # online: START's, as before
    assert 'cp1' not in towers and '"cp' not in towers      # nothing of it goes to the account service


def test_the_team_tower_matches_the_server(out):
    h, order, venues = row(out, 'tsrv')
    # pool 1..10 less 3 and 7: eight opponents, four floors; venues without the community one (30)
    assert len(ids(order)) == 8 and sorted(ids(order)) == [1, 2, 4, 5, 6, 8, 9, 10]
    assert ids(venues) == [1, 3, 5, 8]
    # the same numbers in server relay/accounts/towers_team_test.go
    assert (h, order) == TEAM_SERVER_VECTOR


TEAM_SERVER_VECTOR = ('84CCB43A', '6,5,1,8,10,2,4,9')
