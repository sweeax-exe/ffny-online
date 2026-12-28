/* Late watching: a fight that is already under way, from its first step (docs/research/spectator-mode.md 10).
 * Part of netplay.c (its statics), included there once.
 *
 * A watcher that comes mid-fight has the fight's START (WATCHLATE) and every entry from now on, not the ones before.
 * The relay keeps those (feed.go) and answers FEEDGET with them, to a game that announced EXT_FEED and got it back:
 *   T_FEEDGET -> token 8, u32 match, u32 the first step this PC lacks, u8 packets
 *   T_FEED    <- u32 START seed, u32 match, u8 flags, u32 the log's last step, u8 n, n * u8 room slot,
 *                u8 h, h * {u32 step, u8 index into the slots, u32 that player's checksum},
 *                blocks: u32 first step, u8 steps, u16 bytes, every player's entries (netplay_feed.h)
 * feed_tick (network thread) asks, on_feed puts the entries into the spectator store, so spec_late_tick finds the
 * fight's first entries there and starts it; the venue loads while the rest comes. Then spec_catch_up (game thread, at
 * the clean point between two updates) runs updates without drawing and without sound, as a rollback's re-run does
 * (rollback_to), until this PC is nearly live, and it goes on as any watcher. A PC too slow for that, a log that does
 * not come and a fight that ends far ahead of it leave the fight for the room as START does, and the watching goes on
 * with the players' next fight, as before. Nothing of this is sent to the players.
 *
 * A viewer (relay viewers.go; T_VIEWERS says so) is a watcher past the room's few spectator places: none of the
 * players' packets come to it, so everything is fetched here, twice a second, and it plays view_delay steps behind
 * the players' newest: a late or lost packet does not stop it. Its START, the agreed delay and the rematch choices
 * come as a spectator's; catching up ends at that distance.
 *
 * In a hill room (EXT_HILL_FEED) a waiting player who joined during the fight gets that fight's WATCH and is hundreds of
 * steps behind once it loaded: the same catching up, begun by hill_catch_begin. A call, START or the fight's end takes it
 * out of the fight as out of any watched hill fight (lockstep 0, hill_leave_tick). */

#define FEED_PACKETS     8          /* per FEEDGET; the relay sends at most 100 a second */
#define FEED_AGAIN_MS    200        /* no (complete) answer: ask again */
#define FEED_GAP_MS      300        /* a watcher that is not late: a hole in its entries this old is asked for */
#define FEED_FRESH_MS    2000       /* a fight whose players sent nothing this long is not started late */
#define CATCH_NEAR       (viewer_here() ? N.view_delay : 20u)   /* steps behind the players' newest entries: nearly live */
#define FEED_VIEW_MS     500        /* a viewer that has all there is asks again after this */
#define FEED_NONE_MS     1000       /* and after this when there is no log yet */
#define CATCH_STEPS      16         /* updates per frame at most */
#define CATCH_MS         11.0       /* and their time per frame */
#define CATCH_OVER_STEPS 600u       /* the fight is over and this PC further behind than this: the next one */
#define HILL_CATCH_FROM  300u       /* a hill fight's watcher this far behind catches up */
#define CATCH_WINDOW_MS  5000u      /* the pace is judged this often */
#define LAG_STEPS        600u       /* a watcher further behind than this ... */
#define LAG_MS           60000u     /* ... for this long: caught up again, or on to the players' newest fight */
#define CATCH_LEFT_S     120.0      /* longer to go than this at that pace: too slow */

#define SPEC_SUMS (SPEC_CHUNK * SPEC_CHUNKS / HASH_EVERY + 1u)
static struct { uint32_t match, hash; } g_spec_sum[MAXP][SPEC_SUMS];    /* the players' checksums of the whole fight */

static struct {
    uint32_t match, next;           /* the fight asked for (0 none), its first step that is not here */
    uint32_t end;                   /* the log's last step */
    ULONGLONG asked, next_at;       /* the last FEEDGET; when `next` last moved */
    int got, none, ended;           /* FEED packets since; the relay has no log of it; the log is complete */
    uint32_t skip;                  /* a fight given up: not started late again */
    int skipping;                   /* that one is what the players are in */
    unsigned asks, packets, bytes, bad;
} g_feed;                           /* under g_cs */

