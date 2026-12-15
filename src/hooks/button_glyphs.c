/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* PlayStation symbols in the game's own menus, shops, gym, pause menu, tutorial and help cards. VISUAL ONLY.
 *
 * The game draws its Xbox buttons from some fifty small pictures, the same bytes in every archive that
 * has them (screens.viv: the menus, shops and Story screens; misc.viv: hudTutor, popups and pause.xsh).
 * With ui.button_icons on PlayStation (pc_ui_button_icons) the push-buffer executor gets our picture when
 * it binds one of them (nv2a_set_texture_filter, tools/xboxrecomp nv2a_pb_exec.c); it is recognised by a
 * hash of its bytes.
 *
 * Why here and not in the game: the front end has a platform switch of its own (g_console, gPlatform) with
 * the PlayStation 2 symbols behind it, but the same value picks PlayStation 2 menus (COPY ID / ERASE ID),
 * memory card texts and artwork, and the Xbox page header has no such frames. Nothing here writes guest
 * memory or anything the simulation, the rollback or the checksums read, so two players with different
 * icons stay in step, and a change of the setting or of the pad shows in the next frame.
 *
 * The symbols are drawn below (no picture is shipped or read from a file): cross for A, circle for B, square for X, triangle for
 * Y, R2 and L2 for the triggers (the game's R and L are the pad's triggers, pc_input.c), on the same spot and
 * as large as the symbol they stand for. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "button_glyphs.h"
#include "../../tools/xboxrecomp/src/nv2a/nv2a_pgraph_d3d11.h"

#define FMT_P8    0x0Bu         /* palettised, swizzled: the tutorial and the help cards */
#define FMT_DXT3  0x0Eu         /* pause.xsh and a few menus */
#define FMT_DXT5  0x0Fu         /* most menus */
#define KEY_BASE  0xFF5B0000u   /* above every guest texture address */

