/* FFNY 8-Way: the fighter records, moved out of the game's fixed 4-slot block.
 *
 * The game kept 4 records at 0x3B92E0 + slot*0x12E8, with other data straight after slot 3 (0x3BDE80),
 * so there was no room for more. They now live in a block of EW_MAX_SLOTS records from the guest heap.
 * Every game function that addressed the old block runs from a moved copy (src/recomp/gen/eightway_reloc.c,
 * written at build time by tools/eightway-reloc.py), and the hooks read ACTORS through eightway_actors().
 */
#ifndef EIGHTWAY_H
#define EIGHTWAY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The block (eightway.c places it): the 8 records, then the EXTENSIONS of the match set-up's per-slot tables (their
 * slots 4-7; slots 0-3 stay in the game's own tables). tools/eightway-reloc.py reads EW_TABLES from this file:
 * keep one entry a line. */
#define EW_BLOCK_BYTES  0x40000u        /* 256 KB: records, table extensions, 4 more fighter objects */
#define EW_OLD_ACTORS   0x003B92E0u     /* where the game had them */
#define EW_STRIDE       0x12E8u         /* one record */
#define EW_MAX_SLOTS    8               /* room in the new block */
/* slots the game's loops walk: RECOMP_8WAY_FIGHTERS (4..8, default 4), read when the block is made */
#define EW_GAME_SLOTS   g_ew_slots

/* X(name, game address, entry size, offset of the slots 4-7 extension in the block, kind): the game's 4-entry
 * per-fighter tables. They do NOT move (the set-up is copied as one block and read through a pointer: v4 moved them
 * and lost every binding). Slots 0-3 stay in the game's table; slots 4-7 go to the extension through EW_IX (an
 * indexed access) or a walking pointer stepped through EW_IX. EW_SETUP extensions sit in a MIRROR of the whole set-up
 * (0x3B9078..0x3B92DC at block offset EW_MIRROR), so a pointer walking one table that reads another at a fixed
 * distance (sub_000C8820: AI core walker, CPU flag at -0x1F0) still lands right for slots 4-7; fight set-up copies
 * the whole set-up there first. Kinds: EW_SETUP filled at fight set-up from the slot
 * a new fighter copies; EW_STATE fight state, cleared at fight set-up; EW_DATA the game's own data, copied from
 * slots 0-3 when the block is made. tools/eightway-reloc.py reads this list: keep one entry a line. */
