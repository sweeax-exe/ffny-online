"""Build 113: a skin plays with the gameplay its maker set in FFNY Studio (stats, styles, Blazins).

The launcher writes a ``skin-gameplay=<pack id>|<word 3>|<word 11>|<styles>`` line into files.ini for every applied
skin whose op has stats (setup/content_compose.py skin_gameplay), the game reads it with the skins
(pc_content_skins), folds it into the content print, and applies it at the three set-up points a new fighter's
gameplay uses (new_fighters.c), except in a tournament room. No dump needed."""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "setup"))

import content_compose  # noqa: E402
from ffnycontent import newfighter as nf  # noqa: E402

HOOKS = ROOT / "src" / "hooks"
CONTENT_C = (HOOKS / "pc_content.c").read_text(encoding="utf-8")
SKINS_C = (HOOKS / "fighter_skins.c").read_text(encoding="utf-8")
NEW_C = (HOOKS / "new_fighters.c").read_text(encoding="utf-8")
UI = (HOOKS / "skins_ui.inc").read_text(encoding="utf-8")

# bny.trick 1.0.0 as it went live (Nov 26): a skin of Trick (feID 3) with Street Fighting + Kickboxing
TRICK = {"version": 1, "stats": {"upper": 15, "lower": 11, "speed": 9, "toughness": 10, "health": 14, "grapple": 0,
                                 "charisma": 1},
         "styles": ["B", "K"], "blazins": [65, 65, 65, 65]}


def pack(tmp, pack_id, gameplay, mode="skin"):
    folder = tmp / pack_id
    folder.mkdir()
    op = {"op": "new-fighter", "template_fe_id": 3, "template_model": "V2IP_013A", "model": "V2IP_7KLA",
          "name": "bny.trick"}
    if gameplay is not None:
        op["gameplay"] = gameplay
    (folder / "install.json").write_text(json.dumps({"schema": 1, "type": "new-fighter", "entries": [],
                                                     "ops": [op]}), encoding="utf-8")
    return {"id": pack_id, "version": "1.0.0", "content_sha256": "0" * 64, "folder": folder,
            "fighter_mode": mode, "skin_of": 3}


def test_skin_gameplay_words_match_a_new_fighters(tmp_path):
    got = content_compose.skin_gameplay([pack(tmp_path, "studio-bny-trick", TRICK)])
    words = nf.gameplay_words(TRICK)
    assert got == [("studio-bny-trick", words[nf.W_BLAZINS], words[nf.W_GAMEPLAY], "BK")]
    assert nf.gameplay_from_words({nf.W_BLAZINS: got[0][1], nf.W_GAMEPLAY: got[0][2]}) == TRICK


def test_only_skins_with_stats_get_a_line(tmp_path):
    no_styles = dict(TRICK)
    del no_styles["styles"]
    packs = [pack(tmp_path, "a-none", None), pack(tmp_path, "b-voice", {"version": 1, "voice": {"mode": "template"}}),
             pack(tmp_path, "c-fighter", TRICK, mode="fighter"),
             pack(tmp_path, "d-bad", dict(TRICK, stats=dict(TRICK["stats"], upper=99))),
             pack(tmp_path, "e-stats", no_styles)]
    got = content_compose.skin_gameplay(packs)
    assert [g[0] for g in got] == ["e-stats"] and got[0][3] == ""


def test_files_ini_line(tmp_path):
    p = pack(tmp_path, "studio-bny-trick", TRICK)
    content_compose.write_files_ini(tmp_path, [p], [], [], [], [], [])
    lines = (tmp_path / "files.ini").read_text(encoding="utf-8").splitlines()
    skin = [i for i, l in enumerate(lines) if l.startswith("skin=")]
    gp = [i for i, l in enumerate(lines) if l.startswith("skin-gameplay=")]
    assert len(skin) == 1 and len(gp) == 1 and gp[0] > skin[0]   # the game matches it to a skin read before it
    w = nf.gameplay_words(TRICK)
    assert lines[gp[0]] == "skin-gameplay=studio-bny-trick|%08x|%08x|BK" % (w[nf.W_BLAZINS], w[nf.W_GAMEPLAY])


def test_composer_bumped_so_old_compositions_are_redone():
    assert content_compose.COMPOSER >= 12


def test_game_reads_prints_and_applies_it():
    assert 'strncmp(s, "skin-gameplay=", 14)' in CONTENT_C
    assert '"skin-gameplay' in CONTENT_C[CONTENT_C.index("uint32_t pc_content_print(void)"):]   # in the print
    assert "got[k].has_gameplay = raw[i].has_gameplay;" in SKINS_C
    assert "int fighter_skins_slot_gameplay(" in SKINS_C
    sg = NEW_C[NEW_C.index("static const FighterGameplay *slot_gameplay("):]
    sg = sg[:sg.index("\n}\n")]
    assert "fighter_skins_slot_gameplay(s, fe, &w3, &w11)" in sg and "fighter_gameplay_decode(w3, w11" in sg
    assert "g_skins_as_template ||" in sg                                    # tournament rooms: the template's
    assert "g_skins_as_template = netplay_lobby_tset(&tset);" in NEW_C
    assert "g_stock_core[fe]" in NEW_C                                       # the slot checks know a stock core


def test_skin_window_says_so():
    assert "OWN GAMEPLAY" in UI and "NOT IN TOURNAMENTS" in UI
