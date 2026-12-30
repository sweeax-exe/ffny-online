"""A new fighter's own moves: single moves swapped for other fighters' (setup/ffnycontent/moveset.py, the composer's
two side files, and the game's reader src/hooks/fighter_moves_file.c, compiled natively: needs MSVC, `cl` on PATH).
The move tests need the user's own dump. docs/research/fighter-moveset.md."""
import json
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "setup"))
sys.path.insert(0, str(Path(__file__).parent))

import content_compose  # noqa: E402
from ffnycontent import moveset as ms, newfighter as nf, unlimited, viv  # noqa: E402
from test_new_fighter_pack import GAME, composed, make_pack, record  # noqa: E402

needs_game = pytest.mark.skipif(GAME is None, reason="needs the user's own dump")
RECIPE = {"version": 1, "swap": {"1": [18, 1], "2": [10, 16], "16": [60, 17]}}


@pytest.fixture(scope="module")
def lists():
    return ms.MoveLists((GAME / ms.LISTS).read_bytes())


@pytest.fixture(scope="module")
def bank():
    archive, banks = viv.Archive(str(GAME / ms.BANKS)), {}

    def read(core):
        if core not in banks:
            banks[core] = ms.Bank(*(archive.read("wres%03d.%s" % (core, p)) for p in ms.BANK_PARTS))
        return banks[core]
    return read


def unpack(rows):
    return [struct.unpack_from("<3H", rows, 6 * i) for i in range(ms.ENTRIES)]


def test_constants_match_the_game():
    h = (ROOT / "src/hooks/fighter_moves.h").read_text(encoding="utf-8")
    text = lambda name: re.search(r'#define %s\s+"([^"]+)"' % name, h).group(1).replace("\\\\", "/")
    number = lambda name: int(re.search(r"#define %s\s+(\d+)" % name, h).group(1))
    assert (text("FM_SIDE_FILE"), text("FM_BANK_FILE")) == (ms.SIDE_FILE, ms.BANK_FILE)
    assert text("FM_BLAZIN_FILE") == ms.BLAZIN_LIST
    assert number("FM_MAX_FIGHTERS") >= 2 * unlimited.OWN_MAX
    assert number("FM_CORES") == ms.CORES and number("FM_LIST") == 6 * ms.ENTRIES
    assert number("FM_FIRST_BANK") == ms.FIRST_BANK
    assert len(ms.BANK_FILE) == len(ms.BANKS)       # the loader's archive name is overwritten in place


@pytest.mark.parametrize("moves, why", [
    (None, "must be an object"), ({"version": 2, "swap": {"1": [18, 1]}}, "version"),
    ({"version": 1, "swap": {}}, "no move is swapped"), ({"version": 1}, "no move is swapped"),
    ({"version": 1, "swap": {"57": [18, 57]}}, "cannot be swapped"),
    ({"version": 1, "swap": {"54": [18, 71]}}, "another kind"),
    ({"version": 1, "swap": {"01": [18, 1]}}, "cannot be swapped"),
    ({"version": 1, "swap": {"1": [18, 60]}}, "another kind"),
    ({"version": 1, "swap": {"1": [0, 1]}}, "unknown fighter"),
    ({"version": 1, "swap": {"1": [142, 1]}}, "unknown fighter"),
    ({"version": 1, "swap": {"1": [18, 1.0]}}, "names no fighter"),
    ({"version": 1, "swap": {"1": [18, 1]}, "x": 1}, "unknown entry")])
def test_recipe_rules(moves, why):
    assert any(why in p for p in ms.problems(moves))
    op = nf.make_op(55, "V2IP_109A", "V2IP_7K3A", "Doc Two", moves=moves if moves is not None else [])
    assert any(p.startswith("moves: ") for p in nf.op_problems(op))


def test_op_with_moves():
    op = nf.make_op(55, "V2IP_109A", "V2IP_7K3A", "Doc Two", moves=RECIPE)
    assert nf.op_problems(op) == []
    assert nf.fights_as(op, 10) == 10
    styles = {"version": 1, "styles": ["K", "S", "M"]}
    assert nf.fights_as(dict(op, gameplay=styles), 10) == 86 + nf.moveset_of(["K", "S", "M"])


@needs_game
@pytest.mark.parametrize("core", [1, 10, 11, 60, 104, 141])
def test_a_list_laid_out_again_plays_the_same(lists, bank, core):
    """No swap: every move keeps its record, its animations and its hit data."""
    params, rows, parts = ms.compose(lists, bank, core, {})
    own, rows, stock = ms.Bank(*parts), unpack(rows), bank(core)
    assert params == lists.params[core - 1]
    for move, (first, count) in lists.places(core, len(stock.motions)).items():
        word, place, hits = rows[move]
        assert (word, hits) == (lists.entry(core, move)[0], lists.entry(core, move)[2])
        assert own.motions[place:place + count] == stock.motions[first:first + count]
        assert lists.hit_row(rows, place) == lists.hit_row(lists.lists[core - 1], first)


