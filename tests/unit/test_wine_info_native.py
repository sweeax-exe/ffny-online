"""Under Wine the game says its version and the system below it, in the log and in every match report
(src/hooks/wine_info.h). On Windows it says nothing."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

PROGRAM = r'''
#include <string.h>
#include <stdio.h>
#if defined(_WIN32)
#include <windows.h>
/* Wine's ntdll, played by the test: what a PC under Wine answers */
static int g_wine;
static const char *__cdecl fake_version(void) { return "11.0"; }
static void __cdecl fake_host(const char **name, const char **release) { *name = "FreeBSD"; *release = "9.0-RELEASE"; }
static FARPROC fake_proc(HMODULE m, const char *name)
{
    if (g_wine && !strcmp(name, "wine_get_version")) return (FARPROC)(void (*)(void))fake_version;
    if (g_wine > 1 && !strcmp(name, "wine_get_host_version")) return (FARPROC)(void (*)(void))fake_host;
    return (GetProcAddress)(m, name);
}
#define GetProcAddress(m, name) fake_proc(m, name)
#endif
#include "wine_info.h"
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
int main(void)
{
    wine_info w;
    char out[96], tiny[12];
    int bad = 0;
    CHECK(!wine_info_read(&w) && !w.version[0]);                /* not under Wine */
    CHECK(wine_info_json(&w, out, sizeof out) == 0 && !out[0]);
#if defined(_WIN32)
    g_wine = 1;     /* an old Wine without the host's name */
    CHECK(wine_info_read(&w) && !strcmp(w.version, "11.0") && !w.host[0]);
    g_wine = 2;
    CHECK(wine_info_read(&w) && !strcmp(w.host, "FreeBSD") && !strcmp(w.release, "9.0-RELEASE"));
#endif
    wine_info_word(w.version, sizeof w.version, "11.0-rc2 (\"Staging\")\n");
    wine_info_word(w.host, sizeof w.host, "FreeBSD");
    CHECK(!strcmp(w.version, "11.0-rc2Staging"));
    CHECK(wine_info_json(&w, out, sizeof out) == (int)strlen(out));
    CHECK(!strcmp(out, ",\"wine\":\"11.0-rc2Staging\",\"wine_on\":\"FreeBSD\""));
    CHECK(wine_info_json(&w, tiny, sizeof tiny) == 0 && !tiny[0]);      /* no room: nothing, never half a field */
    wine_info_word(w.host, sizeof w.host, NULL); CHECK(!w.host[0]);
    wine_info_word(w.host, sizeof w.host, "0123456789abcdefXYZ"); CHECK(strlen(w.host) == sizeof w.host - 1);
    return bad;
}
'''


def test_wine_info(tmp_path):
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
    netplay = (ROOT / 'src/hooks/netplay.c').read_text(encoding='utf-8')
    report = netplay.split('static int report_json(', 1)[1].split('\n}\n', 1)[0]
    # before the events part ways: "start" carries it too
    assert report.index('wine_info_json(') < report.index('strcmp(event, "start")')
    assert '[SYSTEM] under Wine' in (ROOT / 'src/hooks/pc_settings.c').read_text(encoding='utf-8')
