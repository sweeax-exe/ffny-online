/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* See eightway_hud.h. How the game draws its fight HUD (read from the code, checked in runs, 2026-12-23):
 *
 * One panel object a fighter (0x110C bytes, "PLAYERHUD"; pointers at 0x39C1C8, 4 of them), built by sub_000B57A0
 * (name, slot) from the locators pos_pN_* and text_pN_* of hud.xsh (N = slot + 1): 14 bars and fires of up to 3
 * quads each (health with its damage layer, momentum, the submission's two meters, danger, the Blazin fire, the
 * right stick), 2 frames (mainBarContainer, tapBarContainer) and texts (name, danger, score, points, combo, limb).
 * sub_000B5710 gives each panel its values out of the fight snapshot (0x340D58, 0x550 bytes, filled every step by
 * sub_001A3D50; the 4 fighters' entries of 0xC8 bytes start at +0x18) and runs its animation (sub_000B1C50);
 * sub_000B5AD0 draws them (sub_000B2350), the centre lettering and the clock. The panel finds its own entry by
 * the number it was built with (+0x10F4, 1..4), which also says left or right (bars and texts mirrored) and top or
 * bottom (bars above or below).
 *
 * With more than 4 fighters every panel is built again here as one of those 4 kinds, for its place on the screen:
 * the corner it belongs to. While the game's code updates or draws a panel, the fighter's entry stands in the
 * entry of that kind, and every corner of a quad (sub_0002E2F0) and every text (sub_000B08C0) is moved and scaled
 * from the game's place to the new one. So the art, the values, the fades and the animations are the game's.
 * Nothing the fight reads is changed: the snapshot is put back before the game's code goes on.
 *
 * All 8 stay inside the strips the widescreen placement knows (top y <= 146, bottom y >= 336; left x <= 300, right
 * x >= 340: ws_place_batch, toolkit nv2a_pb_exec.c), so in widescreen each half goes to its side of the screen. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "eightway.h"
#include "eightway_hud.h"
#include "guest_call.h"

extern void sub_000B57A0(void);         /* build a panel: thiscall (hud), (name, slot) */
extern void sub_000B2140(void);         /* a panel's two halves of the destructor, and the memory */
extern void sub_000B61D0(void);
extern void sub_00029740(void);
extern void sub_000B0DE0(void);         /* a bar's value */
extern void sub_000B1C50(void);         /* a panel's step */
extern void sub_000B2350(void);         /* a panel's drawing */
extern void sub_000B3C30(void);         /* the centre lettering's drawing, and its step */
extern void sub_000B4A70(void);
extern void sub_000B54E0(void);         /* the clock */
extern void sub_000B08C0(void);         /* a text (thiscall; right-aligned, 1, dx, dy) */
extern void sub_000B1B10(void);         /* the panel's reactions: Blazin on / off, */
extern void sub_000B1A40(void);         /* "DANGER!" (low health), */
extern void sub_000B19C0(void);         /* the momentum bar flashing */
extern void sub_00012CF0(void);         /* the game's service by number */
extern void sub_001A3D50_gen(void);     /* the snapshot: the game's own body, on the records' old place */

#define PANELS          0x0039C1C8u     /* 4 pointers */
#define SHOW_HUD        0x0039C1D8u     /* byte: the whole HUD */
#define SHOW_PANELS     0x0039C1D9u     /* byte: the panels and the clock */
#define LETTERING       0x0039C1E0u
#define ACTIVE          0x003BDEFCu     /* 1 for each of the game's 4 slots in the fight */
#define SNAP            0x00340D58u
#define SNAP_BYTES      0x550u
#define ENTRIES         (SNAP + 0x18u)
#define ENTRY_BYTES     0xC8u
#define E_FLAGS         0xC2u           /* an entry's word of flags */
#define E_DANGER        0x20u           /* health under the game's limit */
#define E_BLAZIN_SCENE  0x100u          /* he goes Blazin: the HUD is away until this ends */
#define P_TEXTS         0xB9Cu          /* a panel's 7 texts, 0x6C each: name, danger, score, points, combo, tap, limb */
#define TEXT_BYTES      0x6Cu
#define P_SIGNS         0x10ECu         /* bits 0-2: "DANGER!" is shown */
#define P_OUT           0x1104u         /* byte: knocked out, the panel fades away */
#define HUD_READY       0x61Cu
#define REC_OUT         0x932u          /* bit 0x200: out of the fight */
#define MATCH_MODE      0x003B907Eu     /* bit 2: teams */

#if defined(_MSC_VER)
#define EWH_THREAD __declspec(thread)
#else
#define EWH_THREAD __thread
#endif

/* The panel's place in the game's 640x480: a fighter's panel is about 222 wide there, its outer end at x 51 (589 on
 * the right), its texts from y 37 to 101 (443 to 379 at the bottom). */
#define GAME_OUT_X      51.0f
#define GAME_OUT_Y      36.0f
#define SCALE           0.58f
#define EDGE_X          10.0f
#define EDGE_Y          10.0f
#define STEP_X          137.0f          /* from the outer panel to the inner one */
#define WORD_X          205.0f          /* from the name to the panel's inner end: why a fighter is out stands there */
#define P_SIGN          0x450u          /* the "DANGER!" sign: 3 quads, 0xB8 bytes */
#define SIGN_X          8.0f            /* it moves in by this: the inner one ended at x 303, and widescreen takes what
                                         * passes x 300 for a part of the middle and draws it there */

typedef struct Place { float ax, bx, ay, by; } Place;      /* x' = ax * x + bx */
typedef struct Panel { uint32_t at; int place; } Panel;    /* the guest object, and which of the 8 places */

static Panel s_panel[EW_MAX_SLOTS];
static uint16_t s_flags[EW_MAX_SLOTS];          /* fighters 5..8: their entry's flags of the step before */
static uint32_t s_why[EW_MAX_SLOTS];            /* the result code a fighter went out with */
static uint32_t s_hud;                          /* the HUD object the panels belong to, 0: the game's own 4 */
static EWH_THREAD const Place *t_place;         /* what the running code draws: moved and scaled like this */
static EWH_THREAD uint32_t t_panel;
static uint8_t s_saved[4u * ENTRY_BYTES];       /* the game's 4 entries while one of them is lent */

static uint32_t rec_at(uint32_t k) { return EW_BASE + k * EW_STRIDE; }

/* 0..3: the outer places, as the game has them (top left, top right, bottom left, bottom right); 4..7: beside them */
static Place place_of(int place)
{
    Place p;
    int right = place & 1, bottom = place & 2;
    float x = EDGE_X + (place >= 4 ? STEP_X : 0.0f);
    p.ax = p.ay = SCALE;
    p.bx = right ? (640.0f - x) - SCALE * (640.0f - GAME_OUT_X) : x - SCALE * GAME_OUT_X;
    p.by = bottom ? (480.0f - EDGE_Y) - SCALE * (480.0f - GAME_OUT_Y) : EDGE_Y - SCALE * GAME_OUT_Y;
    return p;
}

static int wanted(void)
{
    return g_ew_actors && g_ew_slots > 4u && MEM32(EW_MATCH + 0xCu) == 4u;
}

static int in_fight(uint32_t k)
{
    if (k >= g_ew_slots || k >= EW_MAX_SLOTS) return 0;
    if (k < 4u) return MEM32(ACTIVE + 4u * k) == 1u;
    return MEM32(rec_at(k) + 0x28u) != 0xFFFFFFFFu && MEM32(ACTIVE + 4u * (g_ew_src[k] & 3u)) == 1u;
}

/* Which place each fighter gets: P1..P4 keep their corners, P5..P8 stand beside them. Teams: one side at the top,
 * the other at the bottom (a side of more than 4 goes on in the other row). */
static void places(int out[EW_MAX_SLOTS])
{
    static const int row[2][4] = { { 0, 1, 4, 5 }, { 2, 3, 6, 7 } };
    uint32_t k, used[2] = { 0, 0 };
    for (k = 0; k < EW_MAX_SLOTS; k++) out[k] = (int)k;
    if (!(MEM8(MATCH_MODE) & 2u)) return;
    for (k = 0; k < g_ew_slots; k++) {
        uint32_t side = eightway_side(k) ? 1u : 0u;
        if (used[side] >= 4u) side ^= 1u;
        out[k] = row[side][used[side]++];
    }
}

static void panel_free(uint32_t at)
{
    if (!at) return;
    guest_call(sub_000B2140, at, 0, NULL);
    guest_call(sub_000B61D0, at, 0, NULL);
    guest_call(sub_00029740, 0, 1, &at);
}

/* The fighters' own entries: 0-3 from the snapshot, 4-7 made by the game's own function from their records. It reads
 * 4 records at the place the game had them (0x3B92E0), which nothing uses now that the records have moved. */
static uint32_t entry_of(uint32_t k) { return EW_BASE + EW_HUD_SNAP_OFF + 0x18u + (k - 4u) * ENTRY_BYTES; }

static void entries_make(void)
{
    uint32_t to = EW_BASE + EW_HUD_SNAP_OFF;
    memcpy((void *)XBOX_PTR(EW_OLD_ACTORS), (const void *)XBOX_PTR(rec_at(4)), 4u * EW_STRIDE);
    guest_call(sub_001A3D50_gen, 0, 1, &to);
    memset((void *)XBOX_PTR(EW_OLD_ACTORS), 0, 4u * EW_STRIDE);
}

/* The game's 4 entries are kept in s_saved between lend_begin and lend_end */
static void lend_begin(void) { memcpy(s_saved, (const void *)XBOX_PTR(ENTRIES), sizeof s_saved); }
static void lend_end(void) { memcpy((void *)XBOX_PTR(ENTRIES), s_saved, sizeof s_saved); t_place = NULL; t_panel = 0; }

static void lend(uint32_t k, Place *p)
{
    uint32_t to = ENTRIES + (uint32_t)(s_panel[k].place & 3) * ENTRY_BYTES;
    memcpy((void *)XBOX_PTR(to), k < 4u ? (const void *)(s_saved + k * ENTRY_BYTES)
                                        : (const void *)XBOX_PTR(entry_of(k)), ENTRY_BYTES);
    *p = place_of(s_panel[k].place);
    t_place = p;
    t_panel = s_panel[k].at;
}

static void build(uint32_t hud, const int place[EW_MAX_SLOTS])
{
    uint32_t k, names = EW_BASE + EW_HUD_NAMES_OFF, own[4], made = 0;
    Place p;
    for (k = 0; k < g_ew_slots; k++) {          /* 5..8: their fighter's name, a copy its source's */
        uint32_t from = MEM32(PANELS + 4u * (k < 4u ? k : g_ew_src[k] & 3u));
        memset((void *)XBOX_PTR(names + k * 0x40u), 0, 0x40u);
        if (k >= 4u && ew_is_own(k)) {
            char name[0x40];
            int i, n = eightway_fighter_name((int)k, name, (int)sizeof name);
            for (i = 0; i < n; i++) if (name[i] >= 'a' && name[i] <= 'z') name[i] -= 0x20;
            if (n > 0) { memcpy((void *)XBOX_PTR(names + k * 0x40u), name, (size_t)n); continue; }
        }
        if (from) memcpy((void *)XBOX_PTR(names + k * 0x40u), (const void *)XBOX_PTR(from + P_TEXTS), 0x3Fu);
    }
    for (k = 0; k < 4u; k++) {
        panel_free(MEM32(PANELS + 4u * k));
        own[k] = 0;
    }
    for (k = 4; k < EW_MAX_SLOTS; k++) { panel_free(s_panel[k].at); s_panel[k].at = 0; }
    lend_begin();
    for (k = 0; k < g_ew_slots; k++) {
        uint32_t kind = (uint32_t)(place[k] & 3), args[2] = { names + k * 0x40u, kind }, i;
        s_panel[k].at = 0;
        s_panel[k].place = place[k];
        s_flags[k] = 0;
        s_why[k] = 0;
        lend(k, &p);
        for (i = 0; i < 4u; i++) MEM32(PANELS + 4u * i) = 0;
        guest_call(sub_000B57A0, hud, 2, args);
        s_panel[k].at = MEM32(PANELS + 4u * kind);
        if (k < 4u) own[k] = s_panel[k].at;
        made += s_panel[k].at != 0;
    }
    lend_end();
    for (k = 0; k < 4u; k++) MEM32(PANELS + 4u * k) = own[k];   /* the game's reactions find P1..P4 here */
    s_hud = hud;
    fprintf(stderr, "[8WAY] %u fight HUD panels built (%s)\n", (unsigned)made,
            (MEM8(MATCH_MODE) & 2u) ? "teams: top against bottom" : "no teams");
}

/* The game tells the HUD about low health and the end of a Blazin scene when a fighter's flags change, and looks at
 * its 4 entries only (sub_000BD860). Without this the HUD stayed away for good once one of fighters 5..8 went
 * Blazin (seen 2026-12-23). */
static void flags_step(uint32_t k)
{
    uint32_t now = MEM16(entry_of(k) + E_FLAGS), changed = now ^ s_flags[k], on = (now & E_DANGER) != 0;
    if (changed & E_DANGER) guest_call(sub_000B1A40, s_panel[k].at, 1, &on);
    if (changed & ~now & E_BLAZIN_SCENE) MEM8(SHOW_PANELS) = 1;
    s_flags[k] = (uint16_t)now;
}

int eightway_hud_active(void) { return s_hud != 0; }

int eightway_hud_update(uint32_t hud)
{
    int place[EW_MAX_SLOTS], moved = 0;
    uint32_t k, b, v;
    Place p;
    if (!wanted() || !MEM8(hud + HUD_READY)) return 0;
    places(place);
    for (k = 0; k < g_ew_slots; k++) moved |= place[k] != s_panel[k].place;
    if (s_hud != hud || moved) build(hud, place);       /* moved: the teams were told after the HUD came up */
    entries_make();
    lend_begin();
    for (k = 0; k < g_ew_slots; k++) {
        uint32_t at = s_panel[k].at, e;
        if (!at || !in_fight(k)) continue;
        lend(k, &p);
        e = ENTRIES + (uint32_t)(s_panel[k].place & 3) * ENTRY_BYTES;
        for (b = 0; b < 4u; b++) {              /* health, its slower layer, momentum's fill, momentum's room */
            float f = b == 2u ? MEMF(e + 0x10u) * MEMF(e + 0x14u) : 0.0f;
            if (b == 2u) memcpy(&v, &f, 4);
            else v = MEM32(e + (b == 0u ? 0x8u : b == 1u ? 0xCu : 0x10u));
            guest_call(sub_000B0DE0, at + b * 0xB8u, 1, &v);
        }
        if (k >= 4u) flags_step(k);
        guest_call(sub_000B1C50, at, 0, NULL);
        if (MEM32(rec_at(k) + REC_OUT) & 0x200u) {
            MEM8(at + P_OUT) = 1;
            MEM32(at + P_SIGNS) &= ~7u;         /* no "DANGER!" any more: the word stands there */
        }
    }
    lend_end();
    guest_call(sub_000B4A70, LETTERING, 0, NULL);
    return 1;
}

/* Why a fighter is out, over his faded panel. The game writes it in big letters beside its 4 panels (sub_000B38D0), and
 * keeps 3 results; with 8 panels there is no room for them and up to 7 fighters go out. */
static void word_draw(uint32_t k)
{
    uint32_t text = EW_BASE + EW_HUD_NAMES_OFF + 0x200u, why = s_why[k], right = s_panel[k].place & 1;
    uint32_t args[4] = { !right, 1u, 0, 0 };
    const char *word = (why & 8u) ? "SUBMIT" : (why & 0x800u) ? "RING OUT" : (why & 0x1A0u) ? "KO" : "OUT";
    memcpy((void *)XBOX_PTR(text), (const void *)XBOX_PTR(s_panel[k].at + P_TEXTS), TEXT_BYTES);
    memset((void *)XBOX_PTR(text), 0, 0x40u);
    memcpy((void *)XBOX_PTR(text), word, strlen(word));
    MEMF(text + 0x40u) += right ? -WORD_X : WORD_X;
    MEM8(text + 0x4Cu) = 0xFF; MEM8(text + 0x4Du) = 0xFF; MEM8(text + 0x4Eu) = 0x50; MEM8(text + 0x4Fu) = 0x28;
    guest_call(sub_000B08C0, text, 4, args);
}

int eightway_hud_draw(uint32_t hud)
{
    uint32_t k, shown = 0, id = 0x18u, prompts, show = MEM8(SHOW_PANELS) != 0, kept[4], arg;
    Place p;
    if (!wanted()) return 0;
    if (!MEM8(SHOW_HUD) || !MEM8(hud + HUD_READY)) return 1;
    if (show && s_hud == hud) {                 /* before the first step the panels are not built yet */
        prompts = guest_call(sub_00012CF0, 0x2FB148u, 1, &id);  /* +0x178: a word a slot, 0 shows its button prompts */
        for (k = 0; k < 4u; k++) kept[k] = prompts ? MEM32(prompts + 0x178u + 4u * k) : 0u;
        lend_begin();
        for (k = 0; k < g_ew_slots; k++) {
            if (!s_panel[k].at || !in_fight(k)) continue;
            lend(k, &p);
            if (prompts)
                MEM32(prompts + 0x178u + 4u * (uint32_t)(s_panel[k].place & 3)) = kept[k < 4u ? k : g_ew_src[k] & 3u];
            guest_call(sub_000B2350, s_panel[k].at, 0, NULL);
            if (MEM8(s_panel[k].at + P_OUT)) word_draw(k);
            shown = 1;
        }
        lend_end();
        for (k = 0; k < 4u && prompts; k++) MEM32(prompts + 0x178u + 4u * k) = kept[k];
    }
    arg = !show;
    guest_call(sub_000B3C30, LETTERING, 1, &arg);
    if (shown) guest_call(sub_000B54E0, hud, 0, NULL);
    return 1;
}

void eightway_hud_reset(void)
{
    uint32_t k;
    /* a new round: the next step builds the panels again (sides and copied fighters may be others) */
    for (k = 4; k < EW_MAX_SLOTS; k++) { panel_free(s_panel[k].at); s_panel[k].at = 0; }
    s_hud = 0;
}

void eightway_hud_event(int event)
{
    uint32_t data = MEM32(g_esp + 8u), k, on;
    if (!s_hud || !data) return;
    k = MEM32(data);
    if (k < 4u || k >= EW_MAX_SLOTS || !s_panel[k].at || !in_fight(k)) return;  /* P1..P4: the game's own code */
    on = event == EWH_MOMENTUM ? MEM8(data + 4u) == 1u : event == EWH_BLAZIN_ON;
    guest_call(event == EWH_MOMENTUM ? sub_000B19C0 : sub_000B1B10, s_panel[k].at, 1, &on);
}

void eightway_hud_result(uint32_t losers, uint32_t code)
{
    uint32_t i, k;
    if (g_ew_slots <= 4u || !losers) return;
    for (i = 0; i < EW_MAX_SLOTS && (k = MEM32(losers + 4u * i)) < EW_MAX_SLOTS; i++)
        if (!s_why[k]) s_why[k] = code;
}

void eightway_hud_corner_word(void)
{
    /* (result, dx, dy): dx 0 is the middle of the screen (the end of the fight). The others stay, out of the picture:
     * the game counts them and its announcer speaks with them. */
    if (s_hud && MEM32(g_esp + 4u) != 0xFFFFFFFFu && MEMF(g_esp + 8u) != 0.0f) MEMF(g_esp + 8u) *= 100.0f;
}

/* a panel is being built: its quads get their corners before it is in s_panel */
void eightway_hud_panel(void) { if (t_place) t_panel = g_ecx; }

/* the quad (its 2D object) is one of the 3 of the panel's "DANGER!" */
static int is_sign(uint32_t object)
{
    uint32_t sign = t_panel + P_SIGN;
    return t_panel && object && (object == MEM32(sign + 4u) || object == MEM32(sign + 0x28u) || object == MEM32(sign + 0x4Cu));
}

void eightway_hud_vertex(void)
{
    if (!t_place) return;
    if (is_sign(g_ecx)) MEMF(g_esp + 8u) += (MEM32(t_panel + 0x10F4u) & 1u) ? -SIGN_X : SIGN_X;
    MEMF(g_esp + 8u) = MEMF(g_esp + 8u) * t_place->ax + t_place->bx;
    MEMF(g_esp + 0xCu) = MEMF(g_esp + 0xCu) * t_place->ay + t_place->by;
}

void eightway_hud_text(void (*draw)(void))
{
    uint32_t text = g_ecx, x, y, scale;
    float fx, fy;
    if (!t_place) { draw(); return; }
    x = MEM32(text + 0x40u); y = MEM32(text + 0x44u); scale = MEM32(text + 0x68u);
    fx = MEMF(text + 0x40u); fy = MEMF(text + 0x44u);
    MEMF(text + 0x40u) = fx * t_place->ax + t_place->bx;
    MEMF(text + 0x44u) = fy * t_place->ay + t_place->by;
    MEMF(text + 0x68u) = MEMF(text + 0x68u) * t_place->ay;
    MEMF(g_esp + 0xCu) = MEMF(g_esp + 0xCu) * t_place->ax;  /* its own small shift (the points sliding in) */
    MEMF(g_esp + 0x10u) = MEMF(g_esp + 0x10u) * t_place->ay;
    draw();
    MEM32(text + 0x40u) = x; MEM32(text + 0x44u) = y; MEM32(text + 0x68u) = scale;
}
