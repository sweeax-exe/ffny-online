/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The match summary for 5 to 8 fighters. With 2 to 4 nothing here runs and the screen is the game's.
 *
 * How the game does it (read from the code and the player's own screens.viv, 2026-12-23): at the end of a match
 * sub_00065FD0 counts each fighter's awards (sub_00065AA0: 38 numbers a fighter in the scoring object, at the game
 * data + 0x3BC) out of his statistics (0x3BE160, 0x130 bytes a slot, which the 8-way tables already carry on for
 * slots 4-7). The screen is the APT movie battle/matchSm4: one background with 4 papers, and for each fighter a
 * card (playerContentN), photo, logo and a mover for the list. A card asks Game.GetMatchSummary(slot) for its text
 * (sub_000466C0) and fills itself; when all PLAYERS cards are done, dropWinner() stamps the winners.
 *
 * So: the awards of slots 4-7 are counted by the game's function in the place of slot 0 and kept here; the summary
 * text of a slot 4-7 is written by the game's function the same way; and while the movie is loaded its first two
 * frames get item lists of our own, with the background twice, up to 8 cards and two short scripts. Everything
 * shown is the movie's own art, text and animation, only smaller. Nothing is written to the player's files. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "eightway.h"
#include "eightway_summary.h"
#include "../patches/story_map.h"
#include "../patches/widescreen.h"
#include "guest_call.h"

extern void sub_00012CF0(void);         /* the game's service by number (0x18: the game data) */

#define TEXT            0x00341768u     /* the summary text the game writes */
#define TEXT_MAX        0x5F0u
#define STATS           0x003BE160u
#define STATS_BYTES     0x130u
#define SNAP_SCORE      0x00340E08u     /* slot 0's score in the fight snapshot */
#define ROW_BYTES       0xA0u           /* a fighter's awards in the scoring object, from + 0x10 */
#define GD_SCORING      0x3BCu
#define GD_FIDS         0x1AAAu         /* 5 bytes a slot: the fighter's id, his profile, .., the pad's number */
#define TEAMS           ((MEM8(0x003B907Eu) & 2u) != 0)

static uint8_t s_row[8][ROW_BYTES];     /* the awards of slots 4-7 */
static uint32_t s_score[8];
static uint32_t s_winners;              /* a bit a slot */
static uint32_t s_time_up;              /* the result code when the time ran out, */
static uint32_t s_time_winners;         /* and who won then */
static int s_answer;                    /* sub_000647F0 is answered here, */
static uint32_t s_answer_with;          /* with this */
static int s_movie;                     /* the movie being loaded is the summary's */

void eightway_summary_result(uint32_t winners, uint32_t code)
{
    uint32_t i, k;
    if (g_ew_slots <= 4u) return;
    s_time_up = (code & 6u) && (code & 1u) ? code : 0u;
    s_time_winners = 0;
    for (i = 0; winners && i < 8u && (k = MEM32(winners + 4u * i)) < 8u; i++) s_time_winners |= 1u << k;
}

int eightway_awards_winner(void)
{
    if (!s_answer) return 0;
    g_eax = s_answer_with;
    g_esp += 4;
    return 1;
}

static void winners_find(void) { s_winners = s_time_up ? s_time_winners : eightway_winners(); }

