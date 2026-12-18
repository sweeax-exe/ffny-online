/* When a fight's frame starts.
 *
 * The game's thread finishes a frame about 3 ms after the previous one was presented, and then went
 * straight on: it read the controllers, ran the next step, and only then stood still, before drawing,
 * until the push-buffer executor had presented the frame in between (13 ms later: the executor holds
 * every finished frame for the 60 Hz clock). So a step's controllers were read one whole frame before
 * its drawing could even begin: 30 ms from the read to the present, offline and online alike
 * (docs/input-latency-tracing.md).
 *
 * Here that same wait comes first: the frame's first step check (sub_000D75E0, the main loop) is held
 * until the previous picture is out, then the game reads the controllers, steps, draws and swaps. The
 * presents stay where they are, on the executor's clock; what is spent is part of the time a finished
 * frame used to lie waiting. One step a frame as before, so nothing a step computes changes.
 *
 * A PC that needs that time must keep it. The executor reports how long each finished frame still had
 * to wait for its present and whether the GPU was done with it by then; when that is short again and
 * again because of the hold (frame_start_short), the hold is cut and rests, longer each time. The hold
 * grows by 0.14 ms a frame: the title's 60 Hz clock follows the first check by at most 1% of a period
 * per tick (fc_steer, src/recomp_manual.c), and a jump would give one frame two steps and another none.
 *
 * With the display pacing the presents (vsync on at 60, 120, 180 or 240 Hz) a present waits until the
 * one before it is on the screen, so a frame done early only waits longer, and is shown a whole frame
 * after its present returns whatever it did. There the hold goes on past the previous picture until
 * frames are done just before they can be queued. A frame that misses that point by some milliseconds
 * is still in time for its own blank, which is a frame later.
 *
 * Only while a match is being fought. [display] low_latency = false or RECOMP_FRAME_START=0 turns it
 * off. Windows only: nothing was measured elsewhere. */
#include "host.h"
#include "frame_start.h"
#include "input_latency.h"
#include "recomp/gen/recomp_types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MS 1000000ll
#define HOLD_MOST  (17 * MS)            /* a frame: the previous picture is out by then, or something is wrong */
#define PAST_MOST  (14 * MS)
#define HOLD_STEP  (MS * 14 / 100)
#define HOLD_CUT   (5 * MS)             /* under half a frame, so the steered clock tick stays between two checks */
#define SPARE_LEAST (2 * MS)            /* the executor's timer paces: less, and the next hitch is a late present */
#define PACED_LEAST (MS / 2)            /* the display paces: the present did not have to wait, so it came late */
#define PACED_KEEP  (4 * MS)            /* what the tightest of the last frames shall have, two hitches aside */
#define REST_FIRST 120u
#define REST_MOST  1200u
#define CALM       1800u
#define SHORT_OFTEN 3u                  /* of 64 frames */

/* What the player sees of the pacing: every frame since the start, those without a game update (the picture before
 * it once more) and those with two or more (the motion jumps). Each check behind the frame's first one follows an
 * update. Counted whatever the setting says. */
frame_counts g_frame_counts;
static unsigned s_updates, s_before;    /* in this frame so far, and in the one before */
static int64_t s_first_step;            /* ns: how long the latest frame took for its first step */
static void count_frame(void)
{
    static int begun;
    if (begun) {
        g_frame_counts.all++;
        if (s_updates) g_frame_counts.stepped++, g_frame_counts.step_us += (unsigned long long)s_first_step / 1000u;
        if (!s_updates) g_frame_counts.still++;
        else if (s_updates > 1) g_frame_counts.jump++;
    }
    begun = 1;
    s_before = s_updates;
    s_updates = 0;
}

extern uint64_t xbox_HostNowNs(void);
static uint64_t s_frame_began;          /* the game's thread's: the frame's first check */
static void step_timed(void)            /* behind the frame's first step */
{
    if (!s_frame_began) return;
    s_first_step = (int64_t)(xbox_HostNowNs() - s_frame_began);
    s_frame_began = 0;
}

int frame_start_one_batch(void)
{
    static int batch = -1;
    if (batch < 0) batch = !(getenv("RECOMP_FRAME_START_BATCH") && *getenv("RECOMP_FRAME_START_BATCH") == '0');
    return batch && MEM32(0x003B8F30u) == 1u;       /* the match's phase: 1 fighting */
}

int frame_start_short(int64_t spare, int drawn, int display_paced, int64_t step_ns, int64_t past)
{
    if (display_paced) return past > 0 && spare < PACED_LEAST;
    if (!drawn && step_ns >= MS) return 1;
    return spare < SPARE_LEAST && spare + step_ns >= SPARE_LEAST;
}

