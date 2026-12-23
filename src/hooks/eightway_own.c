/* FFNY 8-Way: fighters 5..8 of their own (see eightway.h, "fighters 5..8 of their own").
 *
 * The front end keeps 4 fighters: four entries a field in its match data (the game data object + 0xC0, which the
 * match reads through match + 0x2FF5C). Game.StartGame fills them from the four fighter ids in the game data. So for
 * slots 4..7 the game's own Game.StartGame runs once more BEFORE the real one, with their ids in place of the four;
 * what it filled is kept in the block (EW_FE2_OFF) and the game data is put back. From there on each loader that reads
 * the four entries reads the second copy for slots 4..7:
 *   the match set-up (sub_000871F0)       -> eightway_own_setup, into the set-up mirror
 *   models and textures (sub_0008B440)    -> EW_FE / EW_FEI in its moved copy
 *   move animations (sub_00087090)        -> eightway_own_moves: a second bank of 4 sets (EW_WRES_OFF)
 *   AI files (sub_000C9110)               -> eightway_own_ai: the same loader on a second list of 4 files
 * All of it is guest memory of the block or the game's heap: nothing here is host state of a running fight but the
 * match's own description (s_extra, g_ew_own, g_ew_src), which does not change during a fight. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "eightway.h"
#include "fighter_skins.h"
#include "guest_call.h"
#include "netplay.h"

extern void sub_000C9110_gen(void);     /* the AI load: thiscall (list of 4 files) */
extern void sub_000294D0(void);         /* frees a loaded file: cdecl (pointer) */
extern void sub_0009FDC0(void);         /* a move bank's constructor: thiscall */
extern void sub_000A02E0(void);         /* loads one set: thiscall (set, character index + 1) */
extern void sub_0009FE50_gen(void);     /* frees a bank's sets: thiscall */
void new_fighters_start_game_done(uint32_t gd);
void fighter_skins_start_game_done(uint32_t gd);

#define GD_FE           0xC0u           /* the match data in the game data object */
#define GD_KEEP_FROM    0xC0u           /* what Game.StartGame writes there: kept over the extra run */
#define GD_KEEP_BYTES   0x300u          /* .. 0x3BF (0x3A0, 0x3B4, 0x3B8 are its last) */
#define GD_MODE         0x344u          /* 1: Battle (the four fighter ids count) */
#define GD_FIGHTER      0x1AAAu         /* + 5 * slot: the fighter byte */
#define GD_TAIL         0x1AC2u         /* .. 0x1AE3: the venue's row, flags */
#define GD_TAIL_BYTES   0x22u
#define HERO_ID         0x63            /* the created fighter: needs a profile, not here */
/* fields of the match data (+ 4 * slot unless said otherwise) */
#define FE_CORE         0xA8u
#define FE_CORE_AI      0xC8u
#define FE_LEVEL        0xD8u
#define FE_BLAZINS      0x18u           /* 4 words a slot */
#define FE_STATS_ON     0x1ECu          /* a byte a slot */
#define FE_STATS        0x1F0u          /* 7 words a slot */
#define FE_NAME         0x158u
/* the AI manager (match + 0x2DC44): its file, 4 x EW_AI_BYTES, ..., + 0x2308 the 4 skills as loaded */
#define AIM_SKILLS      0x2308u
#define AI_SKILL        0x7CCu
#define EW_AIM_OFF      (EW_AI_COPY_OFF - 4u)   /* the second manager: its 4 AIs are the block's AI copies */

static EwFighter s_extra[4] = { { -1, 0, 0, -1, -1 }, { -1, 0, 0, -1, -1 }, { -1, 0, 0, -1, -1 }, { -1, 0, 0, -1, -1 } };
static int s_count;                     /* the fighters asked for; 0: RECOMP_8WAY_FIGHTERS as read with the block */
static int s_set, s_env_read;
static int s_due;                       /* the count was set for the next Game.StartGame, which takes it */
static int s_fe_first[4] = { -1, -1, -1, -1 };  /* the ids of slots 0..3 at the last Game.StartGame */
static int s_moves_loaded, s_ai_loaded;
uint8_t g_ew_own[8];
uint32_t g_ew_hist;

