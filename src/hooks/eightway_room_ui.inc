// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// 8-WAY rooms (NETPLAY_IS_8WAY: one fight of 5 to 8 fighters, a Free for All or two teams) on the online screens. Included
// by online_screen.cpp before its room page, which keeps the header, the messages and the buttons and calls this for
// what eight seats need:
//
//   the room           two rows of four small cards instead of one row of tall ones, one a seat: its player, the
//                      computer's or open; a cursor (D-pad, stick, arrow keys, mouse) to take an open seat (A) or, for the
//                      host, to remove a player (LB)
//   the versus screen  the same two rows with the venue between them
//   the hub            who waits for the mode in Quick Match
//
// Where the cards stand and the cursor goes: eightway_lobby.h.

// The relay takes 8-way rooms: nothing of the mode shows anywhere without it.
bool eight_offered() { return gallery_on() ? !G.no_eight : netplay_8way() != 0; }
bool eight_team(int mode) { return mode == NETPLAY_MODE_8TEAM; }

const ImU32 SIDE_COL[2] = { IM_COL32(20, 70, 150, 210), IM_COL32(150, 14, 30, 210) };    // as the Team rooms' sides

// ---- the settings ----

// What CREATE A ROOM starts with: eight fighters, the computer in the seats nobody takes. The game's own fighters only (the
// relay's rule); the banned tier stays the host's choice.
void eight_settings_on(NetRoomSettings &s)
{
    s.fighters = NETPLAY_8WAY_MAX;
    s.fill = 1;
    s.cpu_seats = 0;
    s.fighter_rules = (s.fighter_rules & NETPLAY_RULES_NO_BANNED) | NETPLAY_RULES_NO_CREATED | NETPLAY_RULES_STANDARD;
}
void eight_settings_off(NetRoomSettings &s, int rules_before)
{
    s.fighters = s.fill = s.cpu_seats = 0;
    s.fighter_rules = (s.fighter_rules & NETPLAY_RULES_NO_BANNED) | (rules_before & ~NETPLAY_RULES_NO_BANNED);
}
int eight_cpus(const NetRoomSettings &s) { return ewr_bits((unsigned)s.cpu_seats & ((1u << s.fighters) - 1)); }

// The seats a player sits in (0: a new room).
unsigned eight_taken(const NetRoom &r)
{
    unsigned m = 0;
    if (r.in_room) for (int i = 0; i < r.seat_count; i++) if (r.seats[i] >= 0) m |= 1u << i;
    return m;
}

// The numbers after any change: teams even, never more CPU seats than the room allows, .max the players' seats.
void eight_settings_fit(NetRoomSettings &s, const NetRoom &r)
{
    const bool team = eight_team(s.mode);
    const int cpus = eight_cpus(s), before = s.fighters, players = r.in_room ? r.player_count : 0;
    s.fighters = ewr_fighters(s.fighters, team, 0);
    int now = std::max(0, std::min(cpus, ewr_most_cpus(s.fighters, players)));
    if (now != cpus || before != s.fighters || s.cpu_seats >> s.fighters) s.cpu_seats = (int)ewr_cpu_seats(s.fighters, team, now, eight_taken(r));
    s.max = s.fighters - eight_cpus(s);
}

std::string eight_fighters_text(const NetRoomSettings &s)
{
    char b[40];
    if (eight_team(s.mode)) snprintf(b, sizeof(b), "%d fighters, %d vs %d", s.fighters, s.fighters / 2, s.fighters / 2);
    else snprintf(b, sizeof(b), "%d fighters", s.fighters);
    return b;
}

