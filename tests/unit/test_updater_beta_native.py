"""Beta updates in the launcher (src/hooks/updater.c, docs/updates.md), compiled natively against a small local update
server and stand-ins for the account service: which build is offered, what makes a build outdated, that only signed betas
count and only from the player's own path, and that a cut-off download goes on where it stopped. Needs MSVC (`cl` on PATH,
e.g. after scripts/env.ps1); skips without it."""
import hashlib
import http.server
import json
import shutil
import subprocess
import sys
import threading

import pytest

from pathlib import Path

ec = pytest.importorskip('cryptography.hazmat.primitives.asymmetric.ec')
from cryptography.hazmat.primitives import hashes                                       # noqa: E402
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature         # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
SETUP = bytes(range(256)) * 4000

DRIVER = r'''
#include "updater_under_test.c"

static int g_status, g_calls;
int g_installs;
static const char *g_answer = "answer.json";

int account_call(const char *method, const char *path, const char *json, char *buf, int size, int receive_ms, void *volatile *live)
{
    FILE *f;
    size_t n = 0;
    (void)method; (void)json; (void)receive_ms; (void)live;
    printf("asked|%s\n", path);
    if (g_status == 200 && (f = fopen(g_answer, "rb")) != NULL) { n = fread(buf, 1, (size_t)size - 1, f); fclose(f); }
    buf[n] = 0;
    return g_status;
}
int account_download(const char *path, unsigned long long from, int (*sink)(void *, const char *, unsigned), void *ctx, int *partial)
{
    static char part[300000];
    FILE *f = fopen("setup.bin", "rb");
    size_t n;
    printf("part|%s|%llu\n", path, from);
    fseek(f, (long)from, SEEK_SET);
    n = fread(part, 1, sizeof(part), f);        /* the line drops after 300000 bytes */
    fclose(f);
    *partial = from != 0;
    if (g_status == 404) return 404;
    g_calls++;
    if (n) sink(ctx, part, (unsigned)n);
    return n == sizeof(part) ? 0 : from ? 206 : 200;
}
void account_init(void) {}
void saves_backup_before_update(void) { g_installs++; }       /* updater_install's first step */

int main(int argc, char **argv)
{
    if (argc == 2) { printf("online|%d|%d\n", updater_local_build(), updater_online_build()); return 0; }
    int build = 0;
    char version[64], notes[1024];
    (void)argc;
    g_status = atoi(argv[1]);
    updater_check();
    while (updater_state() == UPDATER_CHECKING) Sleep(10);
    updater_info(&build, version, sizeof(version), notes, sizeof(notes));
    printf("state|%d|%d|%d|%d|%s|%s\n", (int)updater_state(), build, updater_is_beta(), updater_public_build(), version, notes);
    updater_message(notes, sizeof(notes));
    printf("elsewhere|%d|%s\n", updater_elsewhere_build(), notes);
    if (atoi(argv[2]) == 2) { updater_install(); Sleep(50); printf("after|%d\n", (int)updater_state()); return 0; }
    if (atoi(argv[2]) == 1) {        /* the launcher's window: a few frames */
        int i, on = 0;
        for (i = 0; i < 100; i++) { on = updater_beta_auto(); Sleep(5); }
        printf("auto|%d|%d|%d\n", on, g_installs, (int)updater_state());
        printf("everyone|%d\n", updater_beta_with_everyone());
        return 0;
    }
    if (updater_is_beta()) {
        Download d;
        unsigned char digest[32], want[32];
        int ok;
        memset(&d, 0, sizeof(d));
        d.total = g_size;
        d.file = CreateFileW(L"got.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &d.hash, NULL, 0, NULL, 0, 0);
        if (atoi(argv[2])) g_status = atoi(argv[2]);
        ok = beta_download(&d);
        CloseHandle(d.file);
        BCryptFinishHash(d.hash, digest, 32, 0);
        unhex(g_sha256, want, 32);
        printf("download|%d|%d|%d\n", ok, !memcmp(digest, want, 32), g_calls);
    }
    return 0;
}
'''


def hex_xy(a, b):
    return a.to_bytes(32, 'big').hex() + b.to_bytes(32, 'big').hex()