static const struct { uint64_t hash; uint8_t format, id; } k_known[] = {
    { 0x79c164c18f4fab26ull, FMT_DXT5, GLYPH_ID(GLYPH_DARK,  GLYPH_CROSS) },      /* A */
    { 0x04e76b19d7f85f52ull, FMT_DXT5, GLYPH_ID(GLYPH_DARK,  GLYPH_CIRCLE) },     /* B */
    { 0x5cf44a0d6bfe53ebull, FMT_DXT5, GLYPH_ID(GLYPH_DARK,  GLYPH_SQUARE) },     /* X */
    { 0x7f8649441e8d8a7cull, FMT_DXT5, GLYPH_ID(GLYPH_DARK,  GLYPH_TRIANGLE) },   /* Y */
    { 0x533e96f84f4194beull, FMT_DXT5, GLYPH_ID(GLYPH_LIGHT, GLYPH_CROSS) },
    { 0xaefd4787f30f4e90ull, FMT_DXT5, GLYPH_ID(GLYPH_LIGHT, GLYPH_CIRCLE) },
    { 0xfcf0de8efb607527ull, FMT_DXT5, GLYPH_ID(GLYPH_LIGHT, GLYPH_SQUARE) },
    { 0x8aaa52c4e53c8f0dull, FMT_DXT5, GLYPH_ID(GLYPH_LIGHT, GLYPH_TRIANGLE) },
    { 0x810b64fc2795313cull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_CROSS) },
    { 0x36baa1dfc6719027ull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_CIRCLE) },
    { 0x19adc4aef18cc399ull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_SQUARE) },
    { 0x7ad93134a7ad869full, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_TRIANGLE) },
    { 0x40dd7dd29fbb4e55ull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_R2) },         /* Bloc, R */
    { 0x3e24804d6def79fdull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_L2) },         /* Hard, L */
    { 0xfd0dfcab6bb7c3f4ull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_R2) },         /* French: D */
    { 0xebc56cf81e51bc7aull, FMT_P8,   GLYPH_ID(GLYPH_HUD,   GLYPH_L2) },         /* French: G */
    { 0x249ab9ff29abc4dbull, FMT_DXT3, GLYPH_ID(GLYPH_SMALL, GLYPH_CROSS) },      /* rules, msgCentr */
    { 0x4840ad05faa6e7edull, FMT_DXT5, GLYPH_ID(GLYPH_SMALL, GLYPH_CROSS) },      /* rematch, charDec, Sketch */
    { 0x59ff16c1a76c167cull, FMT_DXT5, GLYPH_ID(GLYPH_SMALL, GLYPH_SQUARE) },      /* Sketch */
    { 0x1dbbadd27fd55dc1ull, FMT_DXT3, GLYPH_ID(GLYPH_LIGHT, GLYPH_CROSS) },      /* rewardun, chooseOp */
    { 0x89234761aea1c8c5ull, FMT_DXT5, GLYPH_ID(GLYPH_GYM, GLYPH_CROSS) },      /* gym, tattoo */
    { 0xf3d72621489a5d69ull, FMT_DXT5, GLYPH_ID(GLYPH_GYM, GLYPH_CIRCLE) },
    { 0x30a41cf269c3f78cull, FMT_DXT5, GLYPH_ID(GLYPH_GYM, GLYPH_SQUARE) },
    { 0x3a87f01e5ea2b99full, FMT_DXT5, GLYPH_ID(GLYPH_GYM, GLYPH_TRIANGLE) },
    { 0x51704f554862aa81ull, FMT_DXT3, GLYPH_ID(GLYPH_PAUSE, GLYPH_CROSS) },
    { 0xe1d4f2d72b9da301ull, FMT_DXT3, GLYPH_ID(GLYPH_PAUSE, GLYPH_CIRCLE) },
    { 0xdb61cbfb907f518full, FMT_DXT3, GLYPH_ID(GLYPH_PAUSE, GLYPH_SQUARE) },
    { 0xac5c2a0ad481b8f4ull, FMT_DXT3, GLYPH_ID(GLYPH_PAUSE, GLYPH_TRIANGLE) },
    { 0x97d5d079dd3244f8ull, FMT_DXT5, GLYPH_ID(GLYPH_KEY, GLYPH_L2) },      /* trophies, L */
    { 0x51012527e35f98ddull, FMT_DXT5, GLYPH_ID(GLYPH_KEY_LIT, GLYPH_L2) },
    { 0xb06cc0c1ededef10ull, FMT_DXT5, GLYPH_ID(GLYPH_KEY, GLYPH_R2) },      /* R */
    { 0x73cd3e6076c26752ull, FMT_DXT5, GLYPH_ID(GLYPH_KEY_LIT, GLYPH_R2) },
    { 0xae67af4859c50bfdull, FMT_DXT5, GLYPH_ID(GLYPH_KEY, GLYPH_L2) },      /* French: G */
    { 0x8475b13df288b6e9ull, FMT_DXT5, GLYPH_ID(GLYPH_KEY_LIT, GLYPH_L2) },
    { 0x990e93fd770d83c4ull, FMT_DXT5, GLYPH_ID(GLYPH_KEY, GLYPH_R2) },      /* French: D */
    { 0x1da7e58e8f9b90aeull, FMT_DXT5, GLYPH_ID(GLYPH_KEY_LIT, GLYPH_R2) },
    { 0x912313c61ddd0c3full, FMT_DXT5, GLYPH_ID(GLYPH_TURN, GLYPH_L2) },      /* clothing, tattoo, wardrobe: L */
    { 0x99271914d3f2f475ull, FMT_DXT5, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_L2) },
    { 0xb1866ed9d7c534aeull, FMT_DXT5, GLYPH_ID(GLYPH_TURN, GLYPH_L2) },      /* French: G */
    { 0xd46d31f6fc94a618ull, FMT_DXT5, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_L2) },
    { 0x2cfa0082d702a532ull, FMT_DXT5, GLYPH_ID(GLYPH_TURN, GLYPH_R2) },      /* R */
    { 0x43dcac6ded1816f8ull, FMT_DXT5, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_R2) },
    { 0x71e7c5a3aee0c5d9ull, FMT_DXT5, GLYPH_ID(GLYPH_TURN, GLYPH_R2) },      /* French: D */
    { 0x40994b8116b8ba11ull, FMT_DXT5, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_R2) },
    { 0x330d76b9f9ec06deull, FMT_DXT3, GLYPH_ID(GLYPH_TURN, GLYPH_L2) },      /* barber, jeweller: L */
    { 0x35eeb798243b85c3ull, FMT_DXT3, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_L2) },
    { 0x735c44e3493648b6ull, FMT_DXT3, GLYPH_ID(GLYPH_TURN, GLYPH_L2) },      /* French: G */
    { 0x68e672284cb2bf5eull, FMT_DXT3, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_L2) },
    { 0xefeef152bea86356ull, FMT_DXT3, GLYPH_ID(GLYPH_TURN, GLYPH_R2) },      /* R */
    { 0x19134f7b5ec91a09ull, FMT_DXT3, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_R2) },
    { 0x427ea168014c28ddull, FMT_DXT3, GLYPH_ID(GLYPH_TURN, GLYPH_R2) },      /* French: D */
    { 0x8f8dc6806f8dfc74ull, FMT_DXT3, GLYPH_ID(GLYPH_TURN_LIT, GLYPH_R2) },
};