void eightway_set_match(int count, const EwFighter extra[4])
{
    int i;
    s_count = count < 4 ? 4 : count > EW_MAX_SLOTS ? EW_MAX_SLOTS : count;
    s_set = 1;
    s_due = 1;
    for (i = 0; i < 4; i++) {
        if (extra) s_extra[i] = extra[i];
        else s_extra[i].fighter = -1, s_extra[i].skin = 0, s_extra[i].human = 0, s_extra[i].level = s_extra[i].side = -1;
    }
}

/* Tests: RECOMP_8WAY_CHARS=<ids of slots 4..7>, RECOMP_8WAY_SKINS, RECOMP_8WAY_HUMANS (0/1 each), RECOMP_8WAY_LEVELS,
 * RECOMP_8WAY_SIDES: four numbers each, for slots 4..7; how many fight: RECOMP_8WAY_FIGHTERS (eightway.c). */
static void env_list(const char *name, int *at0)
{
    const char *e = getenv(name);
    int i;
    for (i = 0; e && *e && i < 4; i++) {
        char *end;
        long v = strtol(e, &end, 0);
        if (end == e) break;
        *(int *)((char *)at0 + (size_t)i * sizeof(EwFighter)) = (int)v;
        e = *end == ',' ? end + 1 : end;
    }
}

static void env_read(void)
{
    if (s_env_read) return;
    s_env_read = 1;
    if (s_set) return;
    env_list("RECOMP_8WAY_CHARS", &s_extra[0].fighter);
    env_list("RECOMP_8WAY_SKINS", &s_extra[0].skin);
    env_list("RECOMP_8WAY_HUMANS", &s_extra[0].human);
    env_list("RECOMP_8WAY_LEVELS", &s_extra[0].level);
    env_list("RECOMP_8WAY_SIDES", &s_extra[0].side);
}

int eightway_fighter(int slot)
{
    if (slot < 0 || slot >= EW_MAX_SLOTS || (uint32_t)slot >= g_ew_slots) return -1;
    if (slot < 4) return s_fe_first[slot];
    return g_ew_own[slot] ? s_extra[slot - 4].fighter : s_fe_first[g_ew_src[slot] & 3u];
}

int eightway_fighter_name(int slot, char *out, int size)
{
    uint32_t p, fe = MEM32(EW_MATCH + 0x2FF5Cu);
    int n = 0;
    if (size <= 0) return 0;
    out[0] = 0;
    if (slot < 0 || (uint32_t)slot >= g_ew_slots || fe < 0x10000u) return 0;
    p = MEM32(EW_FE(fe, slot) + EW_FEI(slot) * 4u + FE_NAME);
    if (p < 0x10000u) return 0;
    while (n < size - 1 && MEM8(p + (uint32_t)n)) { out[n] = (char)MEM8(p + (uint32_t)n); n++; }
    out[n] = 0;
    return n;
}

uint32_t eightway_setup_at(uint32_t slot, uint32_t first, uint32_t size)
{
    return slot < 4u ? first + slot * size : eightway_actors() + EW_MIRROR + (first - EW_SETUP_START) + (slot - 4u) * size;
}

uint32_t eightway_pad_row(uint32_t slot)
{
    uint32_t pad = MEM32(eightway_setup_at(slot, 0x3B9098u, 4u));
    return pad < 8u ? EW_PADROW(0x3B8F48u + pad * 0x20u) : 0u;
}

/* ---- Game.StartGame ---- */

/* The fight set-up and the Story's start: Story builds its fights without the count of the last match (its mode is 0) */
void eightway_not_battle(void)
{
    uint32_t gd = MEM32(0x2FB148u + 0x18u * 4u);
    if (!s_set || g_ew_slots <= 4u || gd < 0x10000u || MEM32(gd + GD_MODE) == 1u) return;
    fprintf(stderr, "[8WAY] not a Battle match (mode %u): the game's own 4 fighters\n", (unsigned)MEM32(gd + GD_MODE));
    eightway_set_match(4, NULL);
    s_due = 0;
    g_ew_slots = 4;
    memset(g_ew_own, 0, sizeof g_ew_own);
}

void eightway_on_funccall(const char *text)
{
    if (!s_set || g_ew_slots <= 4u || strncmp(text, "Game.StartStoryMode", 19)) return;
    eightway_set_match(4, NULL);
    s_due = 0;
    g_ew_slots = 4;
    memset(g_ew_own, 0, sizeof g_ew_own);
}

