/* Leaving a running online fight for the room. Part of netplay.c (its statics), included there once; the rules and the
 * wire are the relay's (server relay/leavefight.go, docs/leave-fight.md there).
 *
 * In a one on one fight of a room, Quick Match, tournament set or ranked set the player holds SELECT + START (or ESC +
 * ENTER) for LEAVE_HOLD_MS; the bar on screen fills and says what comes of it (leave_fight_ui.inc). The complete hold is
 * only a request (T_LEAVEFIGHT): the relay tells both games and the watchers what stands (T_LEAVESTATE), the fight runs
 * on meanwhile, and only the relay's "over" makes a game leave it: LOST (the asker lost this game) or VOID (both
 * stopped it: it does not count). The way out is the pause menu's Quit, as after a desync (desync_quit_tick).
 * Nobody holds: this file reads the local pad once an update and does nothing. The relay must have answered EXT_LEAVE. */

#define LEAVE_WHAT_HOLD    1
#define LEAVE_WHAT_DECIDED 2
#define LEAVE_ST_NONE      0
#define LEAVE_ST_ASKED     1
#define LEAVE_ST_LOST      2
#define LEAVE_ST_VOID      3
#define LEAVE_ST_REFUSED   4
#define LEAVE_F_FINAL      1u
#define LEAVE_F_NOVOID     2u
#define LEAVE_F_SET        4u
#define LEAVE_RETRY_MS     250
#define LEAVE_TRIES        20
#define LEAVE_STALE_MS     3500     /* an ask the relay no longer repeats (it does every second) is off the screen */

/* the relay's last word, and this PC's request: under g_cs */
static struct {
    uint32_t seed, match;
    int state, slot;
    unsigned flags, ms;
    ULONGLONG at;
    uint32_t req_seed, req_match;
    int req, tries;                 /* LEAVE_WHAT_* not taken by the relay yet (0: none) */
    uint8_t id;
    ULONGLONG sent;
    int refused;
    /* the picture's */
    int hud, mine, may_cancel;
    unsigned held;
    ULONGLONG hud_at;
} g_leave;

/* T_LEAVESTATE's body */
static void on_leave_state(const uint8_t *b, int len)
{
    static const char *const what[] = { "nobody asks to stop this fight", "a player asks to stop this fight",
                                        "over: a player left the game and loses it", "over: both players stopped it, it does not count",
                                        "refused: this fight cannot be left" };
    uint32_t seed, match;
    int state, slot;
    if (len < 14) return;
    seed = get32(b); match = get32(b + 4); state = b[8]; slot = b[9];
    if (state > LEAVE_ST_REFUSED || !seed || seed != N.start_seed) return;
    EnterCriticalSection(&g_cs);
    if (g_leave.req && g_leave.id == b[13]) g_leave.req = 0;        /* taken */
    if (state == LEAVE_ST_REFUSED) {
        if (!N.watching) g_leave.refused = 1;
        g_leave.req = 0;
        fprintf(stderr, "[NETPLAY] leave: %s\n", what[state]);
    } else {
        if (g_leave.seed != seed || g_leave.match != match || g_leave.state != state || g_leave.slot != slot)
            fprintf(stderr, "[NETPLAY] leave: %s (slot %d, seed %08X, match %08X, flags %u)\n", what[state], slot, seed, match, b[12]);
        g_leave.seed = seed;
        g_leave.match = match;
        g_leave.state = state;
        g_leave.slot = slot;
        g_leave.ms = (unsigned)b[10] | (unsigned)b[11] << 8;
        g_leave.flags = b[12];
        g_leave.at = GetTickCount64();
    }
    LeaveCriticalSection(&g_cs);
    SetEvent(N.arrived);
}

static void leave_request(int what)
{
    EnterCriticalSection(&g_cs);
    if (!++g_leave.id) g_leave.id = 1;
    g_leave.req = what;
    g_leave.req_seed = N.start_seed;
    g_leave.req_match = N.match;
    g_leave.tries = 0;
    g_leave.sent = 0;
    LeaveCriticalSection(&g_cs);
}

/* Network thread: the request until the relay has taken it. */
static void leave_send_tick(ULONGLONG now)
{
    uint8_t b[6 + 8 + 10];
    int n = 0;
    if (!g_leave.req) return;
    EnterCriticalSection(&g_cs);
    if (g_leave.req && (!N.lobby || !N.have_token || g_leave.req_seed != N.start_seed || g_leave.tries >= LEAVE_TRIES)) g_leave.req = 0;
    if (g_leave.req && now - g_leave.sent >= LEAVE_RETRY_MS) {
        n = header(b, T_LEAVEFIGHT);
        memcpy(b + n, N.token, 8); n += 8;
        put32(b + n, g_leave.req_seed); n += 4;
        put32(b + n, g_leave.req_match); n += 4;
        b[n++] = (uint8_t)g_leave.req;
        b[n++] = g_leave.id;
        g_leave.sent = now;
        g_leave.tries++;
    }
    LeaveCriticalSection(&g_cs);
    if (n) send_raw(b, n);
}