int button_glyphs_texels(int id) { return id / GLYPH_SYMBOLS >= GLYPH_TURN ? 64 : 32; }

int button_glyphs_identify(uint32_t format, uint32_t width, uint32_t height, const void *data)
{
    uint64_t h = 0xcbf29ce484222325ull, w;
    unsigned i;
    if ((width != 32 && width != 64) || height != width || (format != FMT_DXT5 && format != FMT_DXT3 && format != FMT_P8) || !data) return -1;
    for (i = 0; i < width * height; i += 8) {   /* a byte a texel in all three formats */
        memcpy(&w, (const uint8_t *)data + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 32;
    }
    for (i = 0; i < sizeof k_known / sizeof k_known[0]; i++)
        if (k_known[i].hash == h && k_known[i].format == format && button_glyphs_texels(k_known[i].id) == (int)width)
            return k_known[i].id;
    return -1;
}

/* ---- the drawing: signed distances in texels of the game's 32x32 picture, one output pixel of blur ---- */

typedef struct { float r, g, b, a; } Px;

static float cover(float d, float px) { float c = 0.5f - d / px; return c < 0 ? 0 : c > 1 ? 1 : c; }
static float len2(float x, float y) { return sqrtf(x * x + y * y); }

static float seg(float x, float y, float ax, float ay, float bx, float by)
{
    float dx = bx - ax, dy = by - ay, t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return len2(x - ax - t * dx, y - ay - t * dy);
}

static float rbox(float x, float y, float hx, float hy, float r)
{
    float qx = fabsf(x) - hx + r, qy = fabsf(y) - hy + r;
    float out = len2(qx > 0 ? qx : 0, qy > 0 ? qy : 0), in = qx > qy ? qx : qy;
    return out + (in < 0 ? in : 0) - r;
}

static void over(Px *p, float r, float g, float b, float a)
{
    float na = a + p->a * (1 - a);
    if (na > 0) {
        p->r = (r * a + p->r * p->a * (1 - a)) / na;
        p->g = (g * a + p->g * p->a * (1 - a)) / na;
        p->b = (b * a + p->b * p->a * (1 - a)) / na;
    }
    p->a = na;
}

/* The distance to a symbol's stroke, x and y from the disc's centre in units of the disc's radius. */
static float stroke(int symbol, float x, float y)
{
    float a, b;
    switch (symbol) {
    case GLYPH_CROSS:
        a = seg(x, y, -0.52f, -0.52f, 0.52f, 0.52f);
        b = seg(x, y, -0.52f, 0.52f, 0.52f, -0.52f);
        return (a < b ? a : b) - 0.095f;
    case GLYPH_CIRCLE:
        return fabsf(len2(x, y) - 0.585f) - 0.095f;
    case GLYPH_SQUARE:
        return fabsf(rbox(x, y, 0.51f, 0.51f, 0.04f)) - 0.095f;
    default:
        a = seg(x, y, 0.0f, -0.62f, 0.57f, 0.38f);
        b = seg(x, y, 0.57f, 0.38f, -0.57f, 0.38f);
        a = a < b ? a : b;
        b = seg(x, y, -0.57f, 0.38f, 0.0f, -0.62f);
        return (a < b ? a : b) - 0.09f;
    }
}

/* "R2" / "L2", in texels. */
static float trigger_letters(int symbol, float x, float y)
{
    static const float two[][2] = { { 13.6f, 10.0f }, { 13.9f, 8.9f }, { 14.8f, 8.1f }, { 16.0f, 7.9f }, { 17.2f, 8.2f },
                                    { 18.0f, 9.1f }, { 18.1f, 10.2f }, { 17.6f, 11.4f }, { 13.8f, 17.0f }, { 18.4f, 17.0f } };
    static const float r[][2] = { { 7.4f, 17.0f }, { 7.4f, 8.0f }, { 9.6f, 8.0f }, { 10.9f, 8.6f }, { 11.4f, 10.2f },
                                  { 10.9f, 11.8f }, { 9.6f, 12.4f }, { 7.4f, 12.4f } };
    float d = 99, e;
    unsigned i;
    for (i = 0; i + 1 < sizeof two / sizeof two[0]; i++) {
        e = seg(x, y, two[i][0], two[i][1], two[i + 1][0], two[i + 1][1]);
        if (e < d) d = e;
    }
    if (symbol == GLYPH_R2) {
        for (i = 0; i + 1 < sizeof r / sizeof r[0]; i++) {
            e = seg(x, y, r[i][0], r[i][1], r[i + 1][0], r[i + 1][1]);
            if (e < d) d = e;
        }
        e = seg(x, y, 9.5f, 12.4f, 11.6f, 17.0f);
    } else {
        e = seg(x, y, 7.6f, 8.0f, 7.6f, 17.0f);
        if (e < d) d = e;
        e = seg(x, y, 7.6f, 17.0f, 11.6f, 17.0f);
    }
    return (e < d ? e : d) - 0.85f;
}

void button_glyphs_decode(uint32_t format, const void *data, uint32_t *argb)
{
    const uint8_t *b = (const uint8_t *)data;
    int bx, by, i, k;
    for (by = 0; by < 64; by += 4)
        for (bx = 0; bx < 64; bx += 4, b += 16) {
            uint32_t c[4][3], a[8];
            uint64_t bits = 0;
            for (i = 7; i >= 0; i--) bits = bits << 8 | b[i];
            for (i = 0; i < 2; i++) {
                const uint32_t v = b[8 + 2 * i] | (uint32_t)b[9 + 2 * i] << 8;
                c[i][0] = (v >> 11) * 255 / 31; c[i][1] = (v >> 5 & 63) * 255 / 63; c[i][2] = (v & 31) * 255 / 31;
            }
            for (k = 0; k < 3; k++) {
                c[2][k] = (2 * c[0][k] + c[1][k]) / 3;
                c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
            }
            a[0] = b[0]; a[1] = b[1];
            for (i = 2; i < 8; i++)
                a[i] = a[0] > a[1] ? ((8 - i) * a[0] + (i - 1) * a[1]) / 7 :
                       i < 6 ? ((6 - i) * a[0] + (i - 1) * a[1]) / 5 : i == 6 ? 0 : 255;
            for (i = 0; i < 16; i++) {
                const uint32_t *rgb = c[b[12 + i / 4] >> (i % 4) * 2 & 3];
                const uint32_t alpha = format == FMT_DXT3 ? (uint32_t)(bits >> i * 4 & 15) * 17 : a[bits >> (16 + i * 3) & 7];
                argb[(by + i / 4) * 64 + bx + i % 4] = alpha << 24 | rgb[0] << 16 | rgb[1] << 8 | rgb[2];
            }
        }
}

/* The game's 64x64 picture at (x, y) texels, bilinear. */
static Px sample(const uint32_t *game, float x, float y)
{
    const int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f);
    const float fx = x - 0.5f - (float)x0, fy = y - 0.5f - (float)y0;
    Px p = { 0, 0, 0, 0 };
    int i;
    for (i = 0; i < 4; i++) {
        int sx = x0 + (i & 1), sy = y0 + (i >> 1);
        const float w = ((i & 1) ? fx : 1 - fx) * ((i >> 1) ? fy : 1 - fy);
        uint32_t v;
        float a;
        sx = sx < 0 ? 0 : sx > 63 ? 63 : sx;
        sy = sy < 0 ? 0 : sy > 63 ? 63 : sy;
        v = game[sy * 64 + sx];
        a = w * (float)(v >> 24) / 255.0f;
        p.r += a * (float)(v >> 16 & 255); p.g += a * (float)(v >> 8 & 255); p.b += a * (float)(v & 255);
        p.a += a;
    }
    if (p.a > 0) { p.r /= p.a; p.g /= p.a; p.b /= p.a; }
    return p;
}