/* the scoring object (thiscall), the slot */
void eightway_awards(void (*body)(void))
{
    uint32_t scoring = g_ecx, slot = MEM32(g_esp + 4u), k, first, zero = 0;
    uint8_t row[ROW_BYTES], stats[STATS_BYTES];
    if (g_ew_slots <= 4u || slot > 3u) { body(); return; }
    if (slot == 0) winners_find();
    s_answer = 1;
    s_answer_with = (s_winners >> slot & 1u) ? slot : 0xFFFFFFFFu;
    body();
    if (slot == 3u) {
        memcpy(row, (const void *)XBOX_PTR(scoring + 0x10u), ROW_BYTES);
        memcpy(stats, (const void *)XBOX_PTR(STATS), STATS_BYTES);
        first = MEM32(scoring + 4u);            /* who hit first */
        for (k = 4; k < g_ew_slots; k++) {
            memset((void *)XBOX_PTR(scoring + 0x10u), 0, ROW_BYTES);
            memcpy((void *)XBOX_PTR(STATS), (const void *)XBOX_PTR(g_ew_actors + EW_T_S3BE160 + (k - 4u) * STATS_BYTES), STATS_BYTES);
            MEM32(scoring + 4u) = first == k ? 0u : 0xFFFFFFFFu;
            s_answer_with = (s_winners >> k & 1u) ? 0u : 0xFFFFFFFFu;
            guest_call(body, scoring, 1, &zero);
            memcpy(s_row[k], (const void *)XBOX_PTR(scoring + 0x10u), ROW_BYTES);
            s_score[k] = MEM32(g_ew_actors + EW_HUD_SNAP_OFF + 0x18u + (k - 4u) * 0xC8u + 0x98u);
        }
        memcpy((void *)XBOX_PTR(scoring + 0x10u), row, ROW_BYTES);
        memcpy((void *)XBOX_PTR(STATS), stats, STATS_BYTES);
        MEM32(scoring + 4u) = first;
        fprintf(stderr, "[8WAY] awards of %u fighters counted, winners %02X\n", (unsigned)g_ew_slots, (unsigned)s_winners);
    }
    s_answer = 0;
}

static int is_human(uint32_t k, uint32_t gd) { return k < 4u ? MEM32(gd + 0x178u + 4u * k) == 0u : eightway_human(k); }

/* The number of a player ("P5"), where the card's colour does not say it: 0 when it does */
static int player_number(uint32_t k, uint32_t gd)
{
    if (!is_human(k, gd) || (k < 4u && !TEAMS)) return 0;
    return 1 + (int)(k < 4u ? (uint32_t)MEM8(gd + GD_FIDS + 5u * k + 3u) & 7u : k);
}

/* The first five values of the text are who the fighter is; the rest is what he earned. */
static void text_rewrite(uint32_t k, uint32_t gd)
{
    char out[TEXT_MAX], name[0x40], *text = (char *)XBOX_PTR(TEXT);
    const char *rest = strstr(text, "&total="), *at = strstr(text, "fighter="), *end;
    uint32_t src = k < 4u ? k : g_ew_src[k] & 3u, row = gd + GD_FIDS + 5u * src;
    int n = 0, human = is_human(k, gd), fid, cid;
    if (!rest || !at) return;
    if (k >= 4u && ew_is_own(k)) n = eightway_fighter_name((int)k, name, (int)sizeof name);
    if (n <= 0 && k >= 4u) {            /* a copy: its source's name */
        uint32_t s = MEM32(gd + 0x218u + 4u * src);
        for (n = 0; s && n < (int)sizeof name - 1 && MEM8(s + (uint32_t)n); n++) name[n] = (char)MEM8(s + (uint32_t)n);
        name[n] = 0;
    } else if (n <= 0) {
        end = strchr(at, '&');
        n = end ? (int)(end - (at + 8)) : 0;
        if (n > (int)sizeof name - 1) n = (int)sizeof name - 1;
        memcpy(name, at + 8, (size_t)n);
        name[n] = 0;
    }
    fid = k >= 4u && ew_is_own(k) ? eightway_fighter((int)k) : (int)MEM8(row);
    cid = (int)(TEAMS ? (eightway_side(k) ? 1u : 0u) : k & 3u);     /* the card's colour: teams one each */
    if (!human) cid = -1 - cid;
    else if (k < 4u && !TEAMS) cid = (int)(int8_t)MEM8(row + 3u);   /* the pad, as in the game */
    n = snprintf(out, sizeof out, "win=%d&isAI=%d&fighter=%s&fid=%d&cid=%d%s", (int)(s_winners >> k & 1u), !human, name, fid, cid, rest);
    if (n > 0 && n < (int)sizeof out) memcpy(text, out, (size_t)n + 1u);
}

