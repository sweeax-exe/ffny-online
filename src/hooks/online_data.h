/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* What the online hub offers: the fighters, venues and match types, read at run time from the
 * player's own dump (game/fighter.xml, game/venue.xml), so no names ship with the port. */
#ifndef DEFJAM_ONLINE_DATA_H
#define DEFJAM_ONLINE_DATA_H

#include "new_fighter_places.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OnlineFighter {
    int id;             /* Battle-mode ID (the Character record's front-end ID in assets/djv2.sod):
                         * what Controller.ControllerSetup takes. The fighter.xml ID, but for four
                         * fighters (online_data.c, k_battle_ids) */
    char name[32];
    const char *style;  /* "Street fighting", ...; "" if none */
} OnlineFighter;

typedef struct OnlineVenue {
    int fe_id;          /* venue.xml feID: what Game.ChooseVenue takes */
    char name[48];
} OnlineVenue;

typedef struct OnlineMode {
    int type;           /* front-end match-type index (Game.SetMatchType) */
    const char *name;
    int fighters;       /* fighters in the match; free places go to the CPU */
    int venue;          /* a special match's own venue (venue.xml feID); 0: the room votes */
} OnlineMode;

/* The venues with a one-on-one start table only (Gun Hill Garage, Red Hook Tire Co., Crow's Office):
 * never in a vote of a mode with more than two fighters (docs/research/team-and-special-match-types.md). */
#define ONLINE_ONE_ON_ONE_VENUE(fe) ((fe) == 17 || (fe) == 24 || (fe) == 26)
#define ONLINE_MODE_TEAM 1      /* Team, 2 vs 2: room slots 0 and 1 against 2 and 3 */
/* A new venue (FFNY Studio's new-venue packs, build 82 in the hub): the feIDs the account service lets a pack
 * claim. Offered only in rooms with community content on (not STANDARD ONLY); never in ranked or the quick pools. */
#define ONLINE_NEW_VENUE(fe) ((fe) >= 28 && (fe) <= 63)
/* A new fighter's place (new_fighter_places.h: 100..127 and 20 free IDs below 98; content packs). */
#define ONLINE_NEW_FIGHTER(id) new_fighter_is_place(id)

/* Each returns the count and sets *out to a list that lives as long as the process. The two
 * from the dump are empty when it cannot be read. */
int online_fighters(const OnlineFighter **out);
/* Build 125: stock fighters a player may pick, but never a CPU place, a tower opponent or a draft pick: Suspect (60). */
int online_select_only(const OnlineFighter **out);
int online_venues(const OnlineVenue **out);
int online_modes(const OnlineMode **out);
/* Build 90: the fighting styles the dump's fighters have ("Street fighting", ...; fighter.xml's codes), in the order
 * CHOOSE FIGHTER's style filter cycles them, and one stock fighter's style by Battle-mode ID ("" if none or unknown). */
int online_styles(const char *const **out);
const char *online_fighter_style(int id);
/* A style's bit in a Character row's style bits (new_fighters_style_bits; 0 for an unknown name), and the names of
 * the styles set in `bits` ("Street fighting / Kickboxing"); returns the text's length. */
unsigned online_style_bit(const char *style);
int online_style_names(int bits, char *out, int size);

/* The new fighters (their places, new_fighter_places.h; content packs; new_fighters.h): offered in the hub's fighter
 * list, never as CPU places, random picks or in drafts. */
int online_new_fighters(const OnlineFighter **out);
const char *online_fighter_name(int id);    /* "Fighter 12" if unknown */
/* A fighter ID as saved by builds that offered Teck, Santos, O.E and Eric Sermon under their
 * fighter.xml IDs (13 and 14), as the Battle-mode ID; any other ID unchanged. */
int online_fighter_id(int id);
/* Build 95: the database has a Character row for this front-end ID (its own fighters; not a place, a number or 99). */
int online_fighter_has_row(int id);
const char *online_venue_name(int fe_id);
const OnlineMode *online_mode(int type);    /* NULL if not offered */

/* RANDOM picks in the online hub (build 67): 0..n-1 (0 for n <= 1) from a host generator of its own,
 * seeded from the clock once, never the guest's rand() (the lockstep's state is not touched; the
 * pick is made on this PC and sent like any other). */
int online_random_below(int n);
/* A fighter of online_fighters() at random (55 when the list is empty): the tests' RANDOM pick. */
int online_random_fighter(void);
/* The same among the fighters not in blocked (a room's FIGHTER RULES, build 68); every fighter blocked: any. */
int online_random_fighter_except(const unsigned char *blocked, int nblocked);

#ifdef __cplusplus
}
#endif

#endif
