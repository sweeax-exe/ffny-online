/* Game-state telemetry for the scenario harness, enabled by RECOMP_TEST_OBSERVATIONS=1.
 *
 * Emits two kinds of line on stderr:
 *
 *   [TEST-STATE] {...}   a sample of the match and the four fighter records every
 *                        STATE_PERIOD fight steps: raw fields, for calibration and
 *                        for a report to plot.
 *   [TEST-EVENT] {...}   an edge the harness asserts on: rng, match_start, movement,
 *                        attack, damage, result, match_over.
 *
 * Everything is specific to the verified USA dump. The addresses come from
 * docs/research/simulation-tick.md, match-end-state.md and fighter-record-fields.md;
 * docs/research/combat-telemetry.md says which were confirmed against live fights.
 *
 * "step" counts entries to sub_00087700, the routine that advances a live fight
 * by one simulation step. It restarts at each match start. It is not a count of
 * presented frames: the game runs zero to four steps per frame.
 *
 * The probes read guest memory and never write it, with two opt-in exceptions
 * that exist so a scenario can be repeated:
 *   RECOMP_TEST_RNG_SEED=<n>  replaces the seed argument of the match's random
 *     number generator, which the game otherwise takes from the time-stamp counter;
 *   RECOMP_TEST_ISOLATE_CROWD=1  removes the other things that make two runs of one pinned
 *     fight differ on a slow host (docs/research/deck-determinism-98.md): the match logic's two
 *     time-seeded generators are seeded too, the fighters meet no spectators, and the general-
 *     purpose generator, which code outside the fight step also draws from, restarts from the
 *     step number at every step (all below). It changes how the fight plays, so a run with it
 *     has its own golden stream;
 *   RECOMP_TEST_INPUT=<file>  replaces a fighter's pad input, step by step (below).
 */
/* ffny 8-way */
#include "eightway.h"
#include "host.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "recomp/gen/recomp_types.h"
#include "recorder.h"
#include "test_observations.h"
#include "rollback.h"
#include "towers_online.h"
#include "input_latency.h"
#include "input_consumption.h"
#include "fight_check.h"

#define ACTORS        eightway_actors()
#define STRIDE        0x12E8u
#define SLOTS         4
#define STATE_PERIOD  30            /* fight steps between [TEST-STATE] samples */

/* Match globals (match-end-state.md, simulation-tick.md). */
#define G_FLAGS       0x003B9054u   /* bit 0x08: match decided */
#define G_PHASE       0x003B8F30u   /* 0 start, 1 fighting, 2 decided, 3 finished */
#define G_WINNER      0x003B8F40u
#define G_CLOCK_MIN   0x003B9030u
#define G_CLOCK_SEC   0x003B9034u
#define G_MATCH_TYPE  0x003B9084u
#define G_TIME_SCALE  0x003B8F2Cu
#define G_RNG_UTIL    0x0039C160u   /* a general-purpose generator also drawn outside the fight step */
#define G_RNG_STATE   0x003C1404u   /* the match random number generator's state word */

/* Fighter record fields (fighter-record-fields.md). */
#define F_SLOT        0x28u         /* 0xFFFFFFFF when the slot is unused */
#define F_CHARACTER   0x2Cu
#define F_STATE       0x30u
#define F_POS_X       0x44u
#define F_POS_Y       0x48u
#define F_POS_Z       0x4Cu
#define F_FACING      0x54u
#define F_HEALTH      0x350u
#define F_HEALTH_MAX  0x354u
#define F_CONTROL     0x937u        /* bit 0: CPU */
#define F_HELD        0x9E0u
#define F_PRESSED     0x9F0u
#define F_STICK_X     0x9FCu
#define F_STICK_Y     0xA00u

#define DIRECTION_BITS 0x3000Fu     /* d-pad nibble, left stick, right stick */
#define ACTION_BITS    0x30F0u      /* 0x10 0x20 0x40 0x80 0x1000 0x2000 */
#define MOVE_DISTANCE  2.0f         /* world units walked during one hold of a direction */
#define MOVE_STEP_MAX  1.0f         /* a larger change in one step is a reposition, not a walk */

static LONG64 s_step;               /* fight steps since the last match start */
static LONG s_match;                /* match ordinal in this process */
static int s_in_match, s_setup_due, s_over_reported;
static int s_moved[SLOTS], s_holding[SLOTS];
static float s_hold_x[SLOTS], s_hold_z[SLOTS], s_path[SLOTS];
static LONG64 s_press_step[SLOTS];
static uint32_t s_press_bits[SLOTS];
static LONG s_budget = 20000;       /* lines; a runaway must not fill the disk */
static int s_dump_pad;              /* RECOMP_TEST_PAD_DUMP=1: raw pad entries in the samples */

/* Each line is built whole and written with one call: stderr is shared with
 * every other thread's log, and a line assembled from several writes had other
 * output land in the middle of its JSON. */
static HOST_TLS char s_line[4096];
static HOST_TLS size_t s_len;

static void put(const char *format, ...)
{
    va_list args;
    int n;
    if (s_len >= sizeof(s_line) - 1) return;
    va_start(args, format);
    n = vsnprintf(s_line + s_len, sizeof(s_line) - s_len, format, args);
    va_end(args);
    if (n < 0) return;
    s_len += (size_t)n;
    if (s_len > sizeof(s_line) - 1) s_len = sizeof(s_line) - 1;
}

static void end_line(void)
{
    /* A line that filled the buffer was cut short and is not valid JSON: drop it. */
    if (s_len < sizeof(s_line) - 1) {
        fprintf(stderr, "%s}\n", s_line);
        /* And into the play-test recorder's events.jsonl, as {"kind":"game","tag":...}. */
        if (recorder_on() && s_line[0] == '[') {
            const char *close = strchr(s_line, ']');
            const char *brace = close ? strchr(close, '{') : NULL;
            if (brace) {
                char fields[4200];
                snprintf(fields, sizeof fields, "\"tag\":\"%.*s\",%s", (int)(close - s_line - 1), s_line + 1,
                         brace + 1);
                recorder_event("game", fields);
            }
        }
    }
    s_len = 0;
    s_line[0] = 0;
}

static uint32_t record(int slot) { return ACTORS + (uint32_t)slot * STRIDE; }

static float f32(uint32_t address)
{
    uint32_t bits = MEM32(address);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return isfinite(value) ? value : 0.0f;
}

static int active(int slot) { return MEM32(record(slot) + F_SLOT) != 0xFFFFFFFFu; }

static int is_cpu(int slot)
{
    /* The byte at F_CONTROL, read through its containing dword. */
    return (int)((MEM32(record(slot) + (F_CONTROL & ~3u)) >> (8u * (F_CONTROL & 3u))) & 1u);
}

static int budget(void) { return InterlockedDecrement(&s_budget) >= 0; }

static void begin_line(const char *tag, const char *event)
{
    s_len = 0;
    put("[%s] {\"event\":\"%s\",\"match\":%ld,\"step\":%lld,\"host_ms\":%llu",
        tag, event, (long)s_match, (long long)s_step, (unsigned long long)GetTickCount64());
}

