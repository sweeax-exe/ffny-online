"""A bug report without a keyboard, compiled natively.

report_chord.h: both shoulder buttons and both triggers held for two seconds are F9, with a line after one second; a
short hold, a hold let go after the line, and a game that stood still meanwhile send nothing by surprise.
bug_report.c bug_report_last_session: the launcher's "Report a bug" finds the last run in which the game itself ran, not
a start that stayed in the launcher nor this run's own log; on Linux and a Mac also where the installed game's start
writes them. Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1), or a C compiler and OpenSSL's headers off Windows."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = sys.platform == 'win32'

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
#if defined(_WIN32)
#include <windows.h>
#endif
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
    if (argc > 2 && !strcmp(argv[1], "log")) {          /* the log as it is sent */
        Buf b = { 0 };
        read_log(argv[2], &b);
        fwrite(b.p, 1, b.n, stdout);
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "crash")) {        /* the offer after a crash, made once */
        char path[300] = "";
        freopen(argv[2], "a", stderr);
        printf("%d|", bug_report_last_crash(path, sizeof(path)));
        printf("%s|", path);
        if (path[0]) bug_report_crash_seen(path);
        printf("%d", bug_report_last_crash(path, sizeof(path)));
        return 0;
    }
    if (argc > 1) freopen(argv[1], "a", stderr);        /* this run's own log */
    printf("%d|%s|%s|%d|%d", bug_report_last_session(&s), s.path, s.when, s.crashed, s.froze);
    return 0;
}
'''


@pytest.fixture(scope='module')
def built(tmp_path_factory):
    tmp = tmp_path_factory.mktemp('report')
    cc = shutil.which('cl') if WINDOWS else shutil.which('clang') or shutil.which('cc')
    if not cc:
        pytest.skip('needs MSVC' if WINDOWS else 'no C compiler on PATH')
    if not WINDOWS and not (ROOT / 'tools/xboxrecomp/src/platform/win32_compat.h').is_file():
        pytest.skip('tools/xboxrecomp is not checked out')
    for name, text, libs in (('chord', CHORD, []), ('session', SESSION, ['bcrypt.lib', 'kernel32.lib'])):
        (tmp / (name + '.c')).write_text(text, encoding='utf-8')
        if WINDOWS:
            cmd = [cc, '/nologo', '/W3', '/std:c11', '/D_CRT_SECURE_NO_WARNINGS', '/I%s' % (ROOT / 'src/hooks'), name + '.c',
                   '/Fe:' + name + '.exe'] + (['/link'] + libs if libs else [])
        else:
            platform = ROOT / 'tools/xboxrecomp/src/platform'
            cmd = [cc, '-w', '-D_GNU_SOURCE', '-DDEFJAM_ONLINE_POSIX=1', '-I%s' % (ROOT / 'src/hooks'), '-I%s' % (ROOT / 'src'),
                   '-I%s' % platform, name + '.c', '-o', name + '.exe']
            if libs:
                cmd += [str(ROOT / 'src/hooks/online_posix.c'), str(ROOT / 'src/host_posix_files.c'),
                        *map(str, sorted(platform.glob('*.c'))), '-lpthread', '-lm'] + ([] if sys.platform == 'darwin' else ['-lcrypto'])
        r = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True)
        if r.returncode and sys.platform.startswith('linux') and 'openssl/' in r.stderr:
            pytest.skip('no OpenSSL headers')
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


def run_session(built, tmp, *args, **env):
    keep = {k: v for k, v in os.environ.items() if k != 'DEFJAM_LOG_DIR'}
    return subprocess.run([str(built / 'session.exe'), *args], cwd=tmp, capture_output=True, text=True, check=True, env={**keep, **env})


def session(built, tmp, own=None, **env):
    r = run_session(built, tmp, own or os.devnull, **env)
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


def test_the_offer_after_a_crash_is_made_once(built, tmp_path):
    logs = tmp_path / 'logs'
    logs.mkdir()
    own = logs / 'run-20261229-110000.log.err'
    (logs / 'run-20261229-094113.log.err').write_text(GAME + '[CRASH] at 0x1\n')
    r = run_session(built, tmp_path, 'crash', 'logs/' + own.name)
    assert r.stdout.replace('\\', '/') == '1|logs/run-20261229-094113.log.err|0'


@pytest.mark.skipif(WINDOWS, reason='Windows keeps its logs beside the game')
def test_the_installed_games_logs(built, tmp_path):
    """setup/linux/launcher.sh and the Mac's starter name them play-<time>, in a folder of their own."""
    logs = tmp_path / 'state/logs'
    logs.mkdir(parents=True)
    (tmp_path / 'logs').mkdir()
    (tmp_path / 'logs/run-20261229-120000.log.err').write_text(GAME)         # beside the game: not where this start writes
    (logs / 'run-20261228-230000.log.err').write_text(GAME)                  # an older copy's name in the same folder
    (logs / 'play-20261229-094113.log.err').write_text(GAME)
    (logs / 'play-20261229-101500.log.err').write_text('[UI] launcher only\n')
    own = logs / 'play-20261229-110000.log.err'
    own.write_text(GAME)
    env = dict(DEFJAM_LOG_DIR=str(logs))
    assert session(built, tmp_path, str(own), **env)[1:3] == (str(logs / 'play-20261229-094113.log.err'), '29 Dec 2026, 09:41')
    (logs / 'play-20261229-101500.log.err').write_text(GAME + '[CRASH] at 0x1\n')
    assert run_session(built, tmp_path, 'crash', str(own), **env).stdout == '1|%s|0' % (logs / 'play-20261229-101500.log.err')


@pytest.mark.skipif(WINDOWS, reason='the Windows names are tested on Windows')
def test_the_log_does_not_name_the_player(built, tmp_path):
    (tmp_path / 'a.log.err').write_text('save /home/jordan/x, card /run/media/jordan/card/y, jordan stays elsewhere\n')
    r = run_session(built, tmp_path, 'log', 'a.log.err', HOME='/home/jordan', USER='jordan')
    assert r.stdout == 'save ~/x, card /run/media/~/card/y, jordan stays elsewhere\n'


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
    keys = ui.split('extern "C" int pc_ui_sdl_event(')[1].split('\n}\n')[0]          # off Windows: the same, without a picture
    assert 'SDL_SCANCODE_F9' in keys and 'report_now();' in keys
    assert 'report_now();' in ui.split('void report_pad_poll()')[1].split('\nvoid ')[0]