class Env:
    def __init__(self, folder):
        self.folder = folder
        self.key = ec.generate_private_key(ec.SECP256R1())
        self.files = {}

    def sign(self, text, key=None):
        return hex_xy(*decode_dss_signature((key or self.key).sign(text.encode(), ec.ECDSA(hashes.SHA256()))))

    def manifest(self, build, **more):
        m = {'build': build, 'version': f'0.7-remaster.{build}', 'notes': 'Say "hi" to <new> & old\nLine two \u00e9',
             'setup': f'DefJamSetup-remaster-{build}.exe', 'sha256': hashlib.sha256(SETUP).hexdigest(), 'size': len(SETUP), **more}
        return json.dumps(m, separators=(',', ':'), ensure_ascii=False)

    def public(self, build, **more):
        if build is None:
            self.files = {}
            return
        text = self.manifest(build, **more)
        self.files = {'/latest.json': text.encode(), '/latest.json.sig': self.sign(text).encode()}

    def beta(self, build, key=None, edit=None, **more):
        text = self.manifest(build, **({'beta': 1} | more))
        answer = json.dumps({'manifest': edit(text) if edit else text, 'signature': self.sign(text, key)}, ensure_ascii=False)
        # Go's encoder writes these three as \u00XX
        for c in '<>&':
            answer = answer.replace(c, f'\\u{ord(c):04x}')
        (self.folder / 'answer.json').write_text(answer, encoding='utf-8', newline='')

    def run(self, local=126, status=200, download=0, system=''):
        import os
        out = subprocess.run([str(self.other if system else self.exe), str(status), str(download)], cwd=self.folder, capture_output=True, text=True,
                             encoding='utf-8', check=True, timeout=60, env=dict(os.environ, RECOMP_TEST_LOCAL_BUILD=str(local),
                                      TEMP=str(self.folder / 'temp'), TMP=str(self.folder / 'temp'))).stdout
        got = {}
        for line in out.splitlines():
            tag, *rest = line.split('|')
            if tag in ('state', 'download', 'asked', 'auto', 'everyone', 'elsewhere', 'after'):
                got[tag] = rest
            elif tag == 'part':
                got.setdefault('part', []).append(rest)
        return got


@pytest.fixture(scope='module')
def env(tmp_path_factory):
    if sys.platform != 'win32':
        pytest.skip('Windows only')
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('the native fixture needs MSVC')
    root = tmp_path_factory.mktemp('updbeta')       # an installation: <root>/versions/<id>/source and installed.json
    folder = root / 'versions' / '1' / 'source'
    folder.mkdir(parents=True)
    (folder / 'temp').mkdir()
    e = Env(folder)
    e.root = root
    (root / 'installed.json').write_text(json.dumps({'data': str(root / 'data')}))

    class Files(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            body = e.files.get(self.path)
            self.send_response(200 if body else 404)
            self.send_header('Content-Length', str(len(body or b'')))
            self.end_headers()
            self.wfile.write(body or b'')

        def log_message(self, *a):
            pass

    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Files)
    threading.Thread(target=server.serve_forever, daemon=True).start()

    # the launcher's own source, asking the local server and trusting the test's key
    src = (ROOT / 'src/hooks/updater.c').read_text(encoding='utf-8')
    for old, new in (('{ L"play.defjam.online", L"49.12.78.32", L"142.132.178.17" }', '{ L"127.0.0.1" }'),
                     ('#define UPDATE_PORT 27778', f'#define UPDATE_PORT {server.server_port}'),
                     ('http_get_from(L"play.defjam.online", INTERNET_DEFAULT_HTTPS_PORT', 'http_get_from(L"127.0.0.1", 1')):
        assert src.count(old) == 1, old
        src = src.replace(old, new)
    (folder / 'updater_under_test.c').write_text(src, encoding='utf-8')
    sig = (ROOT / 'src/hooks/update_sig.c').read_text(encoding='utf-8')
    start = sig.index('const char update_public_key[] =')
    n = e.key.public_key().public_numbers()
    sig = sig[:start] + f'const char update_public_key[] = "{hex_xy(n.x, n.y)}";' + sig[sig.index(';', start) + 1:]
    (folder / 'update_sig.c').write_text(sig, encoding='utf-8')
    (folder / 'driver.c').write_text(DRIVER, encoding='utf-8')
    (folder / 'setup.bin').write_bytes(SETUP)
    e.exe = folder / 'updbeta.exe'
    # the same source as another system's game takes it: the Xbox one, the only other that has Windows' headers. What it does
    # there is the same on Linux and the Mac: everything hangs on ONLINE_PLATFORM (online_platform.h).
    e.other = folder / 'updother.exe'
    for exe, more in ((e.exe, []), (e.other, ['/DDEFJAM_XBOX=1'])):
        built = subprocess.run([compiler, '/nologo', '/W3', '/TC', '/utf-8', '/DUNICODE', '/D_UNICODE', '/D_CRT_SECURE_NO_WARNINGS',
                                *more, '/I' + str(ROOT / 'src/hooks'), '/I' + str(ROOT / 'src'), 'driver.c', 'update_sig.c',
                                '/Fe:' + str(exe), '/link', 'user32.lib', 'shell32.lib', 'bcrypt.lib', 'winhttp.lib'],
                               cwd=folder, capture_output=True, text=True)
        assert built.returncode == 0, built.stdout + built.stderr
    yield e
    server.shutdown()


