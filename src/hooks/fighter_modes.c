/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* STANDARD and COMMUNITY; see fighter_modes.h. */
#include "fighter_modes.h"
#include "netplay_lineup_rules.h"
#include "new_fighter_places.h"

#include <stddef.h>

int fmode_of_rules(int rules)
{
    if (rules < 0) return FMODE_ALL;
    if (rules & FMODE_RULE_COMMUNITY) return FMODE_COMMUNITY;
    return rules & FMODE_RULE_STANDARD ? FMODE_STANDARD : FMODE_ALL;
}

int fmode_set_rules(int rules, int mode)
{
    if (mode == FMODE_COMMUNITY) return FMODE_RULE_COMMUNITY;
    rules &= ~(FMODE_RULE_STANDARD | FMODE_RULE_COMMUNITY);
    return mode == FMODE_STANDARD ? rules | FMODE_RULE_STANDARD : rules;
}

int fmode_is_community(int fighter, int skin)
{
    if (netlineup_is_number(fighter) || new_fighter_is_place(fighter)) return 1;
    return fighter >= 0 && fighter < 98 && skin > 0;
}

int fmode_is_standard(int fighter)
{
    return fighter >= 0 && fighter <= NETLINEUP_CREATED && !new_fighter_is_place(fighter);
}

void fmode_remember(FighterPicks *p, int mode, int fighter, int skin)
{
    if (skin < 0) skin = 0;
    if (mode != FMODE_COMMUNITY) {
        p->fighter = fighter;
        p->skin = mode == FMODE_STANDARD ? 0 : skin;
    }
    if (fmode_is_community(fighter, skin)) {
        if (mode != FMODE_STANDARD) {
            p->community = fighter;
            p->community_skin = skin;
        }
    } else if (fmode_is_standard(fighter) && mode != FMODE_COMMUNITY) {
        p->standard = fighter;
    }
}

int fmode_pick(const FighterPicks *p, int mode, int (*have)(int fighter, int skin), int *fighter, int *skin)
{
    *fighter = -1;
    *skin = 0;
    if (mode == FMODE_COMMUNITY) {
        int f = p->community, s = p->community_skin;
        if (!fmode_is_community(f, s) || (have && !have(f, s))) {
            f = p->fighter;
            s = p->skin;
            if (!fmode_is_community(f, s) || (have && !have(f, s))) return FMODE_PICK_CHOOSE;
        }
        *fighter = f;
        *skin = s;
        return FMODE_PICK_OK;
    }
    if (mode == FMODE_STANDARD) {
        if (fmode_is_standard(p->fighter)) {
            *fighter = p->fighter;
            return p->skin > 0 ? FMODE_PICK_OWN_LOOK : FMODE_PICK_OK;
        }
        if (!fmode_is_standard(p->standard)) return FMODE_PICK_CHOOSE;
        *fighter = p->standard;
        return FMODE_PICK_OK;
    }
    if (p->fighter < 0) return FMODE_PICK_CHOOSE;
    *fighter = p->fighter;
    *skin = p->skin;
    return FMODE_PICK_OK;
}

int fmode_cpu_roster(const int *ids, int n, int *out, int cap)
{
    int i, j, k = 0;
    for (i = 0; i < n && k < cap; i++) {
        const int id = ids[i];      /* out may be ids: what is written lies at or before i */
        if (!new_fighter_is_place(id)) continue;
        for (j = 0; j < k && out[j] != id; j++) {}
        if (j < k) continue;
        for (j = k++; j > 0 && out[j - 1] > id; j--) out[j] = out[j - 1];
        out[j] = id;
    }
    return k;
}

static unsigned fold(unsigned h, unsigned v)
{
    int i;
    for (i = 0; i < 4; i++, v >>= 8) h = (h ^ (v & 0xFFu)) * 16777619u;
    return h;
}

unsigned fmode_cpu_print(unsigned seed, unsigned content, const int *roster, int n)
{
    unsigned h = 2166136261u;
    int i;
    if (n <= 0) return 0;
    h = fold(fold(fold(h, seed), content), (unsigned)n);
    for (i = 0; i < n; i++) h = fold(h, (unsigned)roster[i]);
    return h ? h : 1u;
}

int fmode_cpu_agree(unsigned mine, int wanted, const unsigned *said, const unsigned char *heard, int players, int self)
{
    unsigned first = 0;
    int i, any = 0;
    if (self >= 0) {
        if (!wanted || !mine) return 0;
        first = mine;
        any = 1;
    }
    for (i = 0; i < players; i++) {
        if (i == self || !heard[i]) continue;
        if (!any) { first = said[i]; any = 1; }
        else if (said[i] != first) return 0;
    }
    if (!any) return wanted && mine;        /* a spectator before any player's word: the room's own rules */
    if (!first) return 0;
    return first == mine ? 1 : -1;
}