static void put_fighters(void)
{
    int slot, first = 1;
    put(",\"fighters\":[");
    for (slot = 0; slot < SLOTS; slot++) {
        uint32_t r = record(slot);
        if (!active(slot)) continue;
        put("%s{\"slot\":%d,\"character\":%u,\"cpu\":%d,\"state\":%u,"
            "\"x\":%.4g,\"y\":%.4g,\"z\":%.4g,\"facing\":%.4g,"
            "\"health\":%.6g,\"health_max\":%.6g,\"held\":%u,\"pressed\":%u,"
            "\"stick_x\":%.3g,\"stick_y\":%.3g}",
            first ? "" : ",", slot, MEM32(r + F_CHARACTER), is_cpu(slot), MEM32(r + F_STATE),
            (double)f32(r + F_POS_X), (double)f32(r + F_POS_Y), (double)f32(r + F_POS_Z),
            (double)f32(r + F_FACING), (double)f32(r + F_HEALTH), (double)f32(r + F_HEALTH_MAX),
            MEM32(r + F_HELD), MEM32(r + F_PRESSED),
            (double)f32(r + F_STICK_X), (double)f32(r + F_STICK_Y));
        if (s_dump_pad) {
            /* Calibration only: the raw pad-table entry the fighter reads. */
            int i;
            s_len--;                                   /* reopen the object */
            put(",\"pad\":\"");
            for (i = 0; i < 8; i++)
                put("%08x", MEM32(0x003B8F48u + (uint32_t)slot * 0x20u + 4u * (uint32_t)i));
            put("\"}");
        }
        first = 0;
    }
    put("]");
}

static void put_slot_list(const char *name, uint32_t list)
{
    int i, first = 1;
    put(",\"%s\":[", name);
    /* Up to four slot indices ended by -1, on the guest stack or in guest data.
     * Anything outside guest RAM is not followed. */
    if (list >= 0x10000u && list < 0x04000000u - 16u) {
        int n = (int)(g_ew_slots > 4u ? g_ew_slots : SLOTS);       /* 8-way fights: up to 8 (eightway.h) */
        for (i = 0; i < n; i++) {
            uint32_t value = MEM32(list + 4u * (uint32_t)i);
            if (value >= (uint32_t)n) break;
            put("%s%u", first ? "" : ",", value);
            first = 0;
        }
    }
    put("]");
}


/* RECOMP_TEST_DRAWS=1: count every draw from a random generator by generator and
 * calling site, and report the counts at a few points of a match. Two runs whose
 * counts differ at the same point drew a different number of values on the way
 * there, which is how host-timed code (menus, loading) leaks into a fight.
 * The last line of a report has the generators' states, the game's own count of
 * screen updates (0x340538) and the count of background-crowd updates.
 * Generator 1 is the C runtime's rand, 2 the match generator; anything else is the
 * address of an object-form generator. */
#define DRAW_MAX 256
static struct { uint32_t generator, caller; LONG count; } s_draws[DRAW_MAX];
static LONG s_draw_used;
static SRWLOCK s_draw_lock = SRWLOCK_INIT;
static int s_draws_on = -1;
static LONG s_crowd_updates;         /* calls of the background crowd's update */

void defjam_test_draw(uint32_t generator, uint32_t caller)
{
    LONG i;
    if (s_draws_on < 0) s_draws_on = defjam_test_observations_enabled() && getenv("RECOMP_TEST_DRAWS") != NULL;
    if (!s_draws_on) return;
    AcquireSRWLockExclusive(&s_draw_lock);
    for (i = 0; i < s_draw_used; i++)
        if (s_draws[i].generator == generator && s_draws[i].caller == caller) break;
    if (i == s_draw_used && s_draw_used < DRAW_MAX) {
        s_draws[i].generator = generator;
        s_draws[i].caller = caller;
        s_draws[i].count = 0;
        s_draw_used++;
    }
    if (i < DRAW_MAX) s_draws[i].count++;
    ReleaseSRWLockExclusive(&s_draw_lock);
}

static void draws_report(const char *when)
{
    LONG i;
    if (s_draws_on <= 0) return;
    for (i = 0; i < s_draw_used; i++) {
        begin_line("TEST-DRAWS", when);
        put(",\"generator\":%u,\"caller\":%u,\"count\":%ld", s_draws[i].generator, s_draws[i].caller, s_draws[i].count);
        end_line();
    }
    begin_line("TEST-DRAWS", when);
    put(",\"utility_state\":%u,\"logic_state\":%u,\"match_state\":%u,\"screen_updates\":%u,\"crowd_updates\":%ld",
        MEM32(0x39C160), MEM32(0x37705C), MEM32(0x3C1404), MEM32(0x340538), s_crowd_updates);
    end_line();
}

/* sub_000DB870: the background crowd's animation update. Counted for the draw
 * report: it is called once a screen update, and one call more or fewer while the
 * match loads is enough to put the crowd in a different pose for the whole fight
 * (docs/research/crowd-nondeterminism.md). */
void defjam_test_crowd_update(void)
{
    if (s_draws_on > 0) InterlockedIncrement(&s_crowd_updates);
}

/* sub_001A4D90: the match is being set up. The records are filled by this call,
 * so the match_start event waits for the first step after it. */
void defjam_test_match_start(void)
{
    if (!defjam_test_observations_enabled()) return;
    InterlockedIncrement(&s_match);
    draws_report("setup");
    s_dump_pad = getenv("RECOMP_TEST_PAD_DUMP") != NULL;
    s_step = 0;
    s_in_match = 1;
    s_setup_due = 1;
    s_over_reported = 0;
    if (defjam_test_bot_enabled()) defjam_test_bot_match_start();
    memset(s_moved, 0, sizeof(s_moved));
    memset(s_holding, 0, sizeof(s_holding));
    memset(s_press_step, 0, sizeof(s_press_step));
    memset(s_press_bits, 0, sizeof(s_press_bits));
}

/* sub_001BC690(seed, increment): the match's random number generator is seeded. */
void defjam_test_rng(uint32_t stack)
{
    const char *want;
    uint32_t seed, increment;
    int forced = 0;
    if (!defjam_test_observations_enabled()) return;
    seed = MEM32(stack + 4);
    increment = MEM32(stack + 8);
    want = getenv("RECOMP_TEST_RNG_SEED");
    if (want && *want) {
        seed = (uint32_t)strtoul(want, NULL, 0);
        MEM32(stack + 4) = seed;        /* the one deliberate write; see the header */
        forced = 1;
    }
    if (!budget()) return;
    begin_line("TEST-EVENT", "rng");
    put(",\"seed\":%u,\"increment\":%u,\"forced\":%s", seed, increment, forced ? "true" : "false");
    end_line();
}

/* RECOMP_TEST_ISOLATE_CROWD=1 (see the header). The seed the pinned generators start from is the
 * run's RECOMP_TEST_RNG_SEED, or a constant when there is none. */
static int isolating(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RECOMP_TEST_ISOLATE_CROWD"); on = e && *e == '1'; }
    return on && defjam_test_observations_enabled();
}

static uint32_t isolation_seed(void)
{
    const char *e = getenv("RECOMP_TEST_RNG_SEED");
    return (e && *e) ? (uint32_t)strtoul(e, NULL, 0) : 0x00D19DEFu;
}

/* Fighters against spectators. sub_001B8760 walks the spectator slot table (count at 0x3494E0, entries of 0x34
 * bytes from the pointer at 0x3494E4) once per fighter per step and sets bit 0x12 of the flags byte at
 * 0x3B8F20 for a fighter that is close enough to one. The slots' positions come from the spectators'
 * animations, which advance with the host's timing, so the same fight meets them at different steps in
 * different runs and the flag then changes what the CPU fighter plans (the first field to differ was
 * always the CPU fighter's brain, then its position). An isolated run therefore shows the loop an empty
 * table. The count is cleared before every step and the game puts it back with the table. */
#define SPECTATOR_COUNT 0x003494E0u

/* sub_00087700: one simulation step of a live fight is about to run. */
/* ---- Save states for the rollback groundwork (tests; src/hooks/test_control.c) ----------------
 *
 * The fight's state is the game's heap (one 42 MiB block MmAllocateContiguousMemoryEx gave it in the
 * 0x80000000 window) plus the XBE's .data/.bss, less what other threads own: their stacks and TLS,
 * the driver sections, the audio refill, mailbox and loader clusters inside .data and the game's
 * D3D wrapper caches (docs/research/rollback-state.md). A save copies the kept ranges at the start
 * of a step, on the game thread; a load copies them back there and rewinds the step counter. Each
 * step's fingerprint (the fighter records, the match globals and the generators) is kept so a
 * replay can be compared with the first pass. */