// The fight of these settings against the computer alone, offline: this player first (in side 1), the game's own fighters,
// nobody twice, one of the chosen venues. It starts at the next quiet moment of the main menu, as an online one.
void eight_offline_start(const NetRoomSettings &s, int fighter, int skin)
{
    AutoMatch m{};
    unsigned char used[AUTOMATCH_SLOTS];
    const bool team = eight_team(s.mode);
    m.type = team ? 1 : 3;
    m.count = ewr_fighters(s.fighters, team, 0);
    m.venue = s.pool_count > 0 ? s.pool[GetTickCount64() % (unsigned)s.pool_count] : 1;
    m.cpu_level = 2 - s.cpu_level;      // the page's CPU LEVEL, for all of them (automatch.c difficulty_for_online)
    for (int i = 0; i < AUTOMATCH_SLOTS; i++) {
        m.pad[i] = i ? -1 : 0;
        // the game's slots: side 1 has 0 and 1, side 2 has 2 and 3, the further ones a half each
        m.side[i] = i < 4 ? i / 2 : i >= 4 + (m.count - 4) / 2;
        m.fighter[i] = i == 0 ? fighter : i < m.count ? online_random_fighter_except(used, i) : 0;
        used[i] = (unsigned char)m.fighter[i];
    }
    m.skin[0] = skin;
    fprintf(stderr, "[ONLINE] offline 8-way fight: %d fighters%s, venue %d, fighter %d\n", m.count, team ? " in teams" : "", m.venue, fighter);
    automatch_request(&m);
}

// ---- the room ----

// What one card shows, in the room and on the versus screen.
struct EightCard {
    int fighter = -1;                   // the portrait, -1 none known
    std::string name, label;            // the player (or CPU), the fighter
    int ping = -1;
    bool you = false, host = false, muted = false;
    const social::Look *look = nullptr;
    const char *plate = nullptr;        // READY, ON RESULTS, CHANGING
    ImU32 plate_col = 0;
    const char *tag = nullptr;          // ROLLBACK, LOCKSTEP, RESTART
    ImU32 tag_col = 0;
    int side = -1;                      // a team fight's side: a bar in its colour at the foot
};

// The portrait on the left, the state beside it, the names under both: the tall card's parts, turned.
void eight_card(ImDrawList *dl, const Frame &f, const EwBox &b, const EightCard &c)
{
    const float ph = b.h - 36, pw = ph / 1.5f, px = b.x + 4, py = b.y + 4, rx = px + pw + 4, rr = b.x + b.w - 5;
    glass(dl, f, b.x, b.y, b.w, b.h, 9, c.you ? IM_COL32(44, 30, 20, 255) : IM_COL32(10, 10, 13, 255), 0.62f);
    if (c.fighter < 0 || !portrait(dl, f, c.fighter, px, py, pw, ph))
        text(dl, f, g_title, 34, px + pw / 2, py + ph / 2 - 22, GREY, "?", CENTER);
    if (c.look) look_card(dl, f, b.x, b.y, b.w, b.h, 9, c.look, 4 + ph);
    if (c.host) text(dl, f, g_title, 10, rx, b.y + 6, ORANGE, "HOST", LEFT, 1.0f);
    else if (c.you) text(dl, f, g_title, 10, rx, b.y + 6, ORANGE, "YOU", LEFT, 1.0f);
    if (c.ping >= 0) {
        char ms[16];
        snprintf(ms, sizeof(ms), "%d MS", c.ping);
        ping_bars(dl, f, rx, b.y + 21, 10, c.ping);
        text(dl, f, g_title, fit_size(f, g_title, 10, ms, rr - rx - 21), rx + 21, b.y + 21, ping_colour(c.ping), ms, LEFT, 1.0f);
    }
    if (c.tag) {
        float ts = fit_size(f, g_title, 9, c.tag, rr - rx - 8), tw = text_width(f, g_title, ts, c.tag);
        rect(dl, f, rx - 1, b.y + 36, tw + 8, 13, IM_COL32(0, 0, 0, 160), 4);
        text(dl, f, g_title, ts, rx + 3, b.y + 37.5f, c.tag_col, c.tag, LEFT, 1.0f);
    }
    if (c.muted) text(dl, f, g_title, 10, rx, b.y + 52, RED, "MUTED", LEFT, 1.0f);
    if (c.plate) {
        float cs = fit_size(f, g_title, 13, c.plate, rr - rx - 6);
        rect(dl, f, rx, py + ph - 19, rr - rx, 18, c.plate_col, 5);
        text(dl, f, g_title, cs, (rx + rr) / 2, py + ph - 17.5f + (13 - cs) * 0.5f, WHITE, c.plate, CENTER, 0.8f);
    }
    if (c.side >= 0) rect(dl, f, b.x + 6, b.y + b.h - 4, b.w - 12, 2.5f, SIDE_COL[c.side], 1);
    {
        const float iw = look_tier(c.look) >= 0 ? 15.0f : 0.0f, room = b.w - 12 - iw, cx = b.x + b.w / 2;
        ImU32 nc = look_col(c.look, c.you ? ORANGE : CREAM);
        float ns = std::max(8.0f, fit_size(f, g_hand, 14, c.name.c_str(), room)), nw = text_width(f, g_hand, ns, c.name.c_str());
        dl->PushClipRect(f.p(b.x + 3, b.y), f.p(b.x + b.w - 3, b.y + b.h), true);
        if (iw > 0) look_icon(dl, f, cx - (nw + iw) / 2, py + ph + 9, 13, c.look);
        text(dl, f, g_hand, ns, cx + iw / 2, py + ph + 1 + (14 - ns) * 0.6f, nc, c.name.c_str(), CENTER, 1.0f);
        float ls = fit_size(f, g_title, 10, c.label.c_str(), b.w - 12);
        text(dl, f, g_title, ls, cx, py + ph + 17 + (10 - ls) * 0.5f, GREY, c.label.c_str(), CENTER, 0.6f);
        dl->PopClipRect();
    }
}