void eightway_start_game(void (*real)(void), uint32_t gd)
{
    uint32_t base = eightway_actors(), args[3], game = g_ecx, k;
    uint8_t keep[GD_KEEP_BYTES], tail[GD_TAIL_BYTES], ids[4];
    GuestRegs regs;
    int any = 0;
    memset(g_ew_own, 0, sizeof g_ew_own);
    if (gd < 0x10000u) return;
    for (k = 0; k < 4; k++) s_fe_first[k] = MEM8(gd + GD_FIGHTER + 5u * k);
    env_read();
    /* A match from the game's own menus (nobody said who fights in slots 4..) and one of another mode have the game's 4.
     * A Rematch does not come here and keeps its count. */
    if (s_set && (!s_due || MEM32(gd + GD_MODE) != 1u)) eightway_set_match(4, NULL);
    s_due = 0;
    if (s_set) g_ew_slots = (uint32_t)s_count;
    if (g_ew_slots <= 4u || !real || MEM32(gd + GD_MODE) != 1u) return;
    for (k = 4; k < g_ew_slots; k++) {
        int id = s_extra[k - 4u].fighter;
        if (id >= 0 && id < 256 && id != HERO_ID) any = 1;
    }
    if (!any) return;
    for (k = 0; k < 3; k++) args[k] = MEM32(g_esp + 4u * k);        /* the return address and the two arguments */
    guest_regs_save(&regs);
    memcpy(keep, (const void *)XBOX_PTR(gd + GD_KEEP_FROM), sizeof keep);
    memcpy(tail, (const void *)XBOX_PTR(gd + GD_TAIL), sizeof tail);
    for (k = 0; k < 4; k++) {
        int id = k + 4u < g_ew_slots ? s_extra[k].fighter : -1;
        ids[k] = MEM8(gd + GD_FIGHTER + 5u * k);
        MEM8(gd + GD_FIGHTER + 5u * k) = (uint8_t)(id >= 0 && id < 256 && id != HERO_ID ? id : 0xFF);
        fighter_skins_set_slot((int)k + 4, id, s_extra[k].skin);
    }
    real();
    guest_regs_restore(&regs);
    fighter_skins_extra(1);             /* skins of slots 4..7 for entries 0..3 */
    new_fighters_start_game_done(gd);
    fighter_skins_start_game_done(gd);
    fighter_skins_extra(0);
    memcpy((void *)XBOX_PTR(base + EW_FE2_OFF), (const void *)XBOX_PTR(gd + GD_FE), EW_FE_BYTES);
    memcpy((void *)XBOX_PTR(gd + GD_KEEP_FROM), keep, sizeof keep);
    memcpy((void *)XBOX_PTR(gd + GD_TAIL), tail, sizeof tail);
    for (k = 0; k < 4; k++) MEM8(gd + GD_FIGHTER + 5u * k) = ids[k];
    for (k = 0; k < 3; k++) MEM32(g_esp + 4u * k) = args[k];
    g_ecx = game;
    for (k = 4; k < g_ew_slots; k++) {
        uint32_t core = MEM32(base + EW_FE2_OFF + FE_CORE + 4u * (k - 4u));
        g_ew_own[k] = s_extra[k - 4u].fighter >= 0 && core != 0xFFFFFFFFu;
        if (!g_ew_own[k])
            fprintf(stderr, "[8WAY] slot %u: no fighter %d here: a copy\n", (unsigned)k, s_extra[k - 4u].fighter);
        MEM8(base + EW_FE2_OFF + 0x128u + (k - 4u)) = 0;            /* never a created fighter */
    }
}

/* ---- the fight ---- */

