/* FFNY 8-Way: the new fighter-record block (see eightway.h).
 *
 * Where it lives: NOT the guest heap. Taking 38 KB from the heap at fight start (v1) shifted every later
 * allocation and the fight crashed ~16 frames in (a linked list at 0x2F9B88 got a handle as a node, the USB
 * driver read a float as a pointer): something in the game or the kernel layer relies on where its
 * allocations land. So the block sits in memory nobody allocates: the main thread's stack region.
 *
 * Guest stack region (xbox_memory_layout.h): XBOX_STACK_BASE (0x00780000), 8 MB. The lower 16 x 256 KB are
 * worker stacks (XBOX_WORKER_STACK_*); the rest is the main thread's stack, which grows DOWN from the top
 * (ESP 0x00F7FFF0). The block goes just above the worker stacks after a 4 KB gap: the main thread would
 * need a stack ~4 MB deep to reach it. The heap layout stays exactly as in FFNY Online.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#include "recomp/gen/recomp_types.h"
#include "eightway.h"
#include "guest_call.h"

extern void sub_001C5B50_8w(void);    /* who an attack can reach: the moved copy (eightway_targets) */
extern void sub_000624D0(void);         /* the game's fighter object constructor (thiscall), as sub_0008CB90 runs it */

extern uint32_t g_xbox_stack_base;      /* the toolkit's guest stack region (xbox_memory_layout.c) */
extern uint32_t g_xbox_stack_size;

#define EW_WORKER_STACKS  (16u * 256u * 1024u)  /* XBOX_WORKER_STACK_COUNT * XBOX_WORKER_STACK_SIZE */
#define EW_GAP            0x1000u
#define EW_BYTES          EW_BLOCK_BYTES     /* the records and the moved tables */
#define EW_GAME_SLOTS_DEFAULT 4u
#define EW_MAIN_STACK_MIN (2u * 1024u * 1024u)  /* refuse if less than this would be left for the main stack */

uint32_t g_ew_actors;
uint32_t g_ew_slots = EW_GAME_SLOTS_DEFAULT;
int g_ew_guard;
uint32_t g_ew_src[8] = { 0, 1, 2, 3, 0, 1, 2, 3 };
uint32_t g_ew_view;                    /* sub_001C5B50_8w's 4 records: g_ew_actors, or 4 records on */
static int s_objs_built;
static volatile long s_once;            /* 0 nobody, 1 one thread is setting the block up, 2 done */

static long once_claim(void)
{
#if defined(_MSC_VER)
    return _InterlockedCompareExchange(&s_once, 1, 0);
#else
    return __sync_val_compare_and_swap(&s_once, 0, 1);
#endif
}

uint32_t eightway_actors(void)
{
    uint32_t a = g_ew_actors, top, i, used = 0;
    const uint8_t *p;
    if (a) return a;
    if (once_claim() != 0) {            /* another thread is setting it up: wait for it */
        while (s_once != 2) { }
        return g_ew_actors;
    }
    a = g_xbox_stack_base + EW_WORKER_STACKS + EW_GAP;
    top = g_xbox_stack_base + g_xbox_stack_size;
    if (!g_xbox_stack_base || a + EW_BYTES + EW_MAIN_STACK_MIN > top) {
        fprintf(stderr, "[8WAY] the guest stack region (0x%08X, %u KB) has no room for the fighter records\n",
                (unsigned)g_xbox_stack_base, (unsigned)(g_xbox_stack_size / 1024u));
        abort();
    }
    /* the place should never have been touched: say so if it was (then something else uses it) */
    p = (const uint8_t *)XBOX_PTR(a);
    for (i = 0; i < EW_BYTES; i++) used += p[i] != 0;
    if (used)
        fprintf(stderr, "[8WAY] WARNING: 0x%08X..0x%08X was not empty (%u bytes set): something else uses it\n",
                (unsigned)a, (unsigned)(a + EW_BYTES), (unsigned)used);
    /* the old block was zero (the image's uninitialised data), so the new one starts zero too */
    memset((void *)XBOX_PTR(a), 0, EW_BYTES);
    {   /* how many fighter slots the game walks: RECOMP_8WAY_FIGHTERS, 4..8 */
        const char *e = getenv("RECOMP_8WAY_FIGHTERS");
        int n = e ? atoi(e) : 4;
        if (n < 4) n = 4;
        if (n > EW_MAX_SLOTS) n = EW_MAX_SLOTS;
        g_ew_slots = (uint32_t)n;
        g_ew_guard = getenv("RECOMP_8WAY_GUARD") != NULL;
    }
    /* EW_DATA tables: the game's own per-fighter data, slots 4-7 copied from slots 0-3 */
#define EW_X_DATA(n, old, size, off, kind) \
    if ((kind) == EW_DATA) { uint32_t k; for (k = 0; k < 4u; k++) \
        memcpy((void *)XBOX_PTR(a + (off) + k * (size)), (const void *)XBOX_PTR((old) + k * (size)), (size)); }
    EW_TABLES(EW_X_DATA)
#undef EW_X_DATA
    g_ew_hist = (a + EW_HIST_OFF - 0x3BFE90u + 19u) / 20u;     /* EW_HIST: whole entries (20 bytes) from the game's table */
    g_ew_actors = a;
    g_ew_view = a;
    s_once = 2;
    fprintf(stderr, "[8WAY] fighter records moved: 0x%08X -> 0x%08X (%d slots of room, the game walks %u; "
            "stack region 0x%08X + %u KB)\n", (unsigned)EW_OLD_ACTORS, (unsigned)a, EW_MAX_SLOTS, (unsigned)g_ew_slots,
            (unsigned)g_xbox_stack_base, (unsigned)(g_xbox_stack_size / 1024u));
    return a;
}