void button_glyphs_draw(int id, int size, const uint32_t *game, uint32_t *argb)
{
    static const float colour[4][3] = { { 206, 211, 252 }, { 232, 122, 116 }, { 255, 170, 240 }, { 98, 196, 128 } };
    static const struct { float c, r; int light; } disc[GLYPH_STYLES] = {
        { 10.5f, 10.5f, 0 }, { 11.0f, 10.1f, 1 }, { 8.5f, 8.5f, 0 }, { 11.0f, 11.0f, 1 }, { 13.0f, 10.1f, 0 }, { 11.0f, 10.1f, 0 }
    };
    const int style = id / GLYPH_SYMBOLS, symbol = id % GLYPH_SYMBOLS;
    const float c = disc[style].c, R = disc[style].r, px = (float)button_glyphs_texels(id) / (float)size;
    int i, j;
    for (j = 0; j < size; j++)
        for (i = 0; i < size; i++) {
            const float x = ((float)i + 0.5f) * px, y = ((float)j + 0.5f) * px;
            Px p = { 0, 0, 0, 0 };
            if (style >= GLYPH_TURN) {              /* the arrow and the key's frame stay the game's */
                const float kx = symbol == GLYPH_R2 ? 10.6f : 28.2f, ky = 29.6f;
                const float d = rbox(x - kx, y - ky, 7.9f, 7.7f, 1.0f);
                p = sample(game, x, y);
                over(&p, 0, 0, 0, cover(d, px));
                over(&p, 110, 108, 114, 0.6f * cover(fabsf(d + 1.1f) - 0.5f, px) * (y < ky - 3 ? 1.0f : 0.0f));
                over(&p, 255, 255, 255, cover(trigger_letters(symbol, x - kx + 12.9f, y - ky + 12.2f), px));
            } else if (style >= GLYPH_KEY) {               /* the black key in its paper (or red) frame */
                const float d = rbox(x - 9.8f, y - 9.1f, 9.4f, 8.6f, 1.6f);
                if (style == GLYPH_KEY_LIT) over(&p, 190, 0, 0, cover(d, px));
                else over(&p, 189, 182, 170, cover(d, px));
                over(&p, 0, 0, 0, cover(d + 1.6f, px));
                over(&p, 110, 108, 114, 0.6f * cover(fabsf(d + 2.5f) - 0.5f, px) * (x + y < 18.0f ? 1.0f - (x + y) / 18.0f : 0.0f));
                over(&p, 255, 255, 255, cover(trigger_letters(symbol, x + 3.1f, y + 3.4f), px));
            } else if (symbol >= GLYPH_R2) {        /* the black key with its lit top left edge */
                float d = rbox(x - 13.0f, y - 12.6f, 9.9f, 9.5f, 2.2f), lit;
                over(&p, 0, 0, 0, cover(d, px));
                lit = cover(fabsf(d + 2.3f) - 0.7f, px) * (1.0f - (x + y - 10.0f) / 18.0f);
                over(&p, 150, 148, 156, lit < 0 ? 0 : lit > 0.75f ? 0.75f : lit);
                over(&p, 255, 255, 255, cover(trigger_letters(symbol, x, y), px));
            } else {
                const float dx = x - c, dy = y - c, d = len2(dx, dy) - R;
                float gloss = 1.0f - len2((dx + 0.42f * R) / (0.46f * R), (dy + 0.50f * R) / (0.36f * R));
                if (disc[style].light) over(&p, 226, 226, 230, cover(d, px));
                over(&p, 0, 0, 0, cover(disc[style].light ? d + 1.15f : d, px));
                over(&p, 18, 18, 21, cover(d + 1.5f, px));
                if (gloss > 0) over(&p, 150, 150, 160, gloss * 0.55f * cover(d + 1.5f, px));
                over(&p, colour[symbol][0], colour[symbol][1], colour[symbol][2], cover(R * stroke(symbol, dx / R, dy / R), px));
            }
            argb[j * size + i] = (uint32_t)(p.a * 255 + 0.5f) << 24 | (uint32_t)(p.r + 0.5f) << 16 |
                                (uint32_t)(p.g + 0.5f) << 8 | (uint32_t)(p.b + 0.5f);
        }
}

