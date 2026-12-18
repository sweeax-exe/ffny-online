/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* See netplay_feel_rules.h. */
#include "netplay_feel_rules.h"
#include <math.h>
#include <string.h>

#define STICK_ON      0.4        /* 0x2F058C and 0x2F0590 */
#define STICK_MARGIN  0.0005     /* of the magnitude (a pad's smallest change is 0.00003 to 0.008) */
#define ANGLE_MARGIN  0.02       /* degrees */

/* The sector of `count` that the stick points at, the first one centred on up, going clockwise; -1 too close to
 * the line between two. The game: trunc((180 - atan2(x, -y) + half a sector) / a sector). */
static int sector(double x, double y, int count)
{
    double wide = 360.0 / count;
    double a = (180.0 - atan2(x, -y) * 57.29577951308232 + wide / 2) / wide, f = floor(a);
    double in = (a - f) * wide;
    if (in < ANGLE_MARGIN || in > wide - ANGLE_MARGIN) return -1;
    return (int)f % count;
}

int netfeel_left_class(float x, float y)
{
    double m;
    int k;
    if (!isfinite(x) || !isfinite(y)) return -1;
    m = sqrt((double)x * x + (double)y * y);
    if (fabs(m - STICK_ON) < STICK_MARGIN) return -1;
    if (m < STICK_ON) return 0;
    k = sector(x, y, 8);
    return k < 0 ? -1 : 1 + k;
}

int netfeel_right_class(float x, float y)
{
    double m;
    int k;
    if (!isfinite(x) || !isfinite(y)) return -1;
    /* -0.0 points the other way for atan2: only a true zero is "at rest" */
    if (x == 0.0f && y == 0.0f) return signbit(x) || signbit(y) ? -1 : 8;
    m = sqrt((double)x * x + (double)y * y);
    if (m < STICK_MARGIN || fabs(m - STICK_ON) < STICK_MARGIN) return -1;
    k = sector(x, y, 4);
    return k < 0 ? -1 : k + (m > STICK_ON ? 4 : 0);
}

int netfeel_same_input(const uint8_t *used, const uint8_t *real, int exact_left)
{
    float u[4], r[4];
    int a;
    if (memcmp(used, real, 8) || memcmp(used + 24, real + 24, 8)) return 0;
    if (memcmp(used + 8, real + 8, 8)) {
        if (exact_left) return 0;
        memcpy(u, used + 8, 8);
        memcpy(r, real + 8, 8);
        a = netfeel_left_class(u[0], u[1]);
        if (a < 0 || a != netfeel_left_class(r[0], r[1])) return 0;
    }
    if (memcmp(used + 16, real + 16, 8)) {
        memcpy(u + 2, used + 16, 8);
        memcpy(r + 2, real + 16, 8);
        a = netfeel_right_class(u[2], u[3]);
        if (a < 0 || a != netfeel_right_class(r[2], r[3])) return 0;
    }
    return 1;
}

double netfeel_ahead(uint32_t my_newest, uint32_t their_newest_here, uint32_t their_newest, uint32_t my_newest_there)
{
    return ((double)(int32_t)(my_newest - their_newest_here) - (double)(int32_t)(their_newest - my_newest_there)) / 2.0;
}

void netsync_reset(NetSync *y) { memset(y, 0, sizeof(*y)); }

static double median(const double *s, int n)
{
    double t[NETSYNC_WINDOW];
    int i, j;
    for (i = 0; i < n; i++) {
        double v = s[i];
        for (j = i; j > 0 && t[j - 1] > v; j--) t[j] = t[j - 1];
        t[j] = v;
    }
    return t[n / 2];
}

int netsync_step(NetSync *y, int have, double ahead)
{
    double m;
    if (y->gap > 0) y->gap--;
    if (y->owed > 0) {
        if (y->gap > 0) return 0;
        y->gap = y->lead ? NETSYNC_FAR_GAP : NETSYNC_GAP;
        if (!--y->owed) y->settle = NETSYNC_SETTLE;
        return 1;
    }
    if (y->settle > 0) { y->settle--; return 0; }
    if (!have || ahead != ahead) return 0;
    y->s[y->n++] = ahead;
    if (y->n < (y->lead ? NETSYNC_FAR_WINDOW : NETSYNC_WINDOW)) return 0;
    m = median(y->s, y->n);
    y->n = 0;
    y->lead = m >= NETSYNC_FAR;
    if (m >= NETSYNC_AHEAD) {
        int most = y->lead ? NETSYNC_FAR_OWED : NETSYNC_MAX_OWED;
        y->owed = m + 0.25 > most ? most : (int)(m + 0.25);
        y->gap = 0;
    }
    return 0;
}

int waitsync_step(WaitSync *y, double waited_ms)
{
    unsigned i, n = 0;
    y->late = (y->late << 1 | (waited_ms >= WAITSYNC_MS)) & ((1u << WAITSYNC_OF) - 1);
    if (y->gap) { y->gap--; return 0; }
    for (i = 0; i < WAITSYNC_OF; i++) n += y->late >> i & 1;
    if (n < WAITSYNC_MANY) return 0;
    y->late = 0;
    y->gap = WAITSYNC_GAP;
    return 1;
}