int eight_my_seat(const NetRoom &r)
{
    for (int i = 0; i < r.seat_count; i++) if (r.seats[i] >= 0 && r.seats[i] == r.you) return i;
    return -1;
}

const NetRoomPlayer *eight_player(const NetRoom &r, int seat)
{
    if (seat < 0 || seat >= r.seat_count || r.seats[seat] < 0) return nullptr;
    for (int i = 0; i < r.player_count; i++) if (r.players[i].slot == r.seats[seat]) return &r.players[i];
    return nullptr;
}

int eight_open_seats(const NetRoom &r)
{
    int n = 0;
    for (int i = 0; i < r.seat_count; i++) n += r.seats[i] == NETPLAY_SEAT_OPEN;
    return n;
}

// A quick room with free seats and two ready players waits a while for more (relay eightway.go, eightHold): seconds left.
int eight_count(const NetRoom &r)
{
    if (r.phase != 0 || r.ms_left <= 0) return 0;
    const long long left = r.ms_left - (long long)(GetTickCount64() - r.received);
    return left > 0 ? (int)((left + 999) / 1000) : 0;
}

// The line under the cards, before READY.
std::string eight_line(const NetRoom &r, bool ready)
{
    const int open = eight_open_seats(r);
    char b[128];
    if (int s = eight_count(r)) {
        snprintf(b, sizeof(b), ready ? "Starting in %d s. More players can still come in." : "Ready up: starting in %d s. More players can still come in.", s);
        return b;
    }
    if (!r.settings.fill && open) {
        snprintf(b, sizeof(b), "Waiting for %d more player%s: the fight starts with every seat taken.", open, open == 1 ? "" : "s");
        return b;
    }
    if (r.player_count < 2) return "Waiting for another player...";
    if (ready) return "Waiting for the others to ready up...";
    if (!open) return "Ready up: when everyone is, the venue vote starts.";
    return open == 1 ? "Ready up: when everyone is, the vote starts and a CPU takes the open seat."
                     : "Ready up: when everyone is, the vote starts and CPUs take the open seats.";
}