static struct {
    ULONGLONG since, win_at, told;
    uint32_t from, win_step, win_behind, live;
    unsigned updates, frames, most, starved;
    double ms;
} g_catch;                          /* game thread */
static DWORD g_catch_tid;

int netplay_catching_up(void) { return N.catching && GetCurrentThreadId() == g_catch_tid; }

static int feed_offered(void) { return N.relay_caps > 0 && (N.relay_ext & EXT_FEED) != 0; }

static int viewer_here(void) { return N.viewer && SPECTATOR_HERE(); }

/* The relay's T_VIEWERS: u16 watchers of the room, u8 this PC is a viewer, u16 how far behind it plays (ms). */
static void on_viewers(const uint8_t *b, int len)
{
    int you, ms;
    if (len < 5) return;
    you = b[2] & 1;
    ms = b[3] | b[4] << 8;
    EnterCriticalSection(&g_cs);
    if (you && !N.viewer) fprintf(stderr, "[NETPLAY] watching as a viewer: from the relay's log, %d ms behind the players\n", ms);
    N.view_count = b[0] | b[1] << 8;
    if (N.roomv.in_room) {
        int all = N.view_count > N.roomv.spectator_count ? N.view_count : N.roomv.spectator_count;
        if (N.roomv.watchers != all) N.roomv.version++;
        N.roomv.watchers = all;
    }
    N.viewer = you;
    N.view_delay = (uint32_t)(ms < 500 ? 500 : ms > 20000 ? 20000 : ms) * 60u / 1000u;
    LeaveCriticalSection(&g_cs);
}

/* The steps a viewer wants past step s before it plays on: its whole distance at the fight's start, a second after a
 * stop. 0: not a viewer. */
static int viewer_buffer_steps(uint32_t s)
{
    if (!viewer_here()) return 0;
    return s <= (uint32_t)N.delay + 1u ? (int)N.view_delay : 60;
}

static int viewer_feed_ended(void) { return viewer_here() && g_feed.ended; }


static int spec_no_log(void)        /* the fight under way will not be shown: no log of it, or given up */
{
    int no;
    EnterCriticalSection(&g_cs);
    no = g_feed.none || g_feed.skipping;
    LeaveCriticalSection(&g_cs);
    return no;
}

static void feed_reset(void)        /* under g_cs: a new START */
{
    uint32_t skip = g_feed.skip;
    memset(&g_feed, 0, sizeof(g_feed));
    g_feed.skip = skip;
    memset(g_spec_sum, 0, sizeof(g_spec_sum));
    N.spec_catch = N.spec_from_late = 0;
}

static void spec_sum_put(int from, uint32_t match, uint32_t step, uint32_t hash)     /* under g_cs */
{
    uint32_t k = step / HASH_EVERY;
    if (from < 0 || from >= MAXP || !step || step % HASH_EVERY || k >= SPEC_SUMS) return;
    g_spec_sum[from][k].match = match;
    g_spec_sum[from][k].hash = hash;
}

/* Under g_cs, before this PC's checksum of step s is compared: the players' that came long before it. */
static void spec_sums_due(uint32_t s)
{
    uint32_t k = s / HASH_EVERY;
    int i;
    if (k >= SPEC_SUMS) return;
    for (i = 0; i < N.players && i < MAXP; i++) {
        NetCheck *r = &g_spec_rh[i][k % SPEC_HASHES];
        if (g_spec_sum[i][k].match != N.match) continue;
        g_spec_sum[i][k].match = 0;
        if (r->step == s && r->match == N.match) continue;
        memset(r, 0, sizeof(*r));
        r->match = N.match;
        r->step = s;
        r->hash = g_spec_sum[i][k].hash;
    }
}

