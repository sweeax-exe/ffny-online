/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The game's own button symbols as PlayStation symbols (button_glyphs.c). */
#ifndef DEFJAM_BUTTON_GLYPHS_H
#define DEFJAM_BUTTON_GLYPHS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { GLYPH_CROSS, GLYPH_CIRCLE, GLYPH_SQUARE, GLYPH_TRIANGLE, GLYPH_R2, GLYPH_L2, GLYPH_SYMBOLS };
/* Where the symbol sits in the game's 32x32 picture, and its rim:
 *   DARK, LIGHT    the menus' two discs
 *   SMALL          the rules card, the message centre, the creator and the rematch question
 *   GYM            the gym's and the tattoo shop's
 *   HUD            the tutorial's and the first-time help cards', with its R and L keys
 *   PAUSE          the pause menu's
 *   KEY, KEY_LIT   the trophy room's R and L keys, at rest and lit
 *   TURN, TURN_LIT the shops' and the closet's turn arrows with an R or L key (64x64): the game's own
 *                  arrow with our key in place of the letter */
enum { GLYPH_DARK, GLYPH_LIGHT, GLYPH_SMALL, GLYPH_GYM, GLYPH_HUD, GLYPH_PAUSE, GLYPH_KEY, GLYPH_KEY_LIT,
       GLYPH_TURN, GLYPH_TURN_LIT, GLYPH_STYLES };
#define GLYPH_ID(style, symbol) ((style) * GLYPH_SYMBOLS + (symbol))
#define GLYPH_IDS (GLYPH_STYLES * GLYPH_SYMBOLS)

/* The PlayStation symbol that stands for this texture of the game, or -1 when it is not a button. */
int button_glyphs_identify(uint32_t format, uint32_t width, uint32_t height, const void *data);
/* The width and height of the game's picture that `id` (GLYPH_ID) replaces: 32, or 64 for the arrows. */
int button_glyphs_texels(int id);
/* Draws picture `id` into size x size pixels 0xAARRGGBB. `game`: for the arrows, the game's picture
 * (button_glyphs_decode, 64x64 pixels); not read for the others. */
void button_glyphs_draw(int id, int size, const uint32_t *game, uint32_t *argb);
/* A 64x64 DXT3 or DXT5 picture as pixels 0xAARRGGBB. */
void button_glyphs_decode(uint32_t format, const void *data, uint32_t *argb);
/* Pixels per 32 texels to draw them with for a frame `height` lines high, with or without texture packs. */
int button_glyphs_size(unsigned height, int hd);
/* Once a frame (pc_ui_overlay): PlayStation symbols or the game's own, and the size to draw them in. */
void button_glyphs_set(int playstation, int size);
/* At start-up, before the first draw. */
void button_glyphs_install(void);

#ifdef __cplusplus
}
#endif
#endif
