/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* A community fighter's own moves (docs/research/fighter-moveset.md).
 *
 * A fighter's moves are data: motion/main_all.dat holds one move list per character index (coreID - 1), which the
 * game reads through the descriptors at 0x3B8648 (sub_001A47B0), and each character has an animation bank of its
 * own in motion/wres_all.viv (wresNNN, NNN = coreID), loaded by sub_000A02E0. A community fighter plays with its
 * template's index, so changing that list would change the template too. The game's five unused test fighters
 * (character indices 76..79 and 81; no select screen, story match or created fighter names them) give every slot
 * an index of its own: the own list and the template's parameters go there for the match, and the slot plays that
 * index. The bank loader then gets the own bank's number and archive for it.
 *
 * All of it happens in the match set-up, before the first fight step, from a file that is in the game-files print
 * (netplay.c); nothing changes during the fight. Offline only for now: online the fighter keeps its template's
 * moves on every PC. */
#define _CRT_SECURE_NO_WARNINGS
#include "host.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "eightway.h"
#include "fighter_moves.h"
#include "netplay.h"
#include "new_fighters.h"

FILE *netplay_open_fight_file(const char *name, int *overridden);   /* netplay.c: as the print reads it */

#define MATCH_OBJ       0x00349760u     /* +0: the main_all.dat block */
#define CHAR_INDEX      0x003B90B8u     /* + 4 * slot: the set-up's character index */
#define BODY_HEIGHT     0x002F0088u     /* + 4 * character index: the body's height factor (float) */
#define BANK_ARCHIVE    0x002A5CE4u     /* "motion/wres_all.viv", the bank loader's archive name */
#define BLAZIN_SET      0x002A0CCCu     /* "blazin": the Blazins' set name (sub_00087090 to sub_000A0C40) */
#define GUEST(at)       ((void *)XBOX_PTR(at))
static const char k_stock_archive[] = "motion/wres_all.viv", k_own_archive[] = "motion/wres_own.viv";
static const int k_free_index[4] = { 76, 77, 78, 79 };      /* the unused test fighters, one per slot */

static uint8_t *s_file;                 /* FM_SIDE_FILE, read once (content changes only between runs) */
static uint32_t s_size;
static int s_state;                     /* 0 not read, 1 usable, -1 none */
static int s_bank[4];                   /* the own bank of each slot this match, 0 = the stock one */

/* the free indices' own data, put back at the next set-up (a rematch keeps the block) */
static struct { uint32_t block, index, height; uint8_t params[FM_PARAMS], list[FM_LIST]; } s_saved[4];

static uint8_t *read_file(const char *name, uint32_t limit, uint32_t *size)
{
    int over;
    FILE *f = netplay_open_fight_file(name, &over);
    uint8_t *d = NULL;
    long n;
    *size = 0;
    if (!f) return NULL;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 && (uint32_t)n <= limit && !fseek(f, 0, SEEK_SET) &&
        (d = (uint8_t *)malloc((size_t)n)) != NULL) {
        if (fread(d, 1, (size_t)n, f) == (size_t)n) *size = (uint32_t)n;
        else { free(d); d = NULL; }
    }
    fclose(f);
    return d;
}

/* Whether the bank archive has the three files of bank number `bank` (its directory holds the names in clear). */
static int bank_present(int bank)
{
    static const char *const ext[3] = { "mnl", "ord", "orl" };
    static uint8_t head[65536];
    char name[32];
    int over, k, found = 0;
    size_t n, i;
    FILE *f = netplay_open_fight_file(FM_BANK_FILE, &over);
    if (!f) return 0;
    n = fread(head, 1, sizeof(head), f);
    fclose(f);
    for (k = 0; k < 3; k++) {
        size_t len = (size_t)snprintf(name, sizeof(name), "wres%03d.%s", bank, ext[k]) + 1;
        for (i = 0; i + len <= n; i++)
            if (head[i] == 'w' && !memcmp(head + i, name, len)) { found++; break; }
    }
    return found == 3;
}

static int load(void)
{
    if (s_state) return s_state > 0;
    s_state = -1;
    s_file = read_file(FM_SIDE_FILE, FM_MAX_FIGHTERS * 1024u, &s_size);
    if (!s_file) return 0;
    if (fighter_moves_parse(s_file, s_size, -1, NULL) <= 0) {
        fprintf(stderr, "[MOVES] %s is not usable; every fighter keeps its template's moves\n", FM_SIDE_FILE);
        return 0;
    }
    fprintf(stderr, "[MOVES] %d community fighters with moves of their own\n",
            fighter_moves_parse(s_file, s_size, -1, NULL));
    s_state = 1;
    return 1;
}

static int tag_is(uint32_t at, const char *tag) { return !memcmp(GUEST(at), tag, 4); }

/* The guest addresses of a character's parameters and list in the loaded block (sub_001A47B0's walk). */
static int find_lists(uint32_t block, int index, uint32_t *params, uint32_t *list)
{
    uint32_t at = block;
    int k;
    if (block < 0x10000u || !tag_is(block, "WAZA")) return 0;
    for (k = 0; k < 6; k++) at += MEM32(at + 4) + 8u;       /* WAZA FZUI NAME, twice */
    for (k = 0; k <= index; k++) {
        if (!tag_is(at, "WPAR") || MEM32(at + 4) != FM_PARAMS) return 0;
        *params = at + 8u;
        at += FM_PARAMS + 8u;
        if (!tag_is(at, "WWAZ") || MEM32(at + 4) != FM_LIST) return 0;
        *list = at + 8u;
        at += FM_LIST + 8u;
    }
    return 1;
}

void fighter_moves_setup_begin(void)
{
    uint32_t block = MEM32(MATCH_OBJ), params, list;
    int s;
    for (s = 0; s < 4; s++) {
        s_bank[s] = 0;
        if (!s_saved[s].block) continue;
        if (s_saved[s].block == block && find_lists(block, k_free_index[s], &params, &list)) {
            memcpy(GUEST(params), s_saved[s].params, FM_PARAMS);
            memcpy(GUEST(list), s_saved[s].list, FM_LIST);
        }
        MEM32(BODY_HEIGHT + 4u * (uint32_t)k_free_index[s]) = s_saved[s].height;
        if (MEM32(CHAR_INDEX + 4u * (uint32_t)s) == (uint32_t)k_free_index[s])      /* a set-up that kept it */
            MEM32(CHAR_INDEX + 4u * (uint32_t)s) = s_saved[s].index;
        s_saved[s].block = 0;
    }
}

void fighter_moves_setup_slot(int slot, int fighter)
{
    FighterMoves m;
    uint32_t block = MEM32(MATCH_OBJ), at = CHAR_INDEX + 4u * (uint32_t)slot, params, list;
    int i, n, index = k_free_index[slot];
    if (fighter < 0 || !load()) return;
    n = fighter_moves_parse(s_file, s_size, -1, NULL);
    for (i = 0; i < n; i++)
        if (fighter_moves_parse(s_file, s_size, i, &m) && m.fighter == fighter) break;
    if (i >= n) return;
    if (netplay_active()) {
        fprintf(stderr, "[MOVES] slot %d fighter %d: its template's moves (own moves are offline only)\n", slot, fighter);
        return;
    }
    if (MEM32(at) != (uint32_t)(m.core - 1)) {
        fprintf(stderr, "[MOVES] slot %d fighter %d: plays character %u, the list is for %d; left\n", slot, fighter,
                MEM32(at), m.core - 1);
        return;
    }
    if (!bank_present(m.bank) || !find_lists(block, index, &params, &list)) {
        fprintf(stderr, "[MOVES] slot %d fighter %d: no animation bank %d or no move data; its template's moves\n",
                slot, fighter, m.bank);
        return;
    }
    s_saved[slot].block = block;
    s_saved[slot].index = MEM32(at);
    memcpy(s_saved[slot].params, GUEST(params), FM_PARAMS);
    memcpy(s_saved[slot].list, GUEST(list), FM_LIST);
    s_saved[slot].height = MEM32(BODY_HEIGHT + 4u * (uint32_t)index);
    memcpy(GUEST(params), m.params, FM_PARAMS);
    memcpy(GUEST(list), m.list, FM_LIST);
    MEM32(BODY_HEIGHT + 4u * (uint32_t)index) = MEM32(BODY_HEIGHT + 4u * (uint32_t)(m.core - 1));
    MEM32(at) = (uint32_t)index;
    s_bank[slot] = m.bank;
    fprintf(stderr, "[MOVES] slot %d fighter %d: own moves (character %d as %d, animation bank %d)\n", slot, fighter,
            m.core - 1, index, m.bank);
}

/* thiscall (slot, number): loads wresNNN of the archive named at BANK_ARCHIVE into the slot. */
void fighter_moves_bank_load(void (*gen)(void))
{
    uint32_t slot = MEM32(g_esp + 4), number = MEM32(g_esp + 8);
    char *name = (char *)GUEST(BANK_ARCHIVE);
    new_fighters_blazin_archive();      /* before sub_00087090 loads the Blazins (sub_000A0C40) */
    if (slot > 3u || !s_bank[slot] || number != (uint32_t)k_free_index[slot] + 1u ||
        memcmp(name, k_stock_archive, sizeof(k_stock_archive))) {
        gen();
        return;
    }
    fprintf(stderr, "[MOVES] slot %u: animation bank %d\n", slot, s_bank[slot]);
    MEM32(g_esp + 8) = (uint32_t)s_bank[slot];
    memcpy(name, k_own_archive, sizeof(k_own_archive));
    gen();
    memcpy(name, k_stock_archive, sizeof(k_stock_archive));
}

static int s_blazin_logged = -1;

void fighter_moves_blazins(const int fighter[4])
{
    static uint8_t *list;           /* FM_BLAZIN_FILE, read once (content changes only between runs) */
    static uint32_t size;
    static int read_it;
    char *set = (char *)GUEST(BLAZIN_SET), name[8], path[32];
    int s, over, i, n;
    memcpy(set, "blazin", 7);
    if (getenv("RECOMP_MOVES_TRACE"))
        fprintf(stderr, "[MOVES] Blazin archive: slots %d %d %d %d, online %d\n", fighter[0], fighter[1], fighter[2],
                fighter[3], netplay_active());
    if (netplay_active()) return;
    if (!read_it) {
        read_it = 1;
        list = read_file(FM_BLAZIN_FILE, FM_BLAZIN_LIMIT, &size);
    }
    n = fighter_moves_blazin_entry(list, size, -1);
    for (s = 0; s < 4 && n > 0; s++) {
        FILE *f;
        for (i = 0; i < n && fighter_moves_blazin_entry(list, size, i) != fighter[s]; i++) {}
        if (i >= n || !fighter_moves_blazin_path(i, path, (int)sizeof(path))) continue;
        f = netplay_open_fight_file(path, &over);
        if (!f) continue;
        fclose(f);
        memcpy(name, path + 7, 6);      /* past "motion\\" */
        name[6] = 0;
        memcpy(set, name, 7);
        if (fighter[s] != s_blazin_logged)      /* once, not at each slot's bank */
            fprintf(stderr, "[MOVES] slot %d fighter %d: own Blazin (%s)\n", s, fighter[s], path);
        s_blazin_logged = fighter[s];
        return;     /* one archive a match: the first slot's */
    }
    s_blazin_logged = -1;
}

/* ---- tests (offline only) ----
 *
 * RECOMP_MOVES_TRACE=1 logs each fighter's move starts: the move id, its record, whether it may finish, the
 * animation and the health, and every loss of health; 2 also where every fighter's animation starts from and is now, every
 * five steps (how FFNY Studio's preview places the two of a throw was checked with it). RECOMP_TEST_MOVES_CLOSE="1@200+360:9" puts slot 1 nine units in front of
 * the other fighter at fight step 200 and every 360 steps after. */

static void close_in(uint32_t rec, float want)
{
    uint32_t r, best = 0;
    float bd = 1e30f, x = MEMF(rec + 0x44), z = MEMF(rec + 0x4C);
    for (r = 0; r < g_ew_slots; r++) {
        uint32_t o = g_ew_actors + r * EW_STRIDE;
        float dx = x - MEMF(o + 0x44), dz = z - MEMF(o + 0x4C);
        if (o == rec || MEM32(o + 0x28) >= g_ew_slots) continue;
        if (dx * dx + dz * dz < bd) { bd = dx * dx + dz * dz; best = o; }
    }
    if (!best || bd < 1e-6f) return;
    bd = sqrtf(bd);
    MEMF(rec + 0x44) = MEMF(best + 0x44) + (x - MEMF(best + 0x44)) / bd * want;
    MEMF(rec + 0x4C) = MEMF(best + 0x4C) + (z - MEMF(best + 0x4C)) / bd * want;
}

void fighter_moves_step(void)
{
    static int trace = -1, close_slot = -1;
    static long long step, first, period;
    static float want = 9.0f;
    static uint32_t last[EW_MAX_SLOTS][3], last_match;
    static float health[EW_MAX_SLOTS];
    uint32_t r;
    if (trace < 0) {
        const char *e = getenv("RECOMP_MOVES_TRACE"), *c = getenv("RECOMP_TEST_MOVES_CLOSE");
        trace = e ? atoi(e) : 0;
        if (c && sscanf(c, "%d@%lld+%lld:%f", &close_slot, &first, &period, &want) < 3) close_slot = -1;
    }
    if ((!trace && close_slot < 0) || netplay_active()) return;
    if (!g_ew_actors) return;       /* where 8-Way keeps the fighters' records (eightway.h) */
    if (MEM32(g_ew_actors + 0x2C) != last_match) { last_match = MEM32(g_ew_actors + 0x2C); step = 0; }
    step++;
    for (r = 0; r < g_ew_slots; r++) {
        uint32_t rec = g_ew_actors + r * EW_STRIDE, slot = MEM32(rec + 0x28), now[3];
        if (slot >= g_ew_slots) continue;
        if ((int)slot == close_slot && period > 0 && step >= first && (step - first) % period == 0) close_in(rec, want);
        now[0] = MEM32(rec + 0xF50); now[1] = MEM32(rec + 0xF54); now[2] = MEM32(rec + 0xFB4);
        if (trace && memcmp(now, last[r], sizeof(now)))
            fprintf(stderr, "[MOVES] s=%lld slot %u char %u move %u record %u finish %u animation %u state %02X "
                    "health %.1f at %.1f %.1f pad %X\n", step, slot, MEM32(rec + 0x2C), now[0], now[1], MEM8(rec + 0xF68),
                    now[2], MEM32(rec + 0x30), (double)MEMF(rec + 0x350), (double)MEMF(rec + 0x44),
                    (double)MEMF(rec + 0x4C), EW_PADROW(0x3B8F48u + slot * 0x20u));
        memcpy(last[r], now, sizeof(now));
        if (trace && MEMF(rec + 0x350) < health[r])
            fprintf(stderr, "[MOVES] s=%lld slot %u hit: health %.1f to %.1f\n", step, slot, (double)health[r],
                    (double)MEMF(rec + 0x350));
        health[r] = MEMF(rec + 0x350);
        if (trace > 1 && step % 5 == 0)
            fprintf(stderr, "[MOVES-AT] s=%lld slot %u move %u animation %u clock %.1f from %.2f %.2f %.2f yaw %.1f now "
                    "%.2f %.2f %.2f yaw %.1f\n", step, slot, now[0], now[2], (double)MEMF(rec + 0x9C),
                    (double)MEMF(rec + 0x44), (double)MEMF(rec + 0x48), (double)MEMF(rec + 0x4C), (double)MEMF(rec + 0x54),
                    (double)MEMF(rec + 0xC4), (double)MEMF(rec + 0xC8), (double)MEMF(rec + 0xCC), (double)MEMF(rec + 0xD4));
    }
}