void eightway_own_setup(uint32_t k)
{
    uint32_t base = g_ew_actors, i = k - 4u, fe = base + EW_FE2_OFF, w;
    char name[40];
    if (!ew_is_own(k)) return;
    MEM32(eightway_setup_at(k, 0x3B90B8u, 4u)) = MEM32(fe + FE_CORE + 4u * i) - 1u;     /* as sub_000871F0 */
    MEM32(eightway_setup_at(k, 0x3B9278u, 4u)) = MEM32(fe + FE_CORE_AI + 4u * i);
    if (s_extra[i].level >= 0) MEM32(eightway_setup_at(k, 0x3B90A8u, 4u)) = (uint32_t)s_extra[i].level;
    for (w = 0; w < 4; w++)
        MEM32(eightway_setup_at(k, 0x3B9288u, 16u) + 4u * w) = MEM32(fe + FE_BLAZINS + 16u * i + 4u * w);
    for (w = 0; w < 7; w++)         /* 0x2E1030: the set-up's defaults, for a fighter without stats of its own */
        MEM32(eightway_setup_at(k, 0x3B9128u, 0x1Cu) + 4u * w) = MEM8(fe + FE_STATS_ON + i) == 1u ?
            MEM32(fe + FE_STATS + 0x1Cu * i + 4u * w) : MEM32(0x2E1030u + (0x3B9128u - EW_SETUP_START) + 0x1Cu * i + 4u * w);
    eightway_fighter_name((int)k, name, (int)sizeof name);
    fprintf(stderr, "[8WAY] slot %u: fighter %d \"%s\" (character %d), %s, CPU level %u\n", (unsigned)k,
            s_extra[i].fighter, name, (int)MEM32(eightway_setup_at(k, 0x3B90B8u, 4u)), s_extra[i].human ? "human" : "CPU",
            (unsigned)MEM32(eightway_setup_at(k, 0x3B90A8u, 4u)));
}

int eightway_human(uint32_t k) { return k >= 4u && k < 8u && s_extra[k - 4u].human == 1; }

int eightway_side(uint32_t k)
{
    if (k < 4u) return k >= 2u;
    if (k < 8u && (s_extra[k - 4u].side == 0 || s_extra[k - 4u].side == 1)) return s_extra[k - 4u].side;
    if (g_ew_slots == 8u) return k >= 6u;       /* 4 against 4: slot ^ 1 stays a team mate, as in the game's 2 against 2 */
    return (int)(k & 1u);                       /* 5 to 7: 0, 1, 4, 6 against 2, 3, 5 */
}

/* ---- move animations ---- */

/* A move without an animation has no length: a grab then ended and started again for ever in one step. A set (sub_000A02E0):
 * + 4 the number of moves, + 0xC a row of 16 bytes each, + 4 and + 8 of it the attacker's and the victim's animation. */
static void check_set(const char *what, uint32_t slot, uint32_t set)
{
    uint32_t n = MEM32(set + 4u), rows = MEM32(set + 0xCu), i, a = 0, b = 0;
    if (rows < 0x10000u) n = 0;
    for (i = 0; i < n && i < 4096u; i++) {
        a += MEM32(rows + 16u * i + 4u) == 0xFFFFFFFFu;
        b += MEM32(rows + 16u * i + 8u) == 0xFFFFFFFFu;
    }
    fprintf(stderr, "[8WAY] slot %u: %s move set, character %u: %u moves, without an animation: attacker %u, victim %u%s\n",
            (unsigned)slot, what, (unsigned)MEM32(eightway_setup_at(slot, 0x3B90B8u, 4u)), (unsigned)n, (unsigned)a, (unsigned)b,
            n ? "" : " (NOT LOADED)");
}

void eightway_own_moves(int load)
{
    uint32_t bank = eightway_actors() + EW_WRES_OFF, k, args[2];
    if (!load) {
        if (s_moves_loaded) guest_call(sub_0009FE50_gen, bank, 0, NULL);
        s_moves_loaded = 0;
        return;
    }
    if (!EW_WIDE || (MEM32(EW_MATCH + 0x2B9ECu) & 0x200u) == 0) return;
    for (k = 0; g_ew_guard && k < 4u; k++) check_set("the game's", k, EW_MATCH + 0x488u + k * 0x2Cu);
    for (k = 4; k < g_ew_slots; k++) {
        if (!g_ew_own[k]) continue;
        if (!s_moves_loaded) {
            memset((void *)XBOX_PTR(bank), 0, 0xB8u);
            guest_call(sub_0009FDC0, bank, 0, NULL);
            s_moves_loaded = 1;
        }
        args[0] = k - 4u;
        args[1] = MEM32(eightway_setup_at(k, 0x3B90B8u, 4u)) + 1u;
        guest_call(sub_000A02E0, bank, 2, args);
        check_set("own", k, bank + (k - 4u) * 0x2Cu);
    }
}