typedef struct { uint32_t lo, hi; } Range;
static Range k_keep[] = {                   /* saved and restored (the heap's entry: build_segments) */
    { 0x002D54E0u, 0x002EB5ACu },           /* .data, up to the mailbox thread's block */
    { 0x002EBF1Cu, 0x003A9324u },           /* .data/.bss with the small-block free lists at 0x3A4B60.. */
    { 0x003A9684u, 0x003B8070u },           /* past the music refiller, up to the mailbox block */
    { 0x003B83BCu, 0x003C92C8u },           /* the fight's globals, fighter records, pool table */
    { 0x80003000u, 0x82A0D000u },           /* the game's heap */
};
#define KEEP_COUNT (sizeof(k_keep) / sizeof(k_keep[0]))
#define HASH_RING 4096
#define MAX_SKIP 1024
#define MAX_SEGS (KEEP_COUNT + MAX_SKIP + 2)
static uint8_t *s_snap;
static size_t s_snap_size;
static LONG64 s_snap_step = -1;
static volatile LONG s_req_save, s_req_load, s_freeze_ms;
static uint64_t s_hash[HASH_RING];
static LONG64 s_hash_step[HASH_RING];
static Range s_skip[MAX_SKIP];              /* left alone by save and load (other threads' memory) */
static volatile LONG s_skip_count;
static Range s_seg[MAX_SEGS];               /* what the snapshot holds: k_keep less the skips */
static int s_seg_count;

void defjam_test_request_save(void) { InterlockedExchange(&s_req_save, 1); }
void defjam_test_request_load(void) { InterlockedExchange(&s_req_load, 1); }
void defjam_test_request_freeze(unsigned ms) { InterlockedExchange(&s_freeze_ms, (LONG)ms); }
long long defjam_test_snap_step(void) { return s_snap_step; }

int defjam_test_snap_skip(uint32_t addr, uint32_t bytes)
{
    LONG n = s_skip_count;
    if (!bytes) { InterlockedExchange(&s_skip_count, 0); return 0; }
    if (n >= MAX_SKIP) return -1;
    s_skip[n].lo = addr;
    s_skip[n].hi = addr + bytes;
    InterlockedExchange(&s_skip_count, n + 1);
    return n + 1;
}

/* k_keep less the skip ranges and the frame-record queue (the 60 Hz producer thread's, in the heap). */
static void build_segments(void)
{
    Range skip[MAX_SKIP + 1];
    int n = (int)s_skip_count, i, j, k;
    uint32_t queue = MEM32(0x003A017Cu);
    /* the heap block moves with the toolkit's contiguous layout (rollback.c, find_heap) */
    rollback_heap_range(&k_keep[KEEP_COUNT - 1].lo, &k_keep[KEEP_COUNT - 1].hi);
    memcpy(skip, s_skip, (size_t)n * sizeof(Range));
    if (queue >= k_keep[KEEP_COUNT - 1].lo && queue < k_keep[KEEP_COUNT - 1].hi) { skip[n].lo = queue; skip[n].hi = queue + 0x1AA0u; n++; }
    for (i = 1; i < n; i++)                 /* sort by start */
        for (j = i; j > 0 && skip[j].lo < skip[j - 1].lo; j--) { Range t = skip[j]; skip[j] = skip[j - 1]; skip[j - 1] = t; }
    s_seg_count = 0;
    for (k = 0; k < (int)KEEP_COUNT; k++) {
        uint32_t at = k_keep[k].lo;
        for (i = 0; i < n && at < k_keep[k].hi; i++) {
            if (skip[i].hi <= at || skip[i].lo >= k_keep[k].hi) continue;
            if (skip[i].lo > at && s_seg_count < MAX_SEGS) { s_seg[s_seg_count].lo = at; s_seg[s_seg_count].hi = skip[i].lo; s_seg_count++; }
            if (skip[i].hi > at) at = skip[i].hi;
        }
        if (at < k_keep[k].hi && s_seg_count < MAX_SEGS) { s_seg[s_seg_count].lo = at; s_seg[s_seg_count].hi = k_keep[k].hi; s_seg_count++; }
    }
}

/* The fingerprint as it was at the start of `step` (0 if not recorded). */
unsigned long long defjam_test_step_hash(long long step)
{
    int k = (int)(step % HASH_RING);
    return step >= 0 && s_hash_step[k] == step ? s_hash[k] : 0;
}

static uint64_t hash_range(uint64_t h, uint32_t lo, uint32_t hi)
{
    const uint32_t *w = (const uint32_t *)XBOX_PTR(lo);
    size_t n = (hi - lo) / 4, k;
    for (k = 0; k < n; k++) h = (h ^ w[k]) * 0x100000001B3ull;
    return h;
}

/* Sim-owned words only: the four fighter records, the match globals 0x3B8F28..0x3B9074, the match
 * generator 0x3C1404 and the four AI generators 0x3BFC70 + 0x88 * n. */
static uint64_t fingerprint(void)
{
    uint64_t h = 0x9E3779B97F4A7C15ull;
    static int no_sticks = -1;      /* RECOMP_ROLLBACK_SOAK_STICK (netplay.c): all of it but the raw sticks themselves */
    if (no_sticks < 0) no_sticks = getenv("RECOMP_ROLLBACK_SOAK_STICK") != NULL;
    if (no_sticks) {
        uint32_t i, at = ACTORS;
        for (i = 0; i < SLOTS; i++) {
            h = hash_range(h, at, ACTORS + i * STRIDE + F_STICK_X);
            at = ACTORS + i * STRIDE + F_STICK_X + 16u;
        }
        h = hash_range(h, at, ACTORS + SLOTS * STRIDE);
        h = hash_range(h, 0x003B8F28u, 0x003B8F48u);
        for (i = 0; i < 4u; i++) {
            h = hash_range(h, 0x003B8F48u + i * 0x20u, 0x003B8F50u + i * 0x20u);
            h = hash_range(h, 0x003B8F60u + i * 0x20u, 0x003B8F68u + i * 0x20u);
        }
        h = hash_range(h, 0x003B8FC8u, 0x003B9074u);
        h = hash_range(h, G_RNG_STATE, G_RNG_STATE + 8);
        return hash_range(h, 0x003BFC70u, 0x003BFC70u + 4 * 0x88u);
    }
    h = hash_range(h, ACTORS, ACTORS + SLOTS * STRIDE);
    h = hash_range(h, 0x003B8F28u, 0x003B9074u);
    h = hash_range(h, G_RNG_STATE, G_RNG_STATE + 8);
    h = hash_range(h, 0x003BFC70u, 0x003BFC70u + 4 * 0x88u);
    if (g_ew_slots > 4u) {          /* 8-way: fighters 5.. and the slots 4..7 parts of the per-fighter tables */
        h = hash_range(h, ACTORS + SLOTS * STRIDE, ACTORS + EW_AI_COPY_OFF + 4u * EW_AI_BYTES);
        h = hash_range(h, ACTORS + EW_T_PADS, ACTORS + EW_T_S3C81F8 + 4u * 0x118u);
    }
    return h;
}