/* The relay ended the fight this PC is in (or, `watch`, watches): LEAVE_ST_LOST or _VOID, else 0. A watcher counts the
 * START only: the fight is the START's last. */
static int leave_over(int watch)
{
    int r = 0;
    if (g_leave.state != LEAVE_ST_LOST && g_leave.state != LEAVE_ST_VOID) return 0;
    EnterCriticalSection(&g_cs);
    if (N.lobby && N.match_live && N.match_seen && !N.watching == !watch && g_leave.seed == N.start_seed &&
        (watch || g_leave.match == N.match))
        r = g_leave.state;
    LeaveCriticalSection(&g_cs);
    return r;
}

/* The fight is decided on this PC, on real entries: the knockout counts here. */
static int leave_decided(void)
{
    return N.on_results || N.reported ||
           (N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u && (!N.rb_on || (N.rb_decided_step && N.final_step >= N.rb_decided_step)));
}

static int leave_ranked(void)
{
    return N.set_match && !N.tower_match && !(N.tset.match && !memcmp(N.tset_room, N.roomv.code, 6));
}

static int leave_allowed(void)
{
    static int no = -1;
    if (no < 0) no = getenv("RECOMP_TEST_NO_LEAVE") != NULL;
    return !no && N.lobby && N.match_live && N.match_seen && !N.watching && N.lockstep && !N.desync && !N.desync_quit &&
           N.fighting_seen && MEM32(G_MATCH_PHASE) == 1u && !N.rb_decided_step && !N.reported && N.players == 2 && !N.eight &&
           !N.koth_match && !N.rot_match && !N.rts_match && !N.tower_match && N.roomv.settings.mode == 0 &&
           N.report_m.count == 2 && N.relay_caps > 0 && (N.relay_ext & EXT_LEAVE);
}

#if !defined(_WIN32)
extern int host_posix_key_held(int vk);     /* src/host_posix_keys.c */
#endif
static int leave_key(int vk)
{
#if !defined(_WIN32)
    return host_posix_key_held(vk);
#else
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (!fg || !(GetAsyncKeyState(vk) & 0x8000)) return 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
#endif
}

static int leave_down(void)
{
    static const char *test;
    static int read, item;
    static uint64_t began;
    static uint32_t seen;
    static unsigned fights;
    XBOX_INPUT_STATE st;
    if (!read) { read = 1; test = getenv("RECOMP_TEST_LEAVE"); }
    if (test && *test) {            /* tests: "<fight>:<step>[:<ms>],...", fights of this run counted from 1 */
        if (N.match && seen != N.match) { seen = N.match; fights++; }
        int was = item;
        int down = leave_test_down(test, fights, N.step, GetTickCount64(), &item, &began);
        if (item != was) fprintf(stderr, "[NETPLAY] tests: SELECT + START held from step %u of fight %u (RECOMP_TEST_LEAVE)\n", N.step, fights);
        if (down) return 1;
    }
    memset(&st, 0, sizeof(st));
    if (xbox_HostInputGetLocalState(&st) == ERROR_SUCCESS && (st.Gamepad.wButtons & 0x0030) == 0x0030) return 1;
    return leave_key(VK_ESCAPE) && leave_key(VK_RETURN);
}