uint32_t eightway_actors_end(void) { return eightway_actors() + (uint32_t)EW_GAME_SLOTS * EW_STRIDE; }

/* Fight init (sub_001A4D90's entry hook, before its body): the front end filled slots 0-3 of the set-up tables.
 * Slots 4 .. g_ew_slots-1 become copies of the filled slots in turn, as CPU fighters with no pad, a little to the
 * side of the fighter they copy. Their records and fight-state extensions are cleared (the game clears only 4). */
void eightway_stages_fight(void);      /* the stages' audio entry (src/hooks/eightway_stages.c) */

void eightway_fight_setup(void)
{
    uint32_t base = eightway_actors(), n = g_ew_slots, k, src, active[4], na = 0, s;
    eightway_stages_fight();
    for (k = 4; k < EW_MAX_SLOTS; k++) {
        memset((void *)XBOX_PTR(base + k * EW_STRIDE), 0, EW_STRIDE);
        if (k >= n) MEM32(base + k * EW_STRIDE + 0x28u) = 0xFFFFFFFFu;   /* the game's mark of an empty slot */
    }
    memset((void *)XBOX_PTR(base + EW_PAIR_A_OFF), 0, EW_LIST_SCR_OFF + 0x10u - EW_PAIR_A_OFF);   /* pairs, lists */
    g_ew_view = base;
#define EW_X_STATE(nm, old, size, off, kind) \
    if ((kind) == EW_STATE) memset((void *)XBOX_PTR(base + (off)), 0, 4u * (size));
    EW_TABLES(EW_X_STATE)
#undef EW_X_STATE
    if (n <= 4) return;
    /* sources: the CPU fighters first (their AI file is loaded: a copy shares it, eightway_ai_links), then humans
     * (no AI file: a copy of a human fights with an empty AI, 2026-12-11: "easy mode", attacks with no animation) */
    for (s = 0; s < 4; s++)
        if (MEM32(0x3B90B8u + 4u * s) != 0xFFFFFFFFu && MEM32(0x3B9088u + 4u * s) == 1u) active[na++] = s;
    for (s = 0; s < 4; s++)
        if (MEM32(0x3B90B8u + 4u * s) != 0xFFFFFFFFu && MEM32(0x3B9088u + 4u * s) != 1u) active[na++] = s;
    if (!na) return;
    /* the whole set-up into its mirror first: what a walker reads at a fixed distance is right for slots 4-7 too */
    memcpy((void *)XBOX_PTR(base + EW_MIRROR), (const void *)XBOX_PTR(EW_SETUP_START), EW_SETUP_BYTES);
    for (k = 4; k < n; k++) {
        src = active[(k - 4) % na];
#define EW_X_SETUP(nm, old, size, off, kind) \
        if ((kind) == EW_SETUP) memcpy((void *)XBOX_PTR(base + (off) + (k - 4) * (size)), \
                                       (const void *)XBOX_PTR((old) + src * (size)), (size));
        EW_TABLES(EW_X_SETUP)
#undef EW_X_SETUP
        MEM32(base + EW_T_CPU + (k - 4) * 4u) = eightway_human(k) ? 0u : 1u;
        /* its own pad entry, also for a CPU fighter (the AI writes its fighter's pad): the pad code (sub_001BAA00,
         * sub_001B5090, sub_001AD380) indexes the pad states (0x3B8F48 + pad * 0x20) with it, and entries 4..7 are the
         * block's (EW_TABLES PADS). Never -1: "pad -1" is the match's phase and clock state (2026-12-11), and 4..7
         * without the block's rows would be other match state again. */
        MEM32(base + EW_T_PADMAP + (k - 4) * 4u) = k;
        g_ew_src[k] = src;
        if (g_ew_own[k]) eightway_own_setup(k);
        else fprintf(stderr, "[8WAY] slot %u: copy of slot %u (character %d), CPU level %u\n", (unsigned)k, (unsigned)src,
                     (int)MEM32(0x3B90B8u + 4u * src), (unsigned)MEM32(base + EW_T_LEVEL + (k - 4) * 4u));
    }
    if (MEM32(0x3C0494u)) eightway_ai_links();     /* a Rematch loads no AI again: the pointers cleared above */
    /* the match object's fighters: 4 are built into it; slots 4.. get theirs in the block, built once, the way the
     * match object's constructor (sub_0008CB90) builds its own (sub_000624D0, this = the object, no arguments) */
    if (!s_objs_built) {
        for (k = 0; k < 4; k++)
            guest_call(sub_000624D0, base + EW_OBJS + k * EW_FOBJ_SIZE, 0, NULL);
        s_objs_built = 1;
        fprintf(stderr, "[8WAY] 4 more fighter objects built at 0x%08X (0x%X bytes each)\n",
                (unsigned)(base + EW_OBJS), (unsigned)EW_FOBJ_SIZE);
    }
#define EW_XM_FIGHTERS(nm, member, abs, size, ext) \
    for (k = 4; k < n; k++) MEM32(base + (ext) + (k - 4) * 4u) = base + EW_OBJS + (k - 4) * EW_FOBJ_SIZE;
    EW_MEMBERS(EW_XM_FIGHTERS)
#undef EW_XM_FIGHTERS
    /* the match's fighter count (sub_000871F0 set it from the menu: 2, 3 or 4) stays as it is: only the loops in
     * COUNT_RAISE read it as n (EW_MCOUNT), and only when it is 4 */
    if (MEM32(EW_MATCH + 0xCu) == 4u)
        fprintf(stderr, "[8WAY] the match is set up for 4: the fighter update, set-up and draw loops run %u\n", (unsigned)n);
    else
        fprintf(stderr, "[8WAY] the match was set up for %u fighters, not 4: no extra fighters (pick 4 in the menu)\n",
                (unsigned)MEM32(EW_MATCH + 0xCu));
}

