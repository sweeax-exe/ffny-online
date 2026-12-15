"""Community fighters beyond the places (phase 1, offline): the four bank rows and the unindexed records the
composer writes (setup/ffnycontent/unlimited.py, content_compose.finish_logical), and the game's pure side
(src/hooks/fighter_banks.c: the side file check, the set-up command and the picture names),
compiled natively. The composition tests need the user's own dump ($DEFJAM_DATA/extracted or game/)."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "setup"))

import content_compose as cc  # noqa: E402
from ffnycontent import newfighter as nf, unlimited  # noqa: E402


def _game():
    for base in (os.environ.get("DEFJAM_DATA"),):
        if base and (Path(base) / "extracted" / "assets" / "djv2.sod").is_file():
            return Path(base) / "extracted"
    if (ROOT / "game" / "assets" / "djv2.sod").is_file():
        return ROOT / "game"
    return None


GAME = _game()
needs_dump = pytest.mark.skipif(GAME is None, reason="needs the user's own dump")


def test_logical_ids():
    assert nf.is_logical(1000) and nf.is_logical(123456)
    assert not nf.is_logical(999) and not nf.is_logical(127) and not nf.is_logical(nf.MORE_ID)
    assert not nf.is_logical(True) and not nf.is_logical("1000")
    assert unlimited.BANKS == (124, 125, 126, 127)
    assert list(nf.PLACE_ORDER[-4:]) == list(unlimited.BANKS)     # the banks are the places given out last


def _sod():
    return (GAME / "assets" / "djv2.sod").read_bytes()


def _stock(sod):
    return [r for r in nf.characters(sod) if r["main"] == 1 and r["fe_id"] < 100 and r["fe_id"] not in nf.OUTFIT_FE_IDS
            and not nf.is_place(r["fe_id"])]


@needs_dump
def test_records_are_unindexed_and_banks_are_four_rows():
    sod = _sod()
    stock = _stock(sod)
    rows_before = len(nf.characters(sod))
    fighters = [{"id": 1000 + i, "template_fe_id": stock[i % len(stock)]["fe_id"], "name": "Syn %d" % (1000 + i),
                 "model": "V2IP_7%02dA" % i} for i in range(130)]
    fighters[3]["edits"] = nf.gameplay_words({"version": 1, "stats": {"upper": 15, "lower": 15, "speed": 12,
                                              "toughness": 6, "health": 6, "grapple": 0, "charisma": 6},
                                              "blazins": [5, 6, 7, 8]})
    out, side = unlimited.add_records(sod, fighters)
    rows = nf.characters(out)
    # the game's table: the stock rows and the four banks only (the roster list, the unlock set, the select list)
    assert len(rows) == rows_before + 4
    assert {r["fe_id"] for r in rows if r["fe_id"] >= 100} == set(unlimited.BANKS)
    assert all(r["name"].startswith("FFNYBank") and len(r["name"]) < 20 for r in rows if r["fe_id"] in unlimited.BANKS)
    # every stock row keeps its place and words
    before = {r["fe_id"]: (r["index"], r["words"]) for r in nf.characters(sod)}
    assert all(before[r["fe_id"]] == (r["index"], r["words"]) for r in rows if r["fe_id"] in before)
    info = unlimited.read_side(side, out)
    assert [f["id"] for f in info["fighters"]] == list(range(1000, 1130))
    from ffnycontent.sod import Sod
    db = Sod(out)
    for f, spec in zip(info["fighters"], fighters):
        w = struct.unpack_from("<26I", out, f["offset"])
        assert w[nf.W_FE_ID] == f["id"] and db.string(w[nf.W_DISPLAY]) == spec["name"]
        assert db.string(w[nf.W_MODEL]) == spec["model"] and len(db.string(w[nf.W_NAME])) < 20
        assert f["template_fe_id"] == spec["template_fe_id"]
    w3 = struct.unpack_from("<26I", out, info["fighters"][3]["offset"])
    assert (w3[nf.W_BLAZINS], w3[nf.W_GAMEPLAY]) != (0, 0)
    # the same inputs give the same bytes (every PC composes the same database)
    assert unlimited.add_records(sod, fighters) == (out, side)
    with pytest.raises(nf.FighterError):
        unlimited.read_side(side, out[:-4] + b"\0\0\0\1")


@needs_dump
def test_a_place_fighter_on_a_bank_refuses_the_banks():
    sod = _sod()
    sod, _, _ = nf.append_character(sod, 55, 124, "Doc X", "Doc X")
    with pytest.raises(nf.FighterError, match="124"):
        unlimited.add_records(sod, [{"id": 1000, "template_fe_id": 55, "name": "Syn"}])
    with pytest.raises(nf.FighterError):
        unlimited.add_records(_sod(), [{"id": nf.MORE_ID, "template_fe_id": 55, "name": "Syn"}])


@needs_dump
def test_composer_writes_banks_records_and_pictures(tmp_path):
    synth = ROOT / "scripts" / "unlimited-synth.py"
    sys.path.insert(0, str(ROOT / "scripts"))
    import importlib.util
    spec = importlib.util.spec_from_file_location("unlimited_synth", synth)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    written = mod.build(GAME, tmp_path, 5, log=lambda *_: None)
    assert unlimited.SIDE_FILE in written and nf.SOD_PATH in written
    sod = (tmp_path / "assets" / "djv2.sod").read_bytes()
    info = unlimited.read_side((tmp_path / "assets" / "ffny_fighters.bin").read_bytes(), sod)
    assert [f["name"] for f in info["fighters"]] == ["Syn %d" % i for i in range(1000, 1005)]
    from ffnycontent import viv
    screens = viv.Archive(str(tmp_path / "screens" / "screens.viv"))
    names = {n.lower() for n in screens.names()}
    assert "screens/thumbs/thumb1004.big" in names and "screens/portrait/p_cf/p_cf_1005_2p.big" in names
    models = viv.Archive(str(tmp_path / "assets" / "v2ip.viv"))
    assert models.has(mod.model_name(1) + ".o")


DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fighter_banks.h"
static unsigned char *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb"); unsigned char *d; long s;
    if (!f) return NULL; fseek(f, 0, SEEK_END); s = ftell(f); fseek(f, 0, SEEK_SET);
    d = malloc(s); *n = fread(d, 1, s, f); fclose(f); return d;
}
int main(int argc, char **argv) {
    char out[256], why[160];
    if (!strcmp(argv[1], "parse")) {
        size_t a, b; unsigned char *side = slurp(argv[2], &a), *sod = slurp(argv[3], &b);
        FighterBanksEntry *e; int n; uint32_t off[4];
        if (!fighter_banks_parse(side, a, sod, b, &e, &n, off, why, sizeof why)) { printf("refused %s\n", why); return 0; }
        printf("ok %d %d %s %d %08X\n", n, e[n - 1].id, e[n - 1].name, e[0].template_fe_id, off[3]);
        return 0;
    }
    if (!strcmp(argv[1], "setup")) {
        int slot, id, r = fighter_banks_rewrite_setup(argv[2], atoi(argv[3]), out, sizeof out, &slot, &id);
        printf("%d %d %d %s\n", r, slot, id, r ? out : "-");
        return 0;
    }
    if (!strcmp(argv[1], "select")) {
        int t, pad, id, pos, r = fighter_banks_rewrite_select(argv[2], atoi(argv[3]), out, sizeof out, &t, &pad, &id, &pos);
        printf("%d %d %d %d %d %s\n", r, t, pad, id, pos, r ? out : "-");
        return 0;
    }
    if (!strcmp(argv[1], "picture")) {
        int map[4] = { 1007, -1, 1003, -1 };
        int r = fighter_banks_picture_name(argv[2], map, out, sizeof out);
        printf("%d %s\n", r, r ? out : "-");
        return 0;
    }
    return 1;
}
'''


@pytest.fixture(scope="module")
def banks_exe(tmp_path_factory):
    compiler = shutil.which("cl")
    if not compiler:
        pytest.skip("needs MSVC (cl on PATH)")
    folder = tmp_path_factory.mktemp("banks")
    (folder / "driver.c").write_text(DRIVER)
    exe = folder / "fb.exe"
    built = subprocess.run([compiler, "/nologo", "/O2", "/TC", "/I" + str(ROOT / "src/hooks"), str(folder / "driver.c"),
                            str(ROOT / "src/hooks/fighter_banks.c"), "/Fe:" + str(exe)], cwd=folder,
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr

    def run(*args):
        return subprocess.run([str(exe)] + [str(a) for a in args], capture_output=True, text=True).stdout.strip()
    return run


def test_c_set_up_command(banks_exe):
    assert banks_exe("setup", "Controller.ControllerSetup(0,0,1007,0)", 124) == \
        "1 0 1007 Controller.ControllerSetup(0,0,124,0)"
    assert banks_exe("setup", "Controller.ControllerSetup(1,-1,1003,1)", 125) == \
        "1 1 1003 Controller.ControllerSetup(1,-1,125,1)"
    assert banks_exe("setup", "Controller.ControllerSetup(1,1,55,1)", 125) == "0 1 55 -"     # a stock fighter
    assert banks_exe("setup", "Controller.ControllerSetup(-1,0,0,0)", 124) == "0 -1 0 -"     # the reset
    assert banks_exe("setup", "Controller.ControllerSetup(4,0,1007,0)", 124) == "0 4 1007 -"   # no fifth bank
    assert banks_exe("setup", "Game.StartGame()", 124) == "0 -1 -1 -"


def test_c_team_pick_command(banks_exe):
    # chsTeam4 sends the fighter's ID + 1; a community fighter's pick names its bank + 1 (report 20261118-194257)
    assert banks_exe("select", "Controller.ControllerSelect(1,1,1009,1)", 125) == \
        "1 1 1 1008 1 Controller.ControllerSelect(1,1,126,1)"
    assert banks_exe("select", "Controller.ControllerSelect(2,-3,1004,0)", 124) == \
        "1 2 -3 1003 0 Controller.ControllerSelect(2,-3,125,0)"
    assert banks_exe("select", "Controller.ControllerSelect(2,-3,23,2)", 125) == "0 2 -3 22 2 -"    # a stock fighter
    assert banks_exe("select", "Controller.ControllerSelect(-1,0,1009,0)", 125) == "0 -1 0 1008 0 -"  # undo
    assert banks_exe("select", "Controller.ControllerSetup(1,1,1008,1)", 125) == "0 -1 -1 -1 -1 -"


def test_c_picture_names(banks_exe):
    assert banks_exe("picture", "p_cf_125_2p") == "1 p_cf_1008_2p"          # ID + 1 families
    assert banks_exe("picture", "portrait/p_ML_127_3p.swf") == "1 portrait/p_ML_1004_3p.swf"
    assert banks_exe("picture", "l_CF_124_2p") == "1 l_CF_1007_2p"
    assert banks_exe("picture", "thumbs/thumb126off.swf") == "1 thumbs/thumb1003off.swf"
    assert banks_exe("picture", "portrait/125_2p") == "1 portrait/1008_2p"
    # the file a picture comes from (the loader's open)
    assert banks_exe("picture", "screens/match/3_fighters/p_ML_125_2p.big") == \
        "1 screens/match/3_fighters/p_ML_1008_2p.big"
    assert banks_exe("picture", "l_CF_125_2p") == "0 -"                     # bank 1 holds nothing
    assert banks_exe("picture", "p_cf_56_2p") == "0 -"
    assert banks_exe("picture", "thumbs/thumb1240.swf") == "0 -"


@needs_dump
def test_c_side_file_check_agrees(banks_exe, tmp_path):
    sod = _sod()
    stock = _stock(sod)
    fighters = [{"id": 1000 + 3 * i, "template_fe_id": stock[i]["fe_id"], "name": "Syn %d" % i} for i in range(7)]
    out, side = unlimited.add_records(sod, fighters)
    (tmp_path / "sod").write_bytes(out)
    (tmp_path / "side").write_bytes(side)
    off = unlimited.read_side(side)["banks"][127]
    assert banks_exe("parse", tmp_path / "side", tmp_path / "sod") == \
        "ok 7 1018 Syn 6 %d %08X" % (stock[0]["fe_id"], off)
    (tmp_path / "sod2").write_bytes(out[:-1] + bytes([out[-1] ^ 1]))
    assert banks_exe("parse", tmp_path / "side", tmp_path / "sod2").startswith("refused")


def test_hooks_are_wired():
    manual = (ROOT / "src/recomp_manual.c").read_text(encoding="utf-8")
    assert "void sub_000BE760(void)" in manual and "fighter_banks_record(" in manual
    assert "fighter_banks_funccall_before(" in manual and "fighter_banks_funccall_after(" in manual
    assert "fighter_banks_movie_load(" in manual
    hooks = (ROOT / "src/hooks/fighter_bank_hooks.c").read_text(encoding="utf-8")
    assert "ffny_online_locked()" in hooks       # offline only
    assert "Controller.ControllerSelect(" in hooks and "fighter_banks_rewrite_select(" in hooks   # the Team screen
    skins = (ROOT / "src/hooks/fighter_skins.c").read_text(encoding="utf-8")
    assert "Controller.ControllerSelect(" in skins     # the looks follow the Team order


def test_a_banks_picture_file_is_the_fighters_too():
    """The .big a bank's picture comes from is opened under the bound fighter's ID as well: the loader looks the
    movie up in it by name (ticket #265: empty cards on the loading screen and the match summary). Offline only."""
    manual = (ROOT / "src/recomp_manual.c").read_text(encoding="utf-8")
    assert "void sub_001E6690_enter(void) { if (MEM32(g_esp) == 0x00181CF5u) fighter_banks_picture_file(" in manual
    hooks = (ROOT / "src/hooks/fighter_bank_hooks.c").read_text(encoding="utf-8")
    body = hooks[hooks.index("void fighter_banks_picture_file("):]
    body = body[:body.index("\n}\n")]
    assert "ffny_online_locked()" in body and "fighter_banks_picture_name(path, map" in body


def test_every_slot_has_its_own_window_request():
    """Two pads that pick MORE at once each get a window: one request per slot, dropped by the slot's next pick."""
    hooks = (ROOT / "src/hooks/fighter_bank_hooks.c").read_text(encoding="utf-8")
    assert "g_window_req[FB_BANKS]" in hooks and "g_window_req[slot] = 1;" in hooks
    assert hooks.count("g_window_req[slot] = 0;") == 2


def test_the_movie_loader_waits_for_the_window():
    """The last MORE pick leaves the select screen at once: the front end's loader rests until the window's choice,
    so the next screen never loads (or fights with) the fighter MORE bound first. Both reasons run out."""
    manual = (ROOT / "src/recomp_manual.c").read_text(encoding="utf-8")
    body = manual[manual.index("void sub_00181D20(void)\n"):]
    assert body.index("fighter_banks_window_holds()") < body.index("sub_00181D20_gen();")
    hooks = (ROOT / "src/hooks/fighter_bank_hooks.c").read_text(encoding="utf-8")
    holds = hooks[hooks.index("int fighter_banks_window_holds(void)"):]
    holds = holds[:holds.index("\n}\n")]
    assert "now - drawn < 500" in holds and "now - g_window_asked < 1500" in holds
    screen = (ROOT / "src/hooks/online_screen.cpp").read_text(encoding="utf-8")
    assert screen.count("fighter_banks_window_drawn(1);") == 2 and "fighter_banks_window_drawn(0);" in screen


def _apt_patch():
    import importlib.util
    spec = importlib.util.spec_from_file_location("apt_patch", ROOT / "scripts" / "apt-patch.py")
    ap = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(ap)
    return ap


@pytest.mark.parametrize("at", [0x100, 0x101, 0x102, 0x103])
def test_more_check_code(at):
    """The inserted check, at every alignment: a multiple of 4 long, and its jump lands behind the statements."""
    ap = _apt_patch()
    push = bytes([ap.OP_PUSHCONSTBYTE, 1, ap.OP_GETVARIABLE])
    code = ap._asm_taken(at, push, 2, at + 21)
    assert len(code) % 4 == 0
    buf = bytes(at) + code
    ins, pos = [], at
    while len(ins) < 8:
        ins.append(ap._one(buf, pos))
        pos = ins[-1].nxt
    assert [i.op for i in ins] == [ap.OP_PUSHZERO, ap.OP_PUSHCONSTBYTE, ap.OP_GETVARIABLE, ap.OP_PUSHCONSTBYTE,
                                   ap.OP_CALLMETHOD, ap.OP_PUSHLONG, ap.OP_EQUALS2, ap.OP_IF]
    assert ins[5].vals[0] == ap.CHOOSEF_MORE_ID == nf.MORE_ID
    assert ins[7].target == at + len(code) + 21


@pytest.mark.parametrize("at", [0x100, 0x101, 0x102, 0x103])
def test_more_index_code(at):
    """The Team screen's index: 999999 on the stack becomes 124 - (0 - slot), any other ID stays, and the code is a
    multiple of 4 long at every alignment."""
    ap = _apt_patch()
    push = bytes([ap.OP_PUSHCONSTBYTE, 1, ap.OP_GETVARIABLE])
    code = ap._asm_index(at, push)
    assert len(code) % 4 == 0
    buf = bytes(at) + code
    for value, slot, want in ((nf.MORE_ID, 0, 124), (nf.MORE_ID, 3, 127), (1010, 2, 1010), (56, 1, 56)):
        stack, pos = [value], at
        while pos < len(buf):
            i = ap._one(buf, pos)
            pos = i.nxt
            if i.op == ap.OP_PUSHDUPLICATE:
                stack.append(stack[-1])
            elif i.op in (ap.OP_PUSHLONG, ap.OP_PUSHBYTE):
                stack.append(i.vals[0])
            elif i.op == ap.OP_PUSHZERO:
                stack.append(0)
            elif i.op == ap.OP_PUSHCONSTBYTE:
                stack.append("nConID")
            elif i.op == ap.OP_GETVARIABLE:
                assert stack.pop() == "nConID"
                stack.append(slot)
            elif i.op == ap.OP_EQUALS2:
                stack.append(stack.pop() == stack.pop())
            elif i.op == ap.OP_NOT:
                stack.append(not stack.pop())
            elif i.op == ap.OP_SUBTRACT:
                b = stack.pop()
                stack.append(stack.pop() - b)
            elif i.op == ap.OP_POP:
                stack.pop()
            else:
                assert i.op == ap.OP_IF
                pos = i.target if stack.pop() else pos
        assert stack == [want]


@needs_dump
def test_grid_pictures_by_url_patch():
    """apt-patch on the user's own chooseF2/3/4: the three picture calls each get the community thumb call, the
    helper is defined, the copy verifies, and only the action item's pointer changes in place. Version 7: a pick of
    the MORE cell takes no fighter (ticket #265); the game's own two statements stay for every other cell."""
    ap = _apt_patch()
    from ffnycontent import viv
    screens = viv.Archive(str(GAME / "screens" / "screens.viv"))
    assert ap.PATCH_VERSION >= 7
    for name in ap.CHOOSEF_ENTRIES:
        new_raw, lines = ap.choosef_patcher(name)(screens.raw(screens.find(name)))
        team = name == "screens/battle/chooseF4.big"     # its picks go on to the Team screen, as their banks
        assert any("grid pictures by URL: %d bytes inserted" % (360 if team else 332) in line
                   and "a pick of MORE takes no fighter" in line
                   and ("the Team screen gets its bank" in line) == team for line in lines), lines


@needs_dump
def test_more_check_is_verified():
    """A check for another ID, or one that jumps elsewhere, is refused."""
    ap = _apt_patch()
    from ffnycontent import viv
    screens = viv.Archive(str(GAME / "screens" / "screens.viv"))
    name = sorted(ap.CHOOSEF_ENTRIES)[0]
    movie = ap.CHOOSEF_ENTRIES[name][0]
    files = ap.inner_files(ap.refpack_decode(screens.raw(screens.find(name))))
    apt, const = files[movie + ".apt"], files[movie + ".const"]
    new, info = ap.build_choosef_grid(apt, const)
    ap.verify_choosef_grid(apt, new, info)
    more = new.index(bytes([ap.OP_PUSHLONG]) + struct.pack("<i", nf.MORE_ID))
    for at in (more + 1, more + 8):
        bad = bytearray(new)
        bad[at] ^= 4
        with pytest.raises(ap.PatchError):
            ap.verify_choosef_grid(apt, bytes(bad), info)


@needs_dump
def test_a_template_without_thumbs_gets_docs(tmp_path):
    """A fighter beyond the places whose template has no grid thumbs of its own (feID 58) gets Doc's, so its shelf
    cell is not empty (2026-11-16, the 60-cell shelf)."""
    bases = cc.Bases(tmp_path, GAME)
    work = cc.Work(bases)
    rows = {r["fe_id"]: r for r in nf.characters(work.current(nf.SOD_PATH))}
    op = nf.make_op(58, rows[58]["model"], "V2IP_7ZZA", "Syn Thumb")
    cc.apply_new_fighter(work, op, 1000)
    added = {n.lower() for n, _ in work.archives[nf.SCREENS_ARCHIVE.lower()][2]}
    assert "screens/thumbs/thumb1000.big" in added and "screens/thumbs/thumb1000off.big" in added


def test_own_numbers_one_text_with_studio():
    """Build 98: FFNY Studio's ffnystudio/unlimited.py is this file below its first comment lines (own_number is the
    rule Studio's Use in my game and the launcher's compose share). $FFNY_STUDIO_REPO, or the studio/ checkout of
    the main clone beside this worktree."""
    candidates = [os.environ.get("FFNY_STUDIO_REPO"), str(ROOT / "studio")] + [str(p / "studio") for p in ROOT.parents]
    other = next((Path(c) / "ffnystudio" / "unlimited.py" for c in candidates
                  if c and (Path(c) / "ffnystudio" / "unlimited.py").is_file()), None)
    if other is None or "def own_number" not in other.read_text(encoding="utf-8"):
        pytest.skip("no FFNY Studio checkout with own numbers beside this one (set FFNY_STUDIO_REPO)")

    def body(text):
        lines = text.replace("\r\n", "\n").splitlines()
        while lines and lines[0].startswith("#"):
            lines.pop(0)
        return "\n".join(lines)
    mine = (ROOT / "setup" / "ffnycontent" / "unlimited.py").read_text(encoding="utf-8")
    assert body(mine) == body(other.read_text(encoding="utf-8")), "copy the changed unlimited.py over the other"
    assert unlimited.OWN_FIRST > nf.FIRST_LOGICAL and unlimited.OWN_LAST < nf.MORE_ID