// The seats, and the cursor on them while the room is in its lobby (`pad` as the page gets it; `live`: the cursor moves).
// `changing(p)`: the player went back to the fighter select. *remove: the slot whose REMOVE was clicked. Returns true when
// an open seat was asked for (A or a click): that press is used up.
template <class Changing>
bool eight_room_cards(ImDrawList *dl, const Frame &f, const Pad &pad, const NetRoom &r, int fighter, bool live, bool kickable,
                      bool rb_room, bool rb_must, unsigned results_slots, Changing changing, int *remove)
{
    const int n = r.seat_count, mine = eight_my_seat(r);
    const bool team = eight_team(r.settings.mode), rb_lockstep = room_rb_not_built(r);
    if (n < NETPLAY_8WAY_MIN) return false;
    // the cursor: on this player's own seat until it is moved, and again after the seat changed
    if (S.seat_mine != mine || strcmp(S.seat_room, r.code)) {
        S.seat_mine = mine;
        S.seat_sel = mine;
        snprintf(S.seat_room, sizeof(S.seat_room), "%s", r.code);
    }
    if (S.seat_sel < 0 || S.seat_sel >= n) S.seat_sel = std::max(0, mine);
    // the player under the cursor left (or was removed): back to the own seat, or the next A would sit there, not ready
    if (S.seat_taken && r.seats[S.seat_sel] == NETPLAY_SEAT_OPEN) S.seat_sel = std::max(0, mine);
    if (live) {
        const int dx = (pad.right ? 1 : 0) - (pad.left ? 1 : 0), dy = (pad.down ? 1 : 0) - (pad.up ? 1 : 0);
        if (dx || dy) S.seat_sel = ewr_move(S.seat_sel, n, team, dx, dy);
    }
    S.seat_taken = r.seats[S.seat_sel] >= 0;
    int ask = -1;
    for (int side = 0; team && side < 2; side++) {
        EwBox s = ewr_strip(side, n);
        rect(dl, f, s.x, s.y, s.w, s.h, SIDE_COL[side], 5);
        text(dl, f, g_title, 12, s.x + s.w / 2, s.y + 0.5f, WHITE, side ? "TEAM 2" : "TEAM 1", CENTER, 1.0f);
    }
    for (int i = 0; i < n; i++) {
        const EwBox b = ewr_card(EWR_ROOM, i, n, team);
        const float cx = b.x + b.w / 2;
        if (live && mouse_pick(f, b.x, b.y, b.w, b.h)) { S.seat_sel = i; S.seat_taken = r.seats[i] >= 0; }
        const bool here = live && S.seat_sel == i;
        const NetRoomPlayer *p = eight_player(r, i);
        if (!p) {
            const bool cpu = r.seats[i] == NETPLAY_SEAT_CPU;
            glass(dl, f, b.x, b.y, b.w, b.h, 9, IM_COL32(10, 10, 13, 255), 0.62f);
            if (cpu) {
                text(dl, f, g_title, 26, cx, b.y + b.h / 2 - 25, with_alpha(CREAM, 0.7f), "CPU", CENTER, 1.0f);
                text(dl, f, g_title, 11, cx, b.y + b.h / 2 + 8, GREY, upper(cpu_level_text(r.settings.cpu_level)).c_str(), CENTER, 0.6f);
            } else {
                text(dl, f, g_hand, 15, cx, b.y + b.h / 2 - 21, with_alpha(ORANGE, 0.6f), "OPEN SEAT", CENTER, 0.8f);
                text(dl, f, g_title, 11, cx, b.y + b.h / 2, here ? CREAM : GREY,
                     here ? pad_text("press {a} to sit here").c_str() : r.settings.fill ? "a player, or a CPU" : "waiting for a player", CENTER, 0.6f);
                if (live && (mouse_click(f, b.x, b.y, b.w, b.h) || (here && pad.a))) ask = i;
            }
        } else {
            EightCard c;
            c.you = p->slot == r.you;
            c.fighter = p->fighter != 0xFF && (!c.you || room_fighter_fits(r, p->fighter)) ? p->fighter : c.you ? fighter : -1;
            const bool picking = changing(*p);
            c.name = p->name;
            c.label = picking ? "choosing again" : c.fighter >= 0 ? fighter_label(c.fighter, p->slot) : "choosing";
            c.ping = room_ping(p->slot);
            c.host = p->slot == r.host;
            c.muted = !c.you && voice_player_volume(p->slot) == 0;
            c.look = social_enabled() ? look_of(room_account_of(p->name)) : nullptr;
            if (rb_room) {
                int v = room_rb(p->slot);
                if (v >= 0 && (!rb_must || (v & (rb_lockstep ? NETPLAY_RB_NOT_BUILT : 2)))) {
                    c.tag = (v & 1) ? "ROLLBACK" : rb_must && !rb_lockstep ? "RESTART" : "LOCKSTEP";
                    c.tag_col = (v & 1) ? GREEN : GREY;
                }
            }
            if (r.phase == 2 && p->slot < 32 && (results_slots & (1u << p->slot))) { c.plate = "ON RESULTS"; c.plate_col = IM_COL32(60, 60, 66, 230); }
            else if (p->ready && r.phase != 2) { c.plate = "READY"; c.plate_col = with_alpha(RED, 0.9f); }
            else if (picking) { c.plate = "CHANGING"; c.plate_col = IM_COL32(120, 60, 14, 230); }
            eight_card(dl, f, b, c);
        }
        if (here) selector(dl, f, b.x, b.y, b.w, b.h);
        // build 97's REMOVE, for the host: on the card under the mouse or the cursor
        if (p && kickable && p->slot != r.you && (here || mouse_in(f, b.x, b.y, b.w, b.h))) {
            const float rx = b.x + b.w - 63, ry = b.y + 52, rw = 58, rh = 16;
            const bool on = mouse_in(f, rx, ry, rw, rh);
            rect(dl, f, rx, ry, rw, rh, on ? IM_COL32(190, 24, 40, 240) : IM_COL32(110, 14, 26, 225), 4);
            text(dl, f, g_title, 11, rx + rw / 2, ry + 1.5f, WHITE, "REMOVE", CENTER, 1.0f);
            if (mouse_click(f, rx, ry, rw, rh)) *remove = p->slot;
        }
    }
    if (ask < 0) return false;
    if (gallery_on()) return true;
    fprintf(stderr, "[ONLINE] 8-way: asking for seat %d (now %d)\n", ask, mine);
    netplay_lobby_seat(ask);
    return true;
}