void eightway_summary_text(void (*body)(void))
{
    uint32_t args = MEM32(g_esp + 4u), given = args ? MEM32(args) : 0, id = 0x18u, gd, k, scoring, score, zero;
    uint8_t row[ROW_BYTES], profile;
    if (g_ew_slots <= 4u || !given) { body(); return; }
    k = (uint32_t)(MEM8(given) - '0');
    gd = guest_call(sub_00012CF0, 0x2FB148u, 1, &id);
    if (k >= g_ew_slots || !gd) { body(); return; }
    scoring = gd + GD_SCORING;
    s_answer = 1;
    s_answer_with = 0xFFFFFFFFu;        /* text_rewrite says who won */
    if (k < 4u) body();
    else {
        memcpy(row, (const void *)XBOX_PTR(scoring + 0x10u), ROW_BYTES);
        score = MEM32(SNAP_SCORE);
        profile = MEM8(gd + GD_FIDS + 1u);
        memcpy((void *)XBOX_PTR(scoring + 0x10u), s_row[k], ROW_BYTES);
        MEM32(SNAP_SCORE) = s_score[k];
        MEM8(gd + GD_FIDS + 1u) = 0xFFu;        /* no profile: what he earned is nobody's */
        zero = g_ew_actors + EW_SUMMARY_OFF;
        MEM32(zero) = '0';
        MEM32(args) = zero;
        body();
        MEM32(args) = given;
        memcpy((void *)XBOX_PTR(scoring + 0x10u), row, ROW_BYTES);
        MEM32(SNAP_SCORE) = score;
        MEM8(gd + GD_FIDS + 1u) = profile;
    }
    s_answer = 0;
    text_rewrite(k, gd);
}

/* ------------------------------------------------------------------ the movie */

#define MOVIE           0x15Cu          /* matchSm4.apt's movie record: { 9, signature, 3 frames, their list, ... } */
#define ITEM_BYTES      0x40u           /* a PlaceObject: kind, flags, depth, character, 6 floats, 2 colours, ratio, */
#define I_FLAGS         0x04u           /* name, clip depth, clip events */
#define I_DEPTH         0x08u
#define I_CHAR          0x0Cu
#define I_MATRIX        0x10u
#define I_NAME          0x34u
#define I_CLIP          0x38u
#define I_EVENTS        0x3Cu
#define F_CLIP_DEPTH    0x40u
#define BACKGROUND      17u
#define MASK            50u             /* the shape that masks a card's list, */
#define MASK_X          9.0f            /* this big */
#define MASK_Y          38.0f
#define MASK_W          126.0f
#define MASK_H          162.0f

#define PAPERS_X        46.0f           /* the first paper starts here, */
#define PAPERS_STEP     136.0f          /* the next one so much further, */
#define PAPERS_TOP      84.0f
#define PAPERS_BOTTOM   456.0f
#define GAP             26.0f           /* between the two halves */

static uint32_t s_apt, s_at;            /* the movie; where the next thing of ours goes */

static uint32_t off(uint32_t at) { return at - s_apt; }     /* the game adds the movie's address to every pointer */
static uint32_t take(uint32_t bytes) { uint32_t at = s_at; s_at += (bytes + 3u) & ~3u; return at; }
static uint32_t text_at(const char *s)
{
    uint32_t at = take((uint32_t)strlen(s) + 1u);
    memcpy((void *)XBOX_PTR(at), s, strlen(s) + 1u);
    return at;
}

/* A script in the movie's own code. Operands of 4 bytes stand at addresses divisible by 4. */
enum { OP_END = 0x00, OP_SUB = 0x0B, OP_NOT = 0x12, OP_POP = 0x17, OP_GETVAR = 0x1C, OP_SETVAR = 0x1D, OP_ADD = 0x47, OP_LESS = 0x48,
       OP_EQUAL = 0x49, OP_GETMEMBER = 0x4E, OP_SETMEMBER = 0x4F, OP_MUL = 0x0C, OP_CALLMETHODPOP = 0x5D, OP_THIS = 0x70, OP_TRUE = 0x73,
       OP_JUMP = 0x99, OP_FUNCTION = 0x9B, OP_IF = 0x9D, OP_STRING = 0xA1, OP_VAR = 0xA4, OP_MEMBER = 0xA5, OP_FLOAT = 0xB4, OP_LONG = 0xB7 };

