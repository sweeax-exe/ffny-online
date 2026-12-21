/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The online hub's lists. See online_data.h. */
#define _CRT_SECURE_NO_WARNINGS
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "online_data.h"
#include "new_fighters.h"
#include "fighter_banks.h"
#include "pc_content.h"
#include "rts.h"
#if defined(_WIN32)
#include <windows.h>
#endif

#define MAX_FIGHTERS 160
#define MAX_VENUES   48

/* Team is four humans (the relay starts a Team room with four only: netplay puts the humans in the
 * first slots, so with fewer they would all be on one side). The special matches are One on One on
 * their own venue; the room has no vote (docs/research/team-and-special-match-types.md). */
static const OnlineMode k_modes[] = {
    { 0, "One on One", 2, 0 },
    { 1, "Team", 4, 0 },
    { 2, "3-Way", 3, 0 },
    { 3, "Free for All", 4, 0 },
    { 6, "Demolition", 2, 17 },
    { 7, "Inferno", 2, 24 },
    { 8, "Subway", 2, 11 },
    { 9, "Window", 2, 26 },
    { 10, "Cage", 2, 10 },
    { 11, "Ringout", 2, 8 },
};

static OnlineFighter g_fighters[MAX_FIGHTERS];
static OnlineVenue g_venues[MAX_VENUES];
static int g_fighter_count, g_venue_count;
static OnlineFighter g_select_only[1];     /* online_select_only: Suspect */
static int g_select_only_count;
#if !defined(_WIN32)
static int g_loaded;
#endif

static char *read_file(const char *path)
{
#if defined(_WIN32)
    /* UTF-8 paths (pc_content_file's composed venue.xml under a data folder outside the ANSI code page) */
    WCHAR w[1400];
    FILE *f = MultiByteToWideChar(CP_UTF8, 0, path, -1, w, (int)(sizeof w / sizeof w[0])) ? _wfopen(w, L"rb") : NULL;
#else
    FILE *f = fopen(path, "rb");
#endif
    long size;
    char *text;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > (8 << 20)) { fclose(f); return NULL; }
    text = (char *)malloc((size_t)size + 1);
    if (text && fread(text, 1, (size_t)size, f) != (size_t)size) { free(text); text = NULL; }
    if (text) text[size] = 0;
    fclose(f);
    return text;
}

/* The text of <tag>...</tag> inside [from, to), trimmed, into out. 0 if absent. */
static int field(const char *from, const char *to, const char *tag, char *out, int size)
{
    char open[32];
    const char *a, *b;
    int n;
    snprintf(open, sizeof(open), "<%s>", tag);
    a = strstr(from, open);
    if (!a || a >= to) return 0;
    a += strlen(open);
    b = strchr(a, '<');
    if (!b || b > to) return 0;
    while (a < b && isspace((unsigned char)*a)) a++;
    while (b > a && isspace((unsigned char)b[-1])) b--;
    n = (int)(b - a) < size - 1 ? (int)(b - a) : size - 1;
    memcpy(out, a, (size_t)n);
    out[n] = 0;
    return 1;
}

/* fighter.xml's style codes ("Doc (MAR)") and their names, in the order CHOOSE FIGHTER's style filter offers them */
static const char *const k_styles[][2] = {
    { "STF", "Street fighting" },
    { "KIC", "Kickboxing" },
    { "MAR", "Martial arts" },
    { "WRE", "Wrestling" },
    { "SUB", "Submissions" },
};
#define STYLE_COUNT ((int)(sizeof(k_styles) / sizeof(k_styles[0])))
/* each one's bit in a Character row's style bits (word 18; new_fighters_style_bits), in k_styles' order */
static const int k_style_bit[] = { 1, 0, 2, 3, 4 };

static const char *style_name(const char *code)
{
    int i;
    for (i = 0; i < STYLE_COUNT; i++) if (!strcmp(code, k_styles[i][0])) return k_styles[i][1];
    return NULL;
}

/* Battle mode resolves a fighter by the front-end ID of its record in the compiled database
 * (assets/djv2.sod, the Character table), not by fighter.xml. The two agree for every fighter but
 * four: Teck, Santos, O.E and Eric Sermon have other front-end IDs there, and their fighter.xml
 * IDs exist in no record, so a match set up with those left the slot empty and crashed at the
 * load (docs/research/crash-001B2480.md, section 11). The fighter.xml IDs those four's database
 * IDs have are unused placeholders ("EMPTY", "CP ..."), never offered. */
static const struct { int xml_id, fe_id; } k_battle_ids[] = {
    { 40, 85 },     /* Teck */
    { 41, 93 },     /* Santos */
    { 52, 92 },     /* O.E */
    { 78, 91 },     /* Eric Sermon */
};

