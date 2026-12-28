"""The rules that tell a change from outside (src/hooks/integrity.h): the memory trap, the code hash, the clocks and the
programs named by their version text."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

PROGRAM = r'''
#include <stdio.h>
#include "integrity.h"
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
int main(void)
{
    static IntegrityTrap t;
    uint32_t rec[INTEGRITY_SLOTS][INTEGRITY_FIELDS] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 } };
    uint8_t code[1003];
    uint64_t h;
    int bad = 0, i;
#define R (const uint32_t (*)[INTEGRITY_FIELDS])rec
    CHECK(!integrity_trap_check(&t, R, 2));             /* nothing kept yet */
    integrity_trap_set(&t, R, 2);
    CHECK(!integrity_trap_check(&t, R, 2) && !t.writes);
    rec[1][3] = 9;                                      /* the game's own step changes it: not looked at in between */
    CHECK(!integrity_trap_check(&t, R, 2) && !t.writes);
    integrity_trap_set(&t, R, 2);
    rec[1][0] = 100;
    CHECK(integrity_trap_check(&t, R, 2) && t.writes == 1 && t.fields == 1u);
    CHECK(!integrity_trap_check(&t, R, 2) && t.writes == 1);    /* once a frame */
    integrity_trap_set(&t, R, 2);
    CHECK(!integrity_trap_check(&t, R, 8));             /* another set of records: no comparison */
    integrity_trap_set(&t, R, 99);
    CHECK(t.slots == INTEGRITY_SLOTS);

    /* the set-up of a fight: neither what was kept before it nor what was found counts */
    integrity_trap_set(&t, R, 2);
    integrity_trap_setup(&t);
    memset(rec, 0, sizeof rec);
    CHECK(!integrity_trap_check(&t, R, 2) && !t.writes && !t.fields);
    integrity_trap_set(&t, R, 2);
    rec[0][0] = 1;
    CHECK(integrity_trap_check(&t, R, 2) && t.writes == 1);     /* and from then on it looks again */

    for (i = 0; i < (int)sizeof code; i++) code[i] = (uint8_t)(i * 7);
    h = integrity_hash(code, sizeof code);
    CHECK(h == integrity_hash(code, sizeof code));
    for (i = 0; i < (int)sizeof code; i++) { code[i] ^= 1; CHECK(integrity_hash(code, sizeof code) != h); code[i] ^= 1; }

    CHECK(!integrity_clock_off(10000, 10000) && !integrity_clock_off(10000, 10400) && !integrity_clock_off(10000, 9600));
    CHECK(integrity_clock_off(10000, 20000) && integrity_clock_off(10000, 5000) && !integrity_clock_off(5000, 10000));

    CHECK(!strcmp(integrity_known_program("Cheat Engine 7.5"), "Cheat Engine"));
    CHECK(integrity_known_program("cheat engine") && integrity_known_program("System Informer") && integrity_known_program("AutoHotkey Unicode 64-bit"));
    CHECK(!integrity_known_program("The Cheat Engine") && !integrity_known_program("Cheat") && !integrity_known_program("WeModern") &&
          !integrity_known_program("") && !integrity_known_program(NULL) && !integrity_known_program("Def Jam: Fight for NY Online"));
    return bad;
}
'''


def test_integrity(tmp_path):
    compiler = shutil.which('clang') or shutil.which('cc') or shutil.which('gcc')
    if not compiler:
        pytest.skip('no C compiler')
    src = tmp_path / 't.c'
    src.write_text(PROGRAM, encoding='utf-8')
    exe = tmp_path / 't.exe'
    subprocess.run([compiler, '-std=c11', '-Wall', '-Werror', '-I', str(ROOT / 'src/hooks'), str(src), '-o', str(exe)],
                   check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout


def test_wiring():
    manual = (ROOT / 'src/recomp_manual.c').read_text(encoding='utf-8')
    gate = manual.split('void sub_000D75E0(void)\n{', 1)[1].split('\n}\n', 1)[0]
    # looked at after the wait for the next frame, before a step runs; kept at both ways the gate says stop
    assert gate.index('step_gate_check();') < gate.index('integrity_frame_begin();') < gate.index('sub_000D75E0_gen();')
    assert gate.count('integrity_frame_done();') == 2
    # an 8-Way fight's set-up clears the further slots: not a change from outside
    assert 'integrity_fight_setup();' in manual[:manual.index('    eightway_fight_setup();')][-200:]
    ac = (ROOT / 'src/hooks/anticheat.c').read_text(encoding='utf-8')
    assert 'integrity_match_begin();' in ac and 'integrity_json(json' in ac and 'integrity_tools(add_tool);' in ac


def test_findings_go_to_the_service_not_the_log():
    """owner, 2026-12-26: told during the fight, and the log on the player's PC does not name them"""
    import re
    code = (ROOT / 'src/hooks/integrity.c').read_text(encoding='utf-8')
    for text in ('changed while no game code ran', 'a bait value was written', "the game's code was changed", 'clocks run at another speed',
                 'an unsigned library from outside'):
        at = code.index('[INTEGRITY] ' + (text if not text.startswith('changed') else 'fighter %d +%03X ' + text)
                        if 'clocks' not in text else "[INTEGRITY] the game's " + text)
        assert 'say()' in code[max(0, at - 420):at], text
    assert 'ac_tell();' in code.split('static DWORD WINAPI watch(', 1)[1]
    ac = (ROOT / 'src/hooks/anticheat.c').read_text(encoding='utf-8')
    tell = ac.split('void ac_tell(void)', 1)[1].split('\n}\n', 1)[0]
    assert '/api/matches/notice' in tell and 'fprintf' not in tell and 'running()' in tell
    assert not re.search(r'fprintf\(stderr[^;]*g_n?tools', ac)
    netplay = (ROOT / 'src/hooks/netplay.c').read_text(encoding='utf-8')
    assert 'ac_match_begin(N.report_key, reported_fight_runs);' in netplay
    assert 'if (strcmp(event, "start")) ac_match_end();' in netplay
    towers = (ROOT / 'src/hooks/towers.c').read_text(encoding='utf-8')
    assert '"towers %s-%d", run, floor' in towers          # the service's name for a floor (tamper.go)