static void snapshot_point(void)
{
    size_t at;
    int k;
    LONG freeze = InterlockedExchange(&s_freeze_ms, 0);
    if (freeze > 0) {                        /* tests: hold the game thread so a memdiff sees only the others */
        fprintf(stderr, "[SNAP] holding the game thread for %ld ms at step %lld\n", (long)freeze, (long long)s_step);
        fflush(stderr);
        Sleep((DWORD)freeze);
    }
    if (InterlockedExchange(&s_req_load, 0) && s_snap) {
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        for (k = 0, at = 0; k < s_seg_count; at += s_seg[k].hi - s_seg[k].lo, k++)
            memcpy((void *)XBOX_PTR(s_seg[k].lo), s_snap + at, s_seg[k].hi - s_seg[k].lo);
        QueryPerformanceCounter(&t1);
        s_step = s_snap_step;
        fprintf(stderr, "[SNAP] loaded the state of step %lld (%.2f ms)\n", (long long)s_snap_step,
                (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);
        fflush(stderr);
    }
    if (InterlockedExchange(&s_req_save, 0)) {
        size_t need = 0;
        build_segments();
        for (k = 0; k < s_seg_count; k++) need += s_seg[k].hi - s_seg[k].lo;
        if (need > s_snap_size) { free(s_snap); s_snap = (uint8_t *)malloc(need); s_snap_size = s_snap ? need : 0; }
        if (s_snap) {
            LARGE_INTEGER f, t0, t1;
            QueryPerformanceFrequency(&f);
            QueryPerformanceCounter(&t0);
            for (k = 0, at = 0; k < s_seg_count; at += s_seg[k].hi - s_seg[k].lo, k++)
                memcpy(s_snap + at, (const void *)XBOX_PTR(s_seg[k].lo), s_seg[k].hi - s_seg[k].lo);
            QueryPerformanceCounter(&t1);
            s_snap_step = s_step;
            fprintf(stderr, "[SNAP] saved the state of step %lld (%zu KB in %d pieces, %.2f ms)\n", (long long)s_step,
                    need / 1024, s_seg_count, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);
            fflush(stderr);
        }
    }
    {
        int i = (int)(s_step % HASH_RING);
        s_hash[i] = fingerprint();
        s_hash_step[i] = s_step;
    }
}

/* ---- Knockout at a fight step (RECOMP_TEST_KO_STEP=<step>[,<winner slot>|alt]) -------------
 *
 * Tests that only need matches to end (stability, several matches in a row, rollback) ask for
 * the knockout at a fixed step instead of waiting for scripted presses to land a finisher. In
 * this game zero health is not a knockout: a hit with the finishing flag (+0xF68 of the
 * attacker) on a fighter under 10 % health (+0x927 bit 0x10) passes a chance roll in
 * sub_001C5FC0, which marks the knockout's animation in +0x943 and puts the loser in state
 * 0x18 through sub_001B5420. That state's handler (sub_001B39F0) plays the fall and sets the
 * defeat flag +0x932 bit 1; the match's win check (sub_001A7140) then records the decisive
 * result 0x21 and the game runs its own slow motion, results and summary.
 *
 * This does the last part the game's way: from the given step of the fight on (phase 1), every
 * fighter but the winner gets zero health and the knockout state through the same routine, as
 * soon as both are standing free (state 1, so no grapple or throw holds the loser); after
 * KO_GRACE steps it does not wait for that any more. The winner is slot 0 unless named, and
 * "alt" alternates it per match (slot 0 wins the first, 1 the second, ...). In a Team match the
 * winner's partner stands too, and "alt" alternates the sides (slot 0, then slot 2). "humans" knocks
 * out the human fighters only and leaves the CPU fighters standing (build 67: the fight then ends by
 * netplay.c's rule for a fight of CPU fighters only).
 *
 * Lockstep and rollback: it runs at the start of a step (sub_00087700), before the step's
 * checksum, and depends only on the step number, the match ordinal and the fighters' records,
 * all the same on every PC of a room. It keeps no state of its own: a fighter already knocked
 * out (state 0x18 or the defeat flag) is left alone, so a step run again after a rollback does
 * exactly what its first run did. Tests only. */
extern void sub_001B5420(void);     /* (record, state): the state set and restarted */
extern int netplay_fights_skipped(void);    /* netplay.c: a late spectator counts the fights as the players */
#define F_HEALTH_RATIO 0x35Cu
#define F_DEFEAT      0x932u
#define F_KO_ANIM     0x943u
#define STATE_KO      0x18u
#define KO_GRACE      180           /* steps it waits at most for a free stance */

static void call_set_state(uint32_t rec, uint32_t state)
{
    uint32_t eax_ = g_eax, ecx_ = g_ecx, edx_ = g_edx, ebx_ = g_ebx, esi_ = g_esi, edi_ = g_edi,
             ebp_ = g_ebp, sp = g_esp;
    double fp[8];
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    memcpy(fp, g_fp_stack, sizeof(fp));
    g_esp = (sp - 0x80u) & ~3u;         /* below the hook's frame */
    PUSH32(g_esp, state);
    PUSH32(g_esp, rec);
    PUSH32(g_esp, 0u);                  /* a return address the lifted ret only pops */
    sub_001B5420();
    g_eax = eax_; g_ecx = ecx_; g_edx = edx_; g_ebx = ebx_; g_esi = esi_; g_edi = edi_; g_ebp = ebp_;
    g_esp = sp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
}

static int ko_free(uint32_t state) { return state == 1u; }      /* standing or walking */

/* the fighters the knockout looks at: 4, or as many as the 8-way test build walks (eightway.h) */
static int ko_slots(void) { return (int)(g_ew_slots > 4u ? g_ew_slots : SLOTS); }
static int ko_side(int slot) { return g_ew_slots > 4u ? (MEM8(record(slot) + 0x937u) & 4u) != 0 : slot / 2; }

static void ko_step(void)
{
    static int parsed;
    static LONG64 at;
    static int winner_arg;              /* >= 0 a slot, -1 alternate, -2 the CPU fighters stand */
    int slot, winner, losers = 0, ready = 1, team;
    if (!parsed) {
        const char *v = getenv("RECOMP_TEST_KO_STEP");
        parsed = 1;
        at = v ? strtoll(v, NULL, 10) : 0;
        winner_arg = 0;
        if (v && strchr(v, ',')) {
            const char *w = strchr(v, ',') + 1;
            winner_arg = !strncmp(w, "alt", 3) ? -1 : !strncmp(w, "humans", 6) ? -2 : atoi(w);
        }
        if (at > 0)
            fprintf(stderr, "[TEST-KO] knockout from fight step %lld, winner %s%d\n", (long long)at,
                    winner_arg == -2 ? "the CPU fighters, from slot " : winner_arg < 0 ? "alternating from slot " : "slot ",
                    winner_arg < 0 ? 0 : winner_arg);
    }
    if (at <= 0 || s_step < at || MEM32(G_PHASE) != 1u) return;
    if (winner_arg == -2) {     /* the human fighters out, each once it stands free; the CPU fighters stand */
        for (slot = 0; slot < ko_slots(); slot++) {
            uint32_t r = record(slot);
            if (!active(slot) || is_cpu(slot)) continue;
            if (MEM32(r + F_STATE) == STATE_KO || (MEM16(r + F_DEFEAT) & 0x201u)) continue;     /* 0x200: out */
            if (!ko_free(MEM32(r + F_STATE)) && s_step < at + KO_GRACE) continue;
            MEMF(r + F_HEALTH) = 0.0f;
            MEMF(r + F_HEALTH_RATIO) = 0.0f;
            MEM8(r + F_KO_ANIM) = 1;
            call_set_state(r, STATE_KO);
            fprintf(stderr, "[TEST-KO] match %ld step %lld: slot %d (human) knocked out\n", (long)s_match,
                    (long long)s_step, slot);
        }
        return;
    }
    /* Team (the mode mask 0x3B907E is 2): the side of the winner stands, the other side (slots 0 and 1
     * against 2 and 3) is knocked out, and "alt" alternates the sides (slot 0's, then slot 2's) */
    team = MEM8(0x003B907Eu) == 2u;
    winner = winner_arg >= 0 ? winner_arg : (int)((s_match - 1 + netplay_fights_skipped()) % 2) * (team ? 2 : 1);
    {   /* Team Tower Online tests: RECOMP_TEST_TOWERS_ONLINE_LOSE=<floor>: the CPUs' side wins that floor (every copy of
         * the room has the same setting, so the lockstep stays equal) */
        TowersOnlineFloor tf;
        const char *lf = getenv("RECOMP_TEST_TOWERS_ONLINE_LOSE");
        towers_online_view(&tf);
        if (team && tf.on && lf && *lf && atoi(lf) == tf.floor) winner = 2;
    }
    if (winner < 0 || winner >= ko_slots() || !active(winner)) return;
    for (slot = 0; slot < ko_slots(); slot++) {
        uint32_t r = record(slot);
        if (!active(slot) || slot == winner || (team && ko_side(slot) == ko_side(winner))) continue;
        if (MEM32(r + F_STATE) == STATE_KO || (MEM16(r + F_DEFEAT) & 1u)) continue;
        losers |= 1 << slot;
        if (!ko_free(MEM32(r + F_STATE))) ready = 0;
    }
    if (!losers) return;
    if (!ko_free(MEM32(record(winner) + F_STATE))) ready = 0;
    if (!ready && s_step < at + KO_GRACE) return;
    for (slot = 0; slot < ko_slots(); slot++) {
        uint32_t r = record(slot);
        if (!(losers & (1 << slot))) continue;
        MEMF(r + F_HEALTH) = 0.0f;
        MEMF(r + F_HEALTH_RATIO) = 0.0f;
        MEM8(r + F_KO_ANIM) = 1;        /* the plain knockout fall (sub_001C5FC0's default) */
        call_set_state(r, STATE_KO);
        fprintf(stderr, "[TEST-KO] match %ld step %lld: slot %d knocked out (winner slot %d%s)\n", (long)s_match,
                (long long)s_step, slot, winner, ready ? "" : ", not waiting any longer for a free stance");
    }
}

/* RECOMP_TEST_TIME_UP_STEP=<step> (tests only): at that fight step the game's own time limit is on (5 minutes, the
 * selector's 1) and its clock a second before it, so the fight ends by the time-up judge (sub_001A6E40, codes 0x41 and
 * 0x45: the most points, or a draw). The same step on every PC of a room, so the lockstep stays equal. */
static void time_up_step(void)
{
    static LONG64 at = -1;
    if (at < 0) at = getenv("RECOMP_TEST_TIME_UP_STEP") ? strtoll(getenv("RECOMP_TEST_TIME_UP_STEP"), NULL, 10) : 0;
    if (at <= 0 || s_step != at || MEM32(G_PHASE) != 1u) return;
    fprintf(stderr, "[TEST-TIME] the fight's own limit was %u (0: none)\n", MEM32(0x003B9080u));
    MEM32(0x003B9080u) = 1u;
    MEMF(0x003B903Cu) = 299.0f / MEMF(0x0028C798u);
    fprintf(stderr, "[TEST-TIME] match %ld step %lld: a second before the time limit\n", (long)s_match, (long long)s_step);
}

/* RECOMP_TEST_WINDOW_STEP=<step>[,<winner slot>] (tests only): from that fight step, the window finish
 * of Crow's Office as the game makes it when a thrown fighter hits the window (sub_001DA400, match type
 * 0x11): the loser's defeat word gets 0x20, 0x3B9058 bit 0x40, the decision (sub_001A7140, result code
 * 0x201) and the match-over flag 0x3B9054 bit 8 at once, without the decided phases 2 and 3. Any venue;
 * the same step on every PC of a room, so the lockstep stays equal. The winner defaults to slot 0. Armed by
 * defjam_test_step and made by defjam_test_window_apply, which netplay.c's step_body calls after the
 * online step: inside the step, as the real throw is, so the online step's own reading at its top does
 * not see it before the step's body runs. */
extern void sub_001A7140(void);     /* the decision: records the result, writes the winner slot */
static int s_window_loser = -1, s_window_winner;
static void window_step(void)
{
    static int parsed, winner;
    static LONG64 at;
    int slot, loser = -1;
    if (!parsed) {
        const char *v = getenv("RECOMP_TEST_WINDOW_STEP");
        parsed = 1;
        at = v ? strtoll(v, NULL, 10) : 0;
        winner = v && strchr(v, ',') ? atoi(strchr(v, ',') + 1) : 0;
        if (at > 0) fprintf(stderr, "[TEST-WINDOW] window finish from fight step %lld, winner slot %d\n", (long long)at, winner);
    }
    if (at <= 0 || s_step < at || MEM32(G_PHASE) != 1u || (MEM32(0x003B9054u) & 8u)) return;
    if (winner < 0 || winner >= SLOTS || !active(winner)) return;
    for (slot = 0; slot < SLOTS; slot++)
        if (active(slot) && slot != winner) { loser = slot; break; }
    if (loser < 0) return;
    s_window_loser = loser;
    s_window_winner = winner;
}

void defjam_test_window_apply(void)
{
    int loser = s_window_loser, winner = s_window_winner;
    s_window_loser = -1;
    if (loser < 0 || MEM32(G_PHASE) != 1u || (MEM32(0x003B9054u) & 8u)) return;
    {
        uint32_t eax_ = g_eax, ecx_ = g_ecx, edx_ = g_edx, ebx_ = g_ebx, esi_ = g_esi, edi_ = g_edi,
                 ebp_ = g_ebp, sp = g_esp;
        double fp[8];
        int fp_top = g_fp_top;
        uint16_t fp_cw = g_fp_control_word;
        memcpy(fp, g_fp_stack, sizeof(fp));
        MEM8(record(loser) + F_DEFEAT) |= 0x20u;
        MEM32(0x003B9058u) |= 0x40u;
        g_esp = (sp - 0x80u) & ~3u;
        PUSH32(g_esp, 0u);              /* a return address the lifted ret only pops */
        sub_001A7140();
        MEM32(0x003B9054u) |= 8u;
        g_eax = eax_; g_ecx = ecx_; g_edx = edx_; g_ebx = ebx_; g_esi = esi_; g_edi = edi_; g_ebp = ebp_;
        g_esp = sp;
        memcpy(g_fp_stack, fp, sizeof(fp));
        g_fp_top = fp_top;
        g_fp_control_word = fp_cw;
    }
    fprintf(stderr, "[TEST-WINDOW] match %ld step %lld: slot %d out of the window (winner slot %d), result count %u code %04X\n",
            (long)s_match, (long long)s_step, loser, winner, MEM32(0x003BE624u),
            MEM32(0x003BE624u) ? MEM16(0x003BE130u + (MEM32(0x003BE624u) - 1u) * 0x10u + 0xEu) : 0u);
}

/* RECOMP_TEST_STEP_HASH=<file>: one line per fight step, "match step net wide", for the cross-platform
 * determinism check (tests/crossplatform/compare_step_hashes.py). `net` is the state the lockstep compares
 * (netplay.c fighter_hash: action, position, facing and health of every fighter, the CPU fighters' four
 * generators, the shared generator, the step scale and the match generator); `wide` adds every byte of the
 * four fighter records, addresses in the heap aside. Both are FNV-1a 32 over the raw words, so a one-ulp difference shows. Tests only. */
static FILE *s_hash_file;
void (*fight_check_watch)(long long step, unsigned phase, int hashed);      /* fight_check.h */
static int s_hash_on = -1;
static uint32_t fnv_words(uint32_t h, uint32_t base, uint32_t bytes)
{
    uint32_t a;
    for (a = 0; a < bytes; a += 4) h = (h ^ MEM32(base + a)) * 16777619u;
    return h;
}
/* A fighter record holds a few addresses in the game's heap (+0x488, +0xAC0), and the heap is laid out by the size of the
 * host's pages and the order its threads load in: that there is one counts, which one does not. */
static uint32_t fnv_record(uint32_t h, uint32_t base)
{
    uint32_t a, v;
    for (a = 0; a < STRIDE; a += 4) {
        v = MEM32(base + a);
        h = (h ^ (v >= 0x80003000u && v < 0x84000000u ? 0x80003000u : v)) * 16777619u;
    }
    return h;
}
static void step_hash(void)
{
    static const uint32_t fields[6] = { 0x30, 0x44, 0x48, 0x4C, 0x54, 0x350 };
    uint32_t net = 2166136261u, wide = 2166136261u;
    int slot, i;
    if (s_hash_on < 0) {
        const char *path = getenv("RECOMP_TEST_STEP_HASH");
        s_hash_file = path && *path ? fopen(path, fight_check_watch ? "a" : "w") : NULL;     /* its file has a head already */
        s_hash_on = s_hash_file != NULL;
    }
    if (!s_hash_on) return;
    for (slot = 0; slot < SLOTS; slot++) {
        if (!active(slot)) continue;
        for (i = 0; i < 6; i++) net = (net ^ MEM32(record(slot) + fields[i])) * 16777619u;
        wide = fnv_record(wide, record(slot));
    }
    net = fnv_words(net, 0x003BFC70u, 4u * 0x88u);      /* AI_GENS */
    net = fnv_words(net, 0x0039C0E0u, 0x88u);           /* SHARED_GEN */
    net = (net ^ MEM32(0x00349764u)) * 16777619u;       /* TIME_SCALE */
    net = fnv_words(net, 0x003C1400u, 0x88u);           /* MATCH_GEN */
    wide = (wide ^ net) * 16777619u;
    fprintf(s_hash_file, "%ld %lld %08x %08x\n", (long)s_match, (long long)s_step, net, wide);
    if ((s_step & 63) == 0 || fight_check_watch) fflush(s_hash_file);
    if (fight_check_watch) fight_check_watch((long long)s_step, MEM32(G_PHASE), 1);
}

void defjam_test_step(void)
{
    input_latency_step();
    int slot;
    if (!defjam_test_observations_enabled() || !s_in_match) return;
    snapshot_point();
    s_step++;
    if (fight_check_watch) fight_check_watch((long long)s_step, MEM32(G_PHASE), 0);
    step_hash();
    {
        extern void defjam_camera_watch(long long step);
        defjam_camera_watch((long long)s_step);
    }
    {   /* RECOMP_TEST_FAST_KO=<percent>: every fighter fights with that share of its health, so a
         * test match is decided in seconds. Set on the step the fight begins (phase 1; the intro
         * fills the bars before that), which is the same step on every PC of an online room, so the
         * lockstep stays equal. Tests only. */
        static int pct = -1;
        if (pct < 0) pct = getenv("RECOMP_TEST_FAST_KO") ? atoi(getenv("RECOMP_TEST_FAST_KO")) : 0;
        /* from step 120 (after the intro) on, every step of the fight: an online start can come
         * later than step 120, and the bars refill (two-copy rematch tests, 2026-10-24) */
        if (pct > 0 && pct < 100 && s_step >= 120 && MEM32(G_PHASE) == 1)
            for (slot = 0; slot < ko_slots(); slot++)
                if (active(slot)) {
                    float cap = MEMF(record(slot) + F_HEALTH_MAX) * (float)pct / 100.0f;
                    if (MEMF(record(slot) + F_HEALTH) > cap) MEMF(record(slot) + F_HEALTH) = cap;
                }
    }
    ko_step();
    window_step();
    time_up_step();
    if (isolating()) {
        MEM32(SPECTATOR_COUNT) = 0;
        /* The general-purpose generator (G_RNG_UTIL) is also drawn by effects that run once per presented
         * frame, and a host presents a different number of frames between two steps in different runs, so
         * its state at a step differs. In two pinned runs that were otherwise the same it was the one word
         * that differed (the last sample, step 1,771). Whether the fight draws from it was not shown; this
         * removes the question. */
        MEM32(G_RNG_UTIL) = (uint32_t)s_step * 2654435761u + 12345u;
    }
    if (s_step == 1 || s_step == 300 || s_step == 900) draws_report(s_step == 1 ? "step1" : s_step == 300 ? "step300" : "step900");

    if (s_setup_due) {
        s_setup_due = 0;
        if (budget()) {
            begin_line("TEST-EVENT", "match_start");
            put(",\"match_type\":%u", MEM32(G_MATCH_TYPE));
            put_fighters();
            end_line();
        }
    }

    for (slot = 0; slot < SLOTS; slot++) {
        uint32_t r = record(slot), pressed, held;
        if (!active(slot) || is_cpu(slot)) continue;
        /* A human fighter's action press, remembered so a hit it lands can be
         * tied to an input rather than to whatever else was going on. */
        pressed = MEM32(r + F_PRESSED) & ACTION_BITS;
        if (pressed) {
            s_press_step[slot] = s_step;
            s_press_bits[slot] = pressed;
        }
        /* Movement is distance covered during one unbroken hold of a direction,
         * measured from where the hold began. Distance from the spawn point
         * would also count the walk-in before the fight and being thrown. */
        held = MEM32(r + F_HELD);
        if (!(held & DIRECTION_BITS) || MEM32(G_PHASE) != 1u) {
            s_holding[slot] = 0;
        } else if (!s_holding[slot]) {
            s_holding[slot] = 1;
            s_path[slot] = 0.0f;
            s_hold_x[slot] = f32(r + F_POS_X);
            s_hold_z[slot] = f32(r + F_POS_Z);
        } else if (!s_moved[slot]) {
            float dx = f32(r + F_POS_X) - s_hold_x[slot], dz = f32(r + F_POS_Z) - s_hold_z[slot];
            float delta = (float)sqrt((double)(dx * dx + dz * dz));
            s_hold_x[slot] = f32(r + F_POS_X);
            s_hold_z[slot] = f32(r + F_POS_Z);
            /* Walking covers a fraction of a unit per step. A larger jump is the
             * game placing the fighter (the walk-in ending, a throw): not counted. */
            if (delta <= MOVE_STEP_MAX)
                s_path[slot] += delta;
            if (s_path[slot] > MOVE_DISTANCE && budget()) {
                s_moved[slot] = 1;
                begin_line("TEST-EVENT", "movement");
                put(",\"slot\":%d,\"distance\":%.4g,\"held\":%u,\"stick_x\":%.3g,\"stick_y\":%.3g",
                    slot, (double)s_path[slot], held,
                    (double)f32(r + F_STICK_X), (double)f32(r + F_STICK_Y));
                end_line();
            }
        }
    }

    /* Phase 2 or 3 is the game's own "decided". Bit 0x08 of the flag word, which
     * a reading of the code suggested, stayed clear through a knockout in a live
     * One on One (flags went 0x2 -> 0x6: bit 0x04 is the end-of-fight slow motion). */
    if (!s_over_reported && MEM32(G_PHASE) >= 2u && MEM32(G_PHASE) <= 3u) {
        s_over_reported = 1;
        if (budget()) {
            begin_line("TEST-EVENT", "match_over");
            put(",\"winner_slot\":%u,\"phase\":%u,\"clock\":[%u,%u]",
                MEM32(G_WINNER), MEM32(G_PHASE), MEM32(G_CLOCK_MIN), MEM32(G_CLOCK_SEC));
            put_fighters();
            end_line();
        }
    }

    if (s_step % (s_dump_pad ? 6 : STATE_PERIOD) == 1 && budget()) {
        begin_line("TEST-STATE", "sample");
        put(",\"flags\":%u,\"phase\":%u,\"clock\":[%u,%u],\"time_scale\":%.4g,\"rng\":%u,\"rng_util\":%u",
            MEM32(G_FLAGS), MEM32(G_PHASE), MEM32(G_CLOCK_MIN), MEM32(G_CLOCK_SEC), (double)f32(G_TIME_SCALE),
            MEM32(G_RNG_STATE), MEM32(G_RNG_UTIL));
        put_fighters();
        end_line();
    }
}

/* Called from the hit-resolution hook (sub_001A5DD0) with validated slots. */
void defjam_test_attack(int attacker, int defender)
{
    if (!s_in_match || attacker < 0 || defender < 0 || is_cpu(attacker)) return;
    if (!s_press_step[attacker] || !budget()) return;
    begin_line("TEST-EVENT", "attack");
    put(",\"slot\":%d,\"target_slot\":%d,\"pressed\":%u,\"steps_since_press\":%lld",
        attacker, defender, s_press_bits[attacker], (long long)(s_step - s_press_step[attacker]));
    end_line();
}

/* Called from the health-notify hook with a validated record and its values. */
void defjam_test_damage(int defender, float before, float after)
{
    if (!s_in_match || defender < 0 || !(after < before) || !budget()) return;
    begin_line("TEST-EVENT", "damage");
    put(",\"slot\":%d,\"cpu\":%d,\"health_before\":%.6g,\"health_after\":%.6g,\"health_max\":%.6g",
        defender, is_cpu(defender), (double)before, (double)after,
        (double)f32(record(defender) + F_HEALTH_MAX));
    end_line();
}

/* sub_001A6A80(winners, losers, code): the game records a result. */
void defjam_test_result(uint32_t winners, uint32_t losers, uint32_t code)
{
    if (!defjam_test_observations_enabled() || !s_in_match || !budget()) return;
    begin_line("TEST-EVENT", "result");
    put(",\"code\":%u,\"decisive\":%s,\"draw\":%s,\"time_up\":%s", code & 0xFFFFu,
        (code & 1u) ? "true" : "false", (code & 4u) ? "true" : "false", (code & 0x40u) ? "true" : "false");
    put_slot_list("winners", winners);
    put_slot_list("losers", losers);
    put(",\"clock\":[%u,%u]", MEM32(G_CLOCK_MIN), MEM32(G_CLOCK_SEC));
    put_fighters();
    end_line();
}

/* ---- Step-timed input (RECOMP_TEST_INPUT=<file>) ------------------------------
 *
 * Scripted pad input normally arrives through the emulated USB pad on the host's
 * clock, so the same script meets the game at a different simulation step every
 * run and no two fights are alike. With RECOMP_TEST_INPUT the pad-table entry a
 * fighter is about to read is replaced, for the whole match, by what the file
 * says for the current fight step. That is a write to guest memory, and it is
 * the point: the fight's input becomes a function of the step alone.
 *
 * File: one interval per line, `<slot> <first step> <last step> <hex buttons>`,
 * steps counted from the match start, `#` starts a comment. Buttons are the bits
 * of the pad-table word (0x1 0x2 0x4 0x8 directions with 0x8 = right; 0x10 0x20
 * 0x40 0x80 the four face buttons). A slot with no interval at a step gets 0.
 * Only slots named in the file are touched. The table is at PAD_TABLE, 0x20
 * bytes a slot; only its first word (the buttons) is written, and the right
 * stick (+16, +20; the Blazin' moves) when a line adds `<x> <y>` (-1..1).
 */
#define PAD_TABLE     0x003B8F48u
#define INPUT_MAX     16384
#define INPUT_SLOTS   8               /* 4..7: 8-way fights, human slots (eightway.h) */

typedef struct { int slot; LONG64 first, last; uint32_t buttons; int stick; float rx, ry; } InputSpan;
static InputSpan s_input[INPUT_MAX];
static int s_input_count = -1;      /* -1: not loaded */
static int s_input_slots;           /* bit n: slot n is scripted */
static int s_input_sticks;          /* a line moves the right stick: it is written on every step */

static void input_load(void)
{
    const char *path = getenv("RECOMP_TEST_INPUT");
    char line[256];
    FILE *f;
    s_input_count = 0;
    s_input_slots = 0;
    s_input_sticks = 0;
    if (!path || !*path) return;
    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[TEST-EVENT] {\"event\":\"input_error\",\"detail\":\"cannot open the step-input file\"}\n");
        return;
    }
    while (fgets(line, sizeof(line), f) && s_input_count < INPUT_MAX) {
        InputSpan span;
        long long first, last;
        unsigned buttons;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        span.stick = 0;
        span.rx = span.ry = 0.0f;
        switch (sscanf(line, "%d %lld %lld %x %f %f", &span.slot, &first, &last, &buttons, &span.rx, &span.ry)) {
        case 6: span.stick = 1; break;
        case 4: break;
        default: continue;
        }
        if (span.slot < 0 || span.slot >= INPUT_SLOTS || first < 1 || last < first) continue;
        span.first = first;
        span.last = last;
        span.buttons = buttons;
        s_input_sticks |= span.stick;
        s_input[s_input_count++] = span;
        s_input_slots |= 1 << span.slot;
    }
    fclose(f);
    fprintf(stderr, "[TEST-EVENT] {\"event\":\"input_loaded\",\"intervals\":%d,\"slots\":%d}\n",
            s_input_count, s_input_slots);
}