/* Every front-end ID that has a Character record in the database (scripts/sod-characters.py lists
 * them from the player's dump; tests/unit/test_battle_roster.py pins this list to it and to the
 * relay's ValidFighters). A fighter.xml entry with a style but no record is not a Battle-mode
 * fighter: Gwen (39) crashed a live Free for All as the CPU that filled a free place (build 31,
 * WrestlerSpecInit with character index -2). */
static const unsigned char k_sod_fighters[] = {
    0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
    27, 28, 30, 31, 32, 33, 34, 35, 36, 38, 43, 44, 45, 46, 47, 48, 50, 51, 54, 55, 56, 57, 58,
    59, 60, 61, 62, 64, 65, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 80, 81, 82, 83, 84, 85,
    91, 92, 93, 98,
};

/* The Battle-mode ID of a fighter.xml entry; -1 if Battle mode has no such fighter (a placeholder,
 * or an entry without a database record). */
static int battle_id(int xml_id)
{
    unsigned i;
    int id = xml_id;
    for (i = 0; i < sizeof(k_battle_ids) / sizeof(k_battle_ids[0]); i++) {
        if (k_battle_ids[i].xml_id == xml_id) id = k_battle_ids[i].fe_id;
        if (k_battle_ids[i].fe_id == xml_id) return -1;
    }
    for (i = 0; i < sizeof(k_sod_fighters); i++) if (k_sod_fighters[i] == id) return id;
    return -1;
}

/* Build 95: whether the database has a Character row for front-end ID `id` (k_sod_fighters), the same on every PC:
 * a match never loads a fighter without one (netplay_lineup_rules.h). */
int online_fighter_has_row(int id)
{
    unsigned i;
    for (i = 0; i < sizeof(k_sod_fighters); i++) if (k_sod_fighters[i] == id) return 1;
    return 0;
}

/* "Doc (MAR)" -> name "Doc", style "Martial arts". Entries without a known style are not
 * selectable fighters (placeholders, story figures). */
static void load_fighters(void)
{
    char *text = read_file("game/fighter.xml"), *p;
    if (!text) return;
    for (p = strstr(text, "<fighter>"); p && g_fighter_count < MAX_FIGHTERS; p = strstr(p + 1, "<fighter>")) {
        char *end = strstr(p, "</fighter>"), disp[64], id[16], *paren;
        const char *style;
        OnlineFighter *f;
        int fe_id;
        if (!end) break;
        if (!field(p, end, "dispname", disp, sizeof(disp)) || !field(p, end, "ID", id, sizeof(id))) continue;
        /* Build 125: Suspect ("Shadowy Figure" in fighter.xml, no style, a full Character row) is a player's pick only:
         * every PC of a room draws its CPU places from online_fighters() by index, so one more entry there would give a
         * build 124 player another CPU than a build 125 player; the towers' pools are the same list. */
        if (!strcmp(disp, "Shadowy Figure") && battle_id(atoi(id)) >= 0) {
            g_select_only_count = 1;
            g_select_only[0].id = battle_id(atoi(id));
            snprintf(g_select_only[0].name, sizeof(g_select_only[0].name), "Suspect");
            g_select_only[0].style = "";
            continue;
        }
        paren = strrchr(disp, '(');
        if (!paren || strlen(paren) != 5 || paren[4] != ')') {
            /* Lauren is a Battle-mode fighter whose entry has no style (players asked for her) */
            if (strcmp(disp, "Lauren")) continue;
            style = "";
        } else {
            paren[4] = 0;
            style = style_name(paren + 1);
            if (!style) continue;
            while (paren > disp && paren[-1] == ' ') paren--;
            *paren = 0;
        }
        fe_id = battle_id(atoi(id));
        if (fe_id < 0) continue;
        f = &g_fighters[g_fighter_count++];
        f->id = fe_id;
        snprintf(f->name, sizeof(f->name), "%s", disp);
        f->style = style;
    }
    free(text);
}

/* The arenas: a "NNx Name" display name with a front-end ID, not cut, not cinema only. */
/* Build 86: the Run the Streets map is not a venue to vote on or pick: it stays out of every list (its name still
 * answers online_venue_name). */
static int g_rts_fe;
static char g_rts_name[64];

