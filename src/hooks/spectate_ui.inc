// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// The spectator overlay: what a watcher of a room's match sees over the fight (netplay_watch_info). Only a PC that
// watches as a spectator ever has it; the fighters' games never do. Drawing only: it reads what this PC has received
// already (ROOM, TSET, the chat, the tournament page's answers) and writes nothing to the game or the match.
//
//   top     LIVE and the tournament's name | the round, best of N, the game's number, both players with their Discord
//           picture, the games won in boxes and dots | how many watch. A room without a tournament set shows its name and
//           the players' wins in a row instead. Three or four fighters: their names in one line.
//   notice  "You joined at game 3", for a few seconds after coming in the middle
//   bottom  the chat's last lines (social_ui.inc draws them, further out and one more of them), the buttons: hide, chat,
//           quick chat, leave
//
// Hidden (X, or H on the keyboard; kept until the game closes) nothing at all is drawn over the fight, the name tags,
// the start countdown and the notices included (pc_ui.cpp): only the game's picture, for streams. X or H bring it back.
// An 8-way fight has no bar (its panels stand at the picture's top) and a King of the Hill fight keeps its own strip.
//
// The pictures: the social features' avatars (social_ui.inc: fetched and decoded on a thread of social.cpp's), asked for
// while the versus screen is up. A player without one, or who does not show it, has the fighter's portrait, which the
// versus screen has loaded already. The rules (places, which game of the set this fight is, the keys): spectate_rules.h.
//
// Tests: RECOMP_TEST_SPECTATE_KEYS="8:hide,12:hide,20:leave" presses the keys so many seconds into the watched fight.
// Gallery pages: spectate, spectate-late, spectate-room, spectate-long, spectate-team, spectate-typing (a set's),
// spectate-typing-room, spectate-leave, spectate-hidden, over a stand-in with the fight HUD's boxes at their places.

struct SpecTournament {
    unsigned match = 0;             // TSET's match id
    bool found = false;
    std::string name;
    long long acct[2] = { 0, 0 };   // by side (room slot 0 is side 1)
};

struct SpecNet {                    // the lookup's thread hands its answer over here
    std::mutex mu;
    std::atomic<int> busy{0};
    SpecTournament got;
} SPN;

struct SpecShow {                   // one frame's content
    SpecPlan plan = {};
    int count = 2;
    std::string name[SPEC_FIGHTERS];
    int fighter[SPEC_FIGHTERS] = { 0, 0, 0, 0 };
    int side[SPEC_FIGHTERS] = { -1, -1, -1, -1 };
    const Tex *pic[2] = { nullptr, nullptr };
    std::string head, tournament, under[2];
    bool set = false;               // the score is known
    int best_of = 0, wins[2] = { 0, 0 }, watchers = 0;
    std::string note;
    float note_a = 0;
    bool armed = false, chat = false, quick = false;
};

struct SpecUi {
    bool here = false, up = false;  // a match is watched; its fight is on screen and has the overlay (hidden or not)
    NetWatchInfo w = {};
    NetRoom room = {};              // as last heard: the room may close while its last fight still runs here
    NetTSet tset = {};
    SpecSet set = {};
    SpecKeys keys = {};
    // the tournament behind the set
    SpecTournament tn;
    unsigned long long tn_asked = 0;
    int tn_tries = 0;
    // each player's account, looked up again every second until known
    std::string acct_name[2];
    long long acct[2] = { 0, 0 };
    unsigned long long acct_at[2] = { 0, 0 }, list_asked = 0;
    int list_tries = 0;
    // the notice
    unsigned noted = 0;             // the fight it was decided for
    std::string note;
    unsigned long long note_at = 0;
    unsigned logged = 0;
    // tests
    std::vector<std::pair<float, int>> test;    // seconds, 0 hide or 1 leave
    bool test_parsed = false;
    unsigned long long test_at = 0;
    size_t test_next = 0;
    // the gallery
    bool sample = false, sample_typing = false, sample_hidden = false;
    SpecShow show;
    std::vector<NetChatLine> lines;
    Tex face[2];
} SP;

const unsigned long long SPEC_JOINED_MS = 6000;

FightPicture spec_picture(ImVec2 display)
{
    FightPicture pic;
    pic.w = display.x;
    pic.h = display.y;
    pic.wide = ws_aspect();
    pic.stretch = pic.wide <= 0.0f && pc_display("aspect", 0) == 1;
    pic.hud_centred = ws_hud_mode() == WS_HUD_CENTERED;
    return pic;
}

