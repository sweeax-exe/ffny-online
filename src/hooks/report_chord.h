/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* A bug report without a keyboard: both shoulder buttons and both triggers of one pad held for two seconds are F9.
 * A Steam Deck has no F9, a Mac laptop needs fn for it, a console has no keyboard. After one second the screen says
 * that a report is about to go, so whoever held them by chance can let go. Once per hold. Pure rule, times in ms;
 * tests/unit/test_report_without_keyboard_native.py */
#pragma once
#include <stdint.h>

#define REPORT_CHORD_SAY_MS  1000u
#define REPORT_CHORD_FIRE_MS 2000u

typedef struct { uint64_t since; uint8_t held, said, fired; } ReportChord;
enum { REPORT_CHORD_NOTHING, REPORT_CHORD_SAY, REPORT_CHORD_LET_GO, REPORT_CHORD_FIRE };

/* Once a frame per pad: held is 1 while all four are down. SAY: show the line; LET_GO: take it away again, nothing is
 * sent; FIRE: report now. A frame that comes late never skips the line: FIRE only follows a SAY of an earlier frame,
 * at least half of the announced second before. */
static inline int report_chord_step(ReportChord *c, int held, uint64_t now)
{
    if (!held) {
        int was_said = c->said && !c->fired;
        c->held = c->said = c->fired = 0;
        return was_said ? REPORT_CHORD_LET_GO : REPORT_CHORD_NOTHING;
    }
    if (!c->held) { c->held = 1; c->since = now; return REPORT_CHORD_NOTHING; }
    if (c->fired) return REPORT_CHORD_NOTHING;
    if (!c->said) {
        if (now - c->since < REPORT_CHORD_SAY_MS) return REPORT_CHORD_NOTHING;
        c->said = 1;
        if (now - c->since > REPORT_CHORD_FIRE_MS - REPORT_CHORD_SAY_MS / 2)       /* the game stood still meanwhile */
            c->since = now - (REPORT_CHORD_FIRE_MS - REPORT_CHORD_SAY_MS / 2);
        return REPORT_CHORD_SAY;
    }
    if (now - c->since < REPORT_CHORD_FIRE_MS) return REPORT_CHORD_NOTHING;
    c->fired = 1;
    return REPORT_CHORD_FIRE;
}
