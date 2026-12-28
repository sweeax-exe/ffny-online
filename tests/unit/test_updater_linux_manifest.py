"""The Linux setup in latest.json (docs/updates.md, src/hooks/updater.c read_offer), compiled natively: the Windows
launcher takes the Windows setup wherever the linux_* keys stand, the Linux one its own, and a manifest without them
has nothing for Linux. Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1); skips without it."""
import json
import shutil
import subprocess
import sys

import pytest

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WIN = {'build': 131, 'version': '0.13.0', 'notes': 'Now for "linux_setup" and Linux.', 'setup': 'DefJamSetup-131.exe',
       'sha256': 'a' * 64, 'size': 1000}
LINUX = {'linux_build': 130, 'linux_setup': 'DefJamSetup-131-linux-x64.AppImage', 'linux_sha256': 'b' * 64, 'linux_size': 2000}


def driver():
    source = (ROOT / 'src/hooks/updater.c').read_text(encoding='utf-8')
    first = source.index('static int json_string(')
    last = source.index('\n}\n', source.index('static int read_offer(')) + 3
    return '''
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SETUP_MAX (512u * 1024 * 1024)
#include "online_platform.h"
''' + source[first:last] + r'''
int main(int argc, char **argv)
{
    static char text[4096];
    Offer o;
    int ok;
    FILE *f = fopen(argv[1], "rb");
    (void)argc;
    fread(text, 1, sizeof text - 1, f);
    fclose(f);
    ok = read_offer(text, &o);
    printf("%d|%d|%d|%s|%c|%llu", ok, o.here, o.build, o.setup, o.sha256[0], o.size);
    return 0;
}
'''


@pytest.fixture(scope='module')
def games(tmp_path_factory):
    compiler = shutil.which('cl') if sys.platform == 'win32' else None
    if not compiler:
        pytest.skip('the native fixture needs MSVC')
    folder = tmp_path_factory.mktemp('manifest')
    (folder / 'driver.c').write_text(driver(), encoding='utf-8')
    for name, flags in (('windows', []), ('linux', ['/D__linux__=1']), ('mac', ['/D__APPLE__=1'])):
        built = subprocess.run([compiler, '/nologo', '/TC', '/D_CRT_SECURE_NO_WARNINGS', *flags, '/I' + str(ROOT / 'src/hooks'), 'driver.c', f'/Fe:{name}.exe'],
                               cwd=folder, capture_output=True, text=True, errors='replace')
        assert built.returncode == 0, built.stdout + built.stderr

    def read(name, manifest):
        (folder / 'latest.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
        return subprocess.run([str(folder / f'{name}.exe'), 'latest.json'], cwd=folder, capture_output=True, text=True,
                              check=True).stdout.split('|')
    return read


@pytest.mark.parametrize('manifest', [{**WIN, **LINUX}, {**LINUX, **WIN}], ids=['linux keys last', 'linux keys first'])
def test_each_system_takes_its_own_setup(games, manifest):
    assert games('windows', manifest) == ['1', '1', '131', 'DefJamSetup-131.exe', 'a', '1000']
    assert games('linux', manifest) == ['1', '1', '130', 'DefJamSetup-131-linux-x64.AppImage', 'b', '2000']      # its own number


def test_the_mac_takes_the_mac_setup(games):
    mac = {k.replace('linux_', 'mac_'): v for k, v in LINUX.items()} | {'mac_setup': 'FFNY-Online-Setup-130.dmg', 'mac_sha256': 'c' * 64}
    assert games('mac', {**WIN, **LINUX, **mac}) == ['1', '1', '130', 'FFNY-Online-Setup-130.dmg', 'c', '2000']
    assert games('linux', {**WIN, **LINUX, **mac})[3] == LINUX['linux_setup']
    assert games('mac', {**WIN, **LINUX})[:4] == ['1', '0', '0', '']


@pytest.mark.parametrize('change', [{}, {**LINUX, 'linux_setup': '../x.AppImage'}, {**LINUX, 'linux_sha256': 'b' * 63},
                                    {**LINUX, 'linux_size': 0}, {k: v for k, v in LINUX.items() if k != 'linux_build'}],
                         ids=['none', 'path', 'hash', 'size', 'build'])
def test_no_usable_linux_setup_is_not_out_for_linux(games, change):
    ok, here, build, setup, *_ = games('linux', {**WIN, **change})
    assert (ok, here, build, setup) == ('1', '0', '0', '')
    assert games('windows', {**WIN, **change})[:2] == ['1', '1']


def test_the_keys_older_launchers_read_are_not_in_the_linux_ones():
    # every launcher since build 11 looks for the first "key" with its quotes
    assert not any(f'"{key}"' in json.dumps(LINUX) for key in WIN)


def test_the_launcher_offers_nothing_that_is_not_out_here():
    """What the launcher shows hangs on the state: the window and the buttons on AVAILABLE, "check failed" on FAILED."""
    ui = (ROOT / 'src/hooks/pc_ui.cpp').read_text(encoding='utf-8')
    updater = (ROOT / 'src/hooks/updater.c').read_text(encoding='utf-8')
    assert 'say(UPDATER_CURRENT, "Build %d is not on " ONLINE_PLATFORM_NAME " yet.", (int)g_elsewhere);' in updater
    assert 'not out for Linux' not in updater and 'its Linux version is not ready' not in updater
    card = ui[ui.index('static void game_card('):ui.index('static void news_card(')]
    current = card[card.index('case UPDATER_CURRENT:'):card.index('case UPDATER_AVAILABLE:')]
    assert '"Ready to play"' in current and '"Build %d is not on " ONLINE_PLATFORM_NAME " yet"' in current
    popup = ui[ui.index('static void update_popup('):]
    assert popup.index('if (state == UPDATER_AVAILABLE) {') < popup.index('OpenPopup("Update available")')