CURRENT, AVAILABLE, FAILED = 2, 3, 8


def test_nothing_unlocked_is_as_before(env):
    env.public(127)
    for status in (404, 401, 0, -1):
        got = env.run(status=status)
        assert got['state'][:4] == [str(AVAILABLE), '127', '0', '127']
        assert got['asked'] == ['/api/updates/beta?build=126']
    env.public(126)
    assert env.run(status=404)['state'][:4] == [str(CURRENT), '126', '0', '126']
    env.public(None)
    assert env.run(status=404)['state'][0] == str(FAILED)


def test_the_unlocked_beta_is_offered_and_downloaded(env):
    env.public(126)
    env.beta(127)
    got = env.run()
    # offered, and the public build stays 126: the player is not outdated while the beta waits
    assert got['state'][:5] == [str(AVAILABLE), '127', '1', '126', '0.7-remaster.127']
    assert got['state'][5].startswith('Say "hi" to <new> & old')
    # 1024000 bytes over a line that drops every 300000
    assert [int(p[1]) for p in got['part']] == [0, 300000, 600000, 900000]
    assert {p[0] for p in got['part']} == {'/api/updates/beta/DefJamSetup-remaster-127.exe'}
    assert got['download'][:2] == ['1', '1']
    assert (env.folder / 'got.bin').read_bytes() == SETUP


def test_a_beta_installs_by_itself_twice_at_most(env):
    counter = env.folder / 'temp' / 'DefJamUpdate' / 'beta-auto.txt'
    env.public(126)
    env.beta(127)
    # the install itself stops at once here (a made-up installation without a setup to run); each start counts one try
    for installs in ('1', '1', '0', '0'):
        got = env.run(download=1)
        assert got['auto'][1] == installs
    assert counter.read_text().split() == ['127', '2']
    env.beta(128)           # the next beta starts anew
    assert env.run(download=1)['auto'][1] == '1'
    env.public(129)         # an update for everyone asks, as ever
    got = env.run(download=1)
    assert got['state'][:3] == [str(AVAILABLE), '129', '0'] and got['auto'][:2] == ['0', '0']


def test_plays_online_as_the_public_build(env):
    """config/remaster-version.txt: the build, and in a beta that plays with everyone the public build below it."""
    import os
    (env.folder / 'config').mkdir(exist_ok=True)
    version = env.folder / 'config' / 'remaster-version.txt'
    plain = {k: v for k, v in os.environ.items() if not k.startswith('RECOMP_')}
    try:
        for text, want in (('127\n', ['127', '127']), ('128\n127\n', ['128', '127']), ('128\r\n127\r\n', ['128', '127']),
                           ('128\n129\n', ['128', '128']), ('128\n0\n', ['128', '128']), ('128\nx\n', ['128', '128'])):
            version.write_bytes(text.encode())
            out = subprocess.run([str(env.exe), 'online'], cwd=env.folder, capture_output=True, text=True, check=True, env=plain).stdout
            assert out.strip().split('|')[1:] == want, text
    finally:
        version.unlink()
    env.public(127)
    env.beta(140, online=127)
    assert env.run(local=127, download=1)['everyone'] == ['1']
    env.beta(140)
    assert env.run(local=127, download=1)['everyone'] == ['0']


def test_a_source_checkout_installs_nothing(env):
    env.public(126)
    env.beta(130)
    (env.root / 'installed.json').rename(env.root / 'away.json')
    try:
        got = env.run(download=1)
    finally:
        (env.root / 'away.json').rename(env.root / 'installed.json')
    assert got['state'][2] == '1' and got['auto'][:2] == ['0', '0']


def test_taken_back_during_the_download(env):
    env.public(126)
    env.beta(127)
    got = env.run(download=404)
    assert got['download'][0] == '0' and len(got['part']) == 1