/* sub_001B0EC0(file, ai0, ai1, ai2, ai3) (the end of the AI load, sub_000C9110): the AI manager in the match object
 * (0x349760 + 0x2DC44) has 4 slot AIs of 0x890 bytes, loaded from each CPU fighter's AI file; their addresses go to
 * 0x3C0494[slot] and the per-fighter loop right after copies each CPU's AI parameters into its record. Slots 4..
 * had 0 there (their AI read from address 0). They share the AI of the slot they copy (called from the moved copy,
 * right after the 4 stores; tools/eightway-reloc.py FUNC_SUBS). */
void eightway_ai_links(void)
{
    uint32_t base = eightway_actors(), k, from, copy;
    for (k = 4; k < g_ew_slots && k < EW_MAX_SLOTS; k++) {
        /* its own copy of that AI (2026-12-11: sharing one, P5 grabbed and wandered: the slot AI may keep state) */
        copy = base + EW_AI_COPY_OFF + (k - 4u) * EW_AI_BYTES;
        if (eightway_own_ai_ready(k)) {         /* its own files, loaded there (eightway_own_ai) */
            MEM32(base + EW_T_S3C0494 + (k - 4u) * 4u) = copy;
            continue;
        }
        from = MEM32(0x3C0494u + 4u * g_ew_src[k]);
        if (from) memcpy((void *)XBOX_PTR(copy), (const void *)XBOX_PTR(from), EW_AI_BYTES);
        MEM32(base + EW_T_S3C0494 + (k - 4u) * 4u) = from ? copy : 0u;
        if (g_ew_guard)
            fprintf(stderr, "[8WAY] slot %u: AI copied from slot %u's (0x%08X -> 0x%08X)\n", (unsigned)k,
                    (unsigned)g_ew_src[k], (unsigned)from, (unsigned)copy);
    }
}