/* ---- AI files ---- */

static void put_text(uint32_t at, const char *s)
{
    uint32_t i;
    for (i = 0; i < 0x20u; i++) { MEM8(at + i) = (uint8_t)*s; if (*s) s++; }
}

/* The list (sub_000D6EE0 makes the game's): the venue's name, + 0x24 a file name of 0x20 bytes a slot, + 0xA4 the level
 * the file is read for, + 0xB4 1 for three special characters. */
void eightway_own_ai(uint32_t desc)
{
    uint32_t base = eightway_actors(), d = base + EW_DESC_OFF, m = base + EW_AIM_OFF, k, file;
    char name[24];
    s_ai_loaded = 0;
    if (!EW_WIDE || !(g_ew_own[4] | g_ew_own[5] | g_ew_own[6] | g_ew_own[7])) return;
    memcpy((void *)XBOX_PTR(d), (const void *)XBOX_PTR(desc), 0xC4u);
    for (k = 4; k < 8u; k++) {
        uint32_t i = k - 4u, core = MEM32(eightway_setup_at(k, 0x3B9278u, 4u));
        uint32_t level = MEM32(eightway_setup_at(k, 0x3B90A8u, 4u));
        name[0] = 0;
        if (k < g_ew_slots && g_ew_own[k]) {
            int classic = core >= 0x57u && core <= 0x8Du;
            if (!core) core = MEM32(eightway_setup_at(k, 0x3B90B8u, 4u)) + 1u;
            snprintf(name, sizeof name, classic ? "char%04d" : MEM32(EW_SETUP_START) == 2u ? "cha%05d" : "char%04d",
                     classic ? 1 : (int)core);
        }
        put_text(d + 0x24u + 0x20u * i, name);
        MEM32(d + 0xA4u + 4u * i) = MEM32(eightway_setup_at(k, 0x3B9088u, 4u)) ? level : 1u;
        MEM32(d + 0xB4u + 4u * i) = core == 0x2B30u || core == 0x2F17u || core == 0x3312u;
    }
    MEM32(m) = 0;
    s_ai_loaded = 1;                    /* eightway_ai_links: slots 4.. have theirs */
    guest_call(sub_000C9110_gen, m, 1, &d);
    file = MEM32(m);                    /* the venue's AI file, loaded twice now: the game's own load comes next */
    MEM32(m) = 0;
    if (file) guest_call(sub_000294D0, 0, 1, &file);
}

int eightway_own_ai_ready(uint32_t k) { return s_ai_loaded && ew_is_own(k); }

/* sub_000C8820 (entry; thiscall (seed, matches so far)) sets the skill of the game's four AIs: the file's plus a step a
 * rematch, 1..100. The same for slots 4.. here. */
void eightway_ai_skill(void)
{
    uint32_t base = g_ew_actors, k, m = base + EW_AIM_OFF;
    int32_t n = (int32_t)MEM32(g_esp + 8u);
    if (!EW_WIDE) return;
    for (k = 4; k < g_ew_slots; k++) {
        int32_t add = 0, v;
        if (!eightway_own_ai_ready(k)) continue;
        if (MEM32(eightway_setup_at(k, 0x3B9088u, 4u)) && MEM32(EW_SETUP_START) == 2u &&
            MEM32(eightway_setup_at(k, 0x3B9278u, 4u)) != 0x157C1u)
            add = (int32_t)MEM32(0x2AE3A4u + 4u * (uint32_t)(n < 0 ? 0 : n > 5 ? 5 : n));
        v = add + (int32_t)MEM32(m + AIM_SKILLS + 4u * (k - 4u));
        MEM32(base + EW_AI_COPY_OFF + (k - 4u) * EW_AI_BYTES + AI_SKILL) = (uint32_t)(v < 1 ? 1 : v > 100 ? 100 : v);
    }
}

/* before the AI writes this step's pads: rows 4..7 at rest, as the pad reader leaves rows 0..3 without a pad */
void eightway_pads_rest(void) { memset((void *)XBOX_PTR(g_ew_actors + EW_T_PADS), 0, 0x80u); }