/* Tests (src/hooks/test_control.c): add a step-timed interval live, and read the fight step. */
int defjam_test_input_add(int slot, long long first, long long last, unsigned buttons)
{
    if (s_input_count < 0) input_load();
    if (slot < 0 || slot >= INPUT_SLOTS || first < 1 || last < first || s_input_count >= INPUT_MAX) return 0;
    s_input[s_input_count].slot = slot;
    s_input[s_input_count].first = first;
    s_input[s_input_count].last = last;
    s_input[s_input_count].buttons = buttons;
    s_input[s_input_count].stick = 0;
    s_input_count++;
    s_input_slots |= 1 << slot;
    return 1;
}

void defjam_test_input_clear(void)
{
    s_input_count = 0;
    s_input_slots = 0;
}

/* The fight step: online play (netplay.c), the test controls and the recorder's frame rows (upstream);
 * -1 outside a fight. */
long long defjam_test_current_step(void) { return s_in_match ? (long long)s_step : -1; }
/* Rollback (netplay.c): the step count goes back with a load. */
void defjam_test_set_step(long long step) { if (s_in_match && step >= 0) s_step = step; }

/* sub_001BAA00(record): a fighter is about to read its pad-table entry. */
void defjam_test_input(uint32_t actor)
{
    int slot, i;
    uint32_t buttons = 0;
    float rx = 0.0f, ry = 0.0f;
    int stick = 0;
    input_consumption_fighter(actor);
    defjam_input_latency_actor(actor, 0);
    if (!defjam_test_observations_enabled()) return;
    if (s_input_count < 0) input_load();
    if (!s_in_match) return;
    if (actor < ACTORS || actor >= ACTORS + INPUT_SLOTS * STRIDE || (actor - ACTORS) % STRIDE) return;
    slot = (int)((actor - ACTORS) / STRIDE);
    if (defjam_test_bot_input(actor, slot, s_step)) return;     /* RECOMP_TEST_BOT (test_bot.c) */
    if (!s_input_slots) return;
    if (!(s_input_slots & (1 << slot))) return;
    for (i = 0; i < s_input_count; i++)
        if (s_input[i].slot == slot && s_step >= s_input[i].first && s_step <= s_input[i].last) {
            buttons |= s_input[i].buttons;
            if (s_input[i].stick) { stick = 1; rx = s_input[i].rx; ry = s_input[i].ry; }
        }
    {   /* the deliberate write; see above */
        uint32_t row = slot < 4 ? PAD_TABLE + (uint32_t)slot * 0x20u : eightway_pad_row((uint32_t)slot);
        if (row) {
            MEM32(row) = buttons;
            if (stick || s_input_sticks) {
                MEMF(row + 16u) = rx;
                MEMF(row + 20u) = ry;
            }
        }
    }
}