/* The overlay bars of fighters 5..8 (eightway_hud_ui.inc): the game's HUD has 4 panels. Per fighter the four
 * values the game's own panel shows (sub_000B5710 from the fight snapshot, filled by sub_001A3D50 from the record:
 * +0x828, +0x82C, +0x830 times the HUD scale at 0x2C0D54, and +0x830's part (+0x394 - +0x390) / +0x394), plus
 * health +0x350 / +0x354. Only while a fight runs (phase 1 or 2). */
int eightway_hud_extra(EwHudFighter *out, int max)
{
    uint32_t base = g_ew_actors, k, rec, phase = MEM32(0x3B8F30u);
    float scale = MEMF(0x2C0D54u), full, part;
    int n = 0;
    if (!base || g_ew_slots <= 4u || (phase != 1u && phase != 2u)) return 0;
    for (k = 4; k < g_ew_slots && n < max; k++) {
        rec = base + k * EW_STRIDE;
        if (MEM32(rec + 0x28u) == 0xFFFFFFFFu) continue;
        out[n].slot = (int)k;
        out[n].source = (int)g_ew_src[k];
        out[n].v0 = MEMF(rec + 0x828u) * scale;
        out[n].v1 = MEMF(rec + 0x82Cu) * scale;
        out[n].v3 = MEMF(rec + 0x830u) * scale;
        full = MEMF(rec + 0x394u);
        part = full > 0.0f ? (full - MEMF(rec + 0x390u)) / full : 1.0f;
        out[n].v2 = out[n].v3 * part;
        out[n].health = MEMF(rec + 0x354u) > 0.0f ? MEMF(rec + 0x350u) / MEMF(rec + 0x354u) : 0.0f;
        n++;
    }
    return n;
}

/* sub_00034110(slot, ...) plays a fighter's sound with that fighter's per-slot sound state (4 entries of 100
 * bytes): slot 4.. read past it and crashed (2026-12-11, a weapon hit by P5 -> event 0xF1000008 -> sub_00035970).
 * Its entry hook (eightway-merge.py ENTER) gives slots 4.. the sound slot of the fighter they copy. */
void eightway_sound_slot(void)
{
    uint32_t s = MEM32(g_esp + 4u);
    if (g_ew_slots > 4u && s >= 4u && s < 8u) MEM32(g_esp + 4u) = g_ew_src[s];
}

/* sub_001A6750 for more than 4 fighters: 1 when the fight is decided. A fighter is out once +0x932 has 0x200 (sub_001A7140
 * sets it for whoever was knocked out, thrown out or gave up). Teams (0x3B907E bit 2): one side (+0x937 bit 4) has nobody
 * left; otherwise at most one is left. The 1 against 1 mode (bit 1) is always decided, as in the game. */
uint32_t eightway_decided(void)
{
    uint32_t k, rec, side[2] = { 0, 0 };
    uint8_t mode = MEM8(0x3B907Eu);
    if (mode & 1u) return 1u;
    for (k = 0; k < g_ew_slots; k++) {
        rec = EW_BASE + k * EW_STRIDE;
        if (MEM32(rec + 0x28u) == 0xFFFFFFFFu || (MEM32(rec + 0x932u) & 0x200u)) continue;
        side[(MEM8(rec + 0x937u) & 4u) ? 1 : 0]++;
    }
    if (mode & 2u) return side[0] == 0u || side[1] == 0u;
    return side[0] + side[1] <= 1u;
}

