"""PlayStation symbols in the game's own menus (src/hooks/button_glyphs.c): what is recognised, what is drawn.

The C file is compiled on its own; the renderer's side is a stub that keeps the filter. No game file is needed: the
recognised pictures are known by hash only, so a test picture's hash is put in place of one in a copy of the source.
With the player's dump present (DEFJAM_DATA) the table is also checked against the game's own archives.
"""
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'src/hooks/button_glyphs.c'
SYMBOLS = ['CROSS', 'CIRCLE', 'SQUARE', 'TRIANGLE', 'R2', 'L2']
STYLES = ['DARK', 'LIGHT', 'SMALL', 'GYM', 'HUD', 'PAUSE', 'KEY', 'KEY_LIT', 'TURN', 'TURN_LIT']
P8, DXT3, DXT5 = 0x0B, 0x0E, 0x0F

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "button_glyphs.h"
#include "nv2a/nv2a_pgraph_d3d11.h"
static nv2a_texture_filter_fn s_filter;
void nv2a_set_texture_filter(nv2a_texture_filter_fn f) { s_filter = f; }
static unsigned char s_data[4096];
static uint32_t s_game[4096], s_out[256 * 256];
static void load(const char *path)
{
    FILE *f = fopen(path, "rb");
    memset(s_data, 0, sizeof s_data);
    if (f) { if (fread(s_data, 1, sizeof s_data, f)) {} fclose(f); }
}
static void save(const char *path, const uint32_t *p, int n)
{
    FILE *f = fopen(path, "wb");
    fwrite(p, 4, (size_t)n, f);
    fclose(f);
}
int main(int argc, char **argv)
{
    if (!strcmp(argv[1], "identify")) {             /* identify <format> <width> <height> <file>... */
        int i;
        for (i = 5; i < argc; i++) {
            load(argv[i]);
            printf("%d\n", button_glyphs_identify((uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]), (uint32_t)atoi(argv[4]), s_data));
        }
    } else if (!strcmp(argv[1], "draw")) {          /* draw <size per 32 texels> <64x64 DXT5 file> <out prefix> */
        int id, z = atoi(argv[2]);
        char name[512];
        load(argv[3]);
        button_glyphs_decode(0x0F, s_data, s_game);
        sprintf(name, "%sgame", argv[4]);
        save(name, s_game, 4096);
        for (id = 0; id < GLYPH_IDS; id++) {
            int size = button_glyphs_texels(id) / 32 * z;
            button_glyphs_draw(id, size, s_game, s_out);
            sprintf(name, "%s%d", argv[4], id);
            save(name, s_out, size * size);
        }
    } else if (!strcmp(argv[1], "sizes")) {
        printf("%d %d %d %d\n", button_glyphs_size(720, 0), button_glyphs_size(2160, 0), button_glyphs_size(1080, 1),
               button_glyphs_size(2160, 1));
    } else if (!strcmp(argv[1], "filter")) {        /* filter <format> <file>: the switch, the key, the size */
        Nv2aHostTexture t;
        uint32_t f = (uint32_t)atoi(argv[2]), k32;
        const uint32_t *p;
        int on;
        button_glyphs_install();
        load(argv[3]);
        printf("off %d\n", s_filter(f, 32, 32, s_data, &t));
        button_glyphs_set(1, 32);
        on = s_filter(f, 32, 32, s_data, &t);
        printf("on %d %u %u\n", on, t.width, t.height);
        k32 = t.key; p = t.argb;
        printf("again %d\n", s_filter(f, 32, 32, s_data, &t) && t.key == k32 && t.argb == p);
        button_glyphs_set(1, 128);
        on = s_filter(f, 32, 32, s_data, &t);
        printf("large %d %u %d\n", on, t.width, t.key != k32);
        printf("other %d\n", s_filter(f, 64, 64, s_data, &t));
        button_glyphs_set(0, 128);
        printf("off %d\n", s_filter(f, 32, 32, s_data, &t));
    }
    return 0;
}
'''


def glyph_id(style, symbol):
    return STYLES.index(style) * len(SYMBOLS) + SYMBOLS.index(symbol)


def picture_hash(data):
    h = 0xcbf29ce484222325
    for (w,) in struct.iter_unpack('<Q', data):
        h = (h ^ w) * 0x100000001b3 % 2 ** 64
        h ^= h >> 32
    return h


def known():
    """The source's table: (hash, format, id)."""
    rows = re.findall(r'\{ 0x([0-9a-f]{16})ull, FMT_(\w+), +GLYPH_ID\(GLYPH_(\w+), +GLYPH_(\w+)\) \}', SOURCE.read_text(encoding='utf-8'))
    return [(int(h, 16), {'P8': P8, 'DXT3': DXT3, 'DXT5': DXT5}[f], glyph_id(st, sy)) for h, f, st, sy in rows]


TEST_PICTURE = bytes((i * 7 + i // 32) % 251 for i in range(1024))


@pytest.fixture(scope='module')
def tool(tmp_path_factory):
    if not (ROOT / 'tools/xboxrecomp/src/nv2a/nv2a_pgraph_d3d11.h').is_file():
        pytest.skip('needs the initialized toolkit submodule')
    compiler = shutil.which('cl') if os.name == 'nt' else shutil.which('cc')
    if not compiler:
        pytest.skip('needs a C compiler')
    folder = tmp_path_factory.mktemp('button-glyphs')
    (folder / 'driver.c').write_text(DRIVER)
    # the first row (the dark A) answers to the test picture
    text = SOURCE.read_text(encoding='utf-8')
    first = '0x%016xull' % known()[0][0]
    assert text.count(first) == 1
    text = text.replace(first, '0x%016xull' % picture_hash(TEST_PICTURE))
    text = text.replace('"../../tools/xboxrecomp/src/nv2a/nv2a_pgraph_d3d11.h"', '"nv2a/nv2a_pgraph_d3d11.h"')
    (folder / 'glyphs.c').write_text(text, encoding='utf-8')
    exe = folder / ('glyphs.exe' if os.name == 'nt' else 'glyphs')
    includes = [ROOT / 'src/hooks', ROOT / 'tools/xboxrecomp/src']
    if os.name == 'nt':
        cmd = [compiler, '/nologo', '/O2', '/TC', '/D_CRT_SECURE_NO_WARNINGS', *['/I' + str(p) for p in includes],
               'driver.c', 'glyphs.c', '/Fe:' + str(exe)]
    else:
        cmd = [compiler, '-O2', *['-I' + str(p) for p in includes], 'driver.c', 'glyphs.c', '-o', str(exe), '-lm']
    result = subprocess.run(cmd, cwd=folder, capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
    return exe


def run(tool, *args):
    result = subprocess.run([str(tool), *map(str, args)], capture_output=True, text=True, timeout=60)
    assert result.returncode == 0, result.stdout + result.stderr
    return result.stdout.split('\n')[:-1]


def test_table():
    rows = known()
    assert len(rows) == SOURCE.read_text(encoding='utf-8').count('GLYPH_ID(GLYPH_')
    assert len({h for h, _, _ in rows}) == len(rows)
    ids = {i for _, _, i in rows}
    for style in ('DARK', 'LIGHT', 'GYM', 'HUD', 'PAUSE'):          # A, B, X and Y each
        assert {glyph_id(style, s) for s in SYMBOLS[:4]} <= ids
    for style in ('HUD', 'KEY', 'KEY_LIT', 'TURN', 'TURN_LIT'):     # both triggers
        assert {glyph_id(style, s) for s in SYMBOLS[4:]} <= ids


def test_identify(tool, tmp_path):
    good, bad = tmp_path / 'good', tmp_path / 'bad'
    good.write_bytes(TEST_PICTURE)
    bad.write_bytes(TEST_PICTURE[:-1] + b'\0')
    assert run(tool, 'identify', DXT5, 32, 32, good, bad, tmp_path / 'missing') == [str(glyph_id('DARK', 'CROSS')), '-1', '-1']
    assert run(tool, 'identify', DXT3, 32, 32, good) == ['-1']      # the same bytes in another format
    assert run(tool, 'identify', 0x06, 32, 32, good) == ['-1']
    for size in ((64, 64), (64, 32), (32, 64), (16, 16)):
        assert run(tool, 'identify', DXT5, *size, good) == ['-1']


def test_filter_switches_live(tool, tmp_path):
    good = tmp_path / 'good'
    good.write_bytes(TEST_PICTURE)
    assert run(tool, 'filter', DXT5, good) == ['off 0', 'on 1 32 32', 'again 1', 'large 1 128 1', 'other 0', 'off 0']


def test_sizes(tool):
    assert run(tool, 'sizes') == ['32 32 64 128']       # as soft as the game's without a pack, sharp with one


def pixels(image):
    return struct.iter_unpack('4B', image.tobytes())


def dxt5_block(alpha0, alpha1, alpha_bits, c0, c1, bits):
    return struct.pack('<BB6sHHI', alpha0, alpha1, alpha_bits.to_bytes(6, 'little'), c0, c1, bits)


@pytest.mark.parametrize('scale', [32, 128])
def test_drawn_symbols(tool, tmp_path, scale):
    Image = pytest.importorskip('PIL.Image')
    # the arrows' "game picture": opaque grey everywhere but the last 24 columns
    solid, clear = dxt5_block(255, 255, 0, 0x8410, 0x8410, 0), dxt5_block(0, 0, 0, 0, 0, 0)
    game = tmp_path / 'game.dxt'
    game.write_bytes(b''.join(solid if x < 10 else clear for _ in range(16) for x in range(16)))
    run(tool, 'draw', scale, game, str(tmp_path) + os.sep + 'g_')
    discs = {'DARK': (0, 21), 'LIGHT': (1, 21), 'SMALL': (0, 17), 'GYM': (0, 22), 'HUD': (3, 23), 'PAUSE': (1, 21)}
    k = scale // 32
    colours = {}
    for style in STYLES:
        for symbol in SYMBOLS:
            trigger = symbol in ('R2', 'L2')
            if trigger == (style in discs and style != 'HUD'):
                continue
            texels = 64 if style.startswith('TURN') else 32
            size = texels * k
            image = Image.frombytes('RGBA', (size, size), (tmp_path / ('g_%d' % glyph_id(style, symbol))).read_bytes(), 'raw', 'BGRA')
            box = image.getchannel('A').point(lambda v: 255 if v > 40 else 0).getbbox()
            if style in discs and not trigger:
                want = discs[style]
                for got, edge in zip(box, (want[0], want[0], want[1], want[1])):      # where the game's disc is
                    assert abs(got - edge * k) <= k, (style, symbol, box)
                bright = [p for p in pixels(image) if p[3] == 255 and max(p[:3]) - min(p[:3]) > 25 and max(p[:3]) > 150]
                assert bright
                colours[symbol] = max(bright, key=lambda p: max(p[:3]) - min(p[:3]))
            elif texels == 32:
                assert box[2] - box[0] >= 18 * k and box[2] <= 24 * k and box[3] <= 24 * k, (style, symbol, box)
            else:
                assert box[:2] == (0, 0) and abs(box[2] - 40 * k) <= 1 and box[3] == size   # the arrow keeps its outline
                x = (10 if symbol == 'R2' else 28) * k
                white = [p for p in pixels(image.crop((x - 8 * k, 22 * k, x + 8 * k, 38 * k))) if min(p[:3]) > 230]
                assert white
                for x in (2, 36):                                   # and its colour, away from the key
                    assert all(abs(a - b) <= 1 for a, b in zip(image.getpixel((x * k, 5 * k)), (132, 130, 132, 255)))
    assert colours['CROSS'][2] > colours['CROSS'][0]            # blue
    assert colours['CIRCLE'][0] > colours['CIRCLE'][1]          # red
    assert colours['SQUARE'][0] > colours['SQUARE'][1]          # pink
    assert colours['TRIANGLE'][1] > colours['TRIANGLE'][0]      # green


def test_no_simulation_reads():
    """Visual only: the file touches no guest memory and nothing of the netplay state."""
    text = SOURCE.read_text(encoding='utf-8')
    for name in ('MEM32', 'MEM8', 'g_xbox_mem_offset', 'recomp_types.h', 'netplay'):
        assert name not in text


def test_against_the_dump():
    """Every row is a picture of the game, in the format and size the table says."""
    pytest.importorskip('PIL')
    data = Path(os.environ.get('DEFJAM_DATA', '')) / 'extracted'
    if not os.environ.get('DEFJAM_DATA') or not (data / 'screens/screens.viv').is_file():
        pytest.skip('needs the game files')
    sys.path.insert(0, str(ROOT / 'scripts'))
    import hd_assets
    import refpack

    def unpack(b):
        try:
            return hd_assets.unpack_refpack(b)
        except Exception:
            return b

    found = {}
    wanted = {'misc.viv': ('hudtutor.xsh', 'hudtutrf.xsh', 'popups.xsh', 'pause.xsh'),
              'screens.viv': tuple('screens/%s.big' % n for n in (
                  'beloader', 'battle/rules', 'battle/rematch', 'battle/rewardun', 'story/sketch', 'story/gym',
                  'story/trophies', 'story/clothing', 'story/barber'))}
    for viv, names in wanted.items():
        raw = (data / ('assets' if viv == 'misc.viv' else 'screens') / viv).read_bytes()
        for name, offset, size in refpack.big_entries(raw):
            if name.lower() not in names:
                continue
            block = unpack(raw[offset:offset + size])
            images = [block] if name.lower().endswith('.xsh') else [
                unpack(b) for n, b in dict(hd_assets.archive_entries(block)).items() if n.lower().endswith('.xsh')]
            for xsh in images:
                for record, image in hd_assets.shpx_images(xsh):
                    if image and image.size in ((32, 32), (64, 64)) and record['nv2a_format'] in (P8, DXT3, DXT5):
                        start = record['offset'] + 16
                        h = picture_hash(xsh[start:start + image.size[0] * image.size[1]])
                        found[h] = (record['nv2a_format'], image.size[0])
    for h, fmt, i in known():
        assert found.get(h) == (fmt, 64 if i >= glyph_id('TURN', 'CROSS') else 32), '%016x' % h