/* sub_001AD260 (AI state at a match's start): what the game clears for slots 0..3 */
void eightway_ai_rest(void)
{
    uint32_t i;
    MEM32(g_ew_actors + EW_T_S3BF328) = 0;
    for (i = 0; i < EW_HIST_BYTES; i += 4u) MEM32(0x3BFE90u + g_ew_hist * 20u + i) = 0xFFFFFFFFu;
}

/* sub_001C2400: an own move list goes to the first slot with that character; the later ones get a copy (0..3: the
 * game's own loop, right after this). */
void eightway_char_moves(void)
{
    uint32_t i, j;
    for (j = 4; j < g_ew_slots; j++) {
        uint32_t c = MEM32(eightway_setup_at(j, 0x3B90B8u, 4u));
        for (i = 0; i < j; i++)
            if (MEM32(eightway_setup_at(i, 0x3B90B8u, 4u)) == c) {
                memcpy((void *)XBOX_PTR(g_ew_actors + EW_T_S3C81F8 + (j - 4u) * 0x118u),
                       (const void *)XBOX_PTR(EW_IX(0x3C81F8u, 0x118u, EW_T_S3C81F8, 0x3C81F8u + i * 0x118u)), 0x118u);
                break;
            }
    }
}

/* ---- where they start ----
 *
 * The game has 4 places a venue and match class at 0x3C0540 [venue * 4 + class][slot] (x, z): class 0 one against
 * one, 1 teams, 2 three, 3 four. Slots 4.. ran on into the next class or venue. Free for all: between two neighbours of
 * the four (the middles of the figure's sides); teams: see below. Sums and products of the table only. */
static void start_place(uint32_t cls, uint32_t k, float *x, float *z)
{
    uint32_t at = 0x3C0540u + ((MEM32(0x3B9084u) * 4u + cls) * 4u + k) * 8u;
    *x = MEMF(at);
    *z = MEMF(at + 4u);
}

void eightway_start_pos(uint32_t rec)
{
    static const uint8_t ring[4][2] = { { 0, 1 }, { 3, 2 }, { 1, 3 }, { 2, 0 } };   /* indexes into order[] */
    uint32_t k = MEM32(rec + 0x28u), mode = MEM8(0x3B907Eu), order[4] = { 0, 1, 2, 3 }, i;
    float x[4], z[4], px, pz;
    if (k < 4u || k >= 8u) return;
    for (i = 0; i < 4; i++) start_place(mode & 2u ? 1u : 3u, i, &x[i], &z[i]);
    if (mode & 2u) {
        /* beside the pair of its side: the third and fourth of a side stand behind the pair's gap and in it */
        uint32_t side = (uint32_t)eightway_side(k), a = side * 2u, n = 0;
        float mx = (x[a] + x[a + 1u]) * 0.5f, mz = (z[a] + z[a + 1u]) * 0.5f;
        float ox = (x[2u - a] + x[3u - a]) * 0.5f, oz = (z[2u - a] + z[3u - a]) * 0.5f, f;
        for (i = 4; i < k; i++) n += (uint32_t)eightway_side(i) == side;
        f = n == 0 ? 0.2f : n == 1 ? -0.2f : n == 2 ? 0.35f : -0.35f;       /* towards the other side, or away */
        px = mx + (ox - mx) * f;
        pz = mz + (oz - mz) * f;
    } else {
        float far = -1.0f;              /* order: 0, two neighbours, the one across from 0 */
        uint32_t across = 3;
        for (i = 1; i < 4; i++) {
            float dx = x[i] - x[0], dz = z[i] - z[0], d = dx * dx + dz * dz;
            if (d > far) far = d, across = i;
        }
        order[3] = across;
        order[1] = across == 1u ? 2u : 1u;
        order[2] = across == 3u ? 2u : 3u;
        i = k - 4u;
        px = (x[order[ring[i][0]]] + x[order[ring[i][1]]]) * 0.5f;
        pz = (z[order[ring[i][0]]] + z[order[ring[i][1]]]) * 0.5f;
    }
    fprintf(stderr, "[8WAY] slot %u starts at %.1f %.1f (the four: %.1f %.1f, %.1f %.1f, %.1f %.1f, %.1f %.1f)\n", (unsigned)k,
            (double)px, (double)pz, (double)x[0], (double)z[0], (double)x[1], (double)z[1], (double)x[2], (double)z[2],
            (double)x[3], (double)z[3]);
    MEMF(rec + 0x44u) = px;
    MEMF(rec + 0x4Cu) = pz;
}