int button_glyphs_size(unsigned height, int hd)
{
    return !hd ? 32 : height > 1200 ? 128 : 64;     /* 32: as soft as the pictures around it */
}

/* ---- the filter ---- */

static volatile int s_playstation, s_size = 32;

void button_glyphs_set(int playstation, int size)
{
    s_size = size;
    s_playstation = playstation;
}

/* The executor's thread. */
static int glyph_filter(uint32_t format, uint32_t width, uint32_t height, const void *data, Nv2aHostTexture *out)
{
    static uint32_t *drawn[GLYPH_IDS][3];
    int id, size, slot;
    if (!s_playstation) return 0;
    id = button_glyphs_identify(format, width, height, data);
    if (id < 0) return 0;
    size = s_size;
    slot = size >= 128 ? 2 : size >= 64 ? 1 : 0;
    size = button_glyphs_texels(id) << slot;
    if (!drawn[id][slot]) {
        uint32_t *p = (uint32_t *)malloc((size_t)size * (size_t)size * 4);
        static uint32_t game[64 * 64];
        if (!p) return 0;
        if (size == 64 << slot) button_glyphs_decode(format, data, game);
        button_glyphs_draw(id, size, game, p);
        drawn[id][slot] = p;
    }
    out->key = KEY_BASE + (uint32_t)(id * 4 + slot) * 0x100u;
    out->width = out->height = (uint32_t)size;
    out->argb = drawn[id][slot];
    return 1;
}

void button_glyphs_install(void) { nv2a_set_texture_filter(glyph_filter); }