@needs_game
def test_swapped_moves_bring_their_animations_and_hits(lists, bank):
    swap = ms.swaps(RECIPE)
    _, rows, parts = ms.compose(lists, bank, 10, swap)
    own, rows = ms.Bank(*parts), unpack(rows)
    for move, (core, other) in swap.items():
        first, count = lists.places(core, len(bank(core).motions))[other]
        word, place, hits = rows[move]
        assert word & 0xFFF == lists.entry(core, other)[0] & 0xFFF and hits == lists.entry(core, other)[2]
        assert word & 0x8000 == lists.entry(10, move)[0] & 0x8000       # finishing belongs to the button
        assert own.motions[place:place + count] == bank(core).motions[first:first + count]
        assert lists.hit_row(rows, place) == hits
    assert lists.lists[9][1][0] & 0xFFF != rows[1][0] & 0xFFF and lists.lists[9][3][0] == rows[3][0]


@needs_game
def test_swapped_strikes_bring_their_animation_and_hits(lists, bank):
    swap = {54: (18, 55), 72: (31, 71), 88: (18, 90), 93: (40, 91)}
    assert ms.problems({"version": 1, "swap": {str(m): list(s) for m, s in swap.items()}}) == []
    _, rows, parts = ms.compose(lists, bank, 10, swap)
    own, rows = ms.Bank(*parts), unpack(rows)
    for move, (core, other) in swap.items():
        first, count = lists.places(core, len(bank(core).motions))[other]
        word, place, hits = rows[move]
        assert word & 0xFFF == lists.entry(core, other)[0] & 0xFFF and hits == lists.entry(core, other)[2]
        assert word & 0x8000 == lists.entry(10, move)[0] & 0x8000
        assert own.motions[place:place + count] == bank(core).motions[first:first + count]
        assert lists.hit_row(rows, place) == hits       # what the game looks up by the animation


@needs_game
def test_animations_keep_their_names(lists, bank):
    """The sounds are found by the animation's name (animtags.dat), also for a throw the fighter has elsewhere."""
    core, move = next((c, m) for c in range(11, 76) for m in range(1, 21) if lists.has(c, m)
                      and lists.entry(c, m)[0] & 0xFFF == lists.entry(10, 8)[0] & 0xFFF)
    _, rows, parts = ms.compose(lists, bank, 10, {1: (core, move), 2: (18, 1)})
    own, rows = ms.Bank(*parts), unpack(rows)
    assert rows[1][1] == rows[8][1]             # one animation, two buttons
    assert set(own.motions) <= set(bank(10).motions) | set(bank(18).motions)


@needs_game
def test_a_button_without_a_move_stays_without(lists, bank):
    with pytest.raises(ms.MovesetError, match="no move 11"):
        ms.compose(lists, bank, 8, {11: (18, 11)})
    with pytest.raises(ms.MovesetError, match="does not have it"):
        ms.compose(lists, bank, 10, {1: (8, 11)})


def with_moves(folder, model, name, moves, gameplay=None):
    make_pack(folder, model, name, gameplay=gameplay)
    info = json.loads((folder / "install.json").read_text(encoding="utf-8"))
    info["ops"][0]["moves"] = moves
    (folder / "install.json").write_text(json.dumps(info), encoding="utf-8")
    return folder


@needs_game
def test_packs_are_composed_into_the_two_files(tmp_path, lists):
    a = with_moves(tmp_path / "a", "V2IP_7A1A", "First", RECIPE)
    b = with_moves(tmp_path / "b", "V2IP_7A2A", "Second", {"version": 1, "swap": {"1": [11, 16]}})
    bad = with_moves(tmp_path / "c", "V2IP_7A3A", "Third", {"version": 1, "swap": {"1": [8, 11]}})
    plain = make_pack(tmp_path / "d", "V2IP_7A4A", "Fourth")
    packs = [record(b, "b", 1, 1003), record(a, "a", 2, 101), record(bad, "c", 3, 102), record(plain, "d", 4, 103)]
    out = []
    for n, order in enumerate((packs, packs[::-1])):
        data = tmp_path / ("data%d" % n)
        data.mkdir()
        got = content_compose.compose(data, GAME, [dict(p, order=i + 1) for i, p in enumerate(order)])
        assert sorted(got["applied"]) == ["a", "b", "d"] and got["skipped"][0][0] == "c"
        out.append([composed(data, f).read_bytes() for f in (ms.SIDE_FILE, ms.BANK_FILE)])
    assert out[0] == out[1]                         # the same files whatever the packs' order
    side = out[0][0]
    assert struct.unpack_from("<I", side, 4)[0] == 2
    size = 16 + 64 + 780
    assert [struct.unpack_from("<4I", side, 16 + i * size) for i in (0, 1)] == [(101, 10, 1000, 0), (1003, 10, 1001, 0)]
    names = {e.name for e in viv.Archive(str(composed(tmp_path / "data0", ms.BANK_FILE))).entries}
    assert names == {"wres%d.%s" % (n, p) for n in (1000, 1001) for p in ms.BANK_PARTS}