static uint32_t s_pc;
static void op(int o) { MEM8(s_pc++) = (uint8_t)o; }
static uint32_t op32(int o, uint32_t v)
{
    op(o);
    while (s_pc & 3u) MEM8(s_pc++) = 0;
    MEM32(s_pc) = v;
    s_pc += 4u;
    return s_pc - 4u;
}
/* strings go to a part of their own, so that a script stays in one piece */
static uint32_t s_strings;
static uint32_t str(const char *s)
{
    uint32_t at = s_strings;
    memcpy((void *)XBOX_PTR(at), s, strlen(s) + 1u);
    s_strings += ((uint32_t)strlen(s) + 4u) & ~3u;
    return off(at);
}
static void push(const char *s) { op32(OP_STRING, str(s)); }
static void var(const char *s) { op32(OP_VAR, str(s)); }                /* the variable's value */
static void member(const char *s) { op32(OP_MEMBER, str(s)); }          /* of what is on top */
static void num(int v)                                                 /* its operand is not aligned */
{
    uint32_t u = (uint32_t)v;
    op(OP_LONG);
    memcpy((void *)XBOX_PTR(s_pc), &u, 4);
    s_pc += 4u;
}
static uint32_t jump(int o) { return op32(o, 0); }                      /* land() says where to */
static void land(uint32_t from) { MEM32(from) = s_pc - (from + 4u); }
static void back(uint32_t to) { uint32_t from = op32(OP_JUMP, 0); MEM32(from) = to - (from + 4u); }

static uint32_t function_begin(const char *name)
{
    uint32_t at = op32(OP_FUNCTION, str(name));         /* name, 0 parameters, their list, bytes, 2 of the game's own */
    MEM32(at + 4u) = 0;
    MEM32(at + 8u) = str("");
    MEM32(at + 16u) = 0;
    MEM32(at + 20u) = 0;
    s_pc = at + 24u;
    return at + 12u;
}
static void function_end(uint32_t bytes_at) { MEM32(bytes_at) = s_pc - (bytes_at + 12u); }

static uint32_t script_begin(void) { s_pc = s_at; return s_at; }
static void script_end(void) { op(OP_END); s_at = (s_pc + 7u) & ~3u; }

static uint32_t action_item(uint32_t script)
{
    uint32_t at = take(8u);
    MEM32(at) = 1u;
    MEM32(at + 4u) = off(script);
    return at;
}

static uint32_t place_item(uint32_t like, uint32_t depth, const char *name, float sx, float sy, float x, float y)
{
    uint32_t at = take(ITEM_BYTES);
    memcpy((void *)XBOX_PTR(at), (const void *)XBOX_PTR(like), ITEM_BYTES);
    MEM32(at + I_DEPTH) = depth;
    MEMF(at + I_MATRIX) = sx; MEMF(at + I_MATRIX + 4u) = 0.0f; MEMF(at + I_MATRIX + 8u) = 0.0f; MEMF(at + I_MATRIX + 12u) = sy;
    MEMF(at + I_MATRIX + 16u) = x; MEMF(at + I_MATRIX + 20u) = y;
    if (name) MEM32(at + I_NAME) = off(text_at(name));
    return at;
}

/* scrollMoverN for cards 5..8: the list and its bar go where the card's up and down keys sent them */
static uint32_t mover_script(uint32_t card)
{
    char content[24];
    uint32_t at = script_begin(), out;
    snprintf(content, sizeof content, "playerContent%u", (unsigned)card);
    var("scrollOn"); op(OP_TRUE); op(OP_EQUAL); op(OP_NOT); out = jump(OP_IF);
    var("_parent"); member(content); member("listContents"); push("_y"); var("listTarget"); op(OP_SETMEMBER);
    var("_parent"); member(content); member("scroller"); member("scrollBar"); push("_y"); var("scrollTarget"); op(OP_SETMEMBER);
    land(out);
    script_end();
    return at;
}