// The overlay is this fight's (also while hidden); for the chat and the name tags.
bool spec_up() { return SP.up; }
bool spec_hidden() { return SP.up && SP.keys.hidden != 0; }
bool spec_chat_place(ImVec2 display, float *dx, float *dy)
{
    SpecPlan p;
    *dx = *dy = 0;
    if (!SP.up) return false;
    FightPicture pic = spec_picture(display);
    if (!spectate_plan(&pic, SP.w.count, &p)) return false;
    *dx = p.chat_dx;
    *dy = p.chat_dy;
    return true;
}

const char *spec_chat_note()
{
    if (!SP.up) return nullptr;
    NetTSet t;
    bool set = netplay_lobby_tset(&t) != 0;
    return spectate_chat_note(set ? t.match : 0, t.state == NETTSET_OVER);
}

// ---- the tournament's name and the players' accounts: TSET has neither ----

bool spec_find(const TbDoc &d, unsigned match, SpecTournament *out)
{
    if (!d.tourneys) return false;
    for (int i = 0; i < d.matches; i++)
        if (d.m[i].id == (long long)match) {
            out->match = match;
            out->found = true;
            out->name = d.t[0].name;
            out->acct[0] = d.m[i].acct[0];
            out->acct[1] = d.m[i].acct[1];
            return true;
        }
    return false;
}

// Its own thread: the running tournaments' brackets, until one has the match.
void spec_ask(unsigned match)
{
    if (SPN.busy.exchange(1)) return;
    std::thread([match]() {
        SpecTournament found;
        try {
            std::vector<char> buf(TN_ANSWER);
            auto d = std::make_shared<TbDoc>();
            std::vector<long long> ids;
            if (account_call("GET", "/api/game/tournaments", nullptr, buf.data(), (int)buf.size(), 0, nullptr) == 200 &&
                tb_parse(buf.data(), (int)strnlen(buf.data(), buf.size()), d.get()))
                for (int i = 0; i < d->tourneys && ids.size() < 6; i++)
                    if (d->t[i].status == TB_RUNNING) ids.push_back(d->t[i].id);
            for (long long id : ids) {
                std::string path = "/api/game/tournaments/" + std::to_string(id);
                if (account_call("GET", path.c_str(), nullptr, buf.data(), (int)buf.size(), 0, nullptr) != 200) continue;
                if (tb_parse(buf.data(), (int)strnlen(buf.data(), buf.size()), d.get()) && spec_find(*d, match, &found)) break;
            }
        } catch (...) {
            found = SpecTournament();
        }
        fprintf(stderr, "[SPECTATE] match %u: %s\n", match, found.found ? "its tournament is found" : "no running tournament has it");
        if (found.found) {
            std::lock_guard<std::mutex> lock(SPN.mu);
            SPN.got = found;
        }
        SPN.busy = 0;
    }).detach();
}

void spec_tournament(unsigned match)
{
    unsigned long long now = GetTickCount64();
    if (SP.tn.match != match) {
        SP.tn = SpecTournament();
        SP.tn.match = match;
        SP.tn_asked = 0;
        SP.tn_tries = 0;
    }
    if (!match || SP.tn.found) return;
    if (TN.doc && spec_find(*TN.doc, match, &SP.tn)) return;       // the tournament page is where most watchers come from
    {
        std::lock_guard<std::mutex> lock(SPN.mu);
        if (SPN.got.found && SPN.got.match == match) { SP.tn = SPN.got; return; }
    }
    if (SP.tn_tries < 3 && !SPN.busy && (!SP.tn_asked || now - SP.tn_asked > 30000)) {
        SP.tn_asked = now;
        SP.tn_tries++;
        spec_ask(match);
    }
}

