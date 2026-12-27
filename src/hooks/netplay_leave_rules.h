/* Leaving a running fight for the room: the hold (netplay_leave_fight.h). No dependency, so
 * tests/unit/test_netplay_leave_native.py compiles it on its own. */
#ifndef NETPLAY_LEAVE_RULES_H
#define NETPLAY_LEAVE_RULES_H
#include <stdint.h>

#define LEAVE_HOLD_MS 2000u     /* SELECT + START (or ESC + ENTER) held this long */
#define LEAVE_SHOW_MS 200u      /* the bar comes up after this */
#define LEAVE_GAP_MS  300u      /* the pads were not read this long (a standstill): the hold starts over */

typedef struct {
    uint64_t since, last;       /* the hold's start (0: none), the last reading */
    int blocked;                /* it fired, or was down before it was allowed: both have to come up first */
} LeaveHold;

/* One reading: down = both buttons are down, allowed = a hold may start or go on. Returns 1 once when it is complete;
 * *held: how long it has lasted (0: none). */
static int leave_hold_step(LeaveHold *h, int down, int allowed, uint64_t now, unsigned *held)
{
    int gap = h->last && now - h->last > LEAVE_GAP_MS;
    h->last = now;
    *held = 0;
    if (!down) { h->since = 0; h->blocked = 0; return 0; }
    if (!allowed) { h->since = 0; h->blocked = 1; return 0; }
    if (h->blocked) return 0;
    if (!h->since || gap) { h->since = now; return 0; }
    *held = (unsigned)(now - h->since);
    if (*held < LEAVE_HOLD_MS) return 0;
    *held = 0;
    h->since = 0;
    h->blocked = 1;
    return 1;
}

/* Tests: is a hold simulated now? spec is "<fight>:<step>[:<ms>]" items with commas; the fight's number of this run
 * (from 1), the step it starts at, how long (2300 ms unless given). *item, *began keep the state between calls. */
static int leave_test_down(const char *spec, unsigned fight, unsigned step, uint64_t now, int *item, uint64_t *began)
{
    int i = 0;
    while (spec && *spec) {
        unsigned v[3] = { 0, 0, 2300 };
        int k = 0;
        while (*spec && *spec != ',') {
            if (*spec == ':') { if (++k > 2) return 0; v[k] = 0; }
            else if (*spec >= '0' && *spec <= '9') v[k] = v[k] * 10u + (unsigned)(*spec - '0');
            spec++;
        }
        if (*spec) spec++;
        i++;
        if (i <= *item) {
            if (i == *item && *began) {
                if (now - *began < v[2]) return 1;
                *began = 0;
                return 0;               /* let go for one reading at least */
            }
            continue;
        }
        if (v[0] == fight && step >= v[1]) { *item = i; *began = now; return 1; }
        return 0;                       /* in order */
    }
    return 0;
}
#endif