/* Game thread, once an update (never in a re-run): the hold, and the way out once the relay says the fight is over. */
static void leave_tick(void)
{
    static LeaveHold hold;
    static uint32_t done_match;     /* left already */
    static uint32_t told_decided;
    ULONGLONG now = GetTickCount64();
    unsigned held = 0;
    int over, allowed, asked = 0, mine = 0, refused;
    if (!N.lobby || !N.match_live || !N.match_seen) {
        if (g_leave.hud) { EnterCriticalSection(&g_cs); g_leave.hud = 0; LeaveCriticalSection(&g_cs); }
        return;
    }
    if (N.watching) {
        if (!N.hill_watch && N.lockstep && !N.spec_quit && leave_over(1)) leave_watch_over("the players stopped the game");
        return;
    }
    over = leave_over(0);
    if (over && done_match != N.match && !N.desync_quit && !leave_decided()) {
        const char *who;
        int me = N.pos >= 0 && N.pos < MAXP && N.start_slots[N.pos] == g_leave.slot, ranked = leave_ranked(), i;
        unsigned other = 0;
        done_match = N.match;
        for (i = 0; i < N.players && i < MAXP; i++) if (i != N.pos) other |= 1u << i;
        who = player_name(other & 1u ? 0 : 1);
        EnterCriticalSection(&g_cs);
        N.koth_done = 1;            /* the relay has counted it: no RESULT from here */
        N.koth_winner = -1;
        LeaveCriticalSection(&g_cs);
        if (over == LEAVE_ST_LOST && !me) report_left(other);       /* as when that player leaves the room */
        EnterCriticalSection(&g_cs);
        N.reported = 1;
        g_leave.hud = 0;
        LeaveCriticalSection(&g_cs);
        disarm_crash_report();
        fprintf(stderr, "[NETPLAY] leave: the fight is over at step %u (%s): back to the room\n", N.step,
                over == LEAVE_ST_VOID ? "both players stopped it, it does not count" : me ? "this PC left it" : "the other player left it");
        InterlockedExchange(&N.lockstep, 0);
        N.desync_quit = 1;          /* desync_quit_tick, in this update */
        g_quit_why = "leave";
        set_status("Back to the room.");
        if (over == LEAVE_ST_VOID) toast(8000, "Both of you stopped the game: it does not count. Back to the room.");
        else if (me) toast(8000, ranked ? "You left: the set is lost." : "You left the game: you lose it. Back to the room.");
        else toast(8000, ranked ? "%s left: the set is yours." : "%s left the game: it is yours. Back to the room.", who);
        return;
    }
    EnterCriticalSection(&g_cs);
    if (g_leave.state == LEAVE_ST_ASKED && g_leave.seed == N.start_seed && g_leave.match == N.match && now - g_leave.at < LEAVE_STALE_MS) {
        asked = 1;
        mine = N.pos >= 0 && N.pos < MAXP && N.start_slots[N.pos] == g_leave.slot;
    }
    refused = g_leave.refused;
    g_leave.refused = 0;
    LeaveCriticalSection(&g_cs);
    if (refused) toast(6000, "This fight can't be stopped here (an older game on the other side?).");
    if (asked && told_decided != N.match && leave_decided()) {      /* the knockout came first: it counts */
        told_decided = N.match;
        leave_request(LEAVE_WHAT_DECIDED);
    }
    allowed = leave_allowed();
    if (allowed && asked && (mine ? g_leave.flags & LEAVE_F_FINAL : g_leave.flags & LEAVE_F_NOVOID)) allowed = 0;  /* a hold changes nothing */
    if (allowed && g_leave.req) allowed = 0;        /* one is on its way */
    if (allowed || hold.since || hold.blocked) {
        if (leave_hold_step(&hold, leave_down(), allowed, now, &held)) {
            fprintf(stderr, "[NETPLAY] leave: held for %u ms at step %u (%s)\n", LEAVE_HOLD_MS, N.step,
                    !asked ? "asks to stop this fight" : mine ? "calls it off" : "stops it too");
            leave_request(LEAVE_WHAT_HOLD);
        }
    }
    if (asked || held >= LEAVE_SHOW_MS || g_leave.hud) {
        EnterCriticalSection(&g_cs);
        g_leave.hud = (asked || held >= LEAVE_SHOW_MS) && !leave_decided();
        g_leave.mine = asked ? mine : -1;
        g_leave.held = held >= LEAVE_SHOW_MS ? held : 0;
        g_leave.hud_at = now;
        LeaveCriticalSection(&g_cs);
    }
}

int netplay_leave_hud(NetLeaveHud *o)
{
    ULONGLONG now = GetTickCount64();
    int other;
    memset(o, 0, sizeof(*o));
    if (!g_leave.hud) return 0;
    EnterCriticalSection(&g_cs);
    if (g_leave.hud && now - g_leave.hud_at < 1000 && N.lobby && N.match_live && !N.watching && !N.desync_quit) {
        o->asked = g_leave.mine < 0 ? 0 : g_leave.mine ? 1 : 2;
        o->hold_ms = (int)g_leave.held;
        o->hold_total_ms = LEAVE_HOLD_MS;
        o->ranked = leave_ranked();
        o->final = o->asked && (g_leave.flags & LEAVE_F_FINAL);
        o->no_void = o->ranked || (o->asked && (g_leave.flags & LEAVE_F_NOVOID));
        o->tset = N.set_match && !o->ranked;
        if (o->asked) {
            ULONGLONG gone = now - g_leave.at;
            o->left_ms = g_leave.ms > gone ? (int)(g_leave.ms - gone) : 0;
        }
        other = N.pos == 0 ? 1 : 0;
        snprintf(o->other, sizeof(o->other), "%s", player_name(other));
        o->up = 1;
    }
    LeaveCriticalSection(&g_cs);
    return o->up;
}
