/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* A community fighter's own move list and animation bank (fighter_moves.c; docs/research/fighter-moveset.md). */
#ifndef FIGHTER_MOVES_H
#define FIGHTER_MOVES_H
#include <stdint.h>

/* Written by the composer (setup/ffnycontent/moveset.py) next to the player's other composed files. */
#define FM_SIDE_FILE    "motion\\ownmoves.dat"  /* the lists */
#define FM_BANK_FILE    "motion\\wres_own.viv"  /* the animation banks, wres1000 and up */

#define FM_BLAZIN_FILE  "motion\\ownblazins.dat"  /* the fighters with a Blazin archive of their own */

#define FM_CORES        141         /* the game's characters (coreID 1..141, character index coreID - 1) */
#define FM_PARAMS       64u         /* a character's parameter block (WPAR) */
#define FM_LIST         780u        /* a move list (WWAZ): 130 entries of three u16 */
#define FM_FIRST_BANK   1000
#define FM_LAST_BANK    9999
#define FM_MAX_FIGHTERS 1024

typedef struct {
    int fighter;                    /* front-end ID (a place), or the logical ID of one beyond the places */
    int core;                       /* the coreID whose moves the list starts from */
    int bank;                       /* its animation bank's number in FM_BANK_FILE */
    const uint8_t *params, *list;   /* FM_PARAMS and FM_LIST bytes inside the file */
} FighterMoves;

/* Pure (tested natively, tests/unit/test_fighter_moves.py): entry i of the side file. Returns the number of
 * entries with i < 0, 1 when entry i is good, 0 when the file or the entry is not. */
int fighter_moves_parse(const uint8_t *file, uint32_t size, int i, FighterMoves *out);

/* Pure, as above: fighter i of FM_BLAZIN_FILE ("FBZ1", the count, the fighters' numbers as u32, ascending). Returns
 * the number of fighters with i < 0, else the fighter's number; 0 when the file is not good, -1 for a wrong i. */
int fighter_moves_blazin_entry(const uint8_t *file, uint32_t size, int i);
/* The archive of the list's fighter i as the fight files name it ("motion\\bz0001.viv": the place in the list, as a
 * player's own fighter's number has five digits and the game's set name room for six letters); 0: no room. */
int fighter_moves_blazin_path(int i, char *out, int size);
#define FM_BLAZIN_LIMIT (8u + 4u * FM_MAX_FIGHTERS)     /* the list's largest size */

/* The match set-up (sub_001A4D90_enter, after the style combinations): slot s plays community fighter `fighter`
 * (-1: anyone else). Call for all four slots between begin and end. */
void fighter_moves_setup_begin(void);
void fighter_moves_setup_slot(int slot, int fighter);

/* The loader of a slot's animation bank (sub_000A02E0). */
void fighter_moves_bank_load(void (*gen)(void));

/* An own Blazin (setup/ffnycontent/moveset.py, blazin_archive): when a slot's community fighter has its own Blazin
 * archive (motion/bzNNNN.viv), the match loads its Blazins from that archive instead of
 * motion/blazin.viv (the set name sub_000A0C40 is given), and only one FM_BLAZIN_FILE lists: those are in the
 * fight-files print (netplay.c). Called as the slots' banks load (sub_000A02E0), before the
 * Blazins load; `fighter` holds each slot's community fighter or -1. Offline only. */
void fighter_moves_blazins(const int fighter[4]);

/* RECOMP_MOVES_TRACE=1: every move start in the log; the tests' position help (fighter_moves.c). */
void fighter_moves_step(void);
#endif