def test_the_higher_build_wins(env):
    env.beta(127)
    env.public(128)
    assert env.run()['state'][:4] == [str(AVAILABLE), '128', '0', '128']
    env.public(126)
    assert env.run(local=127)['state'][:3] == [str(CURRENT), '126', '0']
    env.public(None)        # the update port is blocked, the account service is not
    assert env.run()['state'][:4] == [str(AVAILABLE), '127', '1', '0']


def test_only_signed_betas_from_their_own_path(env):
    env.public(126)
    env.beta(127, key=ec.generate_private_key(ec.SECP256R1()))
    assert env.run()['state'][:3] == [str(CURRENT), '126', '0']
    env.beta(127, edit=lambda t: t.replace('"build":127', '"build":999'))
    assert env.run()['state'][:3] == [str(CURRENT), '126', '0']
    env.beta(127, beta=0)       # a public update handed out as a beta
    assert env.run()['state'][:3] == [str(CURRENT), '126', '0']
    env.public(127, beta=1)     # a beta put in everyone's place
    assert env.run(status=404)['state'][0] == str(FAILED)


def test_a_waiting_beta_does_not_close_online_play():
    for name in ('online_screen.cpp', 'faction_ui.inc'):
        src = (ROOT / 'src/hooks' / name).read_text(encoding='utf-8')
        assert 'updater_public_build()' in src
        assert 'updater_info(&newer' not in src


def own(build, **more):
    """latest.json's keys of the other system (docs/crossplay.md)."""
    return {'xbox_build': build, 'xbox_setup': f'DefJamSetup-{build}-xbox.zip', 'xbox_sha256': 'c' * 64, 'xbox_size': 5000, **more}


def test_a_build_that_is_not_out_for_this_system(env):
    """A Steam Deck, 2026-12-28: "Update available", INSTALL NOW and "check failed" for a build without a Linux setup."""
    env.public(130)
    got = env.run(local=129, status=404, download=2, system='xbox')
    # nothing to install, no build number and no notes for the news card, and nobody is outdated online
    assert got['state'] == [str(CURRENT), '0', '0', '0', '', '']
    assert got['elsewhere'] == ['130', 'Build 130 is not on Xbox yet.']
    assert got['after'] == [str(CURRENT)]           # even asked to install
    got = env.run(local=130, status=404, system='xbox')
    assert got['state'][:4] == [str(CURRENT), '0', '0', '0'] and got['elsewhere'] == ['0', 'You have the newest version (build 130).']
    # the Windows game of the same manifest is offered it, as ever
    got = env.run(local=129, status=404)
    assert got['state'][:4] == [str(AVAILABLE), '130', '0', '130'] and got['elsewhere'][0] == '0'


def test_each_system_has_its_own_newest_build(env):
    env.public(131, **own(130, xbox_version='0.7-xbox.130', xbox_notes='For the console'))
    got = env.run(local=129, status=404, system='xbox')
    assert got['state'] == [str(AVAILABLE), '130', '0', '130', '0.7-xbox.130', 'For the console']
    got = env.run(local=130, status=404, system='xbox')     # up to date here; 131 is not on this system
    assert got['state'][:4] == [str(CURRENT), '130', '0', '130'] and got['elsewhere'] == ['131', 'Build 131 is not on Xbox yet.']
    env.public(131, **own(130))         # an older build never shows the newer one's notes
    assert env.run(local=129, status=404, system='xbox')['state'][4:] == ['130', '']
    env.public(131, **own(131))         # the same build: the same version and notes
    assert env.run(local=130, status=404, system='xbox')['state'][4:] == ['0.7-remaster.131', 'Say "hi" to <new> & old']
    # the Windows game takes its own keys wherever the others stand
    assert env.run(local=130, status=404)['state'][:4] == [str(AVAILABLE), '131', '0', '131']


def test_the_signature_is_as_strict_there(env):
    env.public(131, **own(131))
    env.files['/latest.json'] = env.files['/latest.json'].replace(b'"xbox_build":131', b'"xbox_build":999')
    got = env.run(local=130, status=404, system='xbox')
    assert got['state'][0] == str(FAILED) and got['state'][3] == '0'
    env.public(126)
    env.beta(140)                       # a beta without a setup for this system is not offered
    assert env.run(local=126, system='xbox')['state'][:4] == [str(CURRENT), '0', '0', '0']
    env.beta(140, **own(140))
    assert env.run(local=126, system='xbox')['state'][:4] == [str(AVAILABLE), '140', '1', '0']
