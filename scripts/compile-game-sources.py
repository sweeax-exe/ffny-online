#!/usr/bin/env python3
"""Compile every game-side source file without the dump: hooks, patches, main.c, recomp_manual.c.

CI builds the runtime libraries only (the lifted code needs the player's dump), so the files in
src/ that become part of the game executable were never compiled there; a compiler difference
(MSVC on Windows) would first show on a player's machine, in Setup. This configures the real game
target with two stand-ins in src/recomp/gen -- the toolkit's own `templates/runtime/recomp_types.h`
(identical to what the lift writes) and an empty `recomp_dispatch.c` -- and compiles, without
linking, every object of the game target that does not come from src/recomp/gen. No game code
is involved.

    python scripts/compile-game-sources.py              # build/ci-game-sources
    python scripts/compile-game-sources.py --keep       # leave the stand-ins in place
    python scripts/compile-game-sources.py --link -D DEFJAM_ONLINE_POSIX=OFF      # as the Mac setup builds it

--link (GCC and Clang) also links the game, with empty stand-ins for the lifted functions: a function that only
one system's build has shows there and not on a player's computer (the first Mac setup, 2026-12-28).

Refuses to run where lifted code is present (src/recomp/gen/recomp_0000.c): use a clean checkout.
"""
import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
GEN = REPO / 'src' / 'recomp' / 'gen'
TEMPLATE = REPO / 'tools' / 'xboxrecomp' / 'templates' / 'runtime' / 'recomp_types.h'
STANDINS = {'recomp_types.h': None, 'recomp_dispatch.c': '/* Stand-in for scripts/compile-game-sources.py: no game code. */\n'}


LINK_NAMES = ('recomp_lookup', 'recomp_dispatch_init', 'recomp_dispatch_flat_bytes', 'recomp_get_count', 'xbe_entry_point')


def link_standins(src):
    """C text with an empty weak function for every lifted function the sources name: a real one in src/ wins."""
    names = set(LINK_NAMES)
    for path in sorted(Path(src).rglob('*')):
        if path.suffix in ('.c', '.cpp', '.h', '.inc') and 'gen' not in path.relative_to(src).parts:
            text = path.read_text(encoding='utf-8', errors='replace')
            names.update(re.findall(r'\bsub_[0-9A-F]{8}(?:_[0-9a-z]+)?\b', text))
            names.update('sub_' + a for a in re.findall(r'\bX\(([0-9A-F]{8})\)', text))     # a list for a sub_##a macro
    return ('/* Stand-ins for scripts/compile-game-sources.py --link: no game code. */\n' +
            ''.join('__attribute__((weak)) void %s(void) {}\n' % n for n in sorted(names)))


def game_objects(build):
    """Object files of the game target that are not lifted code, from Ninja's target list."""
    out = subprocess.run(['ninja', '-C', str(build), '-t', 'targets', 'all'], capture_output=True, text=True,
                         check=True).stdout
    objects = []
    for line in out.splitlines():
        target = line.split(':', 1)[0].strip()
        if '.dir/src/' in target and '/recomp/gen/' not in target and target.endswith(('.obj', '.o')):
            objects.append(target)
    return objects


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--build', default=str(REPO / 'build' / 'ci-game-sources'))
    ap.add_argument('--keep', action='store_true', help='leave the stand-ins in src/recomp/gen')
    ap.add_argument('--link', action='store_true', help='link the game too, with empty stand-ins for the lifted code')
    ap.add_argument('-D', dest='define', action='append', default=[], metavar='NAME=VALUE', help='a CMake option')
    a = ap.parse_args(argv)
    if (GEN / 'recomp_0000.c').exists():
        sys.exit('lifted code is present in src/recomp/gen; run this in a clean checkout')
    GEN.mkdir(parents=True, exist_ok=True)
    made = []
    for name, text in STANDINS.items():
        path = GEN / name
        if path.exists():
            continue
        if text is None:
            shutil.copyfile(TEMPLATE, path)
        else:
            path.write_text(link_standins(REPO / 'src') if a.link else text, encoding='utf-8')
        made.append(path)
    try:
        build = Path(a.build)
        subprocess.run(['cmake', '-S', str(REPO), '-B', str(build), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
                        '-DDEFJAM_BUILD_GAME=ON', *('-D' + d for d in a.define)], check=True)
        objects = game_objects(build)
        if not objects:
            sys.exit('the game target has no objects: did the configure keep DEFJAM_BUILD_GAME on?')
        print('compiling %d game-side source files' % len(objects), flush=True)
        r = subprocess.run(['ninja', '-C', str(build), '-k', '0'] + objects)
        if a.link and r.returncode == 0:
            print('linking the game with stand-ins', flush=True)
            r = subprocess.run(['ninja', '-C', str(build), 'defjam_recomp'])
        return r.returncode
    finally:
        if not a.keep:
            for path in made:
                path.unlink()


if __name__ == '__main__':
    sys.exit(main())
