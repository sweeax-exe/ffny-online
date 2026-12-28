"""src/hooks/online_posix.c on Linux and macOS: SHA-256 with the system's library, whole and piece by piece, and the sign-in
file, which nobody but the player may read at any moment."""
import hashlib
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
pytestmark = [pytest.mark.skipif(sys.platform == 'win32', reason='the Windows build does not use it'),
              pytest.mark.skipif(not (ROOT / 'tools/xboxrecomp/CMakeLists.txt').is_file(), reason='needs the toolkit submodule')]

DRIVER = r'''
#include "online_posix.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
void SetLastError(DWORD code) { (void)code; }
static void show(const unsigned char *h) { int i; for (i = 0; i < 32; i++) printf("%02x", h[i]); puts(""); }
static int mode(const char *p) { struct stat s; return stat(p, &s) ? -1 : (int)(s.st_mode & 0777); }
int main(void)
{
    static unsigned char d[300000];
    unsigned char h[32], r1[32], r2[32];
    char me[4096], err[4096];
    size_t i, at = 0, step = 1;
    OnlineSha256 *s;
    FILE *f;
    for (i = 0; i < sizeof(d); i++) d[i] = (unsigned char)(i * 7 + (i >> 8));
    if (!online_posix_sha256("", 0, h)) return 1;
    show(h);
    if (!online_posix_sha256(d, sizeof(d), h)) return 1;
    show(h);
    s = online_sha256_begin();
    while (at < sizeof(d)) { size_t n = step < sizeof(d) - at ? step : sizeof(d) - at; online_sha256_add(s, d + at, n); at += n; step = step * 3 + 1; }
    if (!online_sha256_end(s, h)) return 1;
    show(h);
    s = online_sha256_begin(); online_sha256_add(s, "x", 1); online_sha256_end(s, NULL);      /* given up half way */
    printf("random %d %d\n", online_posix_random(r1, 32) == 0 && online_posix_random(r2, 32) == 0, memcmp(r1, r2, 32) != 0);
    umask(0);
    f = fopen("session", "w"); fputs("old", f); fclose(f);          /* an earlier copy anybody could read */
    printf("before %o\n", mode("session"));
    f = online_posix_private_file("session");
    printf("empty %o %ld\n", mode("session"), f ? ftell(f) : -1L);
    fputs("token", f); fclose(f);
    printf("after %o\n", mode("session"));
    symlink("elsewhere", "link");
    f = online_posix_private_file("link");
    if (f) { fputs("token", f); fclose(f); }
    printf("link %d\n", mode("elsewhere") == -1 || mode("elsewhere") == 0600);
    printf("program %d\n", online_posix_program(me, sizeof(me)) && strstr(me, "online_driver") != NULL);
    printf("stderr %d\n", online_posix_stderr_file(err, sizeof(err)) && strstr(err, "driver.err") != NULL);
    return 0;
}
'''


def test_it(tmp_path):
    cc = shutil.which('clang') or shutil.which('cc')
    if not cc:
        pytest.skip('no C compiler on PATH')
    (tmp_path / 'driver.c').write_text('#include <unistd.h>\n' + DRIVER, encoding='ascii')
    include = [ROOT / 'src/hooks', ROOT / 'src', ROOT / 'tools/xboxrecomp/src/platform']
    libs = [] if sys.platform == 'darwin' else ['-lcrypto', '-lpthread']
    built = subprocess.run([cc, '-w', '-D_GNU_SOURCE', '-DDEFJAM_ONLINE_POSIX=1', *(f'-I{i}' for i in include), 'driver.c',
                            str(ROOT / 'src/hooks/online_posix.c'), str(ROOT / 'src/host_posix_files.c'), '-o', 'online_driver', *libs], cwd=tmp_path, capture_output=True, text=True)
    if built.returncode and sys.platform.startswith('linux') and 'openssl/' in built.stderr:
        pytest.skip('no OpenSSL headers')
    assert built.returncode == 0, built.stderr
    with open(tmp_path / 'driver.err', 'wb') as err:
        out = subprocess.run([str(tmp_path / 'online_driver')], cwd=tmp_path, stdout=subprocess.PIPE, stderr=err, text=True, check=True).stdout
    data = bytes((i * 7 + (i >> 8)) & 255 for i in range(300000))
    whole = hashlib.sha256(data).hexdigest()
    assert out.splitlines() == [hashlib.sha256(b'').hexdigest(), whole, whole, 'random 1 1', 'before 666', 'empty 600 0', 'after 600',
                                'link 1', 'program 1', 'stderr 1']
