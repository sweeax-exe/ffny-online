"""A bug report without a keyboard, compiled natively.

report_chord.h: both shoulder buttons and both triggers held for two seconds are F9, with a line after one second; a
short hold, a hold let go after the line, and a game that stood still meanwhile send nothing by surprise.
bug_report.c bug_report_last_session: the launcher's "Report a bug" finds the last run in which the game itself ran, not
a start that stayed in the launcher nor this run's own log. Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1)."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

CHORD = r'''
#include <stdio.h>
#include <stdlib.h>
#include "report_chord.h"
/* frames as "held:ms held:ms ..."; prints what each asks for that is not nothing */
int main(int argc, char **argv)
{
    ReportChord c = { 0 };
    int i;
    for (i = 1; i < argc; i++) {
        int held = atoi(argv[i]), ask;
        uint64_t ms = strtoull(argv[i] + 2, NULL, 10);
        ask = report_chord_step(&c, held, ms);
        if (ask) printf("%s@%llu ", ask == REPORT_CHORD_SAY ? "say" : ask == REPORT_CHORD_LET_GO ? "letgo" : "fire",
                        (unsigned long long)ms);
    }
    return 0;
}
'''

SESSION = r'''
#include <stdint.h>
#include <windows.h>
#include "bug_report.c"
int account_send_bug_report(const char *t, const void *b, int n, char *a, int s) { (void)t; (void)b; (void)n; (void)a; (void)s; return 0; }
int account_send_report_note(const char *t, const void *b, int n, char *a, int s) { (void)t; (void)b; (void)n; (void)a; (void)s; return 0; }
int updater_local_build(void) { return 1; }
void pc_content_report_line(void) {}
int main(int argc, char **argv)
{
    BugReportSession s;
    char when[40], toast[160] = "";
    if (argc > 1 && !strcmp(argv[1], "names")) {
        int i;
        for (i = 2; i < argc; i++) printf("%s|", bug_report_log_time(argv[i], when, sizeof(when)) ? when : "-");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "hint")) {
        bug_report_hold_hint(1);
        printf("%d %s|", bug_report_toast(toast, sizeof(toast)), toast);
        bug_report_hold_hint(0);
        printf("%d|", bug_report_toast(toast, sizeof(toast)));
        set_toast("Bug report sent - code ABC123. Thanks!", 1);      /* another line stays when the buttons are let go */
        bug_report_hold_hint(0);
        printf("%d", bug_report_toast(toast, sizeof(toast)));
        return 0;
    }
    if (argc > 1) freopen(argv[1], "a", stderr);        /* this run's own log */
    printf("%d|%s|%s|%d|%d", bug_report_last_session(&s), s.path, s.when, s.crashed, s.froze);
    return 0;
}
'''


@pytest.fixture(scope='module')
def built(tmp_path_factory):
    if not shutil.which('cl'):
        pytest.skip('needs MSVC')
    tmp = tmp_path_factory.mktemp('report')
    for name, text, libs in (('chord', CHORD, []), ('session', SESSION, ['bcrypt.lib', 'kernel32.lib'])):
        (tmp / (name + '.c')).write_text(text, encoding='utf-8')
        r = subprocess.run(['cl', '/nologo', '/W3', '/std:c11', '/D_CRT_SECURE_NO_WARNINGS', '/I%s' % (ROOT / 'src/hooks'), name + '.c',
                            '/Fe:' + name + '.exe'] + (['/link'] + libs if libs else []), cwd=tmp, capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
    return tmp


def chord(built, frames):
    r = subprocess.run([str(built / 'chord.exe')] + ['%d:%d' % f for f in frames], capture_output=True, text=True, check=True)
    return r.stdout.split()


def hold(start, end, every=16):
    return [(1, t) for t in range(start, end, every)]


def test_two_seconds_send_once(built):
    got = chord(built, [(0, 0)] + hold(1000, 9000) + [(0, 9000)])
    assert [x.split('@')[0] for x in got] == ['say', 'fire']
    say, fire = (int(x.split('@')[1]) for x in got)
    assert 2000 <= say < 2020 and 3000 <= fire < 3020


def test_short_holds_send_nothing(built):
    assert chord(built, hold(1000, 1990) + [(0, 2000)]) == []
    got = chord(built, hold(1000, 2900) + [(0, 2910)])      # let go after the line
    assert [x.split('@')[0] for x in got] == ['say', 'letgo']


def test_each_hold_starts_over(built):
    got = chord(built, hold(0, 1900) + [(0, 1910)] + hold(1920, 3800) + [(0, 3810)] + hold(4000, 6100))
    assert [x.split('@')[0] for x in got] == ['say', 'letgo', 'say', 'letgo', 'say', 'fire']


def test_a_game_that_stood_still_says_it_first(built):
    got = chord(built, [(1, 1000), (1, 9000)] + hold(9016, 9800))
    assert [x.split('@')[0] for x in got] == ['say', 'fire']
    assert int(got[1].split('@')[1]) - int(got[0].split('@')[1]) >= 500


def session(built, tmp, own=None):
    r = subprocess.run([str(built / 'session.exe')] + ([own] if own else ['nul']), cwd=tmp, capture_output=True, text=True, check=True)
    found, path, when, crashed, froze = r.stdout.split('|')
    return int(found), path.replace('\\', '/'), when, int(crashed), int(froze)


GAME = '[UI] launcher\n' + 'x' * 40000 + '\n  [OHCI0] operational after 12 ms; device 1\nfight\n'


def test_the_last_game_not_the_last_start(built, tmp_path):
    assert session(built, tmp_path)[0] == 0                         # no logs folder
    logs = tmp_path / 'logs'
    logs.mkdir()
    assert session(built, tmp_path)[0] == 0
    (logs / 'run-20261228-200000.log.err').write_text('[UI] launcher only\n')
    assert session(built, tmp_path)[0] == 0                         # never left the launcher
    (logs / 'run-20261228-210000.log.err').write_text(GAME)
    (logs / 'run-20261229-094113.log.err').write_text(GAME)
    (logs / 'run-20261229-101500.log.err').write_text('[UI] launcher only\n')
    (logs / 'run-20261229-101500.log').write_text(GAME)
    (logs / 'run-x.log.err').write_text(GAME)
    assert session(built, tmp_path) == (1, 'logs/run-20261229-094113.log.err', '29 Dec 2026, 09:41', 0, 0)
    own = logs / 'run-20261229-110000.log.err'                      # this run's own log, a game too
    own.write_text(GAME)
    assert session(built, tmp_path, 'logs/' + own.name)[1] == 'logs/run-20261229-094113.log.err'
    assert session(built, tmp_path)[1] == 'logs/' + own.name


def test_it_says_how_the_game_ended(built, tmp_path):
    logs = tmp_path / 'logs'
    logs.mkdir()
    one = logs / 'run-20261229-094113.log.err'
    one.write_text(GAME + 'y' * (2 << 20) + '\n[CRASH] at 0x1\n')
    assert session(built, tmp_path)[3:] == (1, 0)
    one.write_text(GAME)
    (logs / (one.name + '.hang')).write_text('')
    assert session(built, tmp_path)[3:] == (0, 1)


def test_names_and_the_line(built):
    r = subprocess.run([str(built / 'session.exe'), 'names', 'run-20261229-094113.log.err', 'run-20261301-094113.log.err',
                        'run-20261229-094113.log', 'run-2026-09.log.err', 'run-20260105-000001.log.err'], capture_output=True, text=True, check=True)
    assert r.stdout == '29 Dec 2026, 09:41|-|-|-|5 Jan 2026, 00:00|'
    r = subprocess.run([str(built / 'session.exe'), 'hint'], capture_output=True, text=True, check=True)
    assert r.stdout == '1 Keep holding to send a bug report...|0|1'


def test_f9_and_the_pad_go_the_same_way():
    ui = (ROOT / 'src/hooks/pc_ui.cpp').read_text(encoding='utf-8')
    d3d = (ROOT / 'src/hooks/d3d11_translator.c').read_text(encoding='utf-8')
    assert ui.count('    report_pad_poll();') == 2 and ui.count('    pad_mark_poll();') == 2     # the Direct3D and the SDL overlay
    assert 'd3d11_translator_f9();' in ui.split('void report_pad_poll()')[1].split('\nvoid ')[0]
    assert 'd3d11_translator_f9();' in d3d.split('case WM_KEYDOWN:')[1].split('VK_F11')[0]
