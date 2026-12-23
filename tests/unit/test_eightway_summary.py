"""The match summary for 5 to 8 fighters (src/hooks/eightway_summary.c): its hooks are in place, and what it keeps in
the 8-way block has room of its own. The screen itself is judged from pictures (tools/eightway-test.py)."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADER = (ROOT / "src/hooks/eightway.h").read_text(encoding="utf-8")
MANUAL = (ROOT / "src/recomp_manual.c").read_text(encoding="utf-8")
SUMMARY = (ROOT / "src/hooks/eightway_summary.c").read_text(encoding="utf-8")


def body(name):
    return re.search(r"^void %s\(void\)\s*\{.*?\n?\}" % name, MANUAL, re.M | re.S).group(0)


def test_the_hooks_are_in_place():
    assert "eightway_awards(sub_00065AA0_8w)" in body("sub_00065AA0")
    assert "eightway_summary_text(sub_000466C0_gen)" in body("sub_000466C0")
    assert "eightway_awards_winner()" in body("sub_000647F0")
    assert "eightway_summary_load(MEM32(g_esp + 8))" in body("sub_001810B0_enter")
    assert "eightway_summary_loaded(MEM32(g_esp + 8))" in body("sub_00056F50_enter")
    assert "eightway_summary_result(MEM32(g_esp + 4), MEM32(g_esp + 12))" in body("sub_001A6A80_enter")


def test_nothing_happens_with_4_fighters():
    for name in ("eightway_awards", "eightway_summary_text", "eightway_summary_load", "eightway_summary_result"):
        code = re.search(r"^void %s\(.*?\n\}" % name, SUMMARY, re.M | re.S).group(0)
        assert "g_ew_slots <= 4u" in code, name
    pool = re.search(r"^uint32_t eightway_menu_pool\(.*?\n\}", SUMMARY, re.M | re.S).group(0)
    assert "g_ew_slots > 4u && size < 0x400000u ? 0x400000u : size" in pool and "eightway_menu_pool(" in body("sub_00181230")
    loaded = re.search(r"^void eightway_summary_loaded\(.*?\n\}", SUMMARY, re.M | re.S).group(0)
    assert "if (!s_movie || !apt) return;" in loaded


def test_its_part_of_the_block_is_its_own():
    offsets = {k: int(v, 16) for k, v in re.findall(r"#define (EW_\w+_OFF)\s+(0x[0-9A-Fa-f]+)u", HEADER)}
    size = int(re.search(r"#define EW_SUMMARY_BYTES\s+(0x[0-9A-Fa-f]+)u", HEADER).group(1), 16)
    block = int(re.search(r"#define EW_BLOCK\w*\s+(0x[0-9A-Fa-f]+)u", HEADER).group(1), 16)
    start = offsets.pop("EW_SUMMARY_OFF")
    assert start + size <= block
    assert all(not start <= o < start + size for o in offsets.values())
    # the fallers' lists are the last thing before it
    assert max(offsets.values()) + 3 * 0x24 <= start