/* Network thread, with every turn of its loop. */
static void feed_tick(ULONGLONG now)
{
    uint8_t b[6 + 8 + 4 + 4 + 1];
    uint32_t match = 0, live = 0xFFFFFFFFu, from;
    int i, n, late = N.spec_late, players = N.players < MAXP ? N.players : MAXP, view = viewer_here();
    if (!N.watching || !feed_offered() || !N.have_token || players < 1) return;
    EnterCriticalSection(&g_cs);
    if (late) {
        uint32_t cur = 0, f;
        for (i = 0; i < players; i++)
            if ((f = spec_fight_of(g_steps_match[i])) > cur && now - g_steps_at[i] < FEED_FRESH_MS) {
                cur = f;
                match = g_steps_match[i];
            }
        if (match) g_feed.skipping = match == g_feed.skip;
        if (g_feed.skipping) match = 0;
    } else {
        match = N.spec_catch ? g_feed.match : N.lockstep && N.step ? N.match : 0;
    }
    if (!match && !(view && late)) { LeaveCriticalSection(&g_cs); return; }     /* 0: whichever runs now */
    if (match != g_feed.match) {
        g_feed.match = match;
        g_feed.next = 1;
        g_feed.next_at = now;
        g_feed.end = 0;
        g_feed.asked = 0;
        g_feed.none = g_feed.ended = 0;
    }
    if (view) {
        /* asked again at once while there is more, after a while for what is new, and until the fight's log is there */
        ULONGLONG wait = g_feed.none || !match ? FEED_NONE_MS : g_feed.next > g_feed.end ? FEED_VIEW_MS :
                         g_feed.got >= FEED_PACKETS ? 0 : FEED_AGAIN_MS;
        if (now - g_feed.asked < wait || (g_feed.ended && g_feed.next > g_feed.end)) {
            LeaveCriticalSection(&g_cs);
            return;
        }
    }
    while (match) {
        for (i = 0; i < players && spec_has(i, g_feed.next, match); i++) {}
        if (i < players) break;
        g_feed.next++;
        g_feed.next_at = now;
    }
    for (i = 0; i < players; i++)
        if (g_steps_match[i] != match) live = 0;
        else if (g_steps_last[i] < live) live = g_steps_last[i];
    if (live < g_feed.end) live = g_feed.end;       /* the log goes on past what came here (a short cut) */
    from = g_feed.next;
    if (from >= SPEC_CHUNK * SPEC_CHUNKS || (!view && (from > live || g_feed.none ||
        (!late && !N.spec_catch && now - g_feed.next_at < FEED_GAP_MS) ||
        (now - g_feed.asked < FEED_AGAIN_MS && g_feed.got < FEED_PACKETS)))) {
        LeaveCriticalSection(&g_cs);
        return;
    }
    if (!g_feed.asks++ && match) fprintf(stderr, "[NETPLAY] late watching: asking the relay for fight %08X from step %u (live at %u)\n", match, from, live);
    g_feed.asked = now;
    g_feed.got = 0;
    LeaveCriticalSection(&g_cs);
    n = header(b, T_FEEDGET);
    memcpy(b + n, N.token, 8); n += 8;
    put32(b + n, match); n += 4;
    put32(b + n, from); n += 4;
    b[n++] = FEED_PACKETS;
    send_raw(b, n);
}

