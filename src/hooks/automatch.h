/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Starting a match without the menus: the front end's own FuncCall strings, replayed on the
 * game thread from the main menu (docs/research/online-match-setup.md). Online rooms use it so
 * both PCs start the same match with the settings the room agreed on; RECOMP_AUTOMATCH starts
 * one for tests. */
#ifndef DEFJAM_AUTOMATCH_H
#define DEFJAM_AUTOMATCH_H

#include "created_fighter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUTOMATCH_SLOTS 8
typedef struct AutoMatch {
    int type;           /* front-end match-type index: 0 One on One */
    int rules;          /* 0 as the front end sends */
    int venue;          /* venue.xml feID: 1 The Foundation */
    int count;          /* fighters, 2..4; 5..8 an 8-way fight (type 3 or 1): 4.. of the arrays go to eightway_set_match */
    int fighter[AUTOMATCH_SLOTS];   /* Battle-mode ID (src/hooks/online_data.h) */
    int pad[AUTOMATCH_SLOTS];       /* controller port, -1 for the CPU (slots 4..: any other value a player) */
    int skin[AUTOMATCH_SLOTS];        /* build 85: the fighter's skin (fighter_skins.h): 0 its own look, 1.. a skin of it */
    /* ticket #330, offline only (online START names the records): which created fighter a slot of fighter 99 plays.
     * 0 the player's one pick (cp_local_record), 1 cp_rec, -1 none (its save is gone: the slot plays fighter 55) */
    int cp[4];
    uint8_t cp_rec[4][CP_REC_LEN];
    /* 8-way fights only, slots 4..: a team fight's side (0 or 1), and the computer's level as the game counts it (0 Easy,
     * 1 Normal, 2 Hard; -1 the options') */
    int side[AUTOMATCH_SLOTS];
    int cpu_level;
} AutoMatch;

/* Ask for a match; it starts at the next quiet moment on the main menu. */
void automatch_request(const AutoMatch *m);

/* 1 while a request waits or the sequence runs. */
int automatch_pending(void);

/* From the FuncCall hook (src/recomp_manual.c), after the front end's own call returned:
 * `text` is that call. Runs the sequence when it is due. */
void automatch_on_funccall(const char *text);

/* Replays one front-end command on the game thread; returns the guest address of its result
 * string or 0. Defined in src/recomp_manual.c; call only from automatch_on_funccall. */
unsigned int defjam_fe_call(const char *command);
int automatch_hold_funccall(const char *text);     /* 1: the front end's call waits (online rematch) */
unsigned int defjam_menu_call(const char *text);  /* a command as the menu would call it, with the hooks */
/* Tests: a match from "type=0,venue=1,f0=55,p0=0,f1=22,p1=-1" (as RECOMP_AUTOMATCH); a front-end
 * command run on the game thread at the front end's next call. 1 if taken. */
int automatch_request_text(const char *spec);
int automatch_queue_fe(const char *command);

#ifdef __cplusplus
}
#endif

#endif
