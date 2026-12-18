/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Two rules of rollback matches (build 117), pure functions without game memory;
 * tests/unit/test_netplay_feel_native.py compiles them on their own. Both are this PC's own business: neither
 * changes what is sent or what a step computes, so a match between builds with and without them stays in step. */
#ifndef DEFJAM_NETPLAY_FEEL_RULES_H
#define DEFJAM_NETPLAY_FEEL_RULES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- a wrong guess that cannot change the step -------------------------------------------------------------
 *
 * An entry is 32 bytes: held buttons, poll-edge word, left X/Y, right X/Y (floats), two words always 0. The fight
 * reads the sticks in these places only (every access of the lifted code to the pad rows 0x3B8F48 and to the fighter
 * record's +0x9FC..+0xA08, with any register, index or absolute address; the steps that ran again on other sticks of
 * the same class came out the same, RECOMP_ROLLBACK_SOAK_STICK):
 *   sub_001BAA00, each step: the left stick's magnitude > 0.4 and its 45 degree sector, the right stick's
 *     magnitude > 0.4. Everything else of the fight works on those bits.
 *   sub_001D0E80, sub_001D1A90: the right stick's 90 degree quadrant (after a press that may be a few steps old,
 *     so also of a stick that is back below 0.4).
 *   sub_001DB1B0: the left stick's exact angle, once, when a throw is let go (`exact_left`).
 * So two entries with the same words otherwise, the same flag and sector on the left and the same flag and
 * quadrant on the right give the same step bit for bit. Values within a small margin of a boundary count as
 * different, so this need not repeat the game's own rounding. */
int netfeel_same_input(const uint8_t *used, const uint8_t *real, int exact_left);

/* The classes the comparison uses (tests, and the tests' analog input): the left stick: 0 below the threshold, 1 + the
 * sector 0..7 (0 up, 2 right, 4 down, 6 left) above it, -1 too close to a boundary to say. The right stick: the
 * quadrant 0..3, + 4 above the threshold, 8 exactly at rest, -1 too close to say. */
int netfeel_left_class(float x, float y);
int netfeel_right_class(float x, float y);

/* ---- the frame advantage, evened out -----------------------------------------------------------------------
 *
 * The PC that is ahead predicts more and corrects deeper, the other one hardly ever. Both send, each step, the
 * newest of their own entries and (build 109's trailer) the newest of the other's they hold. `mine` = my newest
 * less the newest of theirs here, `theirs` = their newest less the newest of mine there. Each contains one way
 * of the path, so half the difference is how many steps this PC is ahead, the path cancelled out. */
double netfeel_ahead(uint32_t my_newest, uint32_t their_newest_here, uint32_t their_newest, uint32_t my_newest_there);

#define NETSYNC_WINDOW   60      /* steps a decision looks at; their median, so a hitch of one PC does not count */
#define NETSYNC_AHEAD    0.75    /* ahead by this much: give back (one tick leaves it at -0.25 or more) */
#define NETSYNC_MAX_OWED 4       /* ticks one decision gives back at most */
/* Ahead by 2.5 or more, the other PC does not hold its 60 steps a second: without more given back this one runs into
 * the limit of prediction (RB_AHEAD) and stands still there for longer, after corrections of 8 steps. Then up to 6
 * ticks, closer together, and the next decision on a shorter window, since this one has just confirmed the lead. */
#define NETSYNC_FAR      2.5
#define NETSYNC_FAR_OWED 6
#define NETSYNC_FAR_GAP  10
#define NETSYNC_FAR_WINDOW 30
#define NETSYNC_GAP      20      /* steps between two of them (a third of a second) */
#define NETSYNC_SETTLE   20      /* steps after the last one until the next window (the news takes a round trip) */

typedef struct NetSync {
    double s[NETSYNC_WINDOW];
    int n, owed, gap, settle, lead;     /* lead: the last decision found this PC NETSYNC_FAR ahead */
} NetSync;

void netsync_reset(NetSync *y);
/* Once per fight step: `have` 1 when `ahead` (netfeel_ahead against the player furthest behind) is known.
 * Returns 1 when this PC should let one tick of its 60 Hz clock go by now. */
int netsync_step(NetSync *y, int have, double ahead);

/* Build 121, with input delay: the PC that runs ahead finds out by waiting, step after step, for an entry that is still
 * on its way. Once per fight step, with the time it waited: 1 when half of the last eight steps waited (one late packet is
 * not that), and this PC should let a tick go by, after which the entries are there in time. */
#define WAITSYNC_MS   2.0
#define WAITSYNC_OF   8
#define WAITSYNC_MANY 4
#define WAITSYNC_GAP  16         /* steps between two of them */
typedef struct WaitSync { unsigned late, gap; } WaitSync;
int waitsync_step(WaitSync *y, double waited_ms);

#ifdef __cplusplus
}
#endif

#endif