/* sub_001C5B50(self, mode, out): the fighters an attack (or, mode 9, a weapon) of `self` can reach, into out[], 0 at
 * the end; the game's code checks the 4 records one by one (masks from self's state) and its callers keep 4 words.
 * With more than 4 fighters its moved copy runs twice, on records 0-3 and on records 4-7 (g_ew_view), and the lists
 * are joined: in slot order, at most 3 (mode 9: 4; the weapon check's own 8-word list: all), the nearest to self
 * kept, self's current target first as the game does. With 4 it is the moved copy alone. */
void eightway_targets(void)
{
    uint32_t self = MEM32(g_esp + 4u), mode = MEM32(g_esp + 8u), out = MEM32(g_esp + 0xCu);
    uint32_t base, n = g_ew_slots, scr, list9, cap, words, cand[8], c = 0, i, j, v, r, k, args[3], tgt;
    if (n <= 4u) { sub_001C5B50_8w(); return; }
    base = eightway_actors();
    scr = base + EW_LIST_SCR_OFF;
    list9 = base + EW_LIST9_OFF;
    words = (out == list9) ? 8u : 4u;
    cap = (out == list9) ? 8u : (mode == 9u ? 4u : 3u);
    for (v = 0; v < 2u; v++) {
        g_ew_view = base + v * 4u * EW_STRIDE;
        args[0] = self; args[1] = mode; args[2] = scr;
        guest_call(sub_001C5B50_8w, g_ecx, 3, args);
        for (i = 0; i < 4u; i++) {
            r = MEM32(scr + 4u * i);
            if (!r) break;
            if (r < base || (r - base) % EW_STRIDE != 0 || (k = (r - base) / EW_STRIDE) >= n || c >= 8u) continue;
            cand[c++] = r;
        }
    }
    g_ew_view = base;
    for (i = 1; i < c; i++)                 /* slot order */
        for (j = i; j > 0 && cand[j - 1] > cand[j]; j--) { r = cand[j]; cand[j] = cand[j - 1]; cand[j - 1] = r; }
    tgt = (self && mode != 9u) ? MEM32(self) : 0u;
    if (c > cap && self) {                  /* too many: the current target, then the nearest */
        float d[8], sx = MEMF(self + 0x44u), sz = MEMF(self + 0x4Cu);
        uint32_t keep[8], nk = 0, used[8] = { 0 };
        for (i = 0; i < c; i++) {
            float dx = MEMF(cand[i] + 0x44u) - sx, dz = MEMF(cand[i] + 0x4Cu) - sz;
            d[i] = dx * dx + dz * dz;
            if (cand[i] == tgt && nk < cap) { keep[nk++] = cand[i]; used[i] = 1; }
        }
        while (nk < cap) {
            int best = -1;
            for (i = 0; i < c; i++)
                if (!used[i] && (best < 0 || d[i] < d[best])) best = (int)i;
            if (best < 0) break;
            used[best] = 1;
            keep[nk++] = cand[best];
        }
        for (i = 1; i < nk; i++)
            for (j = i; j > 0 && keep[j - 1] > keep[j]; j--) { r = keep[j]; keep[j] = keep[j - 1]; keep[j - 1] = r; }
        memcpy(cand, keep, sizeof keep);
        c = nk;
    }
    if (c > cap) c = cap;
    for (i = 0; i < words; i++) MEM32(out + 4u * i) = 0;
    for (i = 0; i < c; i++) MEM32(out + 4u * i) = cand[i];
    if (tgt)                                /* the game puts self's target first */
        for (i = 1; i < c; i++)
            if (cand[i] == tgt) { MEM32(out + 4u * i) = cand[0]; MEM32(out) = tgt; break; }
    g_esp += 4u;                            /* ret (the caller pops the arguments) */
}

/* RECOMP_8WAY_GUARD: watched guest memory, checked at the entry of every moved function. The last moved functions
 * entered are kept, so a change is logged with what ran just before it (the writer, or the last moved function
 * before an unmoved writer). 2026-12-08: the C runtime's callback list at 0x3C9660 (8 words, walked by
 * sub_001ED5A0) gets a 1 in a fight with 5 fighters. */
/* Ranges watched (some found through pointers, re-read at every check). 2026-12-11: with 5 fighters every text
 * lookup fails (raw keys "~MTCH_CHSEMTCHTYP", "HUD3HIT") and the timer shows 00:00: the text manager (pointer at
 * 0x3412A8, 3 tables of 0x14 from +0) is watched with its tables. */