enum { EW_SETUP = 1, EW_STATE = 2, EW_DATA = 3 };
#define EW_SETUP_START  0x3B9078u       /* the match set-up the front end fills (sub_000871F0: 0x99 words) */
#define EW_SETUP_BYTES  0x264u
#define EW_MIRROR       0x9800u         /* its mirror in the block: slots 4-7 where the game has 0-3 */
#define EW_TABLES(X) \
    X(CPU,     0x3B9088u, 0x004u, 0x09810u, EW_SETUP)  /* 1 = CPU fighter (towers_ai G_CPU_FLAG) */ \
    X(PADMAP,  0x3B9098u, 0x004u, 0x09820u, EW_SETUP)  /* the pad entry of each fighter slot, -1 none */ \
    X(LEVEL,   0x3B90A8u, 0x004u, 0x09830u, EW_SETUP)  /* CPU difficulty */ \
    X(CHAR,    0x3B90B8u, 0x004u, 0x09840u, EW_SETUP)  /* character index, -1 empty slot */ \
    X(BIND,    0x3B90C8u, 0x018u, 0x09850u, EW_SETUP)  /* button bindings, 6 words (sub_001BA760) */ \
    X(BLK1C,   0x3B9128u, 0x01Cu, 0x098B0u, EW_SETUP)  /* 7 words a slot (sub_001B2090) */ \
    X(START,   0x3B9228u, 0x00Cu, 0x099B0u, EW_SETUP)  /* start position x,y,z (sub_001B2130) */ \
    X(T258,    0x3B9258u, 0x004u, 0x099E0u, EW_SETUP)  /* sub_001B2240 */ \
    X(T268,    0x3B9268u, 0x004u, 0x099F0u, EW_SETUP)  /* sub_001B22D0, sub_001B2360 */ \
    X(CORE,    0x3B9278u, 0x004u, 0x09A00u, EW_SETUP)  /* the AI file picker's core ID */ \
    X(BLK10,   0x3B9288u, 0x010u, 0x09A10u, EW_SETUP)  /* 4 words a slot (new_fighters.c) */ \
    X(HCAP,    0x3B92CCu, 0x004u, 0x09A54u, EW_SETUP)  /* health handicap, used when 0x3B92C8 != 0 */ \
    X(S3BE160, 0x3BE160u, 0x130u, 0x09A80u, EW_STATE)  /* fight init clears 4 x 0x130 (sub_001A4D90) */ \
    X(WEAPONS, 0x3BE778u, 0x290u, 0x09F40u, EW_STATE)  /* weapon table, 4 x 0xA4 a fighter (sub_001A3D50) */ \
    X(S3BF730, 0x3BF730u, 0x098u, 0x0A980u, EW_STATE)  /* sub_001B28E0, sub_001B2E70 */ \
    X(S3BF990, 0x3BF990u, 0x0B8u, 0x0ABE0u, EW_STATE)  /* walked from +0x80 (sub_001AD380) */ \
    X(S3BFC70, 0x3BFC70u, 0x088u, 0x0AEC0u, EW_STATE)  /* sub_001AE0C0, sub_001AF9E0 */ \
    X(S3C0450, 0x3C0450u, 0x010u, 0x0B0E0u, EW_STATE)  /* sub_001B0EC0, sub_001B0FB0 */ \
    X(S3C0494, 0x3C0494u, 0x004u, 0x0B120u, EW_STATE)  /* a pointer a fighter (sub_001B0EC0 args) */ \
    /* NOT here: 0x3C04A8 / 0x3C04E8 are 4 x 4 PAIR tables (EW_PAIR below), 0x2EF080 (weapon types, 0x14 each) and \
     * 0x2F34F8 (a radius a bone) are not per fighter: as 4-entry tables they sent bone 4.. to the wrong radius. */ \
    X(PADS,    0x3B8F48u, 0x020u, 0x3BA00u, EW_STATE)  /* the pads the fighters read: slots 4-7 have pads 4-7 (PADMAP) */ \
    X(PADHOLD, 0x3B8FC8u, 0x004u, 0x3BA80u, EW_STATE)  /* a pad's buttons that must be let go first (sub_001B5090) */ \
    X(S3BF328, 0x3BF328u, 0x001u, 0x3BAA0u, EW_STATE)  /* the AI has something for the pad (sub_001B0290) */ \
    X(S3BF420, 0x3BF420u, 0x088u, 0x3BB00u, EW_STATE)  /* AI choice weights (sub_001AD660, sub_001ADFE0) */ \
    X(S3C1488, 0x3C1488u, 0x004u, 0x3C2C0u, EW_STATE)  /* own moves of a slot's character: how many (sub_001C1FF0) */ \
    X(S3C81F8, 0x3C81F8u, 0x118u, 0x3C300u, EW_STATE)  /* the same: 2 x 0x8C bytes a slot */ \
    X(S340678, 0x340678u, 0x004u, 0x0B1B0u, EW_STATE)  /* speech set-up (sub_0003E170) */ \
    X(S340D70, 0x340D70u, 0x0C8u, 0x0B1C0u, EW_STATE)  /* the fight snapshot's fighter entries (sub_001A3D50) */ \
    X(S3A50A0, 0x3A50A0u, 0x010u, 0x0B4E0u, EW_STATE)  /* sub_00100BC0 */ \
    X(S3C13C8, 0x3C13C8u, 0x001u, 0x0B520u, EW_STATE)  /* a byte a fighter (sub_001B95F0) */ \
    X(S3B85C0, 0x3B85C0u, 0x004u, 0x0B540u, EW_STATE)  /* sub_001B3110: slot 7 wrote 1.0 over the move record size 0x3B85DC (2026-12-23) */

