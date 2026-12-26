"""Beta files in the launcher (src/hooks/beta_files.cpp, docs/updates.md): packages of songs and game files the team unlocked
for the account are put into the data folder, taken out when they are taken back, and give back what they replaced. Compiled
natively against stand-ins for the account service. Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1); skips without it."""
import hashlib
import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

DRIVER = r'''
#include "beta_files.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static int g_status, g_cut;
extern "C" void account_init(void) {}
extern "C" int account_call(const char *, const char *path, const char *, char *buf, int size, int, void *volatile *)
{
    printf("asked %s\n", path);
    buf[0] = 0;
    if (g_status == 200)
        if (FILE *f = fopen("answer.json", "rb")) { buf[fread(buf, 1, size - 1, f)] = 0; fclose(f); }
    return g_status;
}
extern "C" int account_download(const char *path, unsigned long long from, int (*sink)(void *, const char *, unsigned), void *ctx, int *partial)
{
    static char part[200000];
    printf("get %s %llu\n", path, from);
    FILE *f = fopen((std::string("packs/") + (strrchr(path, '/') + 1)).c_str(), "rb");
    if (!f) return 404;
    if (g_cut && from >= (unsigned long long)g_cut) { fclose(f); return -1; }
    if (getenv("WHOLE")) {                              // no dropped lines: for the big one
        *partial = from != 0;
        _fseeki64(f, (long long)from, SEEK_SET);
        for (size_t n; (n = fread(part, 1, sizeof part, f)) != 0;) if (!sink(ctx, part, (unsigned)n)) { fclose(f); return 0; }
        fclose(f);
        return from ? 206 : 200;
    }
    fseek(f, (long)from, SEEK_SET);
    size_t n = fread(part, 1, sizeof part, f);          // the line drops after 200000 bytes
    fclose(f);
    *partial = from != 0;
    if (n && !sink(ctx, part, (unsigned)n)) return 0;
    if (getenv("PLAY")) beta_files_stop();              // the player pressed PLAY
    return n == sizeof part ? 0 : from ? 206 : 200;
}
int main(int, char **argv)
{
    g_status = atoi(argv[1]);
    g_cut = atoi(argv[2]);
    printf("changes %d\n", betafiles::sync(std::filesystem::u8path("data")));
}
'''


def pack(files, count=None):
    head = f'FFNYFILES1 {count or len(files)}\n'
    for path, data in files.items():
        head += f'{len(data)} {hashlib.sha256(data).hexdigest()} {path}\n'
    return head.encode() + b''.join(files.values())


class Env:
    def __init__(self, folder, exe):
        self.folder, self.exe, self.data = folder, exe, folder / 'data'
        self.data.mkdir()
        (folder / 'packs').mkdir()
        self.offers = {}

    def offer(self, number, files, paused=0, raw=None):
        raw = raw if raw is not None else pack(files)
        (self.folder / 'packs' / str(number)).write_bytes(raw)
        self.offers[number] = (len(raw), paused)

    def run(self, status=200, cut=0):
        lines = ''.join(f'{n} {size} {paused}\\n' for n, (size, paused) in sorted(self.offers.items()))
        (self.folder / 'answer.json').write_text('{"files":"%s"}\n' % lines)
        r = subprocess.run([str(self.exe), str(status), str(cut)], cwd=self.folder, capture_output=True, timeout=600)
        assert r.returncode == 0, r.stderr
        self.log = r.stderr.decode()
        self.out = r.stdout.decode().splitlines()
        return int(self.out[-1].split()[1])

    def tree(self):
        return {p.relative_to(self.data).as_posix(): p.read_bytes() for p in self.data.rglob('*')
                if p.is_file() and 'beta-files' not in p.parts}


