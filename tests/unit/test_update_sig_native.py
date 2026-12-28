"""The signature check of latest.json and graphics.json (src/hooks/update_sig.c), compiled natively with this system's own
cryptography: BCrypt on Windows, OpenSSL on Linux, the Security framework on macOS. All three must take the same signatures
and refuse the same ones, so the cases and the expected answers here are the same everywhere."""
import base64
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ec = pytest.importorskip('cryptography.hazmat.primitives.asymmetric.ec')
from cryptography.hazmat.primitives import hashes                                                           # noqa: E402
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature       # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
DATA = b'{"build": 131, "setup": "https://example.test/FFNY-Online-Setup.dmg"}\n'

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "update_sig.h"
#include "ecdsa_der.h"

static char *field(char **at) { char *s = *at, *e = strchr(s, '|'); if (e) { *e = 0; *at = e + 1; } return s; }

/* a line: data in hex|signature text|key text ("-": the project's key); "der|r and s in hex" prints the DER form */
int main(void)
{
    static char line[20000];
    static unsigned char data[8000];
    while (fgets(line, sizeof(line), stdin)) {
        char *at = line, *d, *s, *k;
        line[strcspn(line, "\r\n")] = 0;
        d = field(&at); s = field(&at);
        if (!strcmp(d, "der")) {
            unsigned char raw[64], out[ECDSA_DER_MAX];
            int i, n;
            update_unhex(s, raw, 64);
            if (!ecdsa_p256_in_range(raw) || !ecdsa_p256_in_range(raw + 32)) { puts("refused"); continue; }
            n = ecdsa_der(raw, out);
            for (i = 0; i < n; i++) printf("%02x", out[i]);
            puts("");
            continue;
        }
        k = field(&at);
        update_unhex(d, data, (unsigned long)(strlen(d) / 2));
        printf("%d\n", update_signature_ok((const char *)data, (unsigned long)(strlen(d) / 2), s, strcmp(k, "-") ? k : NULL));
    }
    return 0;
}
'''


@pytest.fixture(scope='module')
def check(tmp_path_factory):
    work = tmp_path_factory.mktemp('update-sig')
    (work / 'driver.c').write_text(DRIVER, encoding='ascii')
    source, exe = ROOT / 'src/hooks/update_sig.c', work / ('sig.exe' if sys.platform == 'win32' else 'sig')
    include = [ROOT / 'src/hooks', ROOT / 'src']
    if sys.platform == 'win32':
        cc = shutil.which('cl')
        cmd = [cc, '/nologo', '/W3', '/D_CRT_SECURE_NO_WARNINGS', *(f'/I{i}' for i in include), 'driver.c', str(source), f'/Fe:{exe}',
               'bcrypt.lib']
    else:
        cc = shutil.which('clang') or shutil.which('cc')
        libs = ['-framework', 'Security', '-framework', 'CoreFoundation'] if sys.platform == 'darwin' else ['-lcrypto']
        cmd = [cc, '-Wall', '-DDEFJAM_ONLINE_POSIX=1', *(f'-I{i}' for i in include), 'driver.c', str(source), '-o', str(exe), *libs]
    if not cc:
        pytest.skip('no C compiler on PATH')
    built = subprocess.run(cmd, cwd=work, capture_output=True, text=True, errors='replace')
    if built.returncode and sys.platform.startswith('linux') and 'openssl/' in built.stderr:
        pytest.skip('no OpenSSL headers')
    assert built.returncode == 0, built.stdout + built.stderr

    def ask(*lines):
        out = subprocess.run([str(exe)], input='\n'.join(lines) + '\n', capture_output=True, text=True, check=True).stdout.split()
        assert len(out) == len(lines)
        return out
    return ask


def key_hex(key):
    n = key.public_key().public_numbers()
    return f'{n.x:064x}{n.y:064x}'


def sign(key, data=DATA):
    return decode_dss_signature(key.sign(data, ec.ECDSA(hashes.SHA256())))


def ask_line(sig, key, data=DATA):
    return f'{data.hex()}|{sig}|{key}'


KEY, OTHER = ec.generate_private_key(ec.SECP256R1()), ec.generate_private_key(ec.SECP256R1())


def test_good_signatures(check):
    lines = []
    for _ in range(60):             # enough for numbers with a set top bit and with leading zeros now and then
        r, s = sign(KEY)
        lines += [ask_line(f'{r:064x}{s:064x}', key_hex(KEY)), ask_line(f'{r:064X}{s:064X}', key_hex(KEY).upper()),
                  ask_line(f'{r:064x}{N - s:064x}', key_hex(KEY))]       # the other form of the same signature
    assert set(check(*lines)) == {'1'}


def test_damaged_and_foreign_signatures(check):
    r, s = sign(KEY)
    good = f'{r:064x}{s:064x}'
    bad = [ask_line(good, key_hex(OTHER)), ask_line(good, '-'), ask_line(good, key_hex(KEY), DATA + b' '), ask_line(good, key_hex(KEY), DATA[:-1]),
           ask_line(f'{s:064x}{r:064x}', key_hex(KEY))]
    raw = bytes.fromhex(good)
    for at in range(0, 64, 3):
        broken = bytearray(raw)
        broken[at] ^= 1 << (at % 8)
        bad.append(ask_line(broken.hex(), key_hex(KEY)))
    assert set(check(*bad)) == {'0'}


def test_numbers_out_of_range(check):
    r, s = sign(KEY)
    pairs = [(0, s), (r, 0), (0, 0), (N, s), (r, N), (2**256 - 1, s), (r, 2**256 - 1)]
    pairs += [(r + N, s)] if r + N < 2**256 else []
    assert set(check(*[ask_line(f'{a:064x}{b:064x}', key_hex(KEY)) for a, b in pairs])) == {'0'}


def test_bad_text_and_bad_keys(check):
    r, s = sign(KEY)
    good, key = f'{r:064x}{s:064x}', key_hex(KEY)
    x, y = key[:64], key[64:]
    lines = [ask_line(v, key) for v in ('', good[:-2], good[:-1], 'g' + good[1:], ' ' + good[1:], '0x' + good[2:], good[:64], '+' + good[1:])]
    lines += [ask_line(good, v) for v in (key[:-2], x + f'{(int(y, 16) + 1) % P:064x}', '0' * 128, 'f' * 128, 'zz' + key[2:], y + x)]
    assert set(check(*lines)) == {'0'}


def test_der_is_the_standard_form(check):
    values = [1, 0x7F, 0x80, 0xFF, 0x100, 2**248 - 1, 2**255 - 1, 2**255, N - 1]
    pairs = [(a, b) for a in values for b in values]
    out = check(*[f'der|{a:064x}{b:064x}' for a, b in pairs])
    assert out == [encode_dss_signature(a, b).hex() for a, b in pairs]
    assert set(check(f'der|{0:064x}{1:064x}', f'der|{1:064x}{N:064x}')) == {'refused'}


def test_the_projects_key_is_a_point_of_the_curve():
    text = (ROOT / 'src/hooks/update_sig.c').read_text(encoding='utf-8').split('update_public_key[]', 1)[1].split(';', 1)[0]
    digits = ''.join(part.strip() for part in text.split('"')[1::2])
    assert len(digits) == 128
    ec.EllipticCurvePublicNumbers(int(digits[:64], 16), int(digits[64:], 16), ec.SECP256R1()).public_key()
    assert base64.b16decode(digits.upper())