/* when the last card is done: a stamp on each winner's card, as the game's dropWinner() does it for 4 */
static void winner_function(int size)
{
    uint32_t bytes = function_begin("dropWinner"), out, loop, done, other, end;
    push("callCount"); var("callCount"); num(1); op(OP_ADD); op(OP_SETVAR);
    var("callCount"); var("PLAYERS"); op(OP_EQUAL); op(OP_NOT); out = jump(OP_IF);
    push("ewz"); num(0); op(OP_SETVAR);
    loop = s_pc;
    var("ewz"); var("winningPlayer"); member("length"); op(OP_LESS); op(OP_NOT); done = jump(OP_IF);
    /* attachMovie("winnerClip", "winner" + ewz, 400 + ewz) */
    num(400); var("ewz"); op(OP_ADD); push("winner"); var("ewz"); op(OP_ADD); push("winnerClip"); num(3); op(OP_THIS); push("attachMovie");
    op(OP_CALLMETHODPOP);
    /* languages 1 and 2: its first picture, 3: the second */
    var("language"); num(3); op(OP_EQUAL); op(OP_NOT); other = jump(OP_IF);
    num(2); num(1); push("winner"); var("ewz"); op(OP_ADD); op(OP_GETVAR); push("gotoAndStop"); op(OP_CALLMETHODPOP);
    end = jump(OP_JUMP);
    land(other);
    num(1); num(1); push("winner"); var("ewz"); op(OP_ADD); op(OP_GETVAR); push("gotoAndStop"); op(OP_CALLMETHODPOP);
    land(end);
    /* on the card, where the game's own places are for 4 */
#define CARD() (push("playerContent"), var("winningPlayer"), var("ewz"), op(OP_GETMEMBER), num(1), op(OP_ADD), op(OP_ADD), op(OP_GETVAR))
#define STAMP(m) (push("winner"), var("ewz"), op(OP_ADD), op(OP_GETVAR), push(m))
    STAMP("_x"); CARD(); member("_x"); num(1); op(OP_ADD); op(OP_SETMEMBER);
    STAMP("_y"); CARD(); member("_y"); num(212 * size / 100); op(OP_ADD); op(OP_SETMEMBER);
    STAMP("_xscale"); num(size); op(OP_SETMEMBER);
    STAMP("_yscale"); num(size); op(OP_SETMEMBER);
    push("ewz"); var("ewz"); num(1); op(OP_ADD); op(OP_SETVAR);
    back(loop);
    land(done);
    land(out);
    function_end(bytes);
}

static int text_is(uint32_t at, const char *s)
{
    uint32_t i;
    for (i = 0; s[i]; i++) if (MEM8(at + i) != (uint8_t)s[i]) return 0;
    return MEM8(at + i) == 0;
}

/* a frame's PlaceObject by name (0: by character) */
static uint32_t find_item(uint32_t items, uint32_t count, const char *name, uint32_t character)
{
    uint32_t i;
    for (i = 0; i < count; i++) {
        uint32_t at = s_apt + MEM32(items + 4u * i);
        if (MEM32(at) != 3u) continue;
        if (name ? (MEM32(at + I_FLAGS) & 0x20u) && text_is(s_apt + MEM32(at + I_NAME), name) : MEM32(at + I_CHAR) == character) return at;
    }
    return 0;
}

/* The menus after a fight get a pool of 2 MB, the big menus one of 4 MB. The summary of eight took it down to 640 KB
 * free where four leave 1.4 MB, and once in eight runs no piece was large enough for a texture: the game does not check
 * that and stopped (sub_001801A0 "swizzle temp"). After more than four fighters: the game's own larger size. */
uint32_t eightway_menu_pool(uint32_t size)
{
    const char *e = g_ew_slots > 4u ? getenv("RECOMP_TEST_MENU_POOL_KB") : NULL;   /* tests: another size after such a fight */
    if (e && atoi(e) >= 256 && atoi(e) <= 8192) return (uint32_t)atoi(e) * 1024u;
    return g_ew_slots > 4u && size < 0x400000u ? 0x400000u : size;
}

void eightway_summary_load(uint32_t name)
{
    uint32_t i, base = 0;
    s_movie = 0;
    if (g_ew_slots <= 4u || !g_ew_actors || !name) return;
    for (i = 0; i < 256u && MEM8(name + i); i++) if (MEM8(name + i) == '/' || MEM8(name + i) == '\\') base = i + 1u;
    for (i = 0; i < 9u; i++) if ((MEM8(name + base + i) | 0x20u) != (uint8_t)("matchsm4"[i] | 0x20)) return;
    s_movie = 1;
}

