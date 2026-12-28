"""The online screens name a texture with OS_TEX only.

On Linux a picture is Dear ImGui's own texture (ImTextureData) and its handle is not a pointer: a
direct (ImTextureID)(intptr_t)srv compiles there and hands the driver a pointer as a descriptor set.
"""
import re
from pathlib import Path

HOOKS = Path(__file__).resolve().parents[2] / 'src' / 'hooks'


def test_no_direct_texture_casts_in_the_online_screens():
    bad = []
    for path in sorted(HOOKS.iterdir()):
        if path.suffix not in ('.inc', '.cpp') or path.name.startswith('pc_launcher'):
            continue            # the launcher is Windows only
        for number, line in enumerate(path.read_text(encoding='utf-8', errors='replace').splitlines(), 1):
            if re.search(r'\(ImTextureID\)\s*\(intptr_t\)', line) and '#define OS_TEX' not in line:
                bad.append('%s:%d' % (path.name, number))
    assert not bad, bad


def test_the_linux_reference_keeps_the_texture_data():
    text = (HOOKS / 'online_screen.cpp').read_text(encoding='utf-8', errors='replace')
    assert '#define OS_TEX(srv) ((srv)->td->GetTexRef())' in text