void frame_start_next(frame_start_rule *r, int short_of_time, int64_t waited, int shown, int64_t spare)
{
    int64_t low[SHORT_OFTEN] = { INT64_MAX, INT64_MAX, INT64_MAX }, least;
    unsigned i, k, often;
    uint64_t bits;
    r->room[r->seen++ % FRAME_START_SEEN] = spare < 0 ? 0 : spare + r->past;
    for (i = 0; i < FRAME_START_SEEN && i < r->seen; i++) {     /* the tightest, two hitches aside */
        int64_t v = r->room[i], t;
        for (k = 0; k < SHORT_OFTEN; k++)
            if (v < low[k]) t = low[k], low[k] = v, v = t;
    }
    least = low[SHORT_OFTEN - 1] - r->past;
    if (!r->backoff) r->backoff = REST_FIRST;
    r->shorts = r->shorts << 1 | (short_of_time != 0);
    for (often = 0, bits = r->shorts; bits; bits &= bits - 1) often++;
    if (often >= SHORT_OFTEN && (r->hold > 0 || r->past > 0)) {
        if (r->past > 0) {
            r->past = r->past > HOLD_CUT ? r->past - HOLD_CUT : 0;
        } else {
            if (shown && r->hold > waited) r->hold = waited;    /* from what was spent, not from what was allowed */
            r->hold = r->hold > HOLD_CUT ? r->hold - HOLD_CUT : 0;
        }
        r->rest = r->backoff;
        r->backoff = r->backoff * 2 < REST_MOST ? r->backoff * 2 : REST_MOST;
        r->shorts = 0;
        r->calm = 0;
        return;
    }
    if (++r->calm >= CALM) {
        r->calm = 0;
        r->backoff = REST_FIRST;
    }
    if (least < PACED_KEEP - MS && r->past > 0) r->past -= r->past < HOLD_STEP ? r->past : HOLD_STEP;
    if (r->rest) {
        r->rest--;
        return;
    }
    if (r->hold < HOLD_MOST) r->hold = r->hold + HOLD_STEP < HOLD_MOST ? r->hold + HOLD_STEP : HOLD_MOST;
    else if (least > PACED_KEEP && r->seen >= FRAME_START_SEEN && r->past < PAST_MOST) r->past += HOLD_STEP;
}

#if defined(_WIN32)
extern int recomp_settings_get(const char *section, const char *key, int fallback);
extern void xbox_InputTraceEmit(const char *, int, const void *, unsigned, uint64_t, uint64_t);

int low_latency_on(void)
{
    static int on = -1;
    if (on < 0) on = recomp_settings_get("display", "low_latency", 1) != 0;
    return on;
}

static volatile LONG64 s_shown_at;      /* the latest present's end */
static volatile LONG64 s_last = 2;      /* and its frame: spare ns * 4 + drawn * 2 + display_paced */
static uint64_t s_started;              /* the game's thread's: when this frame's steps could begin */
static int64_t s_step, s_step_before;   /* and how long they took, this frame and the one before */
static HANDLE s_shown;                  /* set after every present */
static volatile LONG s_on = -1;
static uint32_t s_fence;                /* the game's thread's: the last frame's last fence */
static int s_fence_set;

static int on(void)
{
    if (s_on < 0) {
        const char *e = getenv("RECOMP_FRAME_START");
        int want = e && *e ? *e != '0' : low_latency_on();
        s_shown = want ? CreateEventA(NULL, FALSE, FALSE, NULL) : NULL;
        InterlockedExchange(&s_on, s_shown != NULL);
        fprintf(stderr, "[FRAME-START] a fight's frame starts %s ([display] low_latency)\n",
                s_on ? "after the previous picture" : "at once");
    }
    return s_on;
}

void frame_start_swap(uint32_t fence)
{
    s_fence = fence;
    s_fence_set = 1;
}

/* Whether the executor has passed the last frame's last fence, which is behind its present. */
static int picture_out(void)
{
    uint32_t dev = MEM32(0x00234768u), at = dev >= 0x10000u ? MEM32(dev + 0x30u) : 0;
    return !s_fence_set || at < 0x10000u || (int32_t)(MEM32(at) - s_fence) >= 0;
}

static HANDLE timer;
static int timer_set(int64_t ns)
{
    LARGE_INTEGER due;
    due.QuadPart = -(ns / 100);
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
    return timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
}

/* Until `at`, for the part of the hold behind the previous picture. */
static void hold_until(int64_t at)
{
    int64_t left = at - (int64_t)xbox_HostNowNs();
    if (left <= 0 || left > PAST_MOST) return;
    if (left > 600000) {
        if (timer_set(left - 500000)) WaitForSingleObject(timer, 50);
        else if (left > 2 * MS) Sleep((DWORD)(left / MS - 1));
    }
    while ((int64_t)xbox_HostNowNs() < at) YieldProcessor();
}

/* Until the previous picture is out, at most `most`. Returns the time spent. */
static int64_t hold(int64_t most, int *shown)
{
    uint64_t t0 = xbox_HostNowNs(), now = t0;
    HANDLE both[2];
    uint64_t told = 0;
    ResetEvent(s_shown);                /* an earlier frame's */
    both[0] = s_shown;
    while (!(*shown = picture_out()) && (int64_t)(now - t0) < most) {
        int64_t left = most - (int64_t)(now - t0);
        if ((told && now - told < 300000u) || left < 50000) {
            SwitchToThread();           /* the present is done, its fence is a few commands behind */
            now = xbox_HostNowNs();
            continue;
        }
        told = (timer_set(left) ? (both[1] = timer, WaitForMultipleObjects(2, both, FALSE, 50))
                                : WaitForSingleObject(s_shown, 1)) == WAIT_OBJECT_0;
        now = xbox_HostNowNs();
        if (told) told = now;
    }
    return (int64_t)(now - t0);
}