static void load_venues(void)
{
    RtsMap rts;
    /* build 82: the venue.xml the game reads, with the new venues of community packs in it (pc_content.c serves
     * the launcher's composed copy), else the dump's */
    char composed[1024], *text = pc_content_file("venue.xml", composed, sizeof composed) ? read_file(composed) : NULL, *p;
    if (!text) text = read_file("game/venue.xml");
    if (!text) return;
    g_rts_fe = rts_map(&rts) ? rts.fe_id : 0;
    for (p = strstr(text, "<venue>"); p && g_venue_count < MAX_VENUES; p = strstr(p + 1, "<venue>")) {
        char *end = strstr(p, "</venue>"), disp[80], fe[16], *name, *paren;
        int fe_id, i, dup = 0;
        if (!end) break;
        if (!field(p, end, "dispname", disp, sizeof(disp)) || !field(p, end, "feID", fe, sizeof(fe))) continue;
        fe_id = atoi(fe);
        if (fe_id <= 0 || fe_id > 255) continue;
        if (!(isdigit((unsigned char)disp[0]) && isdigit((unsigned char)disp[1]) && isalpha((unsigned char)disp[2]) && disp[3] == ' '))
            continue;
        if (strstr(disp, "CUT") || strstr(disp, "Cinema")) continue;
        for (i = 0; i < g_venue_count; i++) if (g_venues[i].fe_id == fe_id) dup = 1;
        if (dup) continue;
        name = disp + 4;
        paren = strchr(name, '(');
        if (paren) {
            while (paren > name && paren[-1] == ' ') paren--;
            *paren = 0;
        }
        if (fe_id == g_rts_fe) {        /* the Run the Streets map: only its own mode plays it */
            snprintf(g_rts_name, sizeof g_rts_name, "%s", name);
            continue;
        }
        g_venues[g_venue_count].fe_id = fe_id;
        snprintf(g_venues[g_venue_count].name, sizeof(g_venues[0].name), "%s", name);
        g_venue_count++;
    }
    free(text);
    {   /* tests (build 97): RECOMP_TEST_EXTRA_VENUES="29:Harbor Yard,30:Rooftop" lists community venues (feIDs 28..63)
         * this PC does not have, for the online screens' pictures only (nothing plays them) */
        const char *x = getenv("RECOMP_TEST_EXTRA_VENUES");
        while (x && *x && g_venue_count < MAX_VENUES) {
            int fe = atoi(x), i, dup = 0;
            const char *colon = strchr(x, ':'), *comma = strchr(x, ',');
            if (colon && (!comma || colon < comma) && fe >= 28 && fe <= 63) {
                size_t len = comma ? (size_t)(comma - colon - 1) : strlen(colon + 1);
                for (i = 0; i < g_venue_count; i++) if (g_venues[i].fe_id == fe) dup = 1;
                if (!dup) {
                    g_venues[g_venue_count].fe_id = fe;
                    snprintf(g_venues[g_venue_count].name, sizeof(g_venues[0].name), "%.*s", (int)len, colon + 1);
                    g_venue_count++;
                }
            }
            x = comma ? comma + 1 : NULL;
        }
    }
}

#if defined(_WIN32)
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK load_once(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    load_fighters();
    load_venues();
    return TRUE;
}
static void load(void) { InitOnceExecuteOnce(&g_once, load_once, NULL, NULL); }
#else
static void load(void)
{
    if (g_loaded) return;
    g_loaded = 1;
    load_fighters();
    load_venues();
}
#endif

int online_fighters(const OnlineFighter **out) { load(); *out = g_fighters; return g_fighter_count; }
int online_select_only(const OnlineFighter **out) { load(); *out = g_select_only; return g_select_only_count; }

/* Build 90: the styles the dump's fighters have (a style no offered fighter has is left out) */
int online_styles(const char *const **out)
{
    static const char *list[STYLE_COUNT];
    static int count = -1;
    if (count < 0) {
        int i, k, n = 0;
        load();
        for (i = 0; i < STYLE_COUNT; i++)
            for (k = 0; k < g_fighter_count; k++)
                if (g_fighters[k].style == k_styles[i][1]) { list[n++] = k_styles[i][1]; break; }
        count = n;
    }
    *out = list;
    return count;
}

unsigned online_style_bit(const char *style)
{
    int i;
    for (i = 0; i < STYLE_COUNT; i++) if (style && !strcmp(style, k_styles[i][1])) return 1u << k_style_bit[i];
    return 0;
}

int online_style_names(int bits, char *out, int size)
{
    int i, n = 0;
    if (size > 0) out[0] = 0;
    for (i = 0; i < STYLE_COUNT && size > 0; i++)
        if (bits >= 0 && (bits >> k_style_bit[i] & 1))
            n += snprintf(out + n, (size_t)(size - n > 0 ? size - n : 0), "%s%s", n ? " / " : "", k_styles[i][1]);
    return n < size ? n : size - 1;
}

const char *online_fighter_style(int id)
{
    int k;
    load();
    for (k = 0; k < g_fighter_count; k++) if (g_fighters[k].id == id) return g_fighters[k].style;
    return "";
}

/* The new fighters of the database the game reads (new_fighters.c: Character rows with a front-end ID of
 * a new fighter's place, a content pack's), named by their row and styled as their template. Kept apart from
 * online_fighters(): the CPU places, the random pick and the draft stay stock, as the relay's list is. */