/* Tables INSIDE an object, reached as a register + a member offset (+ index): XM(name, member offset, the absolute
 * address of the table in the one object that has it, entry size, extension offset). The match object is the
 * global at 0x349760, so its member tables have fixed addresses too; any other object's address is left alone. */
#define EW_MEMBERS(XM) \
    XM(FIGHTERS, 0x2B9C0u, 0x375120u, 0x004u, 0x0B680u)  /* match 0x349760: a pointer to each slot's fighter object */

/* The match object EMBEDS 4 fighter objects (this + 0x540 + slot * 0xAD20, 44 KB each); slots 4-7 get theirs here,
 * built with the game's constructor sub_000624D0 (eightway_fight_setup). */
#define EW_MATCH        0x349760u
#define EW_FOBJ_SIZE    0xAD20u
#define EW_OBJS         0x10000u        /* 4 x 0xAD20 = 0x2B480 */

#define EW_X_ENUM(n, old, size, off, kind) EW_T_##n = (off),
enum { EW_TABLES(EW_X_ENUM) EW_T_END_ };

extern uint32_t g_ew_actors;
extern uint32_t g_ew_slots;             /* fighter slots the game walks (RECOMP_8WAY_FIGHTERS, 4..8) */

/* An indexed per-fighter table access (entry 0's address + a register term), or a pointer walking one: slots 0-3
 * and anything that is not a slot index (the menu's pointer arithmetic runs through the same addresses) keep the
 * game's address; slots 4-7 go to the table's extension. Only when more than 4 fighters are set: with the default
 * 4 it NEVER changes an address, whatever EW_TABLES says (some entries are from a scan, not yet confirmed). */
static inline uint32_t ew_ix(uint32_t base, uint32_t size, uint32_t ext, uint32_t a)
{
    uint32_t off = a - base;
    if (g_ew_slots <= 4u || off < 4u * size || off >= 8u * size) return a;
    return g_ew_actors + ext + (off - 4u * size);
}
#define EW_IX(base, size, ext, a) ew_ix((base), (size), (ext), (uint32_t)(a))

/* The end of a loop walking a table (old end + field): with more than 4 fighters the walker carries on in the
 * extension, so the loop ends after slot g_ew_slots-1 there (sub_000C8820 never stopped, 2026-12-08). */
static inline uint32_t ew_tend(uint32_t base, uint32_t size, uint32_t ext, uint32_t field)
{
    if (g_ew_slots <= 4u) return base + 4u * size + field;
    return g_ew_actors + ext + (g_ew_slots - 4u) * size + field;
}
#define EW_TEND(base, size, ext, field) ew_tend((base), (size), (ext), (field))

/* `slot * 0xAD20 + this` in the match code (sub_0008B440): slots 4-7 land on the 8-way fighter objects (minus 0x540,
 * since the code adds 0x540 or reads +0x54C from it). */
#define EW_OBJ(a) ew_ix(EW_MATCH, EW_FOBJ_SIZE, EW_OBJS - 0x540u, (uint32_t)(a))

/* The match's fighter count (match+0xC, 2..4 from the menu) as the loops that must include slots 4.. read it
 * (COUNT_RAISE in the tool). Everything else keeps 4: raising match+0xC itself ran every fighter loop of the match
 * a 5th time and slot 4 overwrote the timer, camera, strings and attack state (2026-12-09). Only the match object,
 * only when it was set up for 4. */
#define EW_MCOUNT(obj, v) ((g_ew_slots > 4u && (uint32_t)(obj) == EW_MATCH && (uint32_t)(v) == 4u) ? g_ew_slots \
                           : (uint32_t)(v))