void defjam_input_latency_actor(uint32_t actor, int after)
{
    uint32_t words[12];
    uint32_t pad;
    int slot, i;
    if (!input_latency_on() || actor < ACTORS || actor >= ACTORS + SLOTS * STRIDE ||
        (actor - ACTORS) % STRIDE) return;
    slot = (int)((actor - ACTORS) / STRIDE);
    pad=MEM32(actor+F_SLOT);
    if (pad>=8) return;
    pad=MEM32(0x003B9098u+pad*4u);
    if (pad>=8) return;
    for (i = 0; i < 8; i++) words[i] = MEM32(PAD_TABLE + pad * 0x20u + (uint32_t)i * 4u);
    words[8] = MEM32(actor + F_HELD);
    words[9] = MEM32(actor + F_PRESSED);
    words[10] = MEM32(actor + F_STATE);
    words[11] = (MEM32(actor + (F_CONTROL & ~3u)) >> (8u * (F_CONTROL & 3u))) & 1u;
    words[11] |= pad << 8;
    input_latency_guest(slot, words, after);
}

/* sub_001AD220(seed): the four per-fighter AI generators (0x3BFC70, 0x88 apart)
 * are seeded, each from this one word, which the game takes from the time-stamp
 * counter at every match start. That is what made two runs of the same fight
 * differ from the first half second (docs/research/fight-determinism.md).
 * RECOMP_TEST_RNG_SEED replaces it, as it does the match generator's seed. */
