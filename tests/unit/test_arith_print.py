"""The arithmetic of a fight is the same on this computer as on the others (src/detmath/arith_print.c,
tests/crossplatform/arith_print.py). Also that the check would notice: a build that joins a multiplication and an addition
into one rounding, which arm64 compilers do when nobody forbids it, gives another fingerprint."""
import platform
import shutil
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/crossplatform'))
import arith_print  # noqa: E402

CC = shutil.which('cl') if sys.platform == 'win32' else shutil.which('clang') or shutil.which('cc')
TOOLKIT = ROOT / 'tools/xboxrecomp/CMakeLists.txt'          # not there where CI only runs the script tests
needs_cc = pytest.mark.skipif(not CC or not TOOLKIT.is_file(), reason='needs a C compiler and the toolkit submodule')
KNOWN = arith_print.parse((ROOT / 'tests/crossplatform/arith_print.txt').read_text(encoding='utf-8'))


@needs_cc
def test_this_computer_calculates_as_the_others():
    wrong, _nan = arith_print.differences(arith_print.fingerprint(CC), KNOWN)
    assert not wrong


@needs_cc
def test_the_compiler_settings_do_not_change_it():
    level = 'd' if sys.platform == 'win32' else '0'
    wrong, _nan = arith_print.differences(arith_print.fingerprint(CC, level), KNOWN)
    assert not wrong


@needs_cc
@pytest.mark.skipif(sys.platform == 'win32', reason='needs GCC or Clang')
def test_a_joined_multiply_and_add_is_noticed():
    extra = ['-ffp-contract=fast'] + (['-mfma'] if platform.machine().lower() in ('x86_64', 'amd64') else [])
    wrong, _nan = arith_print.differences(arith_print.fingerprint(CC, extra=extra), KNOWN)
    assert 'multiply-add' in wrong


def test_a_difference_stops_and_a_nan_is_only_named():
    assert arith_print.differences({**KNOWN, 'float': 'x', 'nan-made': 'y'}, KNOWN) == (['float'], ['nan-made'])
    assert arith_print.differences({}, KNOWN)[0]            # a program that printed nothing is no pass