/* The front end's per-slot data (match + 0x2FF5C -> the game data + 0xC0) has 4 slots. A slot k >= 4 with a fighter
 * of its own (eightway_own.c) reads the second copy of that data in the block, where slots 4-7 are entries 0-3; a slot
 * without one reads the slot it copies (g_ew_src). */
extern uint32_t g_ew_src[8];
extern uint8_t g_ew_own[8];             /* 1: slot k >= 4 has a fighter of its own */
#define EW_FE2_OFF      0x3B500u        /* the second copy: fighters 4-7 as entries 0-3 */
#define EW_FE_BYTES     0x280u
#define EW_WRES_OFF     0x3B800u        /* the second move animation bank (4 sets): slots 4-7 */
#define EW_DESC_OFF     0x3B900u        /* the AI load's list of files for slots 4-7 */
#define EW_RESULT_OFF   0x3C780u        /* lists for the result (eightway_fallers), 3 x 0x24 */
#define EW_HIST_OFF     0x3BD40u        /* what slots 4-7 did last: 17 types x 4 slots x 5 words (0x3BFE90) */
#define EW_HIST_BYTES   0x550u
static inline int ew_is_own(uint32_t i) { return g_ew_slots > 4u && i >= 4u && i < 8u && g_ew_own[i]; }
static inline uint32_t ew_fe(uint32_t base, uint32_t i) { return ew_is_own(i) ? g_ew_actors + EW_FE2_OFF : base; }
static inline uint32_t ew_fei(uint32_t i)
{
    if (g_ew_slots <= 4u || i < 4u) return i;
    return ew_is_own(i) ? i - 4u : g_ew_src[i & 7u];
}
#define EW_FE(base, i)  ew_fe((base), (uint32_t)(i))
#define EW_FEI(i)       ew_fei((uint32_t)(i))
/* a pad's row, for code that has the row's address in registers */
#define EW_PADROW(a)    EW_IX(0x3B8F48u, 0x20u, EW_T_PADS, a)
/* the entry of (slot, type) in the table at 0x3BFE90 (20 bytes an entry): slots 4.. run into the next type there */
extern uint32_t g_ew_hist;              /* entries from 0x3BFE90 to the slots 4-7 part in the block */
static inline uint32_t ew_hist(uint32_t slot, uint32_t type)
{
    return (g_ew_slots > 4u && slot >= 4u && slot < 8u) ? g_ew_hist + (slot - 4u) + type * 4u : slot + type * 4u;
}
#define EW_HIST(slot, type) ew_hist((uint32_t)(slot), (uint32_t)(type))
#define EW_SRC(i) ((g_ew_slots <= 4u || (uint32_t)(i) < 4u) ? (uint32_t)(i) : g_ew_src[(uint32_t)(i) & 7u])

/* ---- fighters 5..8 of their own (src/hooks/eightway_own.c) ----
 *
 * One call before Game.StartGame says who fights in slots 4..7; slots 0..3 stay the front end's (automatch.h,
 * Controller.ControllerSetup). It is for that one Game.StartGame: a Rematch (no Game.StartGame) keeps it, the next match
 * from the game's own menus has 4 again. Every value must be the same on
 * every PC of an online match: all of it goes into the fight's state. */
typedef struct EwFighter {
    int fighter;        /* the fighter id of the select screen (0..255); -1: a copy of one of the first four */
    int skin;           /* 0 the stock look, else the skin's number (fighter_skins.h) */
    int human;          /* 1: plays from pad row 4..7 (eightway_pad_row), 0: the computer */
    int level;          /* the computer's level 0..3 as in the options; -1: the match's */
    int side;           /* team fights: 0 or 1; -1: with 8 slots 4, 5 on side 0 and 6, 7 on side 1, else 4, 6 / 5 */
} EwFighter;
/* count: fighters in the fight, 4..8. extra: slots 4..7 (NULL or count 4: the game's own 4). Game thread, in the menus. */
void eightway_set_match(int count, const EwFighter extra[4]);
/* The pad row fighter slot k reads each step: 8 words, +0 buttons, +4 held buttons, +8/+C left stick x/y, +10/+14
 * right stick x/y (floats). Slots 4..7 are at rest again before each step; write them at sub_001BAA00's entry. */