/* ---- opponent, partner, side (sub_001B3110, a record's set-up) ----
 *
 * The game: + 0 the opponent (slot ^ 3), + 4 the partner (slot ^ 1, teams), + 0x937 bit 4 the second side (slots 2, 3).
 * Slots 4..: the side from the match's description; the partner is slot ^ 1 or the next slot of the same side, the opponent the
 * next slot of the other (free for all: slot ^ 3, or the slot after it if that one is empty). */
uint32_t eightway_mate(uint32_t rec, uint32_t other)
{
    uint32_t end = g_ew_actors + g_ew_slots * EW_STRIDE;
    if (rec != other && (MEM8(0x3B907Eu) & 2u) && rec >= g_ew_actors && rec < end && other >= g_ew_actors && other < end &&
        ((MEM8(rec + 0x937u) ^ MEM8(other + 0x937u)) & 4u) == 0)
        return other;
    return MEM32(rec + 8u);
}

void eightway_links(uint32_t rec)
{
    uint32_t k = MEM32(rec + 0x28u), n = g_ew_slots, j, mode = MEM8(0x3B907Eu);
    if (k < 4u || k >= n) return;
    if (mode & 2u) {
        int side = eightway_side(k);
        uint32_t partner = 0, other = 0;
        for (j = 1; j < n; j++) {
            uint32_t o = (k + j) % n, r = g_ew_actors + o * EW_STRIDE;
            if (eightway_side(o) == side) { if (!partner) partner = r; }
            else if (!other) other = r;
        }
        if ((k ^ 1u) < n && eightway_side(k ^ 1u) == side) partner = g_ew_actors + (k ^ 1u) * EW_STRIDE;
        MEM32(rec) = other;
        MEM32(rec + 4u) = partner;
        MEM8(rec + 0x937u) = (uint8_t)((MEM8(rec + 0x937u) & ~4u) | (side ? 4u : 0u));
    } else if ((k ^ 3u) >= n) {
        MEM32(rec) = g_ew_actors + ((k + 1u) % n) * EW_STRIDE;
    }
}

/* ---- who is out, who won ---- */

extern void sub_001A6A80(void);         /* writes a result: cdecl (winners, losers, code), lists of slots ended by -1 */
extern void sub_001A9870(void);         /* the arena kind 4: which of the fallers the camera follows: cdecl (list) */
extern void sub_001BC730(void);         /* the match's dice: cdecl (chance), 0 or 1 */

static uint32_t rec_at(uint32_t k) { return g_ew_actors + k * EW_STRIDE; }
static int is_out(uint32_t k) { return MEM32(rec_at(k) + 0x28u) == 0xFFFFFFFFu || (MEM32(rec_at(k) + 0x932u) & 0x200u) != 0; }
static int marked_side(uint32_t k) { return (MEM8(rec_at(k) + 0x937u) & 4u) != 0; }

uint32_t eightway_standing(void)
{
    uint32_t k, m = 0;
    if (g_ew_actors) for (k = 0; k < g_ew_slots; k++) if (!is_out(k)) m |= 1u << k;
    return m;
}

uint32_t eightway_winners(void)
{
    uint32_t k, j, m = eightway_standing(), out = m;
    if (!(MEM8(0x3B907Eu) & 2u)) return m;
    for (k = 0; k < g_ew_slots; k++) {
        if (MEM32(rec_at(k) + 0x28u) == 0xFFFFFFFFu) continue;
        for (j = 0; j < g_ew_slots; j++)
            if ((m >> j & 1u) && marked_side(j) == marked_side(k)) out |= 1u << k;
    }
    return out;
}

/* sub_001A7140 names the fighter the loser faced as the winner: with more than 4 that one may be out already */
uint32_t eightway_winner(uint32_t loser, uint32_t slot)
{
    uint32_t k, me = (loser - g_ew_actors) / EW_STRIDE;
    int team = (MEM8(0x3B907Eu) & 2u) != 0;
    if (slot < g_ew_slots && slot != me && !is_out(slot) && !(team && marked_side(slot) == marked_side(me))) return slot;
    for (k = 0; k < g_ew_slots; k++)
        if (k != me && !is_out(k) && !(team && marked_side(k) == marked_side(me))) return k;
    return slot;
}

