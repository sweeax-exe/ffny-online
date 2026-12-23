/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The match summary after a fight with 5 to 8 fighters: a card for each of them (eightway_summary.c) */
#ifndef EIGHTWAY_SUMMARY_H
#define EIGHTWAY_SUMMARY_H

#include <stdint.h>

void eightway_awards(void (*body)(void));       /* sub_00065AA0: the awards of a fighter, at the end of a match */
int eightway_awards_winner(void);               /* sub_000647F0: 1: answered (eax, the stack), while those are counted */
void eightway_summary_text(void (*body)(void)); /* sub_000466C0: Game.GetMatchSummary(n) */
void eightway_summary_result(uint32_t winners, uint32_t code);  /* sub_001A6A80: a result of the fight */
uint32_t eightway_menu_pool(uint32_t size);    /* sub_00181230: the bytes of the menus' memory pool */
void eightway_summary_load(uint32_t name);      /* a front-end movie is about to load, */
void eightway_summary_loaded(uint32_t apt);     /* and is in memory, before the game turns its offsets into pointers */

#endif