uint32_t eightway_pad_row(uint32_t slot);
int eightway_fighter(int slot);         /* the fighter id in slot 0..7 (a copy: its source's), -1 none */
int eightway_fighter_name(int slot, char *out, int size);   /* its display name; the length, 0 none */
uint32_t eightway_setup_at(uint32_t slot, uint32_t first, uint32_t size);   /* a set-up table's entry of a slot */
void eightway_start_game(void (*real)(void), uint32_t gd);  /* Game.StartGame: the set-up data of slots 4..7 first */
void eightway_not_battle(void);         /* fight set-up: only a Battle match has more than 4 */
void eightway_on_funccall(const char *text);    /* the menus' calls: Story starts with the game's own 4 */
void eightway_own_setup(uint32_t k);    /* fight set-up of slot k (eightway_fight_setup) */
void eightway_own_ai(uint32_t desc);    /* the AI files of slots 4..7, before the game loads its own four */
void eightway_own_moves(int load);      /* their move animations: after the match's, or freed with them */
void eightway_ai_skill(void);           /* sub_000C8820: their skill */
void eightway_pads_rest(void);
void eightway_ai_rest(void);
void eightway_start_pos(uint32_t rec);
void eightway_links(uint32_t rec);
uint32_t eightway_mate(uint32_t rec, uint32_t other);   /* other if it is a team mate of rec, else rec + 8 */
int eightway_fallers(void);
void eightway_time_up(uint32_t code);
uint32_t eightway_winner(uint32_t loser, uint32_t slot);
uint32_t eightway_standing(void);       /* bit k: slot k is not out. When the fight is decided: the winners left */
uint32_t eightway_winners(void);        /* the same, but in team fights the whole side that won */
void eightway_char_moves(void);
int eightway_human(uint32_t k);         /* slot 4..7 plays from its pad row */
int eightway_side(uint32_t k);          /* team fights: the side of slot 0..7 */
int eightway_own_ai_ready(uint32_t k);

uint32_t eightway_actors(void);         /* the block, made on first use */
uint32_t eightway_actors_end(void);     /* end of the slots the game walks */
void eightway_fight_setup(void);        /* fight init (sub_001A4D90's entry): slots 4.. as copies, CPU */

/* Every moved function starts with EW_ENTER(its guest address). RECOMP_8WAY_GUARD=1 (Debug FFNY 8-Way.bat) then
 * checks the watched memory (eightway.c) at each entry and logs the moved functions that ran when it changed. */
extern int g_ew_guard;
void eightway_guard(uint32_t fn);
void eightway_trace(const char *what);   /* RECOMP_8WAY_GUARD: who called (entry hooks, eightway-merge.py TRACE) */
#define EW_ENTER(fn) do { if (!g_ew_actors) eightway_actors(); if (g_ew_guard) eightway_guard(fn); } while (0)

/* The two 4 x 4 PAIR tables (fighter a against fighter b, a float each): 0x3C04A8 the angle, 0x3C04E8 the distance
 * (sub_001B3EA0 fills them every step; the attack, block and AI code read them). Index (a * 4 + b), so slot 4 ran
 * into the next row (P1 could not be hit, 2026-12-11). With more than 4 fighters they are 8 x 8 in the block: the
 * moved code multiplies by EW_PW, shifts by EW_PSH and reads through EW_PAIR (tools/eightway-reloc.py, pair pass).
 * With 4 every one of them is the game's own value and address. */