void defjam_test_ai_seed(uint32_t stack)
{
    const char *want;
    uint32_t seed;
    int forced = 0;
    if (!defjam_test_observations_enabled()) return;
    seed = MEM32(stack + 4);
    want = getenv("RECOMP_TEST_RNG_SEED");
    if (want && *want) {
        seed = (uint32_t)strtoul(want, NULL, 0);
        MEM32(stack + 4) = seed;        /* deliberate, opt-in; see the header */
        forced = 1;
    }
    if (!budget()) return;
    begin_line("TEST-EVENT", "ai_seed");
    put(",\"seed\":%u,\"forced\":%s", seed, forced ? "true" : "false");
    end_line();
}

/* ---- Captures at a fight step (RECOMP_TEST_SHOT_STEPS=600,1200,...) -------------
 *
 * An entry "400-640/2" is every 2nd step from 400 to 640: a row of pictures for a video.
 *
 * The presenting thread asks, once a frame, whether a capture is due. One is due
 * when the fight has reached the next listed step; the step's number names the
 * file. The picture is of the first frame presented at or after that step, which
 * may show the state one or two steps later: the game runs up to four steps a
 * frame. Steps are counted from the match start, so the list restarts with each
 * match. Steps that went by while a picture was written are left out, so a name stays true. */