static unsigned s_logged;
#define EW_WATCH_N     8
#define EW_WATCH_WORDS 16
static struct { uint32_t at, words; const char *what; uint32_t v[EW_WATCH_WORDS]; int ok; } s_w[EW_WATCH_N];

static uint32_t ew_ptr_ok(uint32_t p) { return (p >= 0x10000u && p < 0x08000000u && !(p & 3u)) ? p : 0u; }

static void ew_watch_ranges(void)
{
    uint32_t mgr = ew_ptr_ok(MEM32(0x3412A8u)), i;
    uint32_t at[EW_WATCH_N] = { 0x3C9660u, 0x3412A8u, mgr, 0, 0, 0, 0, 0 };
    uint32_t words[EW_WATCH_N] = { 8u, 1u, 15u, 8u, 8u, 8u, 4u, 0 };
    static const char *what[EW_WATCH_N] = { "CRT callback list (sub_001ED5A0)", "text manager pointer 0x3412A8",
        "text manager (3 x 0x14)", "text table 0", "text table 1", "text table 2", "text buffer 0x341330", "" };
    for (i = 0; i < 3u; i++) at[3 + i] = mgr ? ew_ptr_ok(MEM32(mgr + 4u + 0x14u * i)) : 0u;
    for (i = 0; i < EW_WATCH_N; i++) {
        if (s_w[i].at != at[i] || s_w[i].words != words[i]) {
            if (s_w[i].ok && s_logged < 150) {
                s_logged++;
                fprintf(stderr, "[8WAY-GUARD] %s now at 0x%08X (was 0x%08X)\n", what[i], (unsigned)at[i], (unsigned)s_w[i].at);
            }
            s_w[i].at = at[i]; s_w[i].words = words[i]; s_w[i].what = what[i]; s_w[i].ok = 0;
        }
    }
}

static uint32_t s_last[8];
static unsigned s_last_n;

/* Entry of the fight step (sub_00087700). Bits 0 and 2 of a skeleton's pose flags say "keep the root bone at x = z = 0":
 * the DRAW code (sub_000230A0) then writes the zeros into the pose the fight reads. The scene that opens a match takes
 * them off fighters 0-3 (sub_0009E640), so there no frame changes the fight. Slots 4.. are in no scene and kept them:
 * the next step started from another pose when a PC drew no frame between two steps, and the online fights went apart
 * (2026-12-23). Both skeletons, as the game does it for 0-3. */
void eightway_step(void)
{
    uint32_t k;
    if (!EW_WIDE || !s_objs_built) return;
    for (k = 4; k < g_ew_slots; k++) {
        uint32_t o = g_ew_actors + EW_OBJS + (k - 4u) * EW_FOBJ_SIZE;
        MEM32(o + 0x30u + 0x140u) &= ~5u;
        MEM32(o + 0x470u + 0x140u) &= ~5u;
    }
}

