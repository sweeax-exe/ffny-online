/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* FFNY 8-Way: the fight HUD with more than 4 fighters: one of the game's own panels for each of them, smaller, 4 along
 * the top and 4 along the bottom. With 2 to 4 fighters every function here leaves the game's HUD alone.
 * Called from the wrappers in src/recomp_manual.c, on the game's thread. */
#ifndef EIGHTWAY_HUD_H
#define EIGHTWAY_HUD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

int eightway_hud_active(void);              /* the 8 panels are up (built for this fight) */
int eightway_hud_update(uint32_t hud);      /* sub_000B5710: 1 when it did the whole update */
int eightway_hud_draw(uint32_t hud);        /* sub_000B5AD0: 1 when it did the whole drawing */
void eightway_hud_reset(void);              /* sub_000B54A0 (a new round) and sub_000B5C20 (the HUD ends), before them */
void eightway_hud_result(uint32_t losers, uint32_t code);   /* sub_001A6A80, before it: slots ended by -1, the result */
void eightway_hud_corner_word(void);        /* sub_000B38D0, before it: "KO", "SUBMIT" beside one of the 4 panels */
void eightway_hud_panel(void);              /* sub_000B1540, before it: a panel is started (ecx) */
void eightway_hud_vertex(void);             /* sub_0002E2F0, before it: a corner of a quad (index, x, y, z, w) */
void eightway_hud_text(void (*draw)(void)); /* sub_000B08C0: a text (thiscall; right, own colour, dx, dy) */

enum { EWH_BLAZIN_ON, EWH_BLAZIN_OFF, EWH_MOMENTUM };
void eightway_hud_event(int event);         /* the entry of the game's bus handlers (event, data): fighters 5..8 */

#ifdef __cplusplus
}
#endif
#endif
