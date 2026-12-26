"""The TOURNAMENTS menu's reader and bracket layout (src/hooks/tournament_bracket.c), compiled natively.

The service's answers are untrusted text: odd ids, broken UTF-8, cut lines, loops between matches and far too many
records must give bounded, printable data and boxes that never overlap. Needs MSVC (`cl` on PATH) on Windows or `cc`
elsewhere; skips without it.
"""
import os
import random
import shutil
import subprocess
from pathlib import Path

import pytest

from tournament_samples import Bracket, round_robin

ROOT = Path(__file__).resolve().parents[2]
HOOKS = ROOT / 'src' / 'hooks'

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tournament_bracket.h"
static TbDoc d; static TbLayout l;
static void dumpstr(const char *s) { for (; *s; s++) printf("%02x", (unsigned char)*s); }
int main(int argc, char **argv)
{
    static char buf[1 << 22]; int n, i; long long me = argc > 3 ? atoll(argv[3]) : 0;
    FILE *f = fopen(argv[2], "rb");
    n = (int)fread(buf, 1, sizeof(buf) - 1, f); fclose(f); buf[n] = 0;
    if (!strcmp(argv[1], "mine")) {
        TbMine m; tb_parse_mine(buf, &m);
        printf("%lld %d %s|%lld|%s|%s|%s|%d\n", m.match, m.state, m.relay, m.tournament, m.name, m.round, m.opponent, m.best_of);
        return 0;
    }
    if (!strcmp(argv[1], "error")) { char e[64]; tb_error(buf, e, sizeof(e)); printf("%s\n", e); return 0; }
    if (!strcmp(argv[1], "png")) { int w = 0, h = 0, ok = tb_png_size((unsigned char *)buf, n, &w, &h); printf("%d %d %d\n", ok, w, h); return 0; }
    i = tb_parse(buf, n, &d);   /* first: C does not say in which order arguments are worked out */
    printf("doc %d %d %d %d %d %d\n", i, d.tourneys, d.players, d.matches, d.games, d.lines);
    for (i = 0; i < d.tourneys; i++) {
        printf("t %lld %d %d %d %d %d ", d.t[i].id, d.t[i].status, d.t[i].format, d.t[i].me, d.t[i].signup, d.t[i].accepted);
        dumpstr(d.t[i].name); printf(" [%s]\n", d.t[i].banner);
    }
    printf("info %d %d %d %d %d %d|%s|%s\n", d.has_info, d.set_len, d.top8_len, d.gf_len, d.gf_reset, d.stock_only, d.page, d.startgg);
    tb_layout(&d, &l);
    printf("size %.1f %.1f %d\n", l.w, l.h, l.heads);
    for (i = 0; i < l.n; i++) printf("b %lld %d %.1f %.1f\n", d.m[l.box[i].match].id, l.box[i].col, l.box[i].x, l.box[i].y);
    for (i = 0; i < l.links; i++) printf("k %d %d\n", l.link[i].from, l.link[i].to);
    for (i = 0; i < l.n; i++)
        printf("v %d %d %d %d\n", tb_move(&d, &l, i, 1, 0), tb_move(&d, &l, i, -1, 0), tb_move(&d, &l, i, 0, 1), tb_move(&d, &l, i, 0, -1));
    i = tb_start(&d, &l, me);
    printf("start %lld\n", i < 0 ? 0 : d.m[l.box[i].match].id);
    { int w, lo, gw, gl; tb_record(&d, 1, &w, &lo, &gw, &gl); printf("rec %d %d %d %d\n", w, lo, gw, gl); }
    return 0;
}
'''


@pytest.fixture(scope='module')
def run(tmp_path_factory):
    compiler = shutil.which('cl') if os.name == 'nt' else shutil.which('cc')
    if not compiler:
        pytest.skip('the native fixture needs a C compiler (MSVC on Windows)')
    folder = tmp_path_factory.mktemp('bracket')
    (folder / 'driver.c').write_text(DRIVER, encoding='utf-8')
    src = str(HOOKS / 'tournament_bracket.c')
    if os.name == 'nt':
        out = folder / 'bracket.exe'
        cmd = [compiler, '/nologo', '/O1', '/W3', '/WX', '/GS', '/TC', '/D_CRT_SECURE_NO_WARNINGS',
               '/I' + str(HOOKS), str(folder / 'driver.c'), src, '/Fe:' + str(out)]
        if os.environ.get('TB_ASAN'):
            cmd += ['/fsanitize=address', '/wd5072']
    else:
        out = folder / 'bracket'
        cmd = [compiler, '-O1', '-std=c11', '-Wall', '-I' + str(HOOKS), str(folder / 'driver.c'), src, '-lm', '-o', str(out)]
    built = subprocess.run(cmd, cwd=folder, capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr

    def call(text, me=0, what='doc'):
        path = folder / 'in.txt'
        path.write_bytes(text if isinstance(text, bytes) else text.encode('utf-8'))
        r = subprocess.run([str(out), what, str(path), str(me)], capture_output=True, text=True)
        assert r.returncode == 0, (r.returncode, r.stderr[-2000:])
        return r.stdout.splitlines()
    return call


def read(lines):
    got = {'boxes': [], 'links': [], 'moves': [], 't': []}
    for l in lines:
        k, _, rest = l.partition(' ')
        if k == 'b':
            i, col, x, y = rest.split()
            got['boxes'].append((int(i), int(col), float(x), float(y)))
        elif k == 'k':
            got['links'].append(tuple(int(v) for v in rest.split()))
        elif k == 'v':
            got['moves'].append(tuple(int(v) for v in rest.split()))
        elif k == 't':
            got['t'].append(rest.split(' '))
        else:
            got[k] = rest.split(' ') if k != 'info' else rest
    return got


def no_overlap(boxes, w=150, h=36):
    for i, a in enumerate(boxes):
        assert a[2] >= 0 and a[3] >= 0
        for b in boxes[i + 1:]:
            assert abs(a[2] - b[2]) >= w or abs(a[3] - b[3]) >= h, (a, b)


@pytest.mark.parametrize('players', [2, 3, 4, 5, 6, 7, 8, 9, 13, 16, 20, 24, 31, 32, 33, 48, 64])
def test_double_elimination(run, players):
    b = Bracket(players).play(players // 2, live=1)
    got = read(run(b.text()))
    shown = [m for m in b.m.values() if m['state'] != 'bye']
    assert len(shown) == 2 * players - 1            # every match but the byes, the reset included
    assert sorted(x[0] for x in got['boxes']) == sorted(m['id'] for m in shown)
    no_overlap(got['boxes'])
    pos = {x[0]: x for x in got['boxes']}
    # the winners over the losers, the grand final after both
    low = max(pos[m['id']][3] for m in shown if m['side'] == 'W')
    losers = [pos[m['id']] for m in shown if m['side'] == 'L']
    assert all(x[3] > low + 36 for x in losers)
    gf = pos[b.key[('F', 1, 1)]]
    assert all(x[1] < gf[1] for i, x in pos.items() if b.m[i]['side'] in 'WL')
    # lines go to a later column, and every match but the last one has one
    boxes = got['boxes']
    assert all(boxes[f][1] < boxes[t][1] for f, t in got['links'])
    assert len(got['links']) == len(shown) - 1
    # a match fed by two of its own side is level with their middle
    for t in range(len(boxes)):
        side = b.m[boxes[t][0]]['side']
        fed = [boxes[f][3] for f, x in got['links'] if x == t and b.m[boxes[f][0]]['side'] == side]
        if side in 'WL' and fed:
            assert abs(boxes[t][3] - (min(fed) + max(fed)) / 2) < 0.11


@pytest.mark.parametrize('players', [2, 4, 5, 8, 20, 32, 64])
def test_every_match_is_reachable(run, players):
    for text in (Bracket(players).text(), Bracket(players, double=False).text(), round_robin(min(players, 24))):
        got = read(run(text))
        start = [x[0] for x in got['boxes']].index(int(got['start'][0]))
        seen, todo = {start}, [start]
        while todo:
            for n in got['moves'][todo.pop()]:
                if n not in seen:
                    seen.add(n)
                    todo.append(n)
        assert len(seen) == len(got['boxes'])


def test_right_follows_the_winner(run):
    b = Bracket(8)
    got = read(run(b.text()))
    ids = [x[0] for x in got['boxes']]
    m = b.at('W', 1, 3)
    assert ids[got['moves'][ids.index(m['id'])][0]] == m['next_win'] == b.key[('W', 2, 2)]
    assert ids[got['moves'][ids.index(b.key[('W', 2, 2)])][1]] == b.key[('W', 1, 3)]
    assert ids[got['moves'][ids.index(b.key[('W', 1, 1)])][2]] == b.key[('W', 1, 2)]
    assert ids[got['moves'][ids.index(b.key[('W', 1, 4)])][2]] == b.key[('L', 1, 1)]       # down out of the winners


def test_opens_on_the_own_match(run):
    b = Bracket(8).play(2, live=1)
    live = next(m for m in b.m.values() if m['state'] == 'live')
    ready = next(m for m in b.m.values() if m['state'] == 'ready')
    start = lambda me: int(read(run(b.text(), me))['start'][0])
    assert start(0) == live['id']                               # a visitor: the first live match
    assert start(ready['acct'][0]) == ready['id']               # a player with a match to play: that one
    assert start(999) == live['id']
    done = Bracket(8).play(99)
    assert int(read(run(done.text()))['start'][0]) == done.key[('F', 1, 1)]


def test_round_robin(run):
    got = read(run(round_robin(6)))
    assert len(got['boxes']) == 15 and not got['links']
    no_overlap(got['boxes'])
    assert max(x[1] for x in got['boxes']) == 4                 # five rounds, five columns
    w, l, gw, gl = (int(v) for v in got['rec'])
    assert w + l == 5 and gw + gl == 15


def test_hand_made_matches(run):
    text = 'V\t1\t0\n' + ''.join('M\t%d\tH\t1\t1\tPool\t3\tready\t1\t2\ta\tb\t0\t0\t0\t0\t0\t\t\t0\n' % i for i in range(1, 17))
    got = read(run(text))
    assert len(got['boxes']) == 16 and max(x[1] for x in got['boxes']) == 2
    no_overlap(got['boxes'])


def test_records(run):
    text = ('V\t1\t1800000000\textra\r\nT\t12\topen\t1799990000\t9\t32\tdouble\tcheckedin\t2\there\t0\tCup\tMo\tnew field\r\n'
            'X\tnobody knows\nI\t3\t5\t7\t1\t1\tEurope\thttps://a.example/tournaments/12\tjavascript:alert(1)\n'
            'D\tone line\nT\t0\topen\t1\t1\t1\tdouble\t\t0\there\t0\tno id\tx\nT\t13\n')
    got = read(run(text))
    assert got['doc'] == ['1', '1', '0', '0', '0', '1']
    assert got['t'][0][:6] == ['12', '2', '0', '5', '1', '9']
    assert got['info'] == '1 3 5 7 1 1|https://a.example/tournaments/12|'        # a bad address is dropped
    assert read(run('<html>502</html>'))['doc'][0] == '0'
    assert read(run(''))['doc'][0] == '0'
    assert read(run('V\t2\t5\n'))['doc'][0] == '0'


def test_names_are_cut_at_whole_characters(run):
    def name(raw):
        got = read(run(b'V\t1\t0\nT\t1\topen\t0\t0\t0\tdouble\t\t0\there\t0\t' + raw + b'\tHost\n'))
        return bytes.fromhex(got['t'][0][6])
    assert name('Ren\u00e9'.encode()) == 'Ren\u00e9'.encode()
    long = name(('\u20ac' * 60).encode())
    assert len(long) <= 128 and long.decode() == '\u20ac' * 42
    assert name(b'a\x01\x7f\x1bb') == b'ab'
    assert name('x\u202ey\u200bz'.encode()) == b'xyz'           # direction and zero-width characters
    assert name(b'\xff\xfeA\xc3') == b'??A?'                   # broken bytes
    assert name(b'\xed\xa0\x80') == b'???'                     # a surrogate


def test_odd_links_and_floods(run):
    rnd = random.Random(5)
    for k in range(12):
        n = rnd.choice([3, 40, 700, 3000])
        rows = ['V\t1\t0']
        for _ in range(n):
            f = ['M', rnd.choice([rnd.randrange(1, 60), 2 ** 80, -5]), rnd.choice('WLFSRHQ'), rnd.choice([0, 1, 2, 3, 9, 10 ** 12]),
                 rnd.randrange(-3, 40), 'label ' * rnd.randrange(12), 3, rnd.choice(['live', 'bye', 'void', 'what', 'ready']), 1, 2,
                 'n' * rnd.randrange(300), '', 10 ** 9, -4, 9, rnd.randrange(60), rnd.randrange(60), 'eu; rm', 'ABCDEFGHIJKL']
            rows.append('\t'.join(str(x) for x in f[:rnd.choice([5, 13, 19, 19, 19])]))
        got = read(run('\n'.join(rows)))
        assert int(got['doc'][3]) <= 1100
        no_overlap(got['boxes'])
        assert all(got['boxes'][a][1] < got['boxes'][b][1] for a, b in got['links'])


def test_mine_and_errors(run):
    text = 'match=77\nstate=live\nrelay=na\ntournament=5\nname=Cup\nround=Winners final\nopponent=Ben\nbestof=5\nlater=1\n'
    assert run(text, what='mine') == ['77 2 na|5|Cup|Winners final|Ben|5']
    assert run('match=0\nstate=none\n', what='mine') == ['0 0 |0||||0']
    assert run('match=9\nstate=ready\nrelay=../../x\n', what='mine') == ['9 1 |0||||0']
    assert run('{"error":"sign-up is \\"closed\\" \\u003cnow\\u003e"}', what='error') == ['Sign-up is "closed" <now>']
    assert run('nothing', what='error') == ['']


def test_banner_field(run):
    row = 'V\t1\t0\nT\t1\topen\t0\t0\t0\tdouble\t\t0\there\t0\tCup\tHost%s\n'
    banner = lambda tail: read(run(row % tail))['t'][0][-1]
    assert banner('\t0123456789ab') == '[0123456789ab]'
    assert banner('') == banner('\t') == banner('\t../../x') == banner('\tABCDEF') == banner('\t' + 'a' * 40) == '[]'


def test_banner_picture_is_checked_before_decoding(run):
    def png(w, h, head=b'\x89PNG\r\n\x1a\n', tail=b'\0' * 40):
        return head + b'\0\0\0\rIHDR' + w.to_bytes(4, 'big') + h.to_bytes(4, 'big') + tail
    size = lambda data: run(data, what='png')[0]
    assert size(png(1024, 512)) == '1 1024 512' and size(png(1, 1)) == '1 1 1'
    for bad in (png(1025, 512), png(1024, 513), png(0, 5), png(2 ** 31, 2), png(9, 9, head=b'\xff\xd8\xff\xe0JFIF'),
                png(9, 9)[:30], b'', png(9, 9, tail=b'\0' * (1024 * 1024))):
        assert size(bad) == '0 0 0'