// ---- the versus screen ----

void versus_venue(ImDrawList *dl, const Frame &f, int venue, float x, float y, float w, float photo, bool row);
void versus_mark(ImDrawList *dl, const Frame &f, float cx, float cy, float size, float s);
void shift_fade(ImDrawList *dl, const Frame &f, int from, float dx, float dy, float alpha);
float ease_out(float t);

void eight_versus(ImDrawList *dl, const Frame &f, const NetVersus &v, float t)
{
    int order[NETPLAY_8WAY_MAX], n = std::min(v.count, (int)NETPLAY_8WAY_MAX), at = 0, k;
    const bool team = v.room_mode == NETPLAY_MODE_8TEAM || is_team(v.type);
    // a card for each fighter: a team fight's sides a row each (the game's slots mix them)
    for (int side = 0; side < 2; side++)
        for (int i = 0; i < n; i++) if ((team && v.side[i] == 1 ? 1 : 0) == side && at < NETPLAY_8WAY_MAX) order[at++] = i;
    for (int s = 0; s < n; s++) {
        const int i = order[s];
        const EwBox b = ewr_card(EWR_VERSUS, s, n, team);
        EightCard c;
        k = dl->VtxBuffer.Size;
        c.fighter = v.fighter[i];
        c.you = i == v.you && !v.cpu[i];
        c.name = v.cpu[i] ? "CPU" : v.name[i][0] ? v.name[i] : "?";
        c.label = online_fighter_name(v.fighter[i]);
        c.ping = v.cpu[i] ? -1 : v.ping[i];
        c.look = v.cpu[i] || !social_enabled() ? nullptr : look_of(room_account_of(v.name[i]));
        c.side = team ? v.side[i] == 1 : -1;
        eight_card(dl, f, b, c);
        float e = ease_out((t - 0.05f - 0.05f * s) / 0.45f);
        shift_fade(dl, f, k, 0, (ewr_row(s, n, team) ? 40.0f : -40.0f) * (1 - e), e);
    }
    k = dl->VtxBuffer.Size;
    float e = ease_out((t - 0.40f) / 0.30f);
    for (int side = 0; side < 2; side++) {      // beside the venue: VS, a team fight's sides over and under it
        const EwBox b = ewr_beside(side);
        const float cx = b.x + b.w / 2;
        if (team) {
            rect(dl, f, b.x, b.y, b.w, 15, SIDE_COL[0], 5);
            text(dl, f, g_title, 12, cx, b.y + 0.5f, WHITE, "TEAM 1", CENTER, 1.0f);
            rect(dl, f, b.x, b.y + b.h - 15, b.w, 15, SIDE_COL[1], 5);
            text(dl, f, g_title, 12, cx, b.y + b.h - 14.5f, WHITE, "TEAM 2", CENTER, 1.0f);
        }
        versus_mark(dl, f, cx, b.y + b.h / 2, team ? 26 : 40, 1.0f + 0.35f * (1 - e));
    }
    shift_fade(dl, f, k, 0, 0, e);
    k = dl->VtxBuffer.Size;
    const EwBox b = ewr_venue();
    versus_venue(dl, f, v.venue, b.x, b.y, b.w, b.h - 12, true);
    e = ease_out((t - 0.50f) / 0.40f);
    shift_fade(dl, f, k, 0, 16 * (1 - e), e);
}

