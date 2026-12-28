"""The sign-in's QR code (src/hooks/qr_code.h), read back with zbarimg. Skipped without a C++ compiler or zbarimg."""
from pathlib import Path
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[2]
CXX = shutil.which('c++') or shutil.which('clang++')
ZBAR = shutil.which('zbarimg')
pytestmark = pytest.mark.skipif(not CXX or not ZBAR, reason='needs a C++ compiler and zbarimg')
PROGRAM = r'''
#include <stdio.h>
#include "qr_code.h"
int main(int argc, char **argv)
{
    QrCode qr(argv[1]);
    if (!qr.size) return 3;
    int side = (qr.size + 8) * 6;
    printf("P1\n%d %d\n", side, side);
    for (int y = 0; y < side; y++, puts(""))
        for (int x = 0; x < side; x++) {
            int u = x / 6 - 4, v = y / 6 - 4;
            putchar(u >= 0 && v >= 0 && u < qr.size && v < qr.size && qr.at(u, v) ? '1' : '0');
        }
}
'''


@pytest.fixture(scope='module')
def program(tmp_path_factory):
    folder = tmp_path_factory.mktemp('qr')
    (folder / 'qr.cpp').write_text(PROGRAM)
    subprocess.run([CXX, '-std=c++17', '-I', str(ROOT / 'src/hooks'), '-o', str(folder / 'qr'), str(folder / 'qr.cpp')], check=True)
    return folder / 'qr'


SIGN_IN = 'https://play.defjam.online/auth/discord/start?login=' + '0123456789abcdef' * 4


# one text per version 1 to 10, at its limit, and the sign-in's address
@pytest.mark.parametrize('text', [('Fight for NY! ' * 20)[:n] for n in (14, 26, 42, 62, 84, 106, 122, 152, 180, 213)] + [SIGN_IN])
def test_reads_back(program, tmp_path, text):
    text = text.rstrip() + ('.' if text.endswith(' ') else '')
    (tmp_path / 'qr.pbm').write_bytes(subprocess.run([program, text], check=True, capture_output=True).stdout)
    out = subprocess.run([ZBAR, '--quiet', '--raw', '-Sdisable', '-Sqrcode.enable', str(tmp_path / 'qr.pbm')],
                         check=True, capture_output=True, text=True).stdout
    assert out == text + '\n'


def test_a_text_that_does_not_fit_gives_no_code(program):
    assert subprocess.run([program, 'x' * 214], capture_output=True).returncode == 3