// The account of fighter i (0, 1); 0 unknown. The bracket's, else the one behind the room slot or the name.
long long spec_account(int i)
{
    int slot = SP.w.slot[i];
    if (slot < 0) return 0;
    if (SP.tn.found && slot < 2 && SP.tn.acct[slot] > 0) return SP.tn.acct[slot];
    std::string name = SP.w.name[i];
    unsigned long long now = GetTickCount64();
    if (SP.acct_name[i] != name) { SP.acct_name[i] = name; SP.acct[i] = 0; SP.acct_at[i] = 0; SP.list_tries = 0; }
    if (SP.acct[i] || (SP.acct_at[i] && now - SP.acct_at[i] < 1000)) return SP.acct[i];
    SP.acct_at[i] = now;
    SP.acct[i] = netplay_room_account(slot);
    if (!SP.acct[i]) SP.acct[i] = room_account_of(name);
    if (!SP.acct[i] && social_enabled()) {      // everyone online, by the name as it is
        int hits = 0;
        for (auto &o : C.v.online_list) if (o.name == name) { SP.acct[i] = o.id; hits++; }
        if (hits != 1) SP.acct[i] = 0;
        if (!hits && SP.list_tries < 5 && (!SP.list_asked || now - SP.list_asked > 30000)) {
            SP.list_asked = now;
            SP.list_tries++;
            social::online_want();
        }
    }
    return SP.acct[i];
}

// The social state and the pictures that arrived: the online screens do this while they are open (chat_begin).
void spec_social()
{
    if (!social_enabled()) return;
    if (social::snapshot(C.v, C.have ? C.v.version : 0xFFFFFFFFu)) C.have = true;
    avatars_update();
}

const Tex *spec_portrait(int fighter)
{
    if (fighter == NETPLAY_CREATED_FIGHTER) return nullptr;
    const Tex *t = &fighter_tex(fighter);
    if (!t->srv && fighter >= FB_FIRST_LOGICAL)
        if (const FighterBanksEntry *e = fighter_banks_find(fighter)) t = &fighter_tex(e->template_fe_id);
    return t->srv && t->w > 0 && t->h > 0 ? t : nullptr;
}

// While the versus screen is up: everything the overlay needs, so the fight itself loads nothing.
void spec_prepare()
{
    static NetWatchInfo w;
    if (gallery_on() || !netplay_watch_info(&w) || w.eight || w.count > SPEC_FIGHTERS) return;
    SP.w = w;
    NetTSet t;
    spec_tournament(netplay_lobby_tset(&t) ? t.match : 0);
    spec_social();
    if (w.count == 2)
        for (int i = 0; i < 2; i++) {
            if (long long id = spec_account(i)) avatar_ask(id);
            spec_portrait(w.fighter[i]);
        }
    static const char *const art[] = { "ui/button_x.png", "ui/button_b.png", "ui/ps_square.png", "ui/ps_circle.png" };
    for (const char *a : art) tex(a);
}

// ---- drawing ----

// A round picture: the player's (tex), or the fighter's portrait, its upper part; without either the initials.
void spec_face(ImDrawList *dl, const Frame &f, float cx, float cy, float r, const Tex *pic, int fighter, const std::string &name,
               ImU32 ring)
{
    ImVec2 c = f.p(cx, cy);
    float rs = r * f.s();
    ImVec2 a(c.x - rs, c.y - rs), b(c.x + rs, c.y + rs);
    dl->AddCircleFilled(c, rs + 1.4f * f.s(), IM_COL32(0, 0, 0, 200), 40);
    const Tex *p = pic && pic->srv ? nullptr : spec_portrait(fighter);
    if (pic && pic->srv) {
        dl->AddImageRounded((ImTextureID)(intptr_t)pic->srv, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rs);
    } else if (p) {
        dl->AddCircleFilled(c, rs, IM_COL32(46, 40, 38, 255), 40);
        dl->AddImageRounded((ImTextureID)(intptr_t)p->srv, a, b, ImVec2(0, 0), ImVec2(1, std::min(1.0f, p->w / p->h)),
                            IM_COL32_WHITE, rs);
    } else {
        draw_avatar(dl, f, cx, cy, r, 0, name);
    }
    dl->AddCircle(c, rs, ring, 40, 1.2f * f.s());
}

