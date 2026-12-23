/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Where the health panels of a fight with 5 to 8 fighters stand (eightway_hud.c): plain arithmetic, no game state, so
 * tests/unit/test_eightway_layout.py can check it for every picture shape.
 *
 * Units: the game's 640x480 picture. Widescreen shows it narrower, by k = (4/3) / aspect around x 320, so there the
 * picture goes on outside 0..640. A window of another shape than the picture only gets bars, and its size only
 * scales the whole picture, so neither changes anything here. */
#ifndef EIGHTWAY_LAYOUT_H
#define EIGHTWAY_LAYOUT_H

/* The game's own panel, measured in runs (2026-12-23); x from its outer end, which is at 51 (589 on the right) */
#define EWL_OUT_X       51.0f
#define EWL_OUT_Y       32.0f           /* the top of a top panel (its name); a bottom one ends at 480 - 36 */
#define EWL_OUT_YB      36.0f
#define EWL_PANEL       222.0f          /* the bars; no text goes further (ew_layout_text) */
#define EWL_NAME        128.0f          /* the name's room: "DANGER!" starts there */
#define EWL_NAME_MIN    0.75f           /* a longer name gets smaller down to this, then it is cut */
#define EWL_WORD_END    218.0f          /* KO, SUBMIT, RING OUT end here, */
#define EWL_WORD_SCALE  0.8f            /* this much smaller than the name ("RING OUT": 101 at full size) */
#define EWL_STEP        236.0f          /* from the outer panel to the inner one */
#define EWL_DEEP        154.0f          /* from the panel's top to the lowest thing it shows (combo, limb, taps) */

#define EWL_WANTED      0.70f           /* the size wanted (the owner's choice, 2026-12-23), */
#define EWL_EDGE        10.0f           /* free at the picture's edges */
#define EWL_CLOCK_L     279.0f          /* the clock at its widest ("44:44") */
#define EWL_CLOCK_R     366.0f
#define EWL_CLOCK_GAP   12.0f           /* free on both sides of it */

typedef struct EwPlace { float ax, bx, ay, by; } EwPlace;  /* x' = ax * x + bx, y' = ay * y + by */

/* k: how much narrower a 4:3 layout is drawn (1: 4:3). reach: how far towards the edge the HUD goes (1: the edge). */
static inline float ew_layout_left(float k, float reach) { return 320.0f - 320.0f * reach / k + EWL_EDGE; }

/* The wanted size, or what fits between the picture's edge and the clock. Both sides get the size of the tighter one. */
static inline float ew_layout_scale(float k, float reach)
{
    float left = EWL_CLOCK_L - EWL_CLOCK_GAP, right = 640.0f - (EWL_CLOCK_R + EWL_CLOCK_GAP);
    float fit = ((left < right ? left : right) - ew_layout_left(k, reach)) / (EWL_STEP + EWL_PANEL);
    return EWL_WANTED < fit ? EWL_WANTED : fit;
}

/* place 0..3: the corners as the game has them (top left, top right, bottom left, bottom right); 4..7: beside them */
static inline EwPlace ew_layout_place(int place, float k, float reach)
{
    EwPlace p;
    int right = place & 1, bottom = place & 2;
    float s = ew_layout_scale(k, reach), x = ew_layout_left(k, reach) + (place >= 4 ? EWL_STEP * s : 0.0f);
    p.ax = p.ay = s;
    p.bx = right ? (640.0f - x) - s * (640.0f - EWL_OUT_X) : x - s * EWL_OUT_X;
    p.by = bottom ? (480.0f - EWL_EDGE) - s * (480.0f - EWL_OUT_YB) : EWL_EDGE - s * EWL_OUT_Y;
    return p;
}

/* How much smaller a text of this width must be drawn to stay in its room. from: where it starts, from the panel's
 * outer end; name: it is the fighter's name */
static inline float ew_layout_text(float width, float from, int name)
{
    float room = name ? EWL_NAME : EWL_PANEL - from;
    if (room < 40.0f) room = 40.0f;
    return width > room ? room / width : 1.0f;
}

#endif