/* RECOMP_8WAY_GUARD: every 2 s, each fighter slot's state (fields: RAGDOLL-HANDOFF.md section 5) */
static void ew_status(void)
{
    static clock_t last;
    clock_t now = clock();
    uint32_t base = g_ew_actors, k, rec, obj;
    if (now - last < 2 * CLOCKS_PER_SEC) return;
    last = now;
    fprintf(stderr, "[8WAY-STATUS] match: fighters %u, phase 0x%08X, flags 0x%08X 0x%08X 0x%02X, clock %u:%02u "
            "(%.2f s), dt %.4f\n", (unsigned)MEM32(EW_MATCH + 0xCu), (unsigned)MEM32(0x3B8F30u),
            (unsigned)MEM32(0x3B9054u), (unsigned)MEM32(0x3B9058u), (unsigned)MEM8(0x3B907Eu),
            (unsigned)MEM32(0x3B9040u), (unsigned)MEM32(0x3B9044u), (double)MEMF(0x3B904Cu), (double)MEMF(0x3B8F2Cu));
    {   /* the game's heaps (sub_001E9E70; the list at 0x3C9158): a circle of free blocks from heap + 0x10 */
        uint32_t h, p, i, n = 0, sum = 0, big = 0;
        for (i = 0; i < 64u; i++) {
            h = MEM32(0x3C9158u + 4u * i);
            if (!h) continue;
            for (p = MEM32(h + 0x20u); n < 20000u && MEM16(p) == 0x4246u; p = MEM32(p + 0x10u), n++) {
                sum += MEM32(p + 4u);
                if (MEM32(p + 4u) > big) big = MEM32(p + 4u);
            }
        }
        fprintf(stderr, "[8WAY-STATUS] heap: %u KB free in %u blocks, the largest %u KB\n", (unsigned)(sum / 1024u), (unsigned)n,
                (unsigned)(big / 1024u));
    }
    {   /* debug: the fight clock stands still in phase 1: a loop; what runs, and the return addresses on the stack */
        static float at; static unsigned same, told;
        float c = MEMF(0x3B904Cu);
        same = (MEM32(0x3B8F30u) == 1u && c == at) ? same + 1u : 0u;
        at = c;
        if (same >= 2u && told < 6u) {
            uint32_t a, v, shown = 0;
            told++;
            fprintf(stderr, "[8WAY-STUCK] moved functions (newest first):");
            for (k = 1; k <= 8; k++) fprintf(stderr, " %08X", (unsigned)s_last[(s_last_n - k) & 7u]);
            fprintf(stderr, "; regs eax %08X ebx %08X ecx %08X edx %08X esi %08X edi %08X; stack", (unsigned)g_eax, (unsigned)g_ebx,
                    (unsigned)g_ecx, (unsigned)g_edx, (unsigned)g_esi, (unsigned)g_edi);
            for (a = g_esp; a < g_esp + 0x600u && shown < 24u; a += 4u) {
                v = MEM32(a);
                if (v >= 0x00011000u && v < 0x00260000u) { fprintf(stderr, " %08X", (unsigned)v); shown++; }
            }
            fprintf(stderr, "\n");
            {   /* the fighter it loops in: two looks a moment apart */
                static const uint16_t f[] = { 0x30, 0x34, 0x3C, 0x80, 0x84, 0x88, 0x8C, 0x9C, 0xA0, 0xA4, 0xA8, 0x2EC, 0x2F0, 0x2F4, 0x2F8,
                                              0x2FC, 0x300, 0x304, 0x308, 0x30C, 0x310, 0x344, 0x3E4, 0x418, 0x454, 0x918, 0x91C, 0x928,
                                              0x932, 0x934, 0x938, 0x940, 0x9E0, 0x9F0, 0xAFC, 0xF50, 0xF54, 0xF58, 0xFB4 };
                uint32_t j, r = ((g_esi - base) % EW_STRIDE == 0u && g_esi - base < 8u * EW_STRIDE) ? g_esi : g_edi;
                if ((r - base) % EW_STRIDE == 0u && r - base < 8u * EW_STRIDE) {
                    fprintf(stderr, "[8WAY-STUCK2] slot %u:", (unsigned)((r - base) / EW_STRIDE));
                    for (j = 0; j < sizeof(f) / sizeof(f[0]); j++) fprintf(stderr, " %X=%X", f[j], (unsigned)MEM32(r + f[j]));
                    fprintf(stderr, "\n");
                }
            }
        }
    }
    for (k = 0; k < g_ew_slots; k++) {
        rec = base + k * EW_STRIDE;
        obj = k < 4 ? MEM32(EW_MATCH + 0x2B9C0u + 4u * k) : MEM32(base + 0xB680u + 4u * (k - 4));
        fprintf(stderr, "[8WAY-STATUS]  slot %u: rec+0x28 %d state 0x%02X pos %.1f %.1f %.1f yaw %.1f health %.1f/%.1f "
                "cpu %u target 0x%08X stun 0x%02X ko %u object 0x%08X\n", (unsigned)k, (int)MEM32(rec + 0x28u),
                (unsigned)MEM32(rec + 0x30u), (double)MEMF(rec + 0x44u), (double)MEMF(rec + 0x48u),
                (double)MEMF(rec + 0x4Cu), (double)MEMF(rec + 0x54u), (double)MEMF(rec + 0x350u),
                (double)MEMF(rec + 0x354u), (unsigned)(MEM8(rec + 0x937u) & 1u), (unsigned)MEM32(rec),
                (unsigned)MEM8(rec + 0x927u), (unsigned)MEM8(rec + 0x943u), (unsigned)obj);
        fprintf(stderr, "[8WAY-STATUS]  slot %u hud: v0 %.3f v1 %.3f v3 %.3f part %.3f (scale %.4f)\n", (unsigned)k,
                (double)(MEMF(rec + 0x828u) * MEMF(0x2C0D54u)), (double)(MEMF(rec + 0x82Cu) * MEMF(0x2C0D54u)),
                (double)(MEMF(rec + 0x830u) * MEMF(0x2C0D54u)),
                (double)(MEMF(rec + 0x394u) > 0.0f ? (MEMF(rec + 0x394u) - MEMF(rec + 0x390u)) / MEMF(rec + 0x394u) : 1.0f),
                (double)MEMF(0x2C0D54u));
    }
    fflush(stderr);
}