static void on_feed(const uint8_t *b, int len)
{
    static uint8_t in[NETFEED_STEPS][NETFEED_ENTRY];
    const uint8_t *p = b, *end = b + len;
    uint32_t match;
    int pos[MAXP], n, i, h;
    if (len < 15) return;
    match = get32(b + 4);
    n = b[13];
    p = b + 14;
    if (!N.watching || (get32(b) != N.start_seed && !(b[8] & 2))) return;
    if (n > MAXP || end - p < n + (b[8] & 2 ? 0 : 1)) return;
    for (i = 0; i < n; i++) pos[i] = p[i] < ROOMSLOTS ? N.pos_of_slot[p[i]] : -1;
    p += n;
    EnterCriticalSection(&g_cs);
    if (viewer_here() && N.spec_late && !g_feed.match && !(b[8] & 3) && match != g_feed.skip && n >= N.players) {
        for (i = 0; i < n; i++) if (pos[i] >= 0 && pos[i] < MAXP) g_steps_match[pos[i]] = match;   /* the fight that runs now */
        g_feed.match = match;
        g_feed.next = 1;
    }
    if (match != g_feed.match || !match) { LeaveCriticalSection(&g_cs); return; }
    g_feed.got++;
    g_feed.packets++;
    g_feed.bytes += (unsigned)len;
    if (b[8] & 2) {                 /* the relay has no log of it (switched off, too long) */
        if (!g_feed.none && !viewer_here()) fprintf(stderr, "[NETPLAY] late watching: the relay has no log of fight %08X\n", match);
        g_feed.none = 1;
        LeaveCriticalSection(&g_cs);
        return;
    }
    if (viewer_here()) {            /* what the players' own packets say to a spectator */
        g_feed.none = 0;
        g_feed.ended = b[8] & 1;
        for (i = 0; i < n; i++) {
            if (pos[i] < 0 || pos[i] >= MAXP) continue;
            if (g_steps_match[pos[i]] != match || get32(b + 9) > g_steps_last[pos[i]]) {
                g_steps_match[pos[i]] = match;
                g_steps_last[pos[i]] = get32(b + 9);
                g_steps_at[pos[i]] = GetTickCount64();
            }
        }
    }
    if (get32(b + 9) > g_feed.end) g_feed.end = get32(b + 9);
    h = *p++;
    if (end - p < 9 * h) h = 0, p = end;
    for (; h > 0; h--, p += 9)
        if (p[4] < n) spec_sum_put(pos[p[4]], match, get32(p), get32(p + 5));
    while (end - p >= 7) {
        uint32_t first = get32(p);
        int steps = p[4], size = p[5] | p[6] << 8, k;
        const uint8_t *q = p + 7, *stop;
        if (end - q < size) { g_feed.bad++; break; }
        stop = q + size;
        for (i = 0; i < n; i++) {
            if (!(q = netfeed_entries(q, stop, steps, in))) { g_feed.bad++; break; }
            for (k = 0; k < steps; k++)
                if (!spec_has(pos[i], first + (uint32_t)k, match)) spec_store(pos[i], match, first + (uint32_t)k, in[k]);
        }
        p = stop;
        if (first + (uint32_t)steps > g_feed.end) g_feed.got = FEED_PACKETS;       /* the newest there is */
    }
    LeaveCriticalSection(&g_cs);
    SetEvent(N.arrived);
}

/* The fight cannot be caught up with: back to the room, and the players' next fight is watched. */
static void spec_catch_stop(const char *why, const char *say)
{
    fprintf(stderr, "[NETPLAY] late watching: given up at step %u, the players at %u (%s; %u updates in %.0f ms)\n", N.step,
            g_catch.live, why, g_catch.updates, g_catch.ms);
    N.spec_catch = 0;
    if (N.hill_watch) {
        InterlockedExchange(&N.lockstep, 0);
        hill_stop_watching(why);
        toast(8000, "%s The next fight shows on your screen again.", say);
        return;
    }
    N.spec_rearm = 1;
    EnterCriticalSection(&g_cs);
    g_feed.skip = N.match;
    LeaveCriticalSection(&g_cs);
    InterlockedExchange(&N.lockstep, 0);
    N.spec_quit = 1;            /* spec_tick, at the next update */
    toast(9000, "%s You watch from the next fight.", say);
}

/* Back in the room from a fight given up: as if this PC had just come (a VOTE asks for the WATCHLATE). */
static void spec_rearm(void)
{
    if (!N.spec_rearm) return;
    N.spec_rearm = 0;
    N.start_seed = 0;
    N.start_this_play = N.over_pending = 0;
    N.playing_since = GetTickCount64();
}