static OnlineFighter g_new_fighters[NEW_FIGHTER_MAX];
static int g_new_fighter_count = -1;

int online_new_fighters(const OnlineFighter **out)
{
    if (g_new_fighter_count < 0) {
        const NewFighter *nf;
        int n = new_fighters_list(&nf), k, i;
        load();
        g_new_fighter_count = 0;
        for (k = 0; k < n && g_new_fighter_count < NEW_FIGHTER_MAX; k++) {
            OnlineFighter *f = &g_new_fighters[g_new_fighter_count];
            if (nf[k].template_fe_id < 0) continue;
            f->id = nf[k].fe_id;
            snprintf(f->name, sizeof(f->name), "%s", nf[k].name);
            f->style = "";
            for (i = 0; i < g_fighter_count; i++)
                if (g_fighters[i].id == nf[k].template_fe_id) f->style = g_fighters[i].style;
            g_new_fighter_count++;
        }
    }
    *out = g_new_fighters;
    return g_new_fighter_count;
}
int online_venues(const OnlineVenue **out) { load(); *out = g_venues; return g_venue_count; }
int online_modes(const OnlineMode **out) { *out = k_modes; return (int)(sizeof(k_modes) / sizeof(k_modes[0])); }

int online_random_below(int n)
{
    static unsigned long long state;
    unsigned long long z;
    if (n <= 1) return 0;
    if (!state) state = ((unsigned long long)time(NULL) << 20) ^ (unsigned long long)clock() ^
                        (unsigned long long)(size_t)&state ^ 0x9E3779B97F4A7C15ull;
    z = (state += 0x9E3779B97F4A7C15ull);       /* splitmix64 */
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return (int)(z % (unsigned long long)n);
}

int online_random_fighter(void) { return online_random_fighter_except(NULL, 0); }

int online_random_fighter_except(const unsigned char *blocked, int nblocked)
{
    const OnlineFighter *all;
    int n = online_fighters(&all), allowed = 0, i, k, pick;
    for (i = 0; i < n; i++) {
        for (k = 0; k < nblocked && blocked[k] != all[i].id; k++) {}
        allowed += k == nblocked;
    }
    if (!allowed) return n > 0 ? all[online_random_below(n)].id : 55;
    pick = online_random_below(allowed);
    for (i = 0; i < n; i++) {
        for (k = 0; k < nblocked && blocked[k] != all[i].id; k++) {}
        if (k == nblocked && pick-- == 0) return all[i].id;
    }
    return 55;
}

int online_fighter_id(int id)
{
    unsigned i;
    for (i = 0; i < sizeof(k_battle_ids) / sizeof(k_battle_ids[0]); i++)
        if (k_battle_ids[i].xml_id == id) return k_battle_ids[i].fe_id;
    return id;
}

const char *online_fighter_name(int id)
{
    static char unknown[4][24];
    static int next;
    int i;
    load();
    for (i = 0; i < g_fighter_count; i++) if (g_fighters[i].id == id) return g_fighters[i].name;
    for (i = 0; i < g_select_only_count; i++) if (g_select_only[i].id == id) return g_select_only[i].name;
    if (new_fighter_is_place(id)) {
        const OnlineFighter *nf;
        int n = online_new_fighters(&nf);
        for (i = 0; i < n; i++) if (nf[i].id == id) return nf[i].name;
    }
    if (id >= FB_FIRST_LOGICAL) {   /* build 86: a community fighter beyond the places, by its number */
        const FighterBanksEntry *e = fighter_banks_find(id);
        if (e && e->name[0]) return e->name;
    }
    /* 99 is a created fighter (NETPLAY_CREATED_FIGHTER): My Stats' last fights said "Fighter 99" (Discord, 2026-11-03) */
    if (id == 99) return "Created Fighter";
    next = (next + 1) % 4;
    snprintf(unknown[next], sizeof(unknown[0]), "Fighter %d", id);
    return unknown[next];
}

const char *online_venue_name(int fe_id)
{
    static char unknown[4][24];
    static int next;
    int i;
    load();
    for (i = 0; i < g_venue_count; i++) if (g_venues[i].fe_id == fe_id) return g_venues[i].name;
    if (g_rts_fe && fe_id == g_rts_fe && g_rts_name[0]) return g_rts_name;
    next = (next + 1) % 4;
    snprintf(unknown[next], sizeof(unknown[0]), "Venue %d", fe_id);
    return unknown[next];
}

const OnlineMode *online_mode(int type)
{
    unsigned i;
    for (i = 0; i < sizeof(k_modes) / sizeof(k_modes[0]); i++) if (k_modes[i].type == type) return &k_modes[i];
    return NULL;
}