/* RECOMP_8WAY_GUARD: entry hooks on game functions (recomp_manual.c, eightway-merge.py TRACE) log their callers:
 * the return addresses found on the guest stack, and the moved functions that ran last. 2026-12-11: the text
 * manager (0x3412A8) is freed (sub_00045200) and made again (sub_00045100) over and over with 5 fighters. */
void eightway_trace(const char *what)
{
    static unsigned n;
    uint32_t sp = g_esp, a, v, k, shown = 0;
    if (!g_ew_guard || n >= 40) return;
    n++;
    fprintf(stderr, "[8WAY-TRACE] %s (clock %ld, phase 0x%08X, fighters %u): stack", what, (long)clock(),
            (unsigned)MEM32(0x3B8F30u), (unsigned)g_ew_slots);
    for (a = sp; a < sp + 0x800u && shown < 16u; a += 4u) {
        v = MEM32(a);
        if (v >= 0x00011000u && v < 0x00260000u) { fprintf(stderr, " %08X", (unsigned)v); shown++; }
    }
    fprintf(stderr, "; moved functions before (newest first):");
    for (k = 1; k <= 8; k++) fprintf(stderr, " %08X", (unsigned)s_last[(s_last_n - k) & 7u]);
    fprintf(stderr, "\n");
    fflush(stderr);
}

void eightway_guard(uint32_t fn)
{
    unsigned w, i, k;
    s_last[s_last_n++ & 7u] = fn;
    if (fn == 0x001A8BC0u || fn == 0x001A2EA0u) {   /* debug: the move tables and each fighter's character at move set-up */
        static int shown;
        if (shown++ < 4) {
            fprintf(stderr, "[8WAY-MOVES] sub_%08X: size 0x%X base 0x%08X", (unsigned)fn, (unsigned)MEM32(0x3B85DCu), (unsigned)MEM32(0x3B85ECu));
            for (k = 0; k < g_ew_slots; k++) {
                uint32_t r = g_ew_actors + k * EW_STRIDE, c = MEM32(r + 0x2Cu);
                fprintf(stderr, " | %u: id %d char %d list 0x%08X", (unsigned)k, (int)MEM32(r + 0x28u), (int)c,
                        c < 256u ? (unsigned)MEM32(0x3B8654u + 16u * c) : 0u);
            }
            fprintf(stderr, "\n"); fflush(stderr);
        }
    }
    ew_status();
    ew_watch_ranges();
    for (w = 0; w < EW_WATCH_N; w++) {
        if (!s_w[w].at) continue;
        for (i = 0; i < s_w[w].words; i++) {
            uint32_t v = MEM32(s_w[w].at + 4u * i);
            if (!s_w[w].ok) { s_w[w].v[i] = v; continue; }
            if (v == s_w[w].v[i]) continue;
            if (s_logged < 150) {
                s_logged++;
                fprintf(stderr, "[8WAY-GUARD] %s: 0x%08X changed 0x%08X -> 0x%08X, seen entering sub_%08X; "
                        "the moved functions before it (newest first):", s_w[w].what, s_w[w].at + 4u * i,
                        s_w[w].v[i], v, fn);
                for (k = 2; k <= 8; k++) fprintf(stderr, " %08X", s_last[(s_last_n - k) & 7u]);
                fprintf(stderr, "\n");
                fflush(stderr);
            }
            s_w[w].v[i] = v;
        }
        s_w[w].ok = 1;
    }
}
