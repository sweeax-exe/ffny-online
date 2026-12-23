/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The room and versus screens of an 8-way fight (5 to 8 fighters; eightway_room_ui.inc): where the cards stand, where the
 * cursor goes, which seats the computer gets. Plain arithmetic, so tests/unit/test_eightway_lobby.py runs it natively.
 *
 * Units: the menus' 640x480 space, which menu_frame() (online_screen.cpp) keeps whole at 4:3 inside every window shape,
 * 5:4 to 32:9; so what fits here fits everywhere. Two rows of cards: a Free for All has the larger half on top, a team
 * fight a side a row. Seats are the relay's: 0.. in a Free for All, in a team fight the first half is side 1. */
#ifndef EIGHTWAY_LOBBY_H
#define EIGHTWAY_LOBBY_H

#define EWR_LEFT        36.0f       /* the pages' own margins */
#define EWR_RIGHT       604.0f
#define EWR_W           136.0f      /* a card: four of them and their gaps fill a row */
#define EWR_GAP         8.0f
#define EWR_STRIP       15.0f       /* a team's name over its row */

typedef struct EwBox { float x, y, w, h; } EwBox;

enum { EWR_ROOM = 0, EWR_VERSUS = 1 };      /* the two pages */

static inline int ewr_top(int n, int team) { return team ? n / 2 : (n + 1) / 2; }     /* seats in the first row */
static inline int ewr_row(int seat, int n, int team) { return seat >= ewr_top(n, team); }
static inline int ewr_cols(int row, int n, int team) { return row ? n - ewr_top(n, team) : ewr_top(n, team); }

/* A row's height and its cards' top. Room: 87 (under the server line) to 370 (over the message). Versus: the venue stands
 * between the rows, 60 (under the mode's name) to 414 (over the loading line). */
static inline float ewr_card_h(int page, int team) { return page == EWR_VERSUS ? 134.0f : team ? 121.0f : 130.0f; }
static inline float ewr_row_y(int page, int row, int team)
{
    if (page == EWR_VERSUS) return row ? 279.0f : 62.0f;
    if (team) return row ? 247.0f : 105.0f;
    return row ? 226.0f : 88.0f;
}

static inline EwBox ewr_card(int page, int seat, int n, int team)
{
    EwBox b;
    int row = ewr_row(seat, n, team), cols = ewr_cols(row, n, team), col = row ? seat - ewr_top(n, team) : seat;
    b.w = EWR_W;
    b.h = ewr_card_h(page, team);
    b.x = 320.0f - (cols * EWR_W + (cols - 1) * EWR_GAP) / 2 + col * (EWR_W + EWR_GAP);
    b.y = ewr_row_y(page, row, team);
    return b;
}

/* The room page: a side's name, over its row. The versus page has them beside the venue. */
static inline EwBox ewr_strip(int side, int n)
{
    EwBox a = ewr_card(EWR_ROOM, side ? n / 2 : 0, n, 1), b = ewr_card(EWR_ROOM, side ? n - 1 : n / 2 - 1, n, 1);
    a.y -= EWR_STRIP + 3;
    a.w = b.x + b.w - a.x;
    a.h = EWR_STRIP;
    return a;
}

/* The versus page: the venue between the rows, and the room at its left (side 0) and right (side 1). */
static inline EwBox ewr_venue(void) { EwBox b = { 152.0f, 203.0f, 336.0f, 68.0f }; return b; }
static inline EwBox ewr_beside(int side)
{
    EwBox v = ewr_venue(), b = { EWR_LEFT, 203.0f, 108.0f, 68.0f };
    if (side) b.x = EWR_RIGHT - b.w;
    (void)v;
    return b;
}

/* The cursor: left and right in the row, up and down to the nearest card of the other one; it stops at the ends. */
static inline int ewr_move(int seat, int n, int team, int dx, int dy)
{
    int row, i, best;
    float cx, d, best_d = 1e9f;
    if (seat < 0 || seat >= n) return 0;
    row = ewr_row(seat, n, team);
    if (dx) {
        int to = seat + (dx > 0 ? 1 : -1);
        return to >= 0 && to < n && ewr_row(to, n, team) == row ? to : seat;
    }
    if (!dy || (dy > 0) == (row == 1)) return seat;
    cx = ewr_card(EWR_ROOM, seat, n, team).x;
    best = seat;
    for (i = 0; i < n; i++) {
        if (ewr_row(i, n, team) == row) continue;
        d = ewr_card(EWR_ROOM, i, n, team).x - cx;
        if (d < 0) d = -d;
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

/* FIGHTERS in the room settings: 5 to 8, a team fight 6 or 8. */
static inline int ewr_fighters(int n, int team, int step)
{
    if (team) n = n + 2 * step < 8 ? 6 : 8;
    else n += step;
    return n < 5 ? 5 : n > 8 ? 8 : n;
}

static inline int ewr_bits(unsigned m) { int n = 0; for (; m; m >>= 1) n += (int)(m & 1u); return n; }

/* The most seats the computer may keep: two players at least, and nobody in the room loses the seat. */
static inline int ewr_most_cpus(int n, int players) { return n - (players < 2 ? 2 : players); }

/* CPU FIGHTERS in the room settings: `count` seats that are always the computer's, as the relay's bits. The last seats of
 * a Free for All; in a team fight side 2 and side 1 in turn. Seats with a player in them (`taken`) come last. */
static inline unsigned ewr_cpu_seats(int n, int team, int count, unsigned taken)
{
    unsigned m = 0;
    int pass, half = n / 2, side, k, tried;
    for (pass = 0; pass < 2; pass++) {
        if (!team) {
            for (k = n - 1; k >= 0 && ewr_bits(m) < count; k--)
                if (!(m >> k & 1u) && (pass || !(taken >> k & 1u))) m |= 1u << k;
            continue;
        }
        for (side = 1, tried = 0; tried < 2 && ewr_bits(m) < count; side = !side) {
            int found = 0;
            for (k = side ? n - 1 : half - 1; k >= (side ? half : 0) && !found; k--)
                if (!(m >> k & 1u) && (pass || !(taken >> k & 1u))) { m |= 1u << k; found = 1; }
            tried = found ? 0 : tried + 1;
        }
    }
    return m;
}

/* The votes on a venue's card, as stars: the distance between them (26 for a few) so that `votes` stay inside `w`. */
static inline float ewr_star_step(int votes, float w)
{
    float s = votes > 0 ? (w - 6.0f) / votes : 26.0f;
    return s < 26.0f ? s : 26.0f;
}

#endif
