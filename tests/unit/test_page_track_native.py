"""The save states' write tracking (src/hooks/page_track.c) without the game, on Linux and macOS: real read-only pages,
real faults, two threads (tests/page_track/test_main.c). Apple Silicon protects memory 16 KB at a time while the save
states are made of 4 KB pages; the macos-latest job of ci.yml runs this with that machine's own pages and fault codes.
On a host with 4 KB pages the larger groups are played as well."""
import mmap
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
HOOKS = ROOT / 'src/hooks'


@pytest.fixture(scope='module')
def exe(tmp_path_factory):
    cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
    if sys.platform == 'win32' or not cc:
        pytest.skip('a test of the signal handler: Linux and macOS with a C compiler')
    out = tmp_path_factory.mktemp('page_track') / 'page_track'
    built = subprocess.run([cc, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(HOOKS),
                            str(ROOT / 'tests/page_track/test_main.c'), str(HOOKS / 'page_track.c'), '-lpthread', '-o', str(out)],
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stdout + built.stderr
    return out


@pytest.mark.parametrize('page', [0, 16384, 65536])
def test_what_is_saved_and_what_is_left_alone(exe, page):
    if page and page <= mmap.PAGESIZE:
        pytest.skip('the host already protects that much at a time')
    run = subprocess.run([str(exe), str(page)], capture_output=True, text=True, timeout=120)
    print(run.stdout)
    assert run.returncode == 0, run.stdout + run.stderr
    assert f'groups of {max(page, mmap.PAGESIZE) // 4096}\n' in run.stdout
    assert 'OK, ' in run.stdout


def test_ci_runs_it_on_a_mac():
    text = (ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
    job = text[text.index('os: [ubuntu-latest, macos-latest]'):]
    assert 'tests/unit/test_page_track_native.py' in job[:job.index('native-fixtures:')]