/* three lists of up to 8 slots, each ended by -1: nobody, the winners, the losers */
static uint32_t result_list(uint32_t which) { return g_ew_actors + EW_RESULT_OFF + which * 0x24u; }

static void result(uint32_t winners, uint32_t losers, uint32_t code)
{
    uint32_t a[3];
    a[0] = winners; a[1] = losers; a[2] = code;
    guest_call(sub_001A6A80, 0, 3, a);
}

/* sub_001A7140 in arena kind 4, for more than 4 fighters: everybody marked 8 in + 0x932 goes out in the same step. As the
 * game does it for its 4 records. 1: done (its result in eax: 1 when the fight is over); 0: nobody fell. */
int eightway_fallers(void)
{
    uint32_t none = result_list(0), up = result_list(1), down = result_list(2), k, i, a = 0, c = 0, side[2] = { 0, 0 }, code;
    if (MEM32(0x3B9084u) != 4u) return 0;
    for (i = 0; i < 27u; i++) MEM32(none + 4u * i) = 0xFFFFFFFFu;
    for (k = 0; k < g_ew_slots; k++) {
        if (is_out(k)) continue;
        if (MEM8(rec_at(k) + 0x932u) & 8u) {
            MEM8(rec_at(k) + 0x932u) &= 0xF7u;
            MEM32(down + 4u * a) = k;
            a++;
        } else {
            MEM32(up + 4u * c) = k;
            c++;
            side[marked_side(k)]++;
        }
    }
    if (!a) return 0;
    code = a == 2u ? 0x1000u : a == 3u ? 0x2000u : a > 3u ? 0x4000u : 0u;
    guest_call(sub_001A9870, 0, 1, &down);
    if (c > 1u && (!(MEM8(0x3B907Eu) & 2u) || (side[0] && side[1]))) {
        result(none, down, 0x100u | (a == 2u ? 0x1000u : 0u));
        g_eax = 0;
        return 1;
    }
    if (c) {
        MEM32(0x3B8F3Cu) = MEM32(up);
        MEM32(0x3B8F40u) = MEM32(up);
        result(up, down, 0x101u | (a > 3u ? 0x2000u : code));
    } else {
        result(none, down, 0x105u | code);
    }
    MEM32(0x3B9054u) |= 8u;
    g_eax = 1;
    return 1;
}

/* sub_001A6E40 for more than 4 fighters: the time is over. Teams with the rule on (0x3B907C bit 0x40): the side with more
 * health left (the mean of its fighters) wins; the same health: the match's dice. Else nobody wins, as in the game. */
void eightway_time_up(uint32_t code)
{
    uint32_t none = result_list(0), list[2], n[2] = { 0, 0 }, k, i, half = 0x3F000000u, w;
    int64_t health[2] = { 0, 0 }, a, b;
    list[0] = result_list(1);
    list[1] = result_list(2);
    for (i = 0; i < 27u; i++) MEM32(none + 4u * i) = 0xFFFFFFFFu;
    if (!(MEM8(0x3B907Cu) & 0x40u) || !(MEM8(0x3B907Eu) & 2u)) {
        result(none, none, code | 1u | (code & 0x40u ? 0u : 4u));
        return;
    }
    for (k = 0; k < g_ew_slots; k++) {
        uint32_t s;
        if (MEM32(rec_at(k) + 0x28u) == 0xFFFFFFFFu) continue;
        s = (uint32_t)marked_side(k);
        if (!is_out(k)) health[s] += (int32_t)MEM32(rec_at(k) + 0x480u);
        MEM32(list[s] + 4u * n[s]) = k;
        n[s]++;
    }
    a = health[0] * (int64_t)(n[1] ? n[1] : 1u);     /* the two means compared without a division */
    b = health[1] * (int64_t)(n[0] ? n[0] : 1u);
    w = a > b ? 0u : b > a ? 1u : (guest_call(sub_001BC730, 0, 1, &half) ? 0u : 1u);
    result(list[w], list[1u - w], code | 3u);
}