/* Where the cards go: up to 4 a half; teams one half each */
static void order(uint32_t half[2][4], uint32_t n[2])
{
    uint32_t k, side;
    n[0] = n[1] = 0;
    for (k = 0; k < g_ew_slots; k++) {
        side = TEAMS ? (eightway_side(k) ? 1u : 0u) : (k >= (g_ew_slots + 1u) / 2u);
        if (n[side] >= 4u) side ^= 1u;
        half[side][n[side]++] = k;
    }
}

void eightway_summary_loaded(uint32_t apt)
{
    static const char *const part[4] = { "logoLoader", "playerContent", "playerPhoto", "scrollMover" };
    static const uint32_t first_depth[4] = { 6u, 20u, 280u, 290u }, step_depth[4] = { 1u, 31u, 1u, 1u }, from1[4] = { 0, 1, 0, 1 };
    uint32_t frames, items, count, half[2][4], n[2], h, j, p, i, list[64], m = 0, like[4][4], back_like, script, at, events, clip, id = 0x18u, gd;
    float k = ws_k(), wide, scale, tag = 0.0f, x, y, papers, mx, my;
    char name[24];

    if (!s_movie || !apt) return;
    s_movie = 0;
    s_apt = apt;
    s_at = g_ew_actors + EW_SUMMARY_OFF + 0x10u;
    s_strings = g_ew_actors + EW_SUMMARY_OFF + EW_SUMMARY_BYTES / 2u;
    if (memcmp((const void *)XBOX_PTR(apt), "Apt Data", 8) || MEM32(apt + MOVIE) != 9u || MEM32(apt + MOVIE + 4u) != 0x09876543u ||
        MEM32(apt + MOVIE + 8u) != 3u || MEM32(apt + MOVIE + 12u) > 0x5000u) goto unknown;
    frames = apt + MEM32(apt + MOVIE + 12u);
    count = MEM32(frames);
    if (count > 40u || MEM32(frames + 4u) > 0x5700u || MEM32(frames + 8u) != 1u) goto unknown;
    items = apt + MEM32(frames + 4u);
    for (p = 0; p < 4u; p++)
        for (j = 0; j < 4u; j++) {
            snprintf(name, sizeof name, "%s%u", part[p], (unsigned)(j + from1[p]));
            if (!(like[p][j] = find_item(items, count, name, 0))) goto unknown;
        }
    if (!(back_like = find_item(items, count, NULL, BACKGROUND))) goto unknown;
    if (MEM32(apt + MEM32(items)) == 3u || MEM32(apt + MEM32(items + 4u)) != 1u) goto unknown;  /* a colour, the script */

    memset((void *)XBOX_PTR(g_ew_actors + EW_SUMMARY_OFF), 0, EW_SUMMARY_BYTES);
    order(half, n);
    papers = (float)(n[0] + n[1]);
    wide = 640.0f;
    if (k < 1.0f) {                             /* up to the picture's edges: the tag lets it into the side areas */
        wide = 640.0f / k;
        tag = (float)WS_STORY_MAP_TEXT_TAG;
    }
    scale = (wide - 24.0f) / (papers * PAPERS_STEP + GAP);
    if (scale > 0.74f) scale = 0.74f;           /* below the title */
    x = 320.0f - 0.5f * scale * (papers * PAPERS_STEP + GAP);
    y = 272.0f - 0.5f * scale * (PAPERS_BOTTOM - PAPERS_TOP);

    list[m++] = MEM32(items);
    list[m++] = MEM32(items + 4u);
    for (h = 0; h < 2u; h++) {
        float gx = x - scale * PAPERS_X, gy = y - scale * PAPERS_TOP + tag, papers_w = (float)n[h] * PAPERS_STEP;
        /* the papers this half needs */
        mx = scale * ((float)n[h] * 135.0f + 3.0f) / MASK_W;    /* from 6 before the first to the next one's edge */
        my = scale * 420.0f / MASK_H;
        at = place_item(back_like, 1u + 2u * h, NULL, mx, my, x - scale * 6.0f - mx * MASK_X, y - scale * 24.0f + tag - my * MASK_Y);
        MEM32(at + I_FLAGS) |= F_CLIP_DEPTH;
        MEM32(at + I_CHAR) = MASK;
        MEM32(at + I_CLIP) = 2u + 2u * h;
        if (n[h] < 4u) list[m++] = off(at);
        list[m++] = off(place_item(back_like, 2u + 2u * h, NULL, scale, scale, gx, gy));
        for (j = 0; j < n[h]; j++) {
            uint32_t slot = half[h][j];
            for (p = 0; p < 4u; p++) {
                snprintf(name, sizeof name, "%s%u", part[p], (unsigned)(slot + from1[p]));
                at = place_item(like[p][slot & 3u], first_depth[p] + step_depth[p] * slot, name, scale, scale,
                                gx + scale * MEMF(like[p][j] + I_MATRIX + 16u), gy + scale * MEMF(like[p][j] + I_MATRIX + 20u));
                if (p == 0u && slot >= 4u) MEM32(at + I_FLAGS) &= ~0x80u;   /* its script is for card 2, and shared */
                if (p == 3u && slot >= 4u) {    /* the other movers' scripts name their card */
                    clip = apt + MEM32(like[p][0] + I_EVENTS);
                    clip = apt + MEM32(clip + 4u);
                    script = mover_script(slot + 1u);
                    events = take(20u);
                    MEM32(events) = 1u;
                    MEM32(events + 4u) = off(events + 8u);
                    MEM32(events + 8u) = MEM32(clip);           /* when: every frame */
                    MEM32(events + 12u) = MEM32(clip + 4u);
                    MEM32(events + 16u) = off(script);
                    MEM32(at + I_EVENTS) = off(events);
                }
                list[m++] = off(at);
            }
        }
        x += scale * (papers_w + GAP);
    }
    script = script_begin();
    push("PLAYERS"); num((int)g_ew_slots); op(OP_SETVAR);
    script_end();
    list[m++] = off(action_item(script));
    at = take(4u * m);
    for (i = 0; i < m; i++) MEM32(at + 4u * i) = list[i];
    MEM32(frames) = m;
    MEM32(frames + 4u) = off(at);

    script = script_begin();
    winner_function((int)(scale * 100.0f + 0.5f));
    for (j = 5; j <= g_ew_slots; j++) {
        char card[24];
        snprintf(card, sizeof card, "playerContent%u", (unsigned)j);
        snprintf(name, sizeof name, "scrollMover%u", (unsigned)j);
        num((int)j - 1); num(1); var(card); push("fillStats"); op(OP_CALLMETHODPOP);
        var(card); push("scrollMover"); var(name); op(OP_SETMEMBER);
    }
    gd = guest_call(sub_00012CF0, 0x2FB148u, 1, &id);
    for (j = 0; gd && j < g_ew_slots; j++) {        /* "P1" comes from the card's colour: the real number */
        char card[24], digit[2] = { 0, 0 };
        if (!(i = (uint32_t)player_number(j, gd))) continue;
        snprintf(card, sizeof card, "playerContent%u", (unsigned)j + 1u);
        digit[0] = (char)('0' + i);
        var(card); member("playerSticker"); push("playerText2"); push(digit); op(OP_SETMEMBER);
    }
    script_end();
    at = take(8u);
    MEM32(at) = MEM32(apt + MEM32(frames + 12u));       /* the game's script of frame 1, then ours */
    MEM32(at + 4u) = off(action_item(script));
    MEM32(frames + 8u) = 2u;
    MEM32(frames + 12u) = off(at);
    fprintf(stderr, "[8WAY] match summary: %u cards (%u + %u), size %.2f, %u + %u bytes\n", (unsigned)g_ew_slots, (unsigned)n[0], (unsigned)n[1],
            scale, (unsigned)(s_at - g_ew_actors - EW_SUMMARY_OFF), (unsigned)(s_strings - g_ew_actors - EW_SUMMARY_OFF - EW_SUMMARY_BYTES / 2u));
    return;
unknown:
    fprintf(stderr, "[8WAY] match summary: matchSm4 is not the known movie; it shows fighters 1 to 4\n");
}