/* n updates of the game, as the main loop runs them, without drawing and without sound (rollback_to's loop). */
static void spec_catch_run(uint32_t steps, double budget)
{
    uint32_t input = MEM32(0x002FB148u + 0x19u * 4u), machine = MEM32(0x002FB148u + 0x17u * 4u);
    uint32_t em = MEM32(0x002FB148u + 0x1Eu * 4u), render = MEM32(0x002FB148u + 4u * 4u);
    uint32_t dt = DT_BITS, j, first = N.step;
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    double fp[8], ms = 0;
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    LARGE_INTEGER t0, t1;
    memcpy(fp, g_fp_stack, sizeof(fp));
    QueryPerformanceCounter(&t0);
    g_catch_tid = GetCurrentThreadId();
    N.catching = N.resim = 1;
    rollback_set_resim(1);
    for (j = 0; j < 2u * steps && N.step - first < steps && ms < budget && N.lockstep; j++) {
        if (N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u) break;       /* decided: the end is shown as it is */
        g_stepped = 0;
        guest_call(sub_000DD930, input, 1, &dt);
        guest_call(sub_00077040, machine, 1, &dt);
        if (g_eax & 0xFFu) {
            guest_call(sub_000BD860, em, 0, NULL);
            guest_call(sub_000BDF40, em, 0, NULL);
            guest_call(sub_0001A240, render, 1, &dt);
        }
        N.updates++;
        g_catch.updates++;
        QueryPerformanceCounter(&t1);
        ms = qpc_ms(t0, t1);
    }
    N.catching = N.resim = 0;
    rollback_set_resim(0);
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
    blazin_sound_sync();
    g_catch.ms += ms;
    g_catch.frames++;
    if (N.step - first > g_catch.most) g_catch.most = N.step - first;
}

/* Game thread: a watched hill fight this PC is far behind of (it joined during it, or loaded long), once per fight. */
static void hill_catch_begin(void)
{
    static uint32_t begun;
    uint32_t live = 0xFFFFFFFFu;
    int i;
    if (N.spec_catch || N.step < 1u || begun == N.match || !feed_offered() || N.hill_leave || !N.lockstep) return;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.players && i < MAXP; i++)
        if (g_steps_match[i] != N.match) live = 0;
        else if (g_steps_last[i] < live) live = g_steps_last[i];
    if (live > N.step + HILL_CATCH_FROM && g_feed.match == N.match && !g_feed.none) {
        begun = N.match;
        memset(&g_catch, 0, sizeof(g_catch));
        N.spec_catch = 1;
    }
    LeaveCriticalSection(&g_cs);
}

/* Game thread, a watched fight that is not being caught up with: a PC too slow to follow falls behind more with every
 * fight of a set. After LAG_MS it catches up (without drawing), or, the players being in a later fight, leaves this one
 * and comes back late to that one. */
static void spec_lag(ULONGLONG now)
{
    static ULONGLONG since, seen;
    static unsigned limit;
    uint32_t live = 0xFFFFFFFFu, mine = 0;
    int i, newer = 0, have_log;
    if (!N.lobby || !N.watching || N.hill_watch || !N.match_live || !N.lockstep || N.step < 1u || !feed_offered()) return;
    if (!limit) limit = getenv("RECOMP_TEST_LAG_MS") ? (unsigned)atoi(getenv("RECOMP_TEST_LAG_MS")) : LAG_MS;
    if (now - seen > 60000) since = 0;          /* another room, another evening */
    seen = now;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (g_steps_match[i] != N.match) {
            if (!mine) mine = spec_fight_of(N.match);
            if (mine && spec_fight_of(g_steps_match[i]) > mine) newer = 1;
            live = 0;
        } else if (g_steps_last[i] < live) live = g_steps_last[i];
    }
    have_log = g_feed.match == N.match && !g_feed.none;
    if (have_log && live < g_feed.end) live = g_feed.end;
    LeaveCriticalSection(&g_cs);
    if (!newer && live <= N.step + LAG_STEPS) { since = 0; return; }
    if (!since) since = now;
    if (now - since < limit || (!newer && !have_log)) return;
    if (N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u) return;      /* decided: its end first */
    since = 0;
    if (newer) {
        memset(&g_catch, 0, sizeof(g_catch));
        g_catch.live = live;
        spec_catch_stop("the players are in a later fight", "This PC fell behind.");
    } else {
        fprintf(stderr, "[NETPLAY] late watching: %u steps behind for %u s: catching up\n", live - N.step, limit / 1000u);
        spec_catch_begin(N.match);
    }
}