void spec_plate(ImDrawList *dl, const Frame &f, const SpecShow &s)
{
    const SpecPlan &p = s.plan;
    const float y = SPEC_BAR_Y, h = SPEC_BAR_H, cx = 320;
    glass(dl, f, p.plate_x, y, p.plate_w, h, 7, IM_COL32(8, 8, 11, 255), 0.78f);
    float hw = p.plate_w - 4 * p.avatar_rad * p.round - 24;
    if (s.count != 2) {
        // three or four: no pictures, the names in one line
        tn_text(dl, f, g_title, 8, 5.5f, cx, y + 3, p.plate_w - 20, TSET_GOLD, s.head, CENTER, 0.7f);
        std::string all;
        for (int i = 0; i < s.count; i++) {
            bool with = i && s.side[i] >= 0 && s.side[i] == s.side[i - 1];
            all += (i ? with ? " & " : "  VS  " : "") + tn_upper(s.name[i]);
        }
        tn_text(dl, f, g_title, 14, 7, cx, y + 13, p.plate_w - 20, WHITE, all, CENTER, 1.0f);
        return;
    }
    static const ImU32 col[2] = { CREW_RED, CREW_BLUE };
    tn_text(dl, f, g_title, 7.5f, 5, cx, y + 2.5f, hw, TSET_GOLD, s.head, CENTER, 0.6f);
    int needed = s.set ? spectate_needed(s.best_of) : 0;
    bool dots = needed > 0 && needed <= SPEC_DOTS, below = dots || !s.under[0].empty() || !s.under[1].empty();
    for (int i = 0; i < 2; i++) {
        bool left = i == 0;
        float x = left ? p.name_l : p.name_r;
        spec_face(dl, f, left ? p.avatar_l : p.avatar_r, p.avatar_y, p.avatar_rad, s.pic[i], s.fighter[i], s.name[i], col[i]);
        tn_text(dl, f, g_title, 12, 7, x, y + (below ? 11.5f : 13.5f), p.name_w, WHITE, tn_upper(s.name[i]), left ? LEFT : RIGHT, 0.9f);
        if (dots) {
            for (int k = 0; k < needed; k++) {
                float dx = (3 + 7.5f * k) * p.round;
                ImVec2 c = f.p(left ? x + dx : x - dx, y + 27.5f);
                if (k < s.wins[i]) dl->AddCircleFilled(c, 2.4f * f.s(), TSET_GOLD, 16);
                else dl->AddCircle(c, 2.1f * f.s(), IM_COL32(200, 196, 186, 170), 16, 0.8f * f.s());
            }
        } else if (!s.under[i].empty()) {
            tn_text(dl, f, g_title, 7, 5, x, y + 24, p.name_w, TSET_GOLD, s.under[i], left ? LEFT : RIGHT, 0.6f);
        }
    }
    if (s.set) {
        for (int i = 0; i < 2; i++) {
            float x = i ? p.score_r : p.score_l;
            rect(dl, f, x, p.score_y, p.score_w, p.score_h, IM_COL32(0, 0, 0, 170), 3);
            rect(dl, f, x, p.score_y + p.score_h - 2, p.score_w, 2, col[i], 0);
            char n[8];
            snprintf(n, sizeof(n), "%d", s.wins[i]);
            text(dl, f, g_title, 14, x + p.score_w / 2, p.score_y, s.wins[i] > s.wins[1 - i] ? TSET_GOLD : WHITE, n, CENTER, 0.8f);
        }
    } else {
        text(dl, f, g_stencil, 16, cx, p.score_y - 1, with_alpha(CREAM, 0.8f), "VS", CENTER, 1.0f);
    }
}

void spec_sides(ImDrawList *dl, const Frame &f, const SpecShow &s)
{
    const SpecPlan &p = s.plan;
    const float y = SPEC_BAR_Y;
    if (p.side_w < 40) return;
    float lw = text_width(f, g_title, 9, "LIVE") + 16, size = 10, tw = 0;
    std::string t;
    if (!s.tournament.empty()) {
        t = tn_fit(f, g_title, size, 7, tn_upper(s.tournament), p.side_w - 14);
        tw = text_width(f, g_title, size, t.c_str());
    }
    float w = std::max(lw + 10, tw + 14);
    glass(dl, f, p.side_l, y, w, t.empty() ? 18 : SPEC_BAR_H, 6, IM_COL32(8, 8, 11, 255), 0.72f);
    rect(dl, f, p.side_l + 5, y + 3, lw, 12, with_alpha(RED, 0.95f), 3);
    dl->AddCircleFilled(f.p(p.side_l + 5 + 5.5f, y + 9), 2.4f * f.s(), (GetTickCount64() / 600) % 2 ? WHITE : with_alpha(WHITE, 0.35f), 12);
    text(dl, f, g_title, 9, p.side_l + 5 + 11, y + 5.2f, WHITE, "LIVE", LEFT, 0.7f);
    if (!t.empty()) text(dl, f, g_title, size, p.side_l + 7, y + 17.5f + (10 - size) * 0.5f, CREAM, t.c_str(), LEFT, 0.8f);
    if (s.watchers > 0) {
        char n[24];
        snprintf(n, sizeof(n), "%d WATCHING", s.watchers);
        float ww = text_width(f, g_title, 9, n) + 14;
        if (ww > p.side_w) return;
        glass(dl, f, p.side_r - ww, y, ww, 18, 6, IM_COL32(8, 8, 11, 255), 0.72f);
        text(dl, f, g_title, 9, p.side_r - ww / 2, y + 5.4f, CREAM, n, CENTER, 0.7f);
    }
}