// ---- Quick Match ----

std::string eight_quick_line(int type)
{
    return eight_team(type) ? "4 VS 4, CPU FIGHTERS FILL UP" : "UP TO 8 FIGHTERS, CPU FIGHTERS FILL UP";
}

// Who waits for this mode right now: the players of its open Quick Match rooms, on every server (this one's list and
// the others', asked again every few seconds while the hub shows the mode).
int eight_waiting(int mode)
{
    static NetServerRoom list[48];
    static unsigned long long asked;
    if (gallery_on()) return G.eight_waiting;
    if (lobby_caps() < 0) return 0;
    unsigned long long now = GetTickCount64();
    if (!asked || now - asked > 4000) { asked = now; netplay_lobby_list(0xFF); netservers_fetch_rooms(); }
    int n = list_rooms(list, 48), waiting = 0;
    for (int i = 0; i < n; i++)
        if (list[i].room.mode == mode && list[i].room.phase == 0 && !strncmp(list[i].room.name, "Quick: ", 7)) waiting += list[i].room.players;
    return waiting;
}

// The hub's plate for it, where the other modes have their STANDARD | COMMUNITY switch.
void eight_waiting_plate(ImDrawList *dl, const Frame &f, float cx, float y, int type, bool bright)
{
    const int n = eight_waiting(type);
    std::string s = n > 0 ? std::to_string(n) + (n == 1 ? " PLAYER WAITING" : " PLAYERS WAITING") : "NOBODY WAITING RIGHT NOW";
    const float w = text_width(f, g_title, 12, s.c_str()) + 34;
    rect(dl, f, cx - w / 2, y - 2, w, 24, IM_COL32(0, 0, 0, 190), 5);
    dl->AddCircleFilled(f.p(cx - w / 2 + 12, y + 10), 3.4f * f.s(), with_alpha(n > 0 ? GREEN : GREY, bright ? 1.0f : 0.7f));
    text(dl, f, g_title, 12, cx + 7, y + 4, with_alpha(n > 0 ? CREAM : GREY, bright ? 1.0f : 0.7f), s.c_str(), CENTER, 0.8f);
}