@pytest.fixture(scope='module')
def exe(tmp_path_factory):
    cl = shutil.which('cl')
    if not cl:
        pytest.skip('needs MSVC')
    folder = tmp_path_factory.mktemp('betafiles')
    src = (ROOT / 'src/hooks/cloud_saves.cpp').read_text(encoding='utf-8')
    # the SHA-256 of cloud_saves.cpp alone: the rest needs the launcher
    start = src.index('// ---- SHA-256 ----')
    end = src.index('\n};', start) + 3
    stream = src[src.index('std::string sha256_stream('):src.index('std::string content_hash(')]
    (folder / 'sha.cpp').write_text('#include "cloud_saves.h"\n#include <algorithm>\n#include <cstring>\n#include <istream>\n#include <ostream>\n'
                                    'namespace cloud {\nnamespace {\n' + src[start:end] + '\n}\n' + stream + '}\n', encoding='utf-8')
    (folder / 'driver.cpp').write_text(DRIVER, encoding='utf-8')
    out = folder / 'betafiles.exe'
    r = subprocess.run([cl, '/nologo', '/std:c++17', '/EHsc', '/W3', '/utf-8', '/D_CRT_SECURE_NO_WARNINGS', '/I' + str(ROOT / 'src/hooks'),
                        'driver.cpp', 'sha.cpp', str(ROOT / 'src/hooks/beta_files.cpp'), '/Fe:' + str(out)],
                       cwd=folder, capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    return out


@pytest.fixture
def env(tmp_path, exe):
    return Env(tmp_path, exe)


SONG = os.urandom(700000)


def test_put_in_and_taken_out(env):
    (env.data / 'music').mkdir()
    (env.data / 'music/mine.mp3').write_bytes(b'my own')
    (env.data / 'music/two.ogg').write_bytes(b'my two')
    before = env.tree()
    env.offer(3, {'music/New/Brüder – 日本.mp3': SONG, 'music/two.ogg': b'their two', 'override/screens/screens.viv': b'v', 'extras/empty': b''})
    assert env.run() == 1, env.log
    assert [x for x in env.out if x.startswith('get')] == [f'get /api/updates/files/3 {n}' for n in (0, 200000, 400000, 600000)]
    assert env.out[-2] == 'asked /api/updates/files?have=3'
    assert env.tree() == before | {'music/New/Brüder – 日本.mp3': SONG, 'music/two.ogg': b'their two', 'override/screens/screens.viv': b'v',
                                   'extras/empty': b''}
    assert not (env.data / 'beta-files/3/files.pack').exists() and not (env.data / 'beta-files/3/new').exists()
    full = env.tree()
    for status in (0, -1, 401, 404, 500):       # no answer, signed out, an older server: nothing changes
        assert env.run(status=status) == 0 and env.tree() == full
    env.offers[3] = (env.offers[3][0], 1)       # paused: kept
    assert env.run() == 0 and env.tree() == full and env.out[0].endswith('have=3')
    env.offers = {}
    assert env.run() == 1 and env.tree() == before
    assert not (env.data / 'music/New').exists() and not (env.data / 'override').exists()
    assert list((env.data / 'beta-files').iterdir()) == []


def test_paused_is_not_fetched_and_a_cut_line_goes_on(env):
    env.offer(1, {'music/a.mp3': SONG}, paused=1)
    assert env.run() == 0 and env.tree() == {}
    env.offer(1, {'music/a.mp3': SONG})
    assert env.run(cut=400000) == 0 and env.tree() == {}
    assert env.run() == 1 and env.out[1] == 'get /api/updates/files/1 400000' and env.tree() == {'music/a.mp3': SONG}


def test_the_game_stops_a_download(env, monkeypatch):
    env.offer(1, {'music/a.mp3': SONG})
    monkeypatch.setenv('PLAY', '1')
    assert env.run() == 0 and env.tree() == {}
    assert [x for x in env.out if x.startswith('get')] == ['get /api/updates/files/1 0']
    monkeypatch.delenv('PLAY')
    assert env.run() == 1 and env.out[1] == 'get /api/updates/files/1 200000' and env.tree() == {'music/a.mp3': SONG}


@pytest.mark.parametrize('order', [(1, 2), (2, 1)])
def test_two_packages_with_the_same_file(env, order):
    (env.data / 'music').mkdir()
    (env.data / 'music/a.mp3').write_bytes(b'mine')
    env.offer(1, {'music/a.mp3': b'one'})
    env.offer(2, {'music/A.mp3': b'two'})
    assert env.run() == 2
    assert (env.data / 'music/a.mp3').read_bytes() == b'two'
    del env.offers[order[0]]
    assert env.run() == 1
    assert (env.data / 'music/a.mp3').read_bytes() == {1: b'two', 2: b'one'}[order[0]]
    env.offers = {}
    assert env.run() == 1
    assert (env.data / 'music/a.mp3').read_bytes() == b'mine'


def test_an_older_one_unlocked_later_goes_below(env):
    env.offer(2, {'music/a.mp3': b'two'})
    assert env.run() == 1
    env.offer(1, {'music/a.mp3': b'one'})
    assert env.run() >= 1
    assert env.tree() == {'music/a.mp3': b'two'}
    del env.offers[2]
    env.run()
    assert env.tree() == {'music/a.mp3': b'one'}


def test_what_the_player_changed_stays(env):
    (env.data / 'music').mkdir()
    (env.data / 'music/a.mp3').write_bytes(b'mine')
    env.offer(1, {'music/a.mp3': b'one', 'music/b.mp3': b'b', 'music/c.mp3': b'c'})
    assert env.run() == 1
    (env.data / 'music/a.mp3').write_bytes(b'edited')
    (env.data / 'music/b.mp3').unlink()
    env.offers = {}
    assert env.run() == 1
    assert env.tree() == {'music/a.mp3': b'edited'}
    assert (env.data / 'beta-files/1-kept/old/0').read_bytes() == b'mine'
    assert env.run() == 0


def test_a_round_that_was_cut_off(env):
    """The computer went off while the files were moved: back to before, then in again."""
    (env.data / 'music').mkdir()
    (env.data / 'music/a.mp3').write_bytes(b'mine')
    files = {'music/a.mp3': b'one', 'music/b.mp3': b'two', 'music/x/c.mp3': b'three'}
    d = env.data / 'beta-files/7'
    (d / 'new').mkdir(parents=True)
    (d / 'old').mkdir()
    (d / 'applying.txt').write_bytes(pack(files)[:-len(b''.join(files.values()))])
    (d / 'old/0').write_bytes(b'mine')
    (env.data / 'music/a.mp3').write_bytes(b'one')
    (d / 'new/1').write_bytes(b'two')
    (d / 'new/2').write_bytes(b'three')
    assert env.run() == 0
    assert env.tree() == {'music/a.mp3': b'mine'}
    env.offer(7, files)
    assert env.run() == 1 and env.tree() == files
    env.offers = {}
    assert env.run() == 1 and env.tree() == {'music/a.mp3': b'mine'}


def test_a_file_in_use_is_tried_again(env):
    if os.name != 'nt':
        pytest.skip('Windows only')
    (env.data / 'override').mkdir()
    (env.data / 'override/b.viv').write_bytes(b'mine')
    env.offer(1, {'music/a.mp3': b'one', 'override/b.viv': b'two'})
    with open(env.data / 'override/b.viv', 'rb'):
        assert env.run() == 0 and 'in use' in env.log
        assert env.tree() == {'override/b.viv': b'mine'}
    assert env.run() == 1 and env.tree() == {'music/a.mp3': b'one', 'override/b.viv': b'two'}
    with open(env.data / 'override/b.viv', 'rb'):
        env.offers = {}
        assert env.run() == 0
    assert env.run() == 1 and env.tree() == {'override/b.viv': b'mine'}


@pytest.mark.parametrize('path', [
    'music/../settings.ini', '../music/a.mp3', 'music/a.exe', 'override/x.DLL', 'settings.ini', 'account.dat', 'save/a', 'beta-files/1/receipt.txt',
    'Music/a.mp3', 'music//a.mp3', 'music/a.mp3/', '/music/a.mp3', 'music\\a.mp3', 'music/C:/a.mp3', 'music/a:b', 'music/con.mp3', 'music/com¹.mp3',
    'music/a.', 'music/a ', 'music/' + 'a' * 200, 'mods/x/d3d11.addon64', 'extras/run.pif', 'music'])
def test_bad_paths(env, path):
    env.offer(1, {'music/ok.mp3': b'x', path: b'y'})
    assert env.run() == 0 and env.tree() == {}, env.log
    assert 'not taken' in env.log


def test_damaged_packages(env):
    good = pack({'music/a.mp3': b'one', 'music/b.mp3': b'two'})
    for bad in (good[:-1] + b'x', good + b'x', good[:-1], good.replace(b'ES1 2', b'ES1 3'), good.replace(b'ES1 2', b'ES1 0'), b'', b'MZ' + good,
                pack({'music/a.mp3': b'one', 'music/A.mp3': b'two'})):
        env.offer(1, None, raw=bad)
        assert env.run() == 0 and env.tree() == {}
    env.offer(1, None, raw=good)
    assert env.run() == 1 and len(env.tree()) == 2


@pytest.mark.slow
def test_as_many_files_as_fit(env):
    """70000 files (the service's limit), with a newer package on top of some; one more file is refused."""
    many = {f'extras/some folder {i % 300}/a file with a rather long name {i}.dat': b'%d' % i for i in range(70000)}
    few = {k: b'newer' for k in list(many)[:3]}
    env.offer(1, many)
    env.offer(2, few)
    assert env.run() == 2, env.log
    assert env.tree() == many | few
    assert env.run() == 0
    del env.offers[1]
    assert env.run() == 1 and env.tree() == few
    env.offers = {}
    assert env.run() == 1 and env.tree() == {}
    env.offer(3, many | {'extras/one more': b''})
    assert env.run() == 0 and 'not a package' in env.log and env.tree() == {}


@pytest.mark.slow
@pytest.mark.skipif('FFNY_BIG_PACK' not in os.environ, reason='FFNY_BIG_PACK: the files.pack of the service\'s TestBetaFilesBig')
def test_more_than_4_gb(env, monkeypatch):
    monkeypatch.setenv('WHOLE', '1')
    source = Path(os.environ['FFNY_BIG_PACK'])
    os.link(source, env.folder / 'packs/1')
    size = source.stat().st_size
    assert size > 5 << 30
    part = env.data / 'beta-files/1/files.pack'     # cut off behind 4 GB: goes on there
    part.parent.mkdir(parents=True)
    with open(source, 'rb') as f, open(part, 'wb') as g:
        for _ in range(4400):
            g.write(f.read(1 << 20))
    env.offers[1] = (size, 0)
    assert env.run() == 1, env.log
    assert env.out[1] == f'get /api/updates/files/1 {4400 << 20}'
    assert (env.data / 'music/big.wav').stat().st_size == 4500 << 20
    assert (env.data / 'override/movies/one.vp6').stat().st_size == 900 << 20
    assert not part.exists()
    env.offers = {}
    assert env.run() == 1 and env.tree() == {}