// The buttons, bottom middle (who talks stands at the bottom left): a pad's button with the key behind the word.
void spec_hints(ImDrawList *dl, const Frame &f, const SpecShow &s)
{
    const float k = 0.66f, fs = 13 * k, gap = 12, h = 16 * k;
    const char *stop = s.armed ? "PRESS AGAIN TO LEAVE" : "LEAVE (ESC)";
    std::string chat = std::string(fight_pad_name()) + " / ENTER", quick = quick_button_name();
    auto glyph_w = [&](const char *word) { return 20 * k * s.plan.round + 2 + text_width(f, g_title, fs, word); };
    auto key_w = [&](const std::string &key, const char *word) {
        return text_width(f, g_body, 8, key.c_str()) + 10 + text_width(f, g_title, fs, word);
    };
    float w = glyph_w("HIDE OVERLAY (H)") + gap + glyph_w(stop);
    if (s.chat) w += key_w(chat, "CHAT") + gap;
    if (s.quick) w += key_w(quick, "QUICK CHAT") + gap;
    float x = 320 - w / 2, y = s.plan.hint_y;
    rect(dl, f, x - 7, y - 4, w + 14, h + 5, IM_COL32(0, 0, 0, 120), 5);
    auto glyph = [&](const char *button, const char *word) {
        Frame g = f;                // the shared hint at two thirds, its corner here
        g.o = f.p(x, y);
        g.sx = f.sy * k;            // the glyph stays round in a stretched picture
        g.sy = f.sy * k;
        hint(dl, g, 0, 0, button, word);
        x += glyph_w(word) + gap;
    };
    auto key = [&](const std::string &name, const char *word) {
        float kw = text_width(f, g_body, 8, name.c_str()) + 6;
        rect(dl, f, x, y - 0.6f, kw, h - 1, IM_COL32(70, 70, 70, 230), 2);
        text(dl, f, g_body, 8, x + kw / 2, y + 0.8f, WHITE, name.c_str(), CENTER, 0);
        text(dl, f, g_title, fs, x + kw + 4, y + k, WHITE, word, LEFT, 0.7f);
        x += key_w(name, word) + gap;
    };
    glyph("x", "HIDE OVERLAY (H)");
    if (s.chat) key(chat, "CHAT");
    if (s.quick) key(quick, "QUICK CHAT");
    glyph("b", stop);
}

void spec_note(ImDrawList *dl, const Frame &f, float y, const std::string &line, float a)
{
    if (a <= 0.01f || line.empty()) return;
    float w = text_width(f, g_title, 12, line.c_str()) + 24;
    rect(dl, f, 320 - w / 2, y, w, 19, IM_COL32(0, 0, 0, (int)(175 * a)), 6);
    text(dl, f, g_title, 12, 320, y + 3.9f, with_alpha(TSET_GOLD, a), line.c_str(), CENTER, 0.8f);
}

void spec_draw(ImDrawList *dl, const Frame &f, const SpecShow &s, bool typing)
{
    spec_plate(dl, f, s);
    spec_sides(dl, f, s);
    spec_note(dl, f, s.plan.note_y, s.note, s.note_a);
    if (!typing) spec_hints(dl, f, s);
}

std::string spec_hidden_line() { return pad_text("Overlay hidden: {X} or H shows it again"); }

// ---- the live fight ----

void spec_test_keys(bool *hide, bool *leave)
{
    if (!SP.test_parsed) {
        SP.test_parsed = true;
        for (const char *e = getenv("RECOMP_TEST_SPECTATE_KEYS"); e && *e;) {
            const char *c = strchr(e, ':'), *n = strchr(e, ',');
            if (c && (!n || c < n)) SP.test.push_back({ (float)atof(e), c[1] == 'l' ? 1 : 0 });
            e = n ? n + 1 : nullptr;
        }
    }
    if (SP.test_next >= SP.test.size() || !SP.w.fight) return;
    unsigned long long now = GetTickCount64();
    if (!SP.test_at) SP.test_at = now;
    const auto &k = SP.test[SP.test_next];
    if ((float)(now - SP.test_at) / 1000.0f < k.first) return;
    SP.test_next++;
    *(k.second ? leave : hide) = true;
    fprintf(stderr, "[SPECTATE] test: %s pressed\n", k.second ? "leave" : "hide");
}

