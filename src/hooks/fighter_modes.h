/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Build 115, STANDARD and COMMUNITY as two online modes (server relay/fighter_modes.go), as pure C
 * (tests/unit/test_fighter_modes.py compiles fighter_modes.c natively).
 *
 * STANDARD: the game's own fighters and created fighters, no community fighters, no skins, normal venues (a STANDARD
 * ONLY room, rules bit 4). COMMUNITY: community fighters (a place or a number) and skins of the game's own fighters
 * alone, every venue (COMMUNITY ONLY, rules bit 8). ALL: today's mix, only in rooms players make themselves. A
 * room's kind is its rules byte's, and equals QUICK's choice byte; a search meets its own kind only. */
#ifndef DEFJAM_FIGHTER_MODES_H
#define DEFJAM_FIGHTER_MODES_H

#ifdef __cplusplus
extern "C" {
#endif

/* Also QUICK's choice byte and [online] fighter_mode + 1. */
enum FighterMode { FMODE_ALL = 0, FMODE_STANDARD = 1, FMODE_COMMUNITY = 2 };

#define FMODE_RULE_STANDARD  4  /* NETPLAY_RULES_STANDARD */
#define FMODE_RULE_COMMUNITY 8  /* NETPLAY_RULES_COMMUNITY */

/* The kind of a room by its rules byte (-1, a relay before build 82: ALL). */
int fmode_of_rules(int rules);
/* `rules` as a room of `mode`: STANDARD and ALL keep the FIGHTER RULES (bits 1 and 2), COMMUNITY has none. */
int fmode_set_rules(int rules, int mode);

/* ---- what may be picked ---- */

/* 1 when `fighter` with look `skin` is a community pick: a place (new_fighter_places.h), a number (1000 and up) or one
 * of the game's own fighters in a skin. Created fighters, "none" and RANDOM are none. */
int fmode_is_community(int fighter, int skin);
/* 1 when `fighter` in its own look plays in a STANDARD room (the game's own or a created one). */
int fmode_is_standard(int fighter);

/* The remembered picks: `fighter`/`skin` the last one outside COMMUNITY (every other page uses it), `standard` the last
 * one that fits STANDARD, `community`/`community_skin` the last one that fits COMMUNITY. -1 none. */
typedef struct FighterPicks { int fighter, skin, standard, community, community_skin; } FighterPicks;

/* A pick made in a room or search of `mode`. */
void fmode_remember(FighterPicks *p, int mode, int fighter, int skin);

enum { FMODE_PICK_CHOOSE = 0, FMODE_PICK_OK = 1, FMODE_PICK_OWN_LOOK = 2 };
/* The remembered pick that plays in `mode`, into *fighter and *skin. have(fighter, skin) says whether this PC still has
 * a community pick (NULL: yes). OWN_LOOK: the remembered skin stays out (STANDARD), the fighter plays in its own look.
 * CHOOSE: nothing remembered fits (*fighter -1): the player has to choose. */
int fmode_pick(const FighterPicks *p, int mode, int (*have)(int fighter, int skin), int *fighter, int *skin);

/* ---- the CPU fighters of a COMMUNITY match ----
 * Every PC works out both draws at START: the game's own fighters as ever, and the community fighters at places. The
 * players tell each other (P_RTT) the print of their community draw, 0 for the own fighters, and the community
 * one plays only when all of them said the same. */

/* The place IDs of `ids` in ascending order into out (cap entries; may be ids itself): their count. */
int fmode_cpu_roster(const int *ids, int n, int *out, int cap);
/* The print of the community draw: the match seed, the content print and the roster. 0 only for an empty roster. */
unsigned fmode_cpu_print(unsigned seed, unsigned content, const int *roster, int n);
/* Whether the community draw plays. `mine`: this PC's print; `wanted`: the room here is a COMMUNITY one; said[i] with
 * heard[i] what player i sent; self this PC's position (-1 a spectator, who sends nothing and follows the players).
 * 1 the community draw, 0 the own fighters, -1 a spectator whose community content differs from the players'. */
int fmode_cpu_agree(unsigned mine, int wanted, const unsigned *said, const unsigned char *heard, int players, int self);

#ifdef __cplusplus
}
#endif

#endif