static int trace_on(void)               /* RECOMP_FRAME_START_TRACE=1: a line per frame of a fight */
{
    static int t = -1;
    if (t < 0) t = getenv("RECOMP_FRAME_START_TRACE") != NULL;
    return t;
}

/* Tests: RECOMP_TEST_FRAME_BURN_MS=<ms>[,<ms>,<every>]: every frame of a fight takes that much longer, as on a PC that
 * draws slowly, and every so many frames one takes the second time, as when something else takes the PC. */
static void test_burn(void)
{
    static int ms = -1, spike, every;
    static unsigned n;
    uint64_t end;
    if (ms < 0) {
        const char *e = getenv("RECOMP_TEST_FRAME_BURN_MS");
        ms = 0;
        if (e) sscanf(e, "%d,%d,%d", &ms, &spike, &every);
    }
    if (ms <= 0 && every <= 0) return;
    end = xbox_HostNowNs() + (uint64_t)(every > 0 && ++n % (unsigned)every == 0 ? spike : ms) * MS;
    while (xbox_HostNowNs() < end) Sleep(1);
}

static void gate(void)
{
    static frame_start_rule rule;
    static unsigned frames, shorts, outs;
    static int64_t spent;
    int64_t waited = 0, last, spare, was;
    int shown = 0, tight, paced;
    if (!on()) return;
    if (MEM32(0x003B8F30u) != 1u) {     /* the match's phase: 1 fighting */
        rule.hold = rule.past = 0;
        rule.seen = 0;
        return;
    }
    test_burn();
    if (rule.hold > 0) waited = hold(rule.hold, &shown);
    if (rule.past > 0 && shown) hold_until(s_shown_at + rule.past);
    if (input_latency_on()) xbox_InputTraceEmit("frame_hold", 0, NULL, 0, (uint64_t)waited, (uint64_t)rule.past);
    last = InterlockedCompareExchange64(&s_last, 0, 0);
    spare = last >> 2;
    paced = (int)(last & 1);
    tight = frame_start_short(spare, (int)(last >> 1 & 1), paced, s_step > s_step_before ? s_step : s_step_before, rule.past);
    s_step_before = s_step;
    s_step = 0;
    s_started = xbox_HostNowNs();
    if (tight) shorts++;
    outs += shown != 0;
    spent += waited;
    was = rule.hold + rule.past;
    frame_start_next(&rule, tight, waited, shown, paced ? spare : -1);
    if (was - (rule.hold + rule.past) > HOLD_STEP) g_frame_counts.cut++;
    if (trace_on())
        fprintf(stderr, "[FSTRACE] %.3f updates %u step %.2f first %.2f held %.2f of %.2f past %.2f shown %d spare %.2f drawn %d tight %d "
                "rest %u\n", (double)s_started / 1e6, s_before, (double)s_step_before / 1e6, (double)s_first_step / 1e6, (double)waited / 1e6, (double)rule.hold / 1e6,
                (double)rule.past / 1e6, shown, (double)spare / 1e6, (int)(last >> 1 & 1), tight, rule.rest);
    if (++frames == 3600) {
        fprintf(stderr, "[FRAME-START] %u frames: held %.1f ms on average, %u until the picture was out "
                        "(and %.1f ms more now), too long %u times\n",
                frames, (double)spent / frames / MS, outs, (double)rule.past / MS, shorts);
        frames = shorts = outs = 0;
        spent = 0;
    }
}

void frame_start_gate(void)
{
    count_frame();
    gate();
    s_frame_began = xbox_HostNowNs();
}

void frame_start_stepped(void)
{
    s_updates++;
    step_timed();
    if (s_on > 0 && s_started) s_step = (int64_t)(xbox_HostNowNs() - s_started);
}

void frame_start_presented(uint64_t spare_ns, int drawn, int display_paced)
{
    if (s_on <= 0) return;              /* the game's thread decides, at its first gate */
    InterlockedExchange64(&s_last, (LONG64)(spare_ns << 2 | (uint64_t)(drawn != 0) << 1 | (uint64_t)(display_paced != 0)));
    InterlockedExchange64(&s_shown_at, (LONG64)xbox_HostNowNs());
    SetEvent(s_shown);
}
#else
int low_latency_on(void) { return 0; }
void frame_start_swap(uint32_t fence) { (void)fence; }
void frame_start_gate(void) { count_frame(); s_frame_began = xbox_HostNowNs(); }
void frame_start_stepped(void) { s_updates++; step_timed(); }
void frame_start_presented(uint64_t spare_ns, int drawn, int display_paced) { (void)spare_ns; (void)drawn; (void)display_paced; }
#endif