// The set as TSET has it now, for spectate_set.
SpecSetNow spec_set_now(const NetTSet &t)
{
    SpecSetNow n = {};
    n.match = t.match;
    n.playing = t.state == NETTSET_PLAYING;
    n.over = t.state == NETTSET_OVER;
    n.best_of = t.best_of;
    n.game = t.game;
    n.wins[0] = t.wins[0];
    n.wins[1] = t.wins[1];
    n.games = t.game_count;
    n.last_winner = -1;
    if (t.game_count > 0) {
        const NetTSetGame &g = t.games[t.game_count - 1];
        if (g.how != NETTSET_DRAW && (g.winner == 0 || g.winner == 1)) n.last_winner = g.winner;
    }
    return n;
}

void spec_fill(SpecShow &s, bool toast)
{
    unsigned long long now = GetTickCount64();
    const NetWatchInfo &w = SP.w;
    NetTSet t;
    bool in_set = netplay_lobby_tset(&t) != 0 && t.match != 0;
    if (in_set) SP.tset = t;
    else if (SP.set.have && SP.set.fight == w.fight) { t = SP.tset; in_set = true; }
    s.count = w.count;
    for (int i = 0; i < w.count && i < SPEC_FIGHTERS; i++) {
        s.name[i] = w.name[i];
        s.fighter[i] = w.fighter[i];
        s.side[i] = w.side[i];
    }
    s.watchers = std::max(SP.room.watchers, SP.room.spectator_count);
    s.chat = room_chat_state() == 1;
    s.quick = s.chat && fight_quick_allowed(SP.room);
    s.armed = spectate_leave_armed(&SP.keys, now) != 0;
    if (in_set) {
        SpecSetNow sn = spec_set_now(t);
        spectate_set(&SP.set, w.fight, &sn);
        spec_tournament(t.match);
        char head[160];
        spectate_headline(textfold_display(t.round), t.best_of, SP.set.have ? SP.set.game : 0, head, (int)sizeof(head));
        s.head = head;
        s.set = SP.set.have != 0;
        s.best_of = t.best_of;
        for (int i = 0; i < 2; i++) s.wins[i] = w.slot[i] == 0 || w.slot[i] == 1 ? SP.set.wins[w.slot[i]] : 0;
        if (SP.tn.found) s.tournament = SP.tn.name;
    } else {
        spectate_set(&SP.set, w.fight, nullptr);
        const char *room = SP.room.settings.name;
        s.head = !room[0] ? "PRIVATE ROOM" : !strncmp(room, "Quick: ", 7) ? "QUICK MATCH" : tn_upper(room);
        for (int i = 0; i < 2; i++)
            if (w.slot[i] >= 0) {
                char streak[24] = "";
                hud_streak_label(hud_stats_streak(w.room_key, w.name[i]), streak, sizeof(streak));
                s.under[i] = streak;
            }
    }
    long long id[2] = { 0, 0 };
    if (w.count == 2)
        for (int i = 0; i < 2; i++)
            if ((id[i] = spec_account(i)) != 0)
                if (AvatarTex *a = avatar_ask(id[i])) s.pic[i] = &a->tex;
    // the notice: decided once a fight, once this PC has caught up with it and nothing else is said
    if (SP.noted != w.fight && w.fight && !w.catching && !toast && (!in_set || SP.set.have)) {
        char line[64];
        SP.noted = w.fight;
        SP.note.clear();
        if (spectate_joined(w.late, in_set ? SP.set.match : 0, SP.set.game, SP.set.seen_match, SP.set.seen_game, line, (int)sizeof(line))) {
            SP.note = line;
            SP.note_at = now;
        }
    }
    if (SP.noted == w.fight && !SP.note.empty() && now - SP.note_at < SPEC_JOINED_MS && !toast) {
        float age = (float)(now - SP.note_at);
        s.note = SP.note;
        s.note_a = std::min(std::min(1.0f, age / 250.0f), (SPEC_JOINED_MS - age) / 700.0f);
    }
    if (SP.logged != w.fight && w.fight && (!in_set || SP.set.have) && !w.catching) {
        SP.logged = w.fight;
        fprintf(stderr, "[SPECTATE] overlay over fight %08X: %d fighters, set %u game %d (%d-%d), %d watching, tournament %s, "
                "accounts %lld and %lld, notice \"%s\"\n", w.fight, w.count, in_set ? t.match : 0, s.set ? SP.set.game : 0,
                s.wins[0], s.wins[1], s.watchers, s.tournament.empty() ? "unknown" : "known", id[0], id[1], s.note.c_str());
    }
}

}   // namespace
namespace online_screen {

// Once a frame, with the overlay closed and no versus screen up: true while this PC watches a fight that has the
// overlay, hidden or not (its keys are read either way).
bool spectate_wanted()
{
    SP.up = false;
    SP.here = !gallery_on() && netplay_watch_info(&SP.w) != 0;
    if (!SP.here) return false;
    SP.up = SP.w.up && !SP.w.eight && SP.w.count <= SPEC_FIGHTERS;
    return SP.up;
}

bool spectate_hidden() { return spec_hidden(); }

void draw_spectate(ImDrawList *dl, ImVec2 display, bool toast)
{
    if (!SP.up) return;
    unsigned long long now = GetTickCount64();
    bool typing = FC.typing || (QW.open && QW.where == QW_FIGHT);
    bool hide = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) || ImGui::IsKeyPressed(ImGuiKey_H, false);
    bool leave = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    int was = SP.keys.hidden;
    spec_test_keys(&hide, &leave);
    if (spectate_keys(&SP.keys, hide, leave, typing || C.kb, now)) {
        fprintf(stderr, "[SPECTATE] leaving the watched fight\n");
        netplay_spectate_stop();
    }
    if (was != SP.keys.hidden) fprintf(stderr, "[SPECTATE] overlay %s\n", SP.keys.hidden ? "hidden" : "shown");
    static NetRoom now_room;
    lobby_room(&now_room);
    if (now_room.in_room) SP.room = now_room;
    spec_social();
    SpecShow s;
    FightPicture pic = spec_picture(display);
    if (!spectate_plan(&pic, SP.w.count, &s.plan)) return;
    Frame f = menu_frame(display);
    spec_fill(s, toast);        // hidden too: the set's numbers are taken once a fight
    if (!SP.keys.hidden) spec_draw(dl, f, s, typing);
    else if (spectate_note_up(&SP.keys, now)) spec_note(dl, f, 446, spec_hidden_line(), 1.0f);
}

}   // namespace online_screen
namespace {

// ---- the gallery ----

bool spec_gallery(const std::string &p)
{
    SP.sample = false;
    if (p.compare(0, 8, "spectate") != 0) return false;
    const auto &list = roster();
    auto fid = [&](int i) { return list.empty() ? 0 : list[(size_t)(i * 7 + 3) % list.size()].id; };
    S.page = HUB;
    SP.sample = true;
    SP.sample_typing = p == "spectate-typing" || p == "spectate-typing-room";
    SP.sample_hidden = p == "spectate-hidden";
    if (!SP.face[0].srv)        // two made-up pictures, the size of the service's
        for (int k = 0; k < 2; k++) {
            std::vector<unsigned char> px(64 * 64 * 4);
            for (int y = 0; y < 64; y++)
                for (int x = 0; x < 64; x++) {
                    unsigned char *q = &px[(size_t)(y * 64 + x) * 4];
                    bool eye = (y > 22 && y < 30) && ((x > 16 && x < 25) || (x > 39 && x < 48)), mouth = y > 42 && y < 47 && x > 20 && x < 44;
                    q[0] = (unsigned char)(eye || mouth ? 20 : k ? 60 : 226);
                    q[1] = (unsigned char)(eye || mouth ? 20 : 120 + y);
                    q[2] = (unsigned char)(eye || mouth ? 24 : k ? 220 : 60);
                    q[3] = 255;
                }
            make_texture(px, 64, 64, SP.face[k]);
        }
    SpecShow &s = SP.show;
    s = SpecShow();
    s.name[0] = "Ann";
    s.name[1] = "Brooklyn Ben";
    for (int i = 0; i < SPEC_FIGHTERS; i++) s.fighter[i] = fid(i);
    s.pic[0] = &SP.face[0];
    s.pic[1] = &SP.face[1];
    s.set = true;
    s.best_of = 5;
    s.wins[0] = 2;
    s.wins[1] = 1;
    s.watchers = 8;
    s.tournament = "Final Bell";
    s.chat = s.quick = true;
    char head[96];
    spectate_headline("Winners round 1", 5, 4, head, (int)sizeof(head));
    s.head = head;
    if (p == "spectate-late") {
        s.best_of = 3;
        s.wins[0] = s.wins[1] = 1;
        s.pic[1] = nullptr;         // no picture: the fighter's portrait
        spectate_headline("Grand final", 3, 3, head, (int)sizeof(head));
        s.head = head;
        s.note = "You joined at game 3";
        s.note_a = 1;
    } else if (p == "spectate-room" || p == "spectate-typing-room") {
        s.set = false;
        s.best_of = 0;
        s.tournament.clear();
        s.head = "ANN'S ROOM";
        s.under[0] = "(4 WINS)";
        s.watchers = 2;
        s.pic[0] = s.pic[1] = nullptr;
    } else if (p == "spectate-long") {
        s.name[0] = "WWWWWWWWWWWWWWWWWWWWWWWW";
        s.name[1] = "The_Longest_Name_Allowed";
        s.tournament = "The Uptown Invitational Winter Championship 2026";
        spectate_headline("Losers quarterfinal, group B", 9, 9, head, (int)sizeof(head));
        s.head = head;
        s.best_of = 9;
        s.wins[0] = s.wins[1] = 4;
        s.watchers = 128;
    } else if (p == "spectate-team") {
        s.count = 4;
        s.set = false;
        s.tournament.clear();
        s.head = "ANN'S ROOM";
        s.name[2] = "Cal";
        s.name[3] = "Dee";
        s.side[0] = s.side[1] = 0;
        s.side[2] = s.side[3] = 1;
    } else if (p == "spectate-leave") {
        s.armed = true;
    }
    static const char *const said[][2] = { { "Cal", "what a comeback" }, { "Dee", "Ann has the meter, watch this" },
                                           { "Eve", "game 5 incoming" }, { "Fox", "let's gooo" } };
    SP.lines.clear();
    for (int i = 0; i < 4; i++) {
        NetChatLine l = {};
        l.slot = NETPLAY_SLOT_SPECTATOR;
        l.spectator = 1;
        l.mine = i == 1;
        snprintf(l.name, sizeof(l.name), "%s", said[i][0]);
        snprintf(l.text, sizeof(l.text), "%s", said[i][1]);
        l.at = GetTickCount64();
        SP.lines.push_back(l);
    }
    return true;
}

// The page: the fight HUD's boxes at their places (measured in game runs), the overlay over them.
bool spec_gallery_draw(ImDrawList *dl, ImVec2 display)
{
    if (!gallery_on() || !SP.sample) return false;
    Frame f = menu_frame(display);
    SpecShow &s = SP.show;
    FightPicture pic = spec_picture(display);
    if (!spectate_plan(&pic, s.count, &s.plan)) return true;
    const ImU32 box = IM_COL32(190, 60, 40, 120), line = IM_COL32(255, 200, 160, 200);
    auto hud = [&](float x, float y, float w, float h, const char *what) {
        rect(dl, f, x, y, w, h, box);
        frame_rect(dl, f, x, y, w, h, line, 0.7f);
        text(dl, f, g_body, 8, x + 3, y + 1, WHITE, what, LEFT, 0.5f);
    };
    for (int i = 0; i < s.count; i++) {
        float x = i & 1 ? s.plan.x1 - 273 : s.plan.x0 + 51, y = i < 2 ? 37.0f : 375.0f;
        hud(x, y, 222, 16, "the game's name line");
        hud(x, y + 16, 222, 29, "the game's bars");
        hud(i & 1 ? x + 86 : x, y + 46, 136, 20, "score");
    }
    hud(280, 38, 77, 30, "clock");
    if (SP.sample_hidden) { spec_note(dl, f, 446, spec_hidden_line(), 1.0f); return true; }
    spec_draw(dl, f, s, SP.sample_typing);
    std::vector<const NetChatLine *> show;
    for (size_t i = SP.lines.size(); i-- > 0;) show.push_back(&SP.lines[i]);
    Frame g = f;
    g.o = f.p(s.plan.chat_dx, s.plan.chat_dy);
    fight_lines_draw(dl, g, show, SP.sample_typing, true);
    if (SP.sample_typing) fight_bar_draw(dl, g, "nice counter", 12, spectate_chat_note(s.set ? 7 : 0, 0));
    return true;
}
