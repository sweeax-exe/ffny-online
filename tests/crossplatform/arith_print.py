#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""Whether this computer's arithmetic is the one the fights are played with.

    python tests/crossplatform/arith_print.py [--cc COMPILER] [--write]

Builds src/detmath/arith_print.c (the operations the lifted game is made of, over fixed inputs) with the game's own
compiler options and compares one hash a class with tests/crossplatform/arith_print.txt, which Windows and Linux on
x86-64 print. No game and no dump. A class that differs stops with exit code 1, except the "nan-" ones: the bits of a NaN
follow the processor (docs/research/arm64-arithmetic.md), and they are only named. --write makes the file anew (x86-64 only).
"""
import argparse
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KNOWN = Path(__file__).with_name('arith_print.txt')
SOURCES = [ROOT / 'tests/crossplatform/arith_print_main.c', ROOT / 'src/detmath/arith_print.c', ROOT / 'src/detmath/detmath.c',
           ROOT / 'src/detmath/detmath_select.c']
INCLUDES = [ROOT / 'tools/xboxrecomp/templates/runtime', ROOT / 'src/detmath', ROOT / 'src']
# CMakeLists.txt gives the game target these (GCC and Clang) and /fp:precise (MSVC's default).
UNIX_OPTIONS = ['-fno-strict-aliasing', '-fwrapv', '-ffp-contract=off']


def command(cc, out, level='2'):
    if Path(cc).stem.lower() in ('cl', 'clang-cl'):
        return [cc, '/nologo', '/O' + level, '/fp:precise', '/std:c11', '/DARITH_PRINT_TEMPLATE', '/D_CRT_SECURE_NO_WARNINGS',
                *('/I' + str(i) for i in INCLUDES), *map(str, SOURCES), '/Fe:' + str(out), '/Fo:' + str(out.parent) + '\\']
    return [cc, '-O' + level, '-std=gnu11', '-w', '-DARITH_PRINT_TEMPLATE', *UNIX_OPTIONS, *('-I' + str(i) for i in INCLUDES),
            *map(str, SOURCES), '-o', str(out), '-lm']


def fingerprint(cc, level='2', extra=()):
    with tempfile.TemporaryDirectory(prefix='arith-print-') as folder:
        out = Path(folder) / ('arith_print.exe' if sys.platform == 'win32' else 'arith_print')
        subprocess.run([*command(cc, out, level), *extra], check=True, cwd=folder, stdout=subprocess.DEVNULL)
        text = subprocess.run([str(out)], check=True, capture_output=True, text=True).stdout
    return parse(text)


def parse(text):
    return dict(line.split() for line in text.splitlines() if line and not line.startswith('#'))


def differences(mine, known):
    """(classes that must be the same and are not, the NaN ones that differ)"""
    names = [n for n in {**known, **mine} if mine.get(n) != known.get(n)]
    return [n for n in names if not n.startswith('nan-')], [n for n in names if n.startswith('nan-')]


def default_cc():
    for name in (('cl',) if sys.platform == 'win32' else ('cc', 'clang', 'gcc')):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit('no C compiler on PATH')


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--cc')
    p.add_argument('--write', action='store_true')
    a = p.parse_args(argv)
    mine = fingerprint(a.cc or default_cc())
    if a.write:
        if platform.machine().lower() not in ('amd64', 'x86_64'):
            sys.exit('the known values are x86-64\'s')
        KNOWN.write_text('# tests/crossplatform/arith_print.py: what x86-64 prints\n' +
                         ''.join('%s %s\n' % i for i in mine.items()), encoding='ascii', newline='\n')
    bad, nan = differences(mine, parse(KNOWN.read_text(encoding='ascii')))
    for name, value in mine.items():
        print('%-14s %s%s' % (name, value, '  DIFFERENT' if name in bad else '  (its own NaN bits)' if name in nan else ''))
    print('%s %s: %s' % (platform.system(), platform.machine(), 'DIFFERENT in ' + ', '.join(bad) if bad else 'the same arithmetic'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