@needs_game
def test_no_own_moves_no_files(tmp_path):
    pack = make_pack(tmp_path / "d", "V2IP_7A4A", "Fourth")
    (tmp_path / "data").mkdir()
    got = content_compose.compose(tmp_path / "data", GAME, [record(pack, "d", 1, 103)])
    assert got["applied"] == ["d"] and not [f for f in got["files"] if f.startswith("motion/")]


DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include "fighter_moves.h"
int main(int argc, char **argv)
{
    static uint8_t d[1 << 20];
    FILE *f = fopen(argv[1], "rb");
    uint32_t n = (uint32_t)fread(d, 1, sizeof(d), f);
    int i, count = fighter_moves_parse(d, n, -1, NULL);
    fclose(f);
    if (argc > 2) {     /* the list of own Blazins */
        char path[24];
        printf("%d\n", count = fighter_moves_blazin_entry(d, n, -1));
        for (i = 0; i < count; i++)
            printf("%d %s\n", fighter_moves_blazin_entry(d, n, i),
                   fighter_moves_blazin_path(i, path, (int)sizeof(path)) ? path : "-");
        printf("%d %d %d\n", fighter_moves_blazin_entry(d, n, count), fighter_moves_blazin_path(-1, path, 24),
               fighter_moves_blazin_path(1, path, 17));
        return 0;
    }
    printf("%d\n", count);
    for (i = 0; i <= count; i++) {
        FighterMoves m;
        if (!fighter_moves_parse(d, n, i, &m)) { printf("-\n"); continue; }
        printf("%d %d %d %d %d\n", m.fighter, m.core, m.bank, m.params[63], m.list[779]);
    }
    return 0;
}
'''


@pytest.fixture(scope="module")
def reader(tmp_path_factory):
    compiler = shutil.which("cl")
    if not compiler:
        pytest.skip("needs MSVC (cl on PATH)")
    folder = tmp_path_factory.mktemp("fm")
    (folder / "driver.c").write_text(DRIVER)
    exe = folder / "fm.exe"
    built = subprocess.run([compiler, "/nologo", "/O2", "/W4", "/WX", "/wd4996", "/wd4100", "/TC",
                            "/I" + str(ROOT / "src/hooks"), str(folder / "driver.c"),
                            str(ROOT / "src/hooks/fighter_moves_file.c"), "/Fe:" + str(exe)], cwd=folder,
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr

    def run(blob, *more):
        (folder / "in.dat").write_bytes(blob)
        return subprocess.run([str(exe), "in.dat", *more], cwd=folder, capture_output=True, text=True,
                              check=True).stdout.split("\n")[:-1]
    return run


def test_the_game_reads_the_side_file(reader):
    good = ms.side_file([(1003, 141, 1001, b"\1" * 64, b"\2" * 780), (101, 10, 1000, b"\3" * 64, b"\4" * 780)])
    assert reader(good) == ["2", "101 10 1000 3 4", "1003 141 1001 1 2", "-"]
    for bad in (b"", good[:15], good[:-1], good + b"\0", b"FMV2" + good[4:],
                good[:4] + struct.pack("<I", 0xFFFFFFFF) + good[8:]):
        assert reader(bad)[0] == "0"
    for core, number in ((0, 1000), (142, 1000), (10, 999), (10, 10000)):
        assert reader(ms.side_file([(101, core, number, bytes(64), bytes(780))])) == ["1", "-", "-"]


def test_the_game_reads_the_list_of_own_blazins(reader):
    class NoArchive:
        names = staticmethod(lambda: [])

    out = ms.blazin_output([(91314, {}), (101, {})], NoArchive, lambda entries, align: b"")
    good = out.pop(ms.BLAZIN_LIST)
    assert [f.replace("/", "\\") for f in out] == ["motion\\bz0000.viv", "motion\\bz0001.viv"]
    assert reader(good, "b") == ["2", "101 motion\\bz0000.viv", "91314 motion\\bz0001.viv", "-1 0 0"]
    for bad in (b"", good[:8], good[:-1], good + b"\0", b"FBZ2" + good[4:], good[:4] + bytes(4) + good[8:],
                good[:8] + good[12:] + good[8:12], good[:8] + good[8:12] * 2):
        assert reader(bad, "b")[0] == "0"
