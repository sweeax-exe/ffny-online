/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The rules behind the spectator overlay (src/hooks/spectate_ui.inc draws it over a fight this PC watches): where it
 * may stand, which game of a tournament set the watched fight is, and its two keys. Pure C with no Windows or game
 * dependencies (tests/unit/test_spectate_native.py compiles it natively).
 *
 *   - The place: the fight HUD starts at y 37 of 480 (the fighters' names, the clock at 38), so the overlay's bar has
 *     the band above it, y 0..35, at every window size: the HUD keeps its height in every picture shape. Its ends are
 *     the HUD's own: the picture's, or the centred 16:9 box's.
 *   - The game: the relay's TSET is about the room, which is ahead of the watched fight by the watcher's buffer (and by
 *     far more while a late watcher catches up). The score is therefore taken once a fight and kept until the next
 *     fight, so a result that arrives early neither gives the end away nor makes the bar jump.
 *   - The keys: hide (kept for the session) and leave (pressed twice, so a slip does not end the watching). */
#ifndef DEFJAM_SPECTATE_RULES_H
#define DEFJAM_SPECTATE_RULES_H

#include <stdint.h>
#include "fight_hud_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPEC_HUD_TOP   35.0f        /* nothing of the bar goes below this: the HUD starts here */
#define SPEC_BAR_Y     2.0f
#define SPEC_BAR_H     32.0f
#define SPEC_FIGHTERS  4            /* more fighters (8-way): their panels stand at the picture's top, no bar */
#define SPEC_DOTS      5

/* In the menu's units (640x480 around the picture's middle; in a wide picture x goes on below 0 and past 640). */
typedef struct SpecPlan {
    float x0, x1;                   /* the HUD's ends */
    float round;                    /* the width of a round thing one unit high (0.75: 4:3 stretched to 16:9) */
    float plate_x, plate_w;         /* the middle: the players and the score */
    float side_l, side_r, side_w;   /* the free room beside it: LIVE and the tournament left, the watchers right */
    float avatar_l, avatar_r, avatar_y, avatar_rad;     /* the two pictures: their centres, the radius (in height) */
    float name_l, name_r, name_w;   /* the names: the left one's left end, the right one's right end, their room */
    float score_l, score_r, score_y, score_w, score_h;  /* the two score boxes' left ends */
    float note_y;                   /* the notice's line, under the clock */
    float chat_dx, chat_dy;         /* how far the chat goes from its place in the menu's corner */
    float hint_y;                   /* the button hints, bottom middle */
} SpecPlan;

/* 0: no overlay for this fight (more than SPEC_FIGHTERS fighters, or no picture). */
int spectate_plan(const FightPicture *pic, int fighters, SpecPlan *out);

/* What TSET says now. */
typedef struct SpecSetNow {
    unsigned match;                 /* 0: no tournament set in this room */
    int playing, over;              /* its state */
    int best_of, game, wins[2];     /* the game that is on or comes next; games won, by side */
    int last_winner;                /* the last finished game's: 0 or 1, else -1 (none, a draw) */
    int games;                      /* finished games (draws too) */
} SpecSetNow;

typedef struct SpecSet {
    uint32_t fight;                 /* the watched fight these belong to, 0 none */
    int have;
    unsigned match;
    int best_of, game, wins[2];     /* as the fight started */
    unsigned seen_match;            /* the last fight's set and game: a gap means this PC joined in between */
    int seen_game;
} SpecSet;

/* Once a frame while fight `fight` is watched. 1: s->have changed to this fight's numbers just now. */
int spectate_set(SpecSet *s, uint32_t fight, const SpecSetNow *now);
/* Games needed to win the set (0 without one), at most SPEC_DOTS dots are drawn. */
int spectate_needed(int best_of);
/* "WINNERS ROUND 1  -  BEST OF 3  -  GAME 2"; returns its length. */
int spectate_headline(const char *round, int best_of, int game, char *out, int size);
/* The notice when this PC came in the middle: 1 and the text. `late`: this fight was under way already. `prev_match`
 * and `prev_game`: the set and game watched before this one (0: none). */
int spectate_joined(int late, unsigned match, int game, unsigned prev_match, int prev_game, char *out, int size);

/* What the chat's bar says about who reads a watcher's line written during a fight. In a tournament set the relay keeps
 * it from the two players until the set is decided (`match`, `over`: as TSET has them now, not as this PC shows the
 * fight, which may be behind); in every other room everyone gets it. */
const char *spectate_chat_note(unsigned match, int over);

#define SPEC_NOTE_MS   2500u        /* the note after hiding */
#define SPEC_LEAVE_MS  3000u        /* the second press of LEAVE counts this long */

typedef struct SpecKeys {
    int hidden;
    uint64_t note_at, armed_at;     /* 0: none */
} SpecKeys;

/* The presses of this frame (edges). `busy`: something else has the pad or the keyboard (the chat's bar, the quick-chat
 * wheel). Returns 1 when the watching is to stop. Hidden, LEAVE does nothing: START and ESC still leave. */
int spectate_keys(SpecKeys *k, int hide, int leave, int busy, uint64_t now);
int spectate_note_up(const SpecKeys *k, uint64_t now);      /* "the overlay is hidden", for a moment */
int spectate_leave_armed(const SpecKeys *k, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif
