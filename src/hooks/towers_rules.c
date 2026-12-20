/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Towers: the pure rules. See towers_rules.h. */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "towers_rules.h"

uint32_t towers_next32(uint32_t *state)
{
    uint32_t z = (*state += 0x9E3779B9u);
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    return z ^ (z >> 16);
}

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

uint32_t towers_roster_hash(const int *ids, int n)
{
    static int sorted[TOWER_MAX_ROSTER];
    uint32_t h = 2166136261u;
    int i, k;
    if (n > TOWER_MAX_ROSTER) n = TOWER_MAX_ROSTER;
    if (n < 0) n = 0;
    memcpy(sorted, ids, (size_t)n * sizeof(int));
    qsort(sorted, (size_t)n, sizeof(int), cmp_int);
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++) h = (h ^ (uint8_t)((uint32_t)sorted[i] >> (8 * k))) * 16777619u;
    return h;
}

/* sorted, without duplicates and without `drop` (-1: none); returns the count */
static int clean_list(int *out, const int *in, int n, int max, int drop)
{
    int i, m = 0;
    for (i = 0; i < n && m < max; i++) if (in[i] >= 0 && in[i] != drop) out[m++] = in[i];
    qsort(out, (size_t)m, sizeof(int), cmp_int);
    for (i = 0, n = 0; i < m; i++) if (!n || out[n - 1] != out[i]) out[n++] = out[i];
    return n;
}

int towers_new_run(TowerRun *run, int tower, uint32_t seed, int fighter, int skin, const int *pool, int pool_n,
                   const int *venues, int venue_n)
{
    uint32_t st = seed;
    int n, i, v[TOWER_MAX_VENUES], vn;
    memset(run, 0, sizeof *run);
    run->tower = tower;
    run->seed = seed;
    run->fighter = fighter;
    run->skin = skin;
    n = clean_list(run->roster, pool, pool_n, TOWER_MAX_ROSTER, fighter);
    vn = clean_list(v, venues, venue_n, TOWER_MAX_VENUES, -1);
    for (i = 0; i < vn; i++)
        if (tower != TOWER_UPTOWN || v[i] < TOWER_FIRST_COMMUNITY_VENUE) run->venues[run->venue_n++] = v[i];
    run->roster_hash = towers_roster_hash(run->roster, n);
    for (i = n - 1; i > 0; i--) {       /* Fisher-Yates over the list sorted by ID */
        int j = (int)(towers_next32(&st) % (uint32_t)(i + 1)), t = run->roster[i];
        run->roster[i] = run->roster[j];
        run->roster[j] = t;
    }
    run->floors = n;
    run->floor = 1;
    run->health_pct = 100;
    if (!n || !run->venue_n) { run->floors = 0; return 0; }
    return n;
}

int towers_team_venue_ok(int tower, int fe)
{
    (void)tower;
    return fe >= 1 && fe < TOWER_FIRST_COMMUNITY_VENUE && fe != 17 && fe != 19 && fe != 24 && fe != 26;
}

int towers_new_team_run(TowerRun *run, int tower, uint32_t seed, int fighter, int skin, int fighter2, int skin2,
                        const int *pool, int pool_n, const int *venues, int venue_n)
{
    uint32_t st = seed;
    int n, i, k, v[TOWER_MAX_VENUES], vn;
    memset(run, 0, sizeof *run);
    run->tower = tower;
    run->seed = seed;
    run->fighter = fighter;
    run->skin = skin;
    run->fighter2 = fighter2;
    run->skin2 = skin2;
    n = clean_list(run->roster, pool, pool_n, TOWER_MAX_ROSTER, fighter);
    for (i = 0, k = 0; i < n; i++) if (run->roster[i] != fighter2) run->roster[k++] = run->roster[i];
    n = k;
    vn = clean_list(v, venues, venue_n, TOWER_MAX_VENUES, -1);
    for (i = 0; i < vn; i++)
        if (towers_team_venue_ok(tower, v[i])) run->venues[run->venue_n++] = v[i];
    for (i = n - 1; i > 0; i--) {       /* Fisher-Yates over the list sorted by ID, as towers_new_run */
        int j = (int)(towers_next32(&st) % (uint32_t)(i + 1)), t = run->roster[i];
        run->roster[i] = run->roster[j];
        run->roster[j] = t;
    }
    n &= ~1;                            /* two a floor: an odd last one is left out */
    run->roster_n = n;
    run->floors = n / 2;
    run->roster_hash = towers_roster_hash(run->roster, n);
    run->floor = 1;
    run->health_pct = 100;
    if (!run->floors || !run->venue_n) { run->floors = 0; return 0; }
    return run->floors;
}

int towers_roster_len(const TowerRun *run)
{
    if (!run) return 0;
    return run->roster_n > 0 ? run->roster_n : run->floors;
}

int towers_opponent(const TowerRun *run, int floor)
{
    if (!run || floor < 1 || floor > run->floors) return -1;
    if (TOWER_IS_TEAM(run->tower)) return 2 * floor - 1 < towers_roster_len(run) ? run->roster[2 * floor - 2] : -1;
    return run->roster[floor - 1];
}

int towers_opponent2(const TowerRun *run, int floor)
{
    if (!run || !TOWER_IS_TEAM(run->tower) || floor < 1 || floor > run->floors || 2 * floor > towers_roster_len(run)) return -1;
    return run->roster[2 * floor - 1];
}

static int venue_index(const TowerRun *run, int floor)
{
    uint32_t st = run->seed ^ ((uint32_t)floor * 0x7FEB352Du) ^ 0xA5A5F00Du;
    return (int)(towers_next32(&st) % (uint32_t)run->venue_n);
}

int towers_venue(const TowerRun *run, int floor)
{
    int i;
    if (!run || run->venue_n <= 0 || floor < 1) return -1;
    i = venue_index(run, floor);
    /* never the same venue on two floors in a row (the previous floor's own draw, unadjusted) */
    if (run->venue_n > 1 && floor > 1 && i == venue_index(run, floor - 1)) i = (i + 1) % run->venue_n;
    return run->venues[i];
}

int towers_is_boss(int tower, int floor, int floors)
{
    if (floor < 1 || floor > floors) return 0;
    if (tower == TOWER_UPTOWN || tower == TOWER_WEEKLY) return floor == floors;     /* the Weekly: Crow on top */
    if (tower == TOWER_FIVE_BOROUGHS) return floor % TOWER_CHAPTER == 0;
    if (TOWER_IS_TEAM(tower)) return floor == floors || floor % TOWER_CHAPTER == 0;
    return 0;
}

int towers_is_save_point(int tower, int beaten, int floors, int chapter)
{
    if (beaten < 1) return 0;
    (void)tower; (void)floors; (void)chapter;
    return 1;       /* build 104 (owner): every won floor is a save point in both towers; a loss still ends the climb */
}

/* a boss floor's extras on top of the floor's ramp */
static void boss_extras(TowerFloorRules *out)
{
    out->boss = 1;
    out->cpu_level = 2;
    out->cpu_damage += 0.10f;
    out->cpu_momentum += 0.25f;
    out->cpu_health *= 1.25f;
    if (out->cpu_momentum > TOWER_MAX_MOMENTUM) out->cpu_momentum = TOWER_MAX_MOMENTUM;
}

int towers_cc_floor(int floor)
{
    if (floor < TOWER_CC_HARD_FLOOR) return TOWER_NORMAL_FLOOR;
    if (floor >= TOWER_CC_RAMP_TOP) return TOWER_RAMP_TOP;
    return TOWER_HARD_FLOOR + (floor - TOWER_CC_HARD_FLOOR) * (TOWER_RAMP_TOP - TOWER_HARD_FLOOR) / (TOWER_CC_RAMP_TOP - TOWER_CC_HARD_FLOOR);
}

void towers_floor_rules(int tower, int floor, int floors, TowerFloorRules *out)
{
    towers_floor_rules_cc(tower, floor, floors, 0, out);
}

void towers_floor_rules_cc(int tower, int floor, int floors, int cc, TowerFloorRules *out)
{
    int boss = towers_is_boss(tower, floor, floors), real = floor;
    /* Build 98 (owner's retune): by the ABSOLUTE floor in both towers, not the share of the tower (Uptown's 72
     * floors stayed Easy to floor 10). Floors 1-2 Easy, 3-6 Normal, 7 on Hard. Build 101 (players had cleared the
     * towers): a steeper top, from floor 7 to floor 40 the CPU's damage 1.00 -> 1.60, its starting momentum
     * 0 -> 0.75 and its health 1.00 -> 1.75, the same after 40; a boss floor adds its extra on top (the momentum
     * stays at most 0.75, a share of the bar). The CPU's brain ramps over the same floors (towers_ai_rules.c).
     * The account service's TowerCPULevel (server relay/accounts/towers.go) is the same level rule; the knobs past
     * Hard are this PC's only (the service never sees them). */
    float t;
    if (cc) floor = towers_cc_floor(floor);
    memset(out, 0, sizeof *out);
    out->cpu_damage = out->cpu_health = 1.0f;
    out->hit_scale = out->max_health = 1.0f;
    if (floor < TOWER_HARD_FLOOR) {
        out->cpu_level = floor < TOWER_NORMAL_FLOOR ? 0 : 1;
    } else {
        t = (float)(floor - TOWER_HARD_FLOOR) / (float)(TOWER_RAMP_TOP - TOWER_HARD_FLOOR);
        if (t > 1.0f) t = 1.0f;
        out->cpu_level = 2;
        out->cpu_damage = 1.0f + TOWER_TOP_DAMAGE * t;
        out->cpu_momentum = TOWER_MAX_MOMENTUM * t;
        out->cpu_health = 1.0f + TOWER_TOP_HEALTH * t;
    }
    if (cc && real > TOWER_CC_RAMP_TOP) {       /* build 124: past the ramp's top a created fighter's climb goes on getting harder */
        t = (float)(real - TOWER_CC_RAMP_TOP) / (float)(TOWER_CC_LAST - TOWER_CC_RAMP_TOP);
        if (t > 1.0f) t = 1.0f;
        out->cpu_damage += TOWER_CC_DAMAGE * t;
        out->cpu_health += TOWER_CC_HEALTH * t;
    }
    if (boss) boss_extras(out);
}

int towers_climber_ok(int tower, int fighter, int new_place)
{
    if (tower != TOWER_UPTOWN && tower != TOWER_TEAM && tower != TOWER_WEEKLY) return 1;  /* build 106: the standard Team Tower as Uptown */
    return !new_place && fighter >= 0 && fighter < TOWER_CREATED_FIGHTER;     /* the service's towerStockFighter */
}

int towers_draw_refights(int refights)
{
    return refights < 0 ? 1 : refights < TOWER_MAX_REFIGHTS;
}

int towers_pending_is_loss(const TowerRun *run, int *beaten)
{
    if (!run || run->in_fight < 1 || run->floors <= 0) return 0;
    if (beaten) *beaten = run->in_fight - 1 < 0 ? 0 : run->in_fight - 1;
    return 1;
}

int towers_health_after_win(int rule, int refill, int end_pct)
{
    int h = end_pct < 1 ? 1 : end_pct > 100 ? 100 : end_pct;
    if (rule == TOWER_HEALTH_CARRY) return h;
    if (rule == TOWER_HEALTH_REFILL) {
        h += refill < 0 ? 0 : refill;
        return h > 100 ? 100 : h;
    }
    return 100;
}

const char *towers_name(int tower)
{
    return tower == TOWER_UPTOWN ? "UPTOWN" : tower == TOWER_FIVE_BOROUGHS ? "FIVE BOROUGHS" :
           tower == TOWER_WEEKLY ? "THE WEEKLY" : tower == TOWER_TEAM ? "TEAM TOWER" :
           tower == TOWER_TEAM_COMMUNITY ? "TEAM TOWER COMMUNITY" : "TOWER";
}

/* ---------------------------------------------------------------- the run file */

#define PUT(...) do { if (n < size) n += snprintf(out + n, (size_t)(size - n), __VA_ARGS__); } while (0)

static int put_list(char *out, int n, int size, const char *key, const int *v, int count)
{
    int i;
    PUT("\"%s\":[", key);
    for (i = 0; i < count; i++) PUT("%s%d", i ? "," : "", v[i]);
    PUT("]");
    return n;
}

/* "cp1":"<save key>","cp1_crc":N, for a created climber. The key's bytes other than letters, digits, '/', '.', '_'
 * and '-' are written %XX, so no name of a save can break the file. */
static int put_created(char *out, int n, int size, int who, int fighter, const TowerCreated *cp)
{
    const unsigned char *p = (const unsigned char *)cp->key;
    if (fighter != TOWER_CREATED_FIGHTER || !*p) return n;
    PUT("\"cp%d\":\"", who);
    for (; *p; p++) {
        if ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || strchr("/._-", *p)) PUT("%c", *p);
        else PUT("%%%02X", *p);
    }
    PUT("\",\"cp%d_crc\":%u,", who, cp->crc);
    return n;
}

int towers_file_write(const TowerRun *const runs[TOWER_COUNT], const int best[TOWER_COUNT], char *out, int size)
{
    int n = 0, t, first = 1;
    if (size <= 0) return 0;
    out[0] = 0;
    PUT("{\"version\":1,\"best\":[");
    for (t = 0; t < TOWER_COUNT; t++) PUT("%s%d", t ? "," : "", best[t]);
    PUT("],\"runs\":[");
    for (t = 0; t < TOWER_COUNT; t++) {
        const TowerRun *r = runs[t];
        if (!r || r->floors <= 0) continue;
        PUT("%s\n{\"tower\":%d,\"seed\":%u,\"fighter\":%d,\"skin\":%d,\"floors\":%d,\"floor\":%d,\"hash\":%u,"
            "\"health\":%d,\"climb_ms\":%u,\"interrupted\":%d,\"in_fight\":%d,\"draws\":%d,\"skipped\":%d,"
            "\"started\":%lld,\"refights\":%d,\"board\":%d,\"net_next\":%d,\"run\":\"%s\",\"fighter2\":%d,"
            "\"skin2\":%d,\"ai2\":%d,\"cc\":%d,\"roster_n\":%d,",
            first ? "" : ",", r->tower, r->seed, r->fighter, r->skin, r->floors, r->floor, r->roster_hash, r->health_pct,
            r->climb_ms, r->interrupted, r->in_fight, r->draws, r->skipped, r->started, r->refights, r->board, r->net_next, r->run_id,
            r->fighter2, r->skin2, r->ai2 ? 1 : 0, r->cc ? 1 : 0, towers_roster_len(r));
        if (r->tower == TOWER_WEEKLY) PUT("\"twist\":%d,\"week\":\"%s\",\"week_end\":%lld,", r->twist, r->week, r->week_end);
        n = put_created(out, n, size, 1, r->fighter, &r->cp[0]);
        if (TOWER_IS_TEAM(r->tower)) n = put_created(out, n, size, 2, r->fighter2, &r->cp[1]);
        n = put_list(out, n, size, "venues", r->venues, r->venue_n);
        PUT(",");
        n = put_list(out, n, size, "roster", r->roster, towers_roster_len(r));
        PUT("}");
        first = 0;
    }
    PUT("]}\n");
    return n < size ? n : 0;
}

/* The value after "key": inside [from, to), or NULL. */
static const char *key_at(const char *from, const char *to, const char *key)
{
    char want[40];
    const char *p;
    snprintf(want, sizeof want, "\"%s\":", key);
    p = strstr(from, want);
    return p && p < to ? p + strlen(want) : NULL;
}

static int read_ll(const char *from, const char *to, const char *key, long long *v)
{
    const char *p = key_at(from, to, key);
    char *end;
    if (!p) return 0;
    *v = strtoll(p, &end, 10);
    return end != p;
}

static int read_int(const char *from, const char *to, const char *key, int *v)
{
    long long x;
    if (!read_ll(from, to, key, &x) || x < -2147483647LL - 1 || x > 2147483647LL) return 0;
    *v = (int)x;
    return 1;
}

static int read_u32(const char *from, const char *to, const char *key, uint32_t *v)
{
    long long x;
    if (!read_ll(from, to, key, &x) || x < 0 || x > 0xFFFFFFFFLL) return 0;
    *v = (uint32_t)x;
    return 1;
}

/* A list of numbers; returns the count, -1 when absent or damaged. */
static int read_list(const char *from, const char *to, const char *key, int *v, int max)
{
    const char *p = key_at(from, to, key);
    int n = 0;
    if (!p || *p != '[') return -1;
    p++;
    while (p < to && *p != ']') {
        char *end;
        long x = strtol(p, &end, 10);
        if (end == p || n >= max) return -1;
        v[n++] = (int)x;
        p = end;
        if (*p == ',') p++;
    }
    return p < to && *p == ']' ? n : -1;
}

/* put_created's entry; anything absent or damaged leaves the key empty (the player's one pick, as before the field). */
static void read_created(const char *from, const char *to, int who, TowerCreated *cp)
{
    char name[16];
    const char *p;
    int k = 0;
    memset(cp, 0, sizeof *cp);
    snprintf(name, sizeof name, "cp%d", who);
    if (!(p = key_at(from, to, name)) || *p != '"') return;
    for (p++; p < to && *p != '"' && k < TOWER_CP_KEY_SIZE - 1; p++) {
        unsigned v = (unsigned char)*p;
        if (*p == '%') {
            char hex[3] = { p[1], p[1] ? p[2] : 0, 0 }, *end;
            v = (unsigned)strtoul(hex, &end, 16);
            if (end != hex + 2 || !v) break;
            p += 2;
        }
        cp->key[k++] = (char)v;
    }
    if (p >= to || *p != '"') { memset(cp, 0, sizeof *cp); return; }
    cp->key[k] = 0;
    snprintf(name, sizeof name, "cp%d_crc", who);
    read_u32(from, to, name, &cp->crc);
}

int towers_file_read(const char *text, TowerRun runs[TOWER_COUNT], int have[TOWER_COUNT], int best[TOWER_COUNT])
{
    const char *end, *p, *list;
    int v[TOWER_COUNT], t;
    for (t = 0; t < TOWER_COUNT; t++) { have[t] = 0; best[t] = 0; }
    if (!text || strncmp(text, "{\"version\":1", 12)) return 0;
    end = text + strlen(text);
    {   /* three towers before build 106 */
        int nb = read_list(text, end, "best", v, TOWER_COUNT);
        if (nb == 3 || nb == TOWER_COUNT)
            for (t = 0; t < nb; t++) best[t] = v[t] < 0 ? 0 : v[t];
    }
    list = key_at(text, end, "runs");
    if (!list || *list != '[') return 1;
    for (p = strchr(list, '{'); p; p = strchr(p + 1, '{')) {
        const char *close = strchr(p, '}');
        TowerRun r;
        int tower = 0, ok;
        long long started = 0;
        if (!close) break;
        memset(&r, 0, sizeof r);
        ok = read_int(p, close, "tower", &tower) && tower >= 1 && tower <= TOWER_COUNT &&
             read_u32(p, close, "seed", &r.seed) && read_int(p, close, "fighter", &r.fighter) &&
             read_int(p, close, "skin", &r.skin) && read_int(p, close, "floors", &r.floors) &&
             read_int(p, close, "floor", &r.floor) && read_u32(p, close, "hash", &r.roster_hash) &&
             read_int(p, close, "health", &r.health_pct);
        if (ok) {
            r.tower = tower;
            read_u32(p, close, "climb_ms", &r.climb_ms);
            read_int(p, close, "interrupted", &r.interrupted);
            read_int(p, close, "in_fight", &r.in_fight);
            read_int(p, close, "draws", &r.draws);
            read_int(p, close, "skipped", &r.skipped);
            if (read_ll(p, close, "started", &started)) r.started = started;
            read_int(p, close, "refights", &r.refights);
            read_int(p, close, "board", &r.board);
            read_int(p, close, "net_next", &r.net_next);
            read_int(p, close, "fighter2", &r.fighter2);
            read_int(p, close, "skin2", &r.skin2);
            read_int(p, close, "cc", &r.cc);        /* build 124: 0 in an older file, the old rules to its end */
            read_int(p, close, "ai2", &r.ai2);      /* build 124; a run file from before it: 0, a player */
            read_int(p, close, "roster_n", &r.roster_n);
            if (!TOWER_IS_TEAM(tower)) r.roster_n = r.ai2 = 0;
            if (r.fighter == TOWER_CREATED_FIGHTER) read_created(p, close, 1, &r.cp[0]);
            if (TOWER_IS_TEAM(tower) && r.fighter2 == TOWER_CREATED_FIGHTER) read_created(p, close, 2, &r.cp[1]);
            if (tower == TOWER_WEEKLY) {    /* build 108: the week's twist, the week and its end */
                const char *q = key_at(p, close, "week");
                int k = 0;
                read_int(p, close, "twist", &r.twist);
                read_ll(p, close, "week_end", &r.week_end);
                if (q && *q == '"')
                    for (q++; q < close && *q != '"' && k < (int)sizeof r.week - 1; q++)
                        if ((*q >= '0' && *q <= '9') || *q == 'W' || *q == '-') r.week[k++] = *q;
                r.week[k] = 0;
            }
            {   /* the server's run id: letters and digits only */
                const char *q = key_at(p, close, "run");
                int k = 0;
                if (q && *q == '"')
                    for (q++; q < close && *q != '"' && k < TOWER_RUN_ID_MAX; q++)
                        if ((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || *q == '-')
                            r.run_id[k++] = *q;
                r.run_id[k] = 0;
            }
            r.venue_n = read_list(p, close, "venues", r.venues, TOWER_MAX_VENUES);
            ok = r.venue_n > 0 && r.floors > 0 && r.floors <= TOWER_MAX_ROSTER &&
                 (!TOWER_IS_TEAM(tower) || r.roster_n == 2 * r.floors) &&
                 read_list(p, close, "roster", r.roster, TOWER_MAX_ROSTER) == towers_roster_len(&r) &&
                 r.floor >= 1 && r.floor <= r.floors && r.health_pct >= 1 && r.health_pct <= 100 &&
                 towers_roster_hash(r.roster, towers_roster_len(&r)) == r.roster_hash &&
                 (tower != TOWER_WEEKLY || (r.week[0] && r.twist > 0 && r.twist < TOWER_TWIST_COUNT));
        }
        if (ok) {
            runs[tower - 1] = r;
            have[tower - 1] = 1;
        }
        p = close;
    }
    return 1;
}

/* ---------------------------------------------------------------- the fixed bosses (build 101) */

/* The story's boss characters, in the versions the story fights them in (fighter.xml's numbered story fighters:
 * D-Mob 59/83/84, Sticky 57/80, Blaze 56/81/82; Battle-mode IDs, every one with a Character row). Five Boroughs'
 * chapter bosses in this order; Crow (58), the story's final boss, closes both towers. */
static const int k_chapter_bosses[] = { 59, 57, 56, 83, 80, 81, 84, 82 };
/* The last boss: Crow, else (a climb with Crow himself) the strongest story boss the roster has. */
static const int k_final_bosses[] = { 58, 82, 84, 81, 83 };

static int roster_at(const TowerRun *run, int id)
{
    int i;
    for (i = 0; i < towers_roster_len(run); i++) if (run->roster[i] == id) return i;
    return -1;
}

/* the team towers: id into roster slot `at` (swapped with the one there) */
static void put_on_slot(TowerRun *run, int id, int at)
{
    int i = roster_at(run, id), t;
    if (i < 0 || at < 0 || at >= towers_roster_len(run)) return;
    t = run->roster[at];
    run->roster[at] = id;
    run->roster[i] = t;
}

static int team_bosses(TowerRun *run)
{
    static const int chapter[3][2] = { { 59, 57 }, { 56, 83 }, { 80, 81 } };
    static const int final_pick[] = { 58, 82, 84, 81, 83, 56, 59, 57, 80 };
    int used[8], nu = 0, placed = 0, i, c, k;
    for (i = 0; i < (int)(sizeof final_pick / sizeof final_pick[0]) && nu < 2; i++)
        if (roster_at(run, final_pick[i]) >= 0) {
            put_on_slot(run, final_pick[i], 2 * run->floors - 2 + nu);
            used[nu++] = final_pick[i];
            placed++;
        }
    for (c = 1; c <= 3 && c * TOWER_CHAPTER < run->floors; c++)
        for (i = 0; i < 2; i++) {
            int id = chapter[c - 1][i], dup = 0;
            for (k = 0; k < nu; k++) dup |= used[k] == id;
            if (dup || roster_at(run, id) < 0) continue;
            put_on_slot(run, id, 2 * c * TOWER_CHAPTER - 2 + i);
            used[nu++] = id;
            placed++;
        }
    return placed;
}

static void put_on_floor(TowerRun *run, int id, int floor)
{
    int i = roster_at(run, id), t;
    if (i < 0 || floor < 1 || floor > run->floors) return;
    t = run->roster[floor - 1];
    run->roster[floor - 1] = id;
    run->roster[i] = t;
}

int towers_place_bosses(TowerRun *run)
{
    int i, chapters, final_id = -1, placed = 0, next = 0, c;
    if (!run || run->floors <= 0) return 0;
    if (TOWER_IS_TEAM(run->tower)) return team_bosses(run);
    for (i = 0; i < (int)(sizeof k_final_bosses / sizeof k_final_bosses[0]) && final_id < 0; i++)
        if (roster_at(run, k_final_bosses[i]) >= 0) final_id = k_final_bosses[i];
    if (run->tower == TOWER_UPTOWN) {
        if (final_id >= 0) { put_on_floor(run, final_id, run->floors); placed++; }
        return placed;
    }
    if (run->tower != TOWER_FIVE_BOROUGHS) return 0;
    chapters = run->floors / TOWER_CHAPTER;
    if (chapters < 1) return 0;
    if (final_id >= 0) { put_on_floor(run, final_id, chapters * TOWER_CHAPTER); placed++; }
    for (c = 1; c < chapters; c++) {
        int id = -1;
        while (next < (int)(sizeof k_chapter_bosses / sizeof k_chapter_bosses[0]) && id < 0) {
            int cand = k_chapter_bosses[next++];
            if (cand != final_id && roster_at(run, cand) >= 0) id = cand;
        }
        if (id < 0) break;          /* the list is used up: the chapters above keep their drawn boss */
        put_on_floor(run, id, c * TOWER_CHAPTER);
        placed++;
    }
    return placed;
}

/* ---------------------------------------------------------------- The Weekly (build 108) */

static const struct { const char *key, *text; } k_twists[TOWER_TWIST_COUNT] = {
    { "", "" },
    { "low_health", "No healing between floors: every fight starts with the health your last win ended with." },
    { "double_damage", "Every hit does double damage, yours and the CPU's." },
    { "cpu_momentum", "The CPU's momentum meter stays full: it can go Blazin' whenever it wants." },
    { "glass_jaw", "You start every fight on half health and nothing heals you above it; the CPU keeps all of its." },
    { "all_bosses", "Every floor is a boss fight: the boss AI and the boss extras on all 20." },
    { "one_venue", "All 20 floors at one venue." },
};

int towers_twist_id(const char *key)
{
    int i;
    if (!key || !*key) return TOWER_TWIST_NONE;
    for (i = 1; i < TOWER_TWIST_COUNT; i++) if (!strcmp(key, k_twists[i].key)) return i;
    return TOWER_TWIST_NONE;
}

const char *towers_twist_key(int twist) { return twist > 0 && twist < TOWER_TWIST_COUNT ? k_twists[twist].key : ""; }
const char *towers_twist_text(int twist) { return twist > 0 && twist < TOWER_TWIST_COUNT ? k_twists[twist].text : ""; }

/* line `key=` of text: its value into out (size), the end of the line through *next; 1 when found from `from` on */
static const char *wk_line(const char *from, const char *key, char *out, int size)
{
    size_t k = strlen(key);
    const char *p = from;
    while (p && *p) {
        if (!strncmp(p, key, k) && p[k] == '=') {
            int n = 0;
            p += k + 1;
            while (*p && *p != '\n' && *p != '\r' && n < size - 1) out[n++] = *p++;
            out[n] = 0;
            return p;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    if (size > 0) out[0] = 0;
    return NULL;
}

int towers_weekly_parse(const char *text, TowerWeekly *out)
{
    char v[256], *bar;
    const char *p;
    int f = 0, i;
    memset(out, 0, sizeof *out);
    out->spare = -1;
    if (!text || !wk_line(text, "enabled", v, sizeof v) || atoi(v) != 1) return 0;
    if (!wk_line(text, "week", out->week, (int)sizeof out->week) || strlen(out->week) != 8) return 0;
    wk_line(text, "name", out->name, (int)sizeof out->name);
    if (wk_line(text, "twist", v, sizeof v)) {      /* id|TITLE */
        bar = strchr(v, '|');
        if (bar) {
            *bar = 0;
            snprintf(out->title, sizeof out->title, "%s", bar + 1);
        }
        snprintf(out->twist_key, sizeof out->twist_key, "%s", v);
        out->twist = towers_twist_id(out->twist_key);
    }
    if (wk_line(text, "rules", v, sizeof v)) out->rules = atoi(v);
    if (!wk_line(text, "seed", v, sizeof v)) return 0;
    out->seed = (uint32_t)strtoul(v, NULL, 10);
    if (!wk_line(text, "floors", v, sizeof v)) return 0;
    out->floors = atoi(v);
    if (wk_line(text, "starts", v, sizeof v)) out->starts = strtoll(v, NULL, 10);
    if (wk_line(text, "ends", v, sizeof v)) out->ends = strtoll(v, NULL, 10);
    if (wk_line(text, "now", v, sizeof v)) out->now = strtoll(v, NULL, 10);
    if (wk_line(text, "roster", v, sizeof v)) out->roster_hash = (uint32_t)strtoul(v, NULL, 16);
    if (wk_line(text, "spare", v, sizeof v)) out->spare = atoi(v);
    if (wk_line(text, "venues", v, sizeof v)) {
        int tmp[TOWER_MAX_VENUES], n = 0;
        for (p = v; *p && n < TOWER_MAX_VENUES; ) {
            char *end;
            long x = strtol(p, &end, 10);
            if (end == p) break;
            tmp[n++] = (int)x;
            p = *end == '|' ? end + 1 : end;
        }
        out->venue_n = clean_list(out->venues, tmp, n, TOWER_MAX_VENUES, -1);
    }
    if (out->floors < 1 || out->floors > TOWER_WEEKLY_MAX_FLOORS || out->venue_n < 1) return 0;
    for (p = text; (p = wk_line(p, "floor", v, sizeof v)) != NULL; ) {   /* floor=<n>|<opponent>|<venue>|<level>|<boss> */
        int n = 0, opp = -1, ven = -1, lvl = 0, boss = 0;
        if (sscanf(v, "%d|%d|%d|%d|%d", &n, &opp, &ven, &lvl, &boss) < 3 || n != f + 1 || f >= out->floors) return 0;
        out->opponent[f] = opp;
        out->venue[f] = ven;
        out->level[f] = lvl;
        out->boss[f] = boss;
        f++;
    }
    if (f != out->floors) return 0;
    for (i = 0; i < f; i++) if (out->opponent[i] < 0) return 0;
    out->valid = 1;
    return 1;
}

int towers_new_weekly_run(TowerRun *run, const TowerWeekly *w, int fighter, int skin)
{
    int i;
    memset(run, 0, sizeof *run);
    if (!w || !w->valid || w->twist == TOWER_TWIST_NONE || w->rules != TOWER_WEEKLY_RULES) return 0;
    run->tower = TOWER_WEEKLY;
    run->seed = w->seed;
    run->fighter = fighter;
    run->skin = skin;
    run->floors = w->floors;
    for (i = 0; i < w->floors; i++) run->roster[i] = w->opponent[i] == fighter ? w->spare : w->opponent[i];
    for (i = 0; i < w->floors; i++) if (run->roster[i] < 0) { run->floors = 0; return 0; }
    for (i = 0; i < w->venue_n; i++) run->venues[i] = w->venues[i];
    run->venue_n = w->venue_n;
    run->roster_hash = towers_roster_hash(run->roster, run->floors);
    run->floor = 1;
    run->health_pct = 100;
    run->twist = w->twist;
    snprintf(run->week, sizeof run->week, "%s", w->week);
    run->week_end = w->ends;
    return run->floors;
}

int towers_run_is_boss(const TowerRun *run, int floor)
{
    if (!run || floor < 1 || floor > run->floors) return 0;
    if (run->tower == TOWER_WEEKLY && run->twist == TOWER_TWIST_ALL_BOSSES) return 1;
    return towers_is_boss(run->tower, floor, run->floors);
}

void towers_run_floor_rules(const TowerRun *run, int floor, TowerFloorRules *out)
{
    towers_floor_rules_cc(run->tower, floor, run->floors, run->cc, out);
    if (run->tower != TOWER_WEEKLY) return;
    switch (run->twist) {
    case TOWER_TWIST_LOW_HEALTH: out->carry_health = 1; break;
    case TOWER_TWIST_DOUBLE_DAMAGE: out->hit_scale = 2.0f; break;
    case TOWER_TWIST_CPU_MOMENTUM: out->momentum_hold = 1; break;
    case TOWER_TWIST_GLASS_JAW: out->max_health = 0.5f; break;
    case TOWER_TWIST_ALL_BOSSES: if (!out->boss) boss_extras(out); break;
    default: break;
    }
}

void towers_iso_week(long long unix_secs, char *out, int size)
{
    /* days since 1970-01-01 (a Thursday); the ISO year is the year of the week's Thursday */
    long long days = unix_secs >= 0 ? unix_secs / 86400 : (unix_secs - 86399) / 86400;
    int wd = (int)(((days + 3) % 7 + 7) % 7);           /* 0 Monday .. 6 Sunday */
    long long thu = days - wd + 3, d = thu;
    int y = 1970, week;
    for (;;) {      /* the Thursday's year and its day of the year */
        int len = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365;
        if (d < 0) { y--; d += (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365; continue; }
        if (d >= len) { d -= len; y++; continue; }
        break;
    }
    week = (int)(d / 7) + 1;
    snprintf(out, (size_t)size, "%04d-W%02d", y, week);
}