/* Game thread, once per update at its clean point, while N.spec_catch. */
static void spec_catch_up(void)
{
    ULONGLONG now = GetTickCount64();
    uint32_t live = 0xFFFFFFFFu, have, behind;
    int i, over = N.roomv.phase != 2;
    static int most = -1;
    if (N.hill_watch) hill_catch_begin();
    if (!N.spec_catch) spec_lag(now);
    if (!N.spec_catch) return;
    if (!N.lobby || !N.watching || !N.match_live) { N.spec_catch = 0; return; }
    if (N.match != g_feed.match || N.step < 1u) return;         /* the venue still loads */
    if (!N.lockstep) { N.spec_catch = 0; return; }              /* START, or the feed stopped */
    if (most < 0) most = getenv("RECOMP_TEST_CATCH_STEPS") ? atoi(getenv("RECOMP_TEST_CATCH_STEPS")) : CATCH_STEPS;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (g_steps_match[i] != N.match) { over = 1; live = 0; }        /* their next fight */
        else {
            int rs = N.start_slots[i];
            if (now - g_steps_at[i] > 5000 && !(rs >= 0 && rs < ROOMSLOTS && R.slot[rs].state == RESUME_HELD)) over = 1;
            if (g_steps_last[i] < live) live = g_steps_last[i];
        }
    }
    have = g_feed.next - 1u;
    LeaveCriticalSection(&g_cs);
    if (live > g_catch.live) g_catch.live = live;
    live = g_catch.live;
    behind = live > N.step ? live - N.step : 0;
    if (!g_catch.since) {
        g_catch.since = g_catch.win_at = now;
        g_catch.from = g_catch.win_step = N.step;
        g_catch.win_behind = behind;
        fprintf(stderr, "[NETPLAY] late watching: catching up from step %u, %u behind, entries here up to %u\n", N.step, behind, have);
    }
    if (over && behind > CATCH_OVER_STEPS) {
        spec_catch_stop("the fight ended", "This fight just ended.");
        return;
    }
    if (behind <= CATCH_NEAR || (N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u)) {
        double s = (now - g_catch.since) / 1000.0;
        fprintf(stderr, "[NETPLAY] late watching: caught up at step %u (from %u in %.1f s; %u updates in %u frames, %.2f ms each, "
                "at most %u steps a frame, %u frames short of entries; %u FEED packets, %u bytes, %u bad)\n", N.step, g_catch.from,
                s, g_catch.updates, g_catch.frames, g_catch.updates ? g_catch.ms / g_catch.updates : 0.0, g_catch.most,
                g_catch.starved, g_feed.packets, g_feed.bytes, g_feed.bad);
        N.spec_catch = 0;
        N.toast_until = 0;
        g_spec_play.fill_due = !viewer_here();      /* a viewer holds more than that already */
        return;
    }
    if (now - g_catch.win_at >= CATCH_WINDOW_MS) {
        double pace = (g_catch.win_behind > behind ? g_catch.win_behind - behind : 0) * 1000.0 / (double)(now - g_catch.win_at);
        if (have > N.step + 60u && (pace < 1.0 || behind / pace > CATCH_LEFT_S)) {
            spec_catch_stop("too slow", "This PC is too slow to catch up with this fight.");
            return;
        }
        g_catch.win_at = now;
        g_catch.win_behind = behind;
    }
    if (now - g_catch.told >= 100) {
        unsigned s = (behind + 59u) / 60u;
        g_catch.told = now;
        EnterCriticalSection(&g_cs);
        snprintf(N.toast, sizeof(N.toast), "CATCHING UP: %u:%02u behind", s / 60u, s % 60u);
        N.toast_until = now + 1500;
        LeaveCriticalSection(&g_cs);
    }
    /* this update's own step comes after these: its entries must be here too */
    if (have > N.step + 2u) {
        uint32_t n = have - N.step - 2u;
        if (n > behind - CATCH_NEAR) n = behind - CATCH_NEAR;
        spec_catch_run(n < (uint32_t)most ? n : (uint32_t)most, CATCH_MS);
    } else {
        g_catch.starved++;
    }
}

/* Network thread, spec_late_tick: the fight that starts here (its number's match id) is under way already. */
static void spec_catch_begin(uint32_t match)
{
    memset(&g_catch, 0, sizeof(g_catch));
    N.spec_catch = N.spec_from_late = feed_offered() && g_feed.match == match;
}