#define EW_WIDE         (g_ew_slots > 4u)
#define EW_PW           (EW_WIDE ? 8u : 4u)
#define EW_PSH          (EW_WIDE ? 3u : 2u)
#define EW_PAIR_A_OFF   0xC000u         /* 8 x 8 floats */
#define EW_PAIR_B_OFF   0xC100u
#define EW_PAIR(v)      (EW_WIDE ? g_ew_actors + ((uint32_t)(v) >= 0x3C04E8u ? EW_PAIR_B_OFF + (uint32_t)(v) - 0x3C04E8u \
                                                   : EW_PAIR_A_OFF + (uint32_t)(v) - 0x3C04A8u) : (uint32_t)(v))
/* The fighter lists of sub_001C5B50 (who an attack can reach): its callers keep 4 words on their stack. The weapon
 * check (sub_001AB2A0, every fighter) gets 8 here instead; eightway_targets() fills the others with the nearest. */
#define EW_LIST9_OFF    0xC200u         /* 8 words */
#define EW_AI_COPY_OFF  0xD000u         /* slots 4-7: a copy of the slot AI they share (eightway_ai_links) */
#define EW_AI_BYTES     0x890u
#define EW_LIST_SCR_OFF 0xC240u         /* 4 words, eightway_targets' own */
#define EW_HUD_SNAP_OFF 0xC280u         /* 0x550 bytes: the HUD snapshot of slots 4-7 (eightway_hud.c) */
#define EW_HUD_NAMES_OFF 0xC800u        /* 8 x 0x40: the names the HUD panels are built with; then a text, 0x6C */
#define EW_SUMMARY_OFF  0x3D000u        /* what the match summary's movie gets from us (eightway_summary.c) */
#define EW_SUMMARY_BYTES 0x3000u
#define EW_LIST9(a)     (EW_WIDE ? g_ew_actors + EW_LIST9_OFF : (uint32_t)(a))
/* Who holds the weapon of a manager slot (its object: + 8 the holder), where the game asks "a fighter (0..3) or a
 * spectator (4..)?": a fighter of slots 4.. counts as one of 0..3 (sub_000BA550, sub_000BA870, sub_000BAF90). */
int eightway_holds_weapon(uint32_t object);     /* 1: the holder is a fighter of slots 4..7 */
#define EW_HOLDER(object) (EW_WIDE && eightway_holds_weapon(object) ? MEM32((object) + 8u) & 3u : MEM32((object) + 8u))
extern uint32_t g_ew_view;              /* the 4 records sub_001C5B50's moved copy looks at (eightway_targets) */
void eightway_step(void);               /* sub_00087700, the fight step: slots 4.. drawn without changing the fight */
void eightway_targets(void);
uint32_t eightway_decided(void);        /* sub_001A6750 for more than 4 fighters */
void eightway_ai_links(void);
void eightway_sound_slot(void);         /* sub_00034110 entry: slots 4.. play with their source's sound slot */           /* slots 4..: the AI of the slot they copy (sub_001B0EC0) */

/* A fighter slot + or - 1, wrapped over the slots the game walks (the game's `& 3`; the same for 4) */
#define EW_WINNER(at, w) (EW_WIDE ? eightway_winner((uint32_t)(at) - 0x932u, (uint32_t)(w)) : (uint32_t)(w))
#define EW_RBIT(k, v)   ((uint32_t)(k) < 4u ? (v) : 0u)
/* a compare with a record's second team mate (+ 8): teams of three and four, any of its side (eightway_mate) */
#define EW_MATE(r, o)   (EW_WIDE ? eightway_mate((uint32_t)(r), (uint32_t)(o)) : MEM32((r) + 8))
#define EW_SWRAP(x)     ((uint32_t)((((int32_t)(x) % (int32_t)g_ew_slots) + (int32_t)g_ew_slots) % (int32_t)g_ew_slots))

#define EW_BASE g_ew_actors
#define EW_END  (g_ew_actors + (uint32_t)EW_GAME_SLOTS * EW_STRIDE)

#ifdef __cplusplus
}
#endif
#endif