#define SHOT_MAX 2048
static LONG64 s_shot_steps[SHOT_MAX];
static int s_shot_count = -1, s_shot_next;
static LONG s_shot_match;

long defjam_test_shot_due(void)
{
    LONG64 step = s_step;       /* written by the game thread; a stale read only delays a frame */
    if (!defjam_test_observations_enabled() || !s_in_match) return 0;
    if (s_shot_count < 0) {
        const char *list = getenv("RECOMP_TEST_SHOT_STEPS");
        s_shot_count = 0;
        while (list && *list && s_shot_count < SHOT_MAX) {
            char *end;
            long long value = strtoll(list, &end, 10);
            if (end == list) break;
            long long last = value, every = 1;
            if (*end == '-') last = strtoll(end + 1, &end, 10);
            if (*end == '/') every = strtoll(end + 1, &end, 10);
            for (; value > 0 && every > 0 && value <= last && s_shot_count < SHOT_MAX; value += every)
                s_shot_steps[s_shot_count++] = value;
            list = (*end == ',') ? end + 1 : end;
        }
    }
    if (s_shot_match != s_match) {
        s_shot_match = s_match;
        s_shot_next = 0;
    }
    while (s_shot_next + 1 < s_shot_count && s_shot_steps[s_shot_next + 1] <= step
           && s_shot_steps[s_shot_next + 1] - s_shot_steps[s_shot_next] <= 4)
        s_shot_next++;
    if (s_shot_next < s_shot_count && step >= s_shot_steps[s_shot_next]) {
        long due = (long)s_shot_steps[s_shot_next++];
        if (budget()) {
            begin_line("TEST-EVENT", "capture");
            put(",\"at_step\":%ld", due);
            end_line();
        }
        return due;
    }
    return 0;
}

/* sub_000AA0D0(this = generator, high, low): the routine every generator of this
 * kind is seeded through. Logged; changed only for 0x376FDC in an isolated run (below).
 *
 * Seven seedings were seen before a One on One: one at start-up (0x39C0E0, the
 * general-purpose generator), the four AI generators (0x3BFC70, 0x88 apart;
 * pinned above through their one seed word), and two more in the match set-up
 * (0x375F68 and 0x376FDC, the latter seeded from the time-stamp counter).
 *
 * Replacing the last three as well was tried on 2026-10-06, in the hope of
 * pinning the crowd, which is the one thing that differs between two frames of
 * the same pinned fight. It did not: the crowd still differed with all seven
 * seeds identical, so the crowd is not chosen from these generators' seeds
 * alone. And it changed the game-state stream, so at least one of them feeds the
 * fight even though their time-seeded values had never made two pinned runs
 * differ in thirty seconds. They are therefore left as the game seeds them, unless the run
 * asks to be isolated.
 *
 * On the Steam Deck (#98) two pinned runs part within a minute, and part of the reason is
 * 0x376FDC, which is CLogic+0x2D87C: the match logic's own generator, seeded from the
 * time-stamp counter at the start of every match. An isolated run seeds it from the
 * run's seed (sub_000C8820 below does the same for the second one, at 0x3773A4). The
 * crowd's generator at 0x375F68 stays as it was.
 *
 * Reported as [TEST-SEED], not [TEST-EVENT]: some seedings happen before the
 * match's own events and are not part of the recorded state stream. */
volatile int defjam_test_quiet_seed;

void defjam_test_generator_seed(uint32_t generator, uint32_t stack)
{
    if (defjam_test_quiet_seed || !defjam_test_observations_enabled()) return;
    if (generator == 0x376FDCu && isolating()) {
        MEM32(stack + 4) = isolation_seed() >> 16;                  /* high, as the game splits the counter */
        MEM32(stack + 8) = isolation_seed() & 0xFFFFu;              /* low */
    }
    if (!budget()) return;
    begin_line("TEST-SEED", "generator");
    put(",\"generator\":%u,\"high\":%u,\"low\":%u", generator, MEM32(stack + 4), MEM32(stack + 8));
    end_line();
}

/* sub_000C8820(this, counter, word): seeds a generator of the same kind as the one above, and the match
 * logic calls it for its second one, CLogic+0x2DC44 (0x3773A4), with the time-stamp counter at every match
 * and round start (sub_0008B730 and sub_000891A0). An isolated run replaces the counter with the seed. */
void defjam_test_logic_seed(uint32_t self, uint32_t stack)
{
    if (self == 0x003773A4u && isolating()) MEM32(stack + 4) = isolation_seed();
}
