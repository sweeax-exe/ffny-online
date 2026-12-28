// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// The chat window of the online screens (the Social Update, stage 2a; docs in the private server
// repository, the owner's approved design of 2026-11-03): tabs ROOM / GLOBAL / FRIENDS / ONLINE (build 76) /
// MESSAGES / CREW, a PlayStation-style on-screen keyboard for the pad, the friends list with online status, and
// toasts for new private messages and friend requests. The network side is social.cpp.
//
// Included by online_screen.cpp inside its anonymous namespace (its helpers, fonts and the 640x480
// frame). Drawn only while social_enabled(): until the service's switch is on (or RECOMP_SOCIAL=on in
// a test) nothing here shows and ENTER keeps choosing as before.
//
// Opens with ENTER or the pad's BACK (not when BACK is the push-to-talk button) on every online page;
// B or ESC closes it. T is push-to-talk and is never bound here; while the text box has the keyboard,
// voice.c leaves a letter key bound to push-to-talk alone (social_typing).

// ONLINE (build 76): everyone online on every server, with what they are doing (draw_online)
enum ChatTab { TAB_ROOM, TAB_GLOBAL, TAB_FRIENDS, TAB_ONLINE, TAB_MESSAGES, TAB_CREW, TAB_COUNT };
const char *const k_tab_names[TAB_COUNT] = { "ROOM", "GLOBAL", "FRIENDS", "ONLINE", "MESSAGES", "CREW" };
const char *const k_tab_shots[TAB_COUNT] = { "social-room", "social-global", "social-friends", "social-online", "social-messages",
                                             "social-crew" };
// GLOBAL's server chips: ALL SERVERS, then one per relay (build 91: the relay table, netservers_def)
const int REGION_COUNT = 1 + NETSERVER_COUNT;
// the chip's region id: "" all, else the relay's global chat region ("eu", "us-east", "sg", "sa")
const char *region_id(int chip) { return chip > 0 && chip <= NETSERVER_COUNT ? netservers_def(chip - 1)->social : ""; }
// the chip's label: "ALL SERVERS", then each relay's short name (with four relays or fewer its name before any " (")
std::string region_chip(int chip)
{
    if (chip <= 0 || chip > NETSERVER_COUNT) return "ALL SERVERS";
    // build 91: seven relays: their short names ("EU", "MIAMI", "LOS ANGELES"), so every chip fits the panel
    std::string n = NETSERVER_COUNT > 4 ? netservers_def(chip - 1)->short_name : netservers_def(chip - 1)->name;
    size_t paren = n.find(" (");
    if (paren != std::string::npos) n.resize(paren);
    for (auto &c : n) c = (char)toupper((unsigned char)c);
    return n;
}

const ImU32 GOLD_TEXT = IM_COL32(255, 205, 60, 255), BLUE_NAME = IM_COL32(142, 199, 255, 255),
            LIVE = IM_COL32(123, 224, 123, 255), DIM = IM_COL32(242, 230, 200, 115),
            BUBBLE_ME = IM_COL32(142, 16, 36, 255), LINE_SEP = IM_COL32(255, 255, 255, 20);

enum KbKind { KB_CHAT, KB_FRIEND, KB_CREW_INVITE, KB_CREW_NAME, KB_CREW_TAG, KB_FIGHT, KB_QUICK, KB_CREW_CHALLENGE, KB_REPORT };
enum FriendAct { ACT_ACCEPT, ACT_DECLINE, ACT_JOIN, ACT_WATCH, ACT_INVITE, ACT_MESSAGE, ACT_REMOVE, ACT_SURE };

struct Chat {
    bool open = false;
    int tab = TAB_GLOBAL;
    social::View v;
    bool have = false;
    std::string draft[TAB_COUNT];
    int cursor[TAB_COUNT] = {};
    int sel[TAB_COUNT] = { -1, -1, 0, 0, 0, -1 };
    int region = 0;                 // GLOBAL: 0 every server, 1..3 one region
    int btn = 0;                    // FRIENDS: the button of the selected row
    float scroll_y = 0;             // FRIENDS: how far the list is scrolled (menu units)
    int line_skip = 0;              // GLOBAL / CREW: the newest lines scrolled past
    long long dm_with = 0;          // MESSAGES: the conversation shown
    long long confirm_remove = 0;   // FRIENDS: REMOVE pressed once on this friend
    // the on-screen keyboard
    bool kb = false;
    int kb_kind = KB_CHAT;
    int kr = 2, kc = 7;
    bool shift = false, caps = false, symbols = false;
    unsigned long long last_dot = 0;
    std::string friend_name;
    int friend_cursor = 0;
    // the player menu (A on a chat line or a room member)
    bool menu = false;
    long long menu_id = 0;
    std::string menu_name;
    int menu_sel = 0;
    std::vector<social::Toast> toasts;
    unsigned long long opened_at = 0, ready_at = 0;
    bool mouse_off = false;         // the page under the chat takes no mouse
    bool opened_once = false;
    int popup_frame = -1;           // the keyboard or the menu opened in this frame: its press is not theirs
    // ROOM (stage 2b): the room's chat through the relay (netplay.c), the last line seen, local mutes
    unsigned room_seen = 0;
    // the mutes themselves are voice_mute.h's: one list for voice and text, by account or name, for the session
    bool menu_room = false;                     // the player menu opened from the ROOM tab
    unsigned menu_account = 0;
    // REPORT (stage 2c): the line the menu was opened on, and the lines before it (room lines only
    // this PC saw: their text goes with the report)
    std::string menu_channel, menu_text, menu_room_code;    // the room's code for a room line
    long long menu_msg = 0;
    std::vector<std::string> menu_context;
    // CREW (stage 2c): the page or its chat, LEAVE pressed once, the menu on a crew mate, a new crew's name
    int crew_view = 0;              // 0 the page, 1 its chat, 2 the crew ladder (stage 3)
    bool confirm_leave = false;
    bool test_leave_sel = false;    // tests (ui:crewleave1): the LEAVE button chosen and pressed once
    // ONLINE (build 76): its list's scroll, the player menu opened from it (INVITE TO MY ROOM) and that
    // player's state, the list last logged
    float online_scroll = 0;
    bool menu_online = false;
    std::string menu_state, online_logged;
    // crew battles (stage 3): the format picker for a challenge (by crew id, else tag), its choice; the
    // ladder's selected row; DECLINE pressed once
    bool picker = false;
    long long picker_crew = 0;
    std::string picker_tag, picker_name;
    int picker_sel = 0, ladder_sel = 0;
    ListNav ladder_nav, online_nav;     // build 96: fast scrolling (list_nav.h)
    bool confirm_decline = false;
    bool menu_crew = false;
    std::string menu_role, crew_new_name;
    // REPORT PLAYER: the form over the player menu (rp: open; it keeps C.menu set, so the menu's rules
    // hold): the player, where they played together, the reason, the note, then the service's answer
    bool rp = false, rp_sent = false;
    long long rp_id = 0;
    std::string rp_name, rp_room, rp_match, rp_note;
    int rp_reason = -1, rp_sel = 0;
    unsigned rp_seq = 0;
} C;

bool chat_mouse_blocked() { return C.mouse_off; }

// Run the Streets' docked chat (rts_social_ui.inc) takes the fight chat's place in its fights, with this state (FC)
bool rts_dock_live();
bool rts_dock_draw(ImDrawList *dl, ImVec2 display);
void rts_dock_send();
void rts_dock_gone();
const char *rts_dock_target();

// ---- the quick-chat wheel (the Social Update; the owner's approved design "Quick chat wheel") ----
//
// Eight ready-made lines on a wheel. The pad's L3 opens it (R3 when L3 is push-to-talk); the stick (either)
// or the D-pad points, and letting go of the button sends the line pointed at. A short press keeps the
// wheel open: then A sends and B cancels. On a keyboard the keys 1-8 send the lines while the chat is
// open (its box empty; with Ctrl also while it holds text).
//
// Where: in a room (the room's chat), on a GLOBAL / CREW / MESSAGES tab of the chat window (to that tab),
// for a spectator over a fight and for a fighter on its match's results (the room's chat, through the
// fight chat's overlay). Never for a fighter in the fight: its pad is the fight's, the same rule as
// typing (social_ui's fight chat). The lines go out as ordinary chat lines, so the relay's and the
// service's limits apply as to typed ones. They are online.quick_chat_1..8 in the settings file, edited
// on the QUICK CHAT page (VOICE CHAT, QUICK CHAT LINES) with the on-screen keyboard.

enum QuickWhere { QW_ROOM, QW_TAB, QW_FIGHT };
const int QUICK_LINES = 8;
const char *const k_quick_defaults[QUICK_LINES] = { "GG", "Run it back?", "One more", "Nice!", "Good luck", "Lag, sorry",
                                                    "Brb", "Let's go!" };

struct QuickWheel {
    bool open = false;
    int where = QW_ROOM;
    int tab = TAB_ROOM;             // QW_TAB: the chat window's tab it sends to
    int sel = -1;                   // the line pointed at, -1 none
    bool sticky = false;            // a short press: it stays open, A sends
    ImGuiKey button = ImGuiKey_None;
    unsigned long long opened = 0;
    int opened_frame = -1;
    bool gallery = false;           // the gallery's picture: drawn, takes no input
    int quick_page_sel = 0;         // the QUICK CHAT page's row
    int editing = -1;               // the line the on-screen keyboard edits
} QW;

// A line as it is sent: trimmed, at most 200 bytes (the relay's limit), cut at a character's start.
std::string quick_clip(std::string t)
{
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
    size_t lead = t.find_first_not_of(" \t");
    t = lead == std::string::npos ? std::string() : t.substr(lead);
    if (t.size() > 200) {
        size_t cut = 200;
        while (cut > 0 && ((unsigned char)t[cut] & 0xC0) == 0x80) cut--;
        t.resize(cut);
    }
    return t;
}

std::string quick_line(int i)
{
    if (i < 0 || i >= QUICK_LINES) return "";
    char key[24], buf[RECOMP_SETTING_TEXT_MAX];
    snprintf(key, sizeof(key), "quick_chat_%d", i + 1);
    buf[0] = 0;
    recomp_settings_get_text("online", key, buf, sizeof(buf), k_quick_defaults[i]);
    std::string t = quick_clip(buf);
    return t.empty() ? std::string(k_quick_defaults[i]) : t;
}

// Empty: the default again.
void quick_line_set(int i, const std::string &text)
{
    if (i < 0 || i >= QUICK_LINES) return;
    char key[24];
    snprintf(key, sizeof(key), "quick_chat_%d", i + 1);
    std::string t = quick_clip(text);
    if (t.empty()) t = k_quick_defaults[i];
    if (recomp_settings_set_text("online", key, t.c_str()) > 0) pc_settings_save();
    fprintf(stderr, "[SOCIAL-UI] quick chat line %d set: %s\n", i + 1, t.c_str());
}

// L3, or R3 when the left stick's click is push-to-talk (online.voice_pad 2).
ImGuiKey quick_button() { return recomp_settings_get("online", "voice_pad", 0) == 2 ? ImGuiKey_GamepadR3 : ImGuiKey_GamepadL3; }
const char *quick_button_name()
{
    bool r = quick_button() == ImGuiKey_GamepadR3;
    return ps_icons() ? (r ? "R3" : "L3") : (r ? "RS" : "LS");
}


// ---- avatars (stage 2c): the players' Discord pictures, as the account service copied them ----
//
// social.cpp downloads and decodes them on a thread of its own; here they become textures on the
// overlay's thread, at most AVATAR_CAP of them (the least recently drawn goes first). A player without
// a picture (none, hidden, or not loaded yet) gets initials on a circle in a colour of their account.

const size_t AVATAR_CAP = 256;
struct AvatarTex { Tex tex; bool none = false; unsigned long long used = 0, asked = 0; };
std::map<long long, AvatarTex> g_avatars;
int g_avatar_textures = 0;          // tests: how many pictures became textures

void avatar_drop(std::map<long long, AvatarTex>::iterator it)
{
    if (it->second.tex.srv) { it->second.tex.srv->Release(); g_avatar_textures--; }
    g_avatars.erase(it);
}

// Once a frame: the pictures that arrived become textures.
void avatars_update()
{
    for (auto &px : social::avatar_take()) {
        if (px.id < 0) {        // forgotten (the player changed their setting): ask again
            auto it = g_avatars.find(-px.id);
            if (it != g_avatars.end()) avatar_drop(it);
            continue;
        }
        AvatarTex &a = g_avatars[px.id];
        a.asked = GetTickCount64();
        if (a.tex.srv) { a.tex.srv->Release(); a.tex.srv = nullptr; g_avatar_textures--; }
        a.none = !px.ok || !make_texture(px.rgba, px.w, px.h, a.tex);
        if (!a.none) g_avatar_textures++;
    }
    while (g_avatars.size() > AVATAR_CAP) {
        auto oldest = g_avatars.begin();
        for (auto it = g_avatars.begin(); it != g_avatars.end(); ++it) if (it->second.used < oldest->second.used) oldest = it;
        avatar_drop(oldest);
    }
}

// A colour of the account: the same on every PC.
ImU32 avatar_colour(long long id, const std::string &name)
{
    unsigned h = (unsigned)(id * 2654435761u);
    if (!id) for (unsigned char c : name) h = h * 31 + c;
    float hue = (h % 360) / 360.0f, r, g, b;
    ImGui::ColorConvertHSVtoRGB(hue, 0.55f, 0.62f, r, g, b);
    return IM_COL32((int)(r * 255), (int)(g * 255), (int)(b * 255), 255);
}

std::string initials(const std::string &name)
{
    std::string out;
    bool start = true;
    for (size_t i = 0; i < name.size() && out.size() < 2; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c == ' ' || c == '_' || c == '.' || c == '-') { start = true; continue; }
        if (start && c < 0x80 && isalnum(c)) out += (char)toupper(c);
        start = false;
    }
    if (out.empty() && !name.empty() && (unsigned char)name[0] < 0x80) out = (char)toupper((unsigned char)name[0]);
    return out.empty() ? "?" : out;
}

// An account's picture, asked for when it is not here yet; its `tex` is empty until it is (or when there is none).
AvatarTex *avatar_ask(long long id)
{
    if (id <= 0 || !social_enabled()) return nullptr;       // the social features off: initials only, nothing is asked
    unsigned long long now = GetTickCount64();
    AvatarTex *a = &g_avatars[id];
    a->used = now;
    // none: ask again after ten minutes (a player may turn theirs on)
    if (!a->tex.srv && (!a->asked || (a->none && now - a->asked > 600000))) {
        a->asked = now;
        a->none = false;
        social::avatar_want(id);
    }
    return a;
}

// A round picture of radius r (menu units) centred at cx, cy; id 0 (a name only): initials.
void draw_avatar(ImDrawList *dl, const Frame &f, float cx, float cy, float r, long long id, const std::string &name,
                 float alpha = 1.0f)
{
    AvatarTex *a = avatar_ask(id);
    ImVec2 c = f.p(cx, cy);
    float rs = r * f.s();
    if (a && a->tex.srv) {
        dl->AddImageRounded(OS_TEX(a->tex.srv), ImVec2(c.x - rs, c.y - rs), ImVec2(c.x + rs, c.y + rs),
                            ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, (int)(255 * alpha)), rs);
    } else {
        dl->AddCircleFilled(c, rs, with_alpha(avatar_colour(id, name), alpha), 24);
        std::string ini = initials(name);
        float size = r * (ini.size() > 1 ? 0.95f : 1.15f);
        text(dl, f, g_title, size, cx, cy - size * 0.62f, with_alpha(IM_COL32(255, 245, 230, 255), alpha), ini.c_str(), CENTER, 0);
    }
    dl->AddCircle(c, rs, with_alpha(IM_COL32(255, 255, 255, 40), alpha), 24, 0.8f * f.s());
}

// ---- room chat (stage 2b): relay-only, so it works with the service's social switch off ----

// -1 no room chat here (no room, or a relay without it), 0 read only, 1 can write.
int room_chat_state(std::string *why = nullptr)
{
    char w[160];
    int s = netplay_room_chat_can_write(w, sizeof(w));
    if (why) *why = w;
    return s;
}

// Only the ROOM tab: the service's social features are off (or not ready), room chat is on.
bool room_only() { return !social_enabled(); }

bool room_muted(const NetChatLine &l)
{
    if (l.system || l.mine) return false;
    if (vmute_is_muted(l.name, l.account)) return true;        // MUTE IN ROOM, or 0 % on the VOICE CHAT page
    if (l.account && !room_only()) {    // muted or blocked in the social features too
        for (auto &m : C.v.muted) if (m.id == (long long)l.account) return true;
        for (auto &b : C.v.blocked) if (b.id == (long long)l.account) return true;
    }
    return false;
}

// The account behind a name in the room (its room lines carry it), else a friend's or crew mate's; 0
// unknown (the picture is then initials).
long long room_account_of(const std::string &name)
{
    static NetChatLine buf[NETPLAY_CHAT_LINES];
    int n = netplay_room_chat(buf, NETPLAY_CHAT_LINES, nullptr);
    for (int i = n - 1; i >= 0; i--) if (buf[i].account && !buf[i].system && name == buf[i].name) return buf[i].account;
    for (auto &fr : C.v.friends) if (fr.name == name) return fr.id;
    for (auto &m : C.v.crew_roster) if (m.name == name) return m.id;
    if (name == C.v.my_name) return C.v.me;
    return 0;
}

// Mute or unmute a player for voice and text together (voice_mute.h): by account when it is known, and by name.
void room_mute(const std::string &name, unsigned account, bool on)
{
    vmute_mute(name.c_str(), account, on);
    fprintf(stderr, "[SOCIAL-UI] room chat: %s %s\n", on ? "muted" : "unmuted", name.c_str());
}

bool room_name_muted(const std::string &name)
{
    return vmute_is_muted(name.c_str(), 0) || social_player_muted(name.c_str(), 0);
}

// The room's lines as the chat's lines (oldest first); *last: the newest one's seq.
std::vector<social::Line> room_lines(unsigned *last = nullptr)
{
    static NetChatLine buf[NETPLAY_CHAT_LINES];
    unsigned seq = 0;
    int n = netplay_room_chat(buf, NETPLAY_CHAT_LINES, &seq);
    if (last) *last = seq;
    std::vector<social::Line> out;
    for (int i = 0; i < n; i++) {
        social::Line l;
        l.seq = buf[i].seq;
        l.from = buf[i].account;
        l.at = buf[i].unix_at;
        l.channel = "room";
        l.name = buf[i].name;
        l.text = buf[i].text;
        l.system = buf[i].system != 0;
        l.mine = buf[i].mine != 0;
        l.hidden = room_muted(buf[i]);
        static unsigned logged;     // each hidden line once in the log (tests)
        if (l.hidden && buf[i].seq > logged) {
            logged = buf[i].seq;
            fprintf(stderr, "[SOCIAL-UI] room chat: line hidden (muted): %s\n", buf[i].name);
        }
        out.push_back(l);
    }
    return out;
}

// Lines of others not seen yet on the ROOM tab.
int room_unread()
{
    static NetChatLine buf[NETPLAY_CHAT_LINES];
    unsigned seq = 0;
    int n = netplay_room_chat(buf, NETPLAY_CHAT_LINES, &seq), u = 0;
    for (int i = 0; i < n; i++)
        if (buf[i].seq > C.room_seen && !buf[i].mine && !buf[i].system && !buf[i].history && !room_muted(buf[i])) u++;
    return u;
}

// ---- text helpers ----

int utf8_runes(const std::string &s)
{
    int n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

int utf8_prev(const std::string &s, int i)
{
    if (i <= 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

int utf8_next(const std::string &s, int i)
{
    if (i >= (int)s.size()) return (int)s.size();
    i++;
    while (i < (int)s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

void utf8_put(std::string &out, unsigned cp)
{
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) { out += (char)(0xC0 | cp >> 6); out += (char)(0x80 | (cp & 0x3F)); }
    else { out += (char)(0xE0 | cp >> 12); out += (char)(0x80 | (cp >> 6 & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
}

void insert_text(std::string &s, int &cur, const std::string &add, int max_runes)
{
    cur = std::max(0, std::min(cur, (int)s.size()));
    if (utf8_runes(s) + utf8_runes(add) > max_runes) return;
    s.insert((size_t)cur, add);
    cur += (int)add.size();
}

void erase_back(std::string &s, int &cur)
{
    cur = std::max(0, std::min(cur, (int)s.size()));
    if (!cur) return;
    int p = utf8_prev(s, cur);
    s.erase((size_t)p, (size_t)(cur - p));
    cur = p;
}

// The characters typed on the keyboard this frame, as UTF-8 (printable only).
std::string typed_chars()
{
    std::string out;
    ImGuiIO &io = ImGui::GetIO();
    for (int i = 0; i < io.InputQueueCharacters.Size; i++) {
        unsigned c = io.InputQueueCharacters[i];
        if (c >= 0x20 && c != 0x7F && (c < 0xD800 || c > 0xDFFF)) utf8_put(out, c);
    }
    return out;
}

std::string clock_text(long long unix_s)
{
    if (unix_s <= 0) return "";
    time_t t = (time_t)unix_s;
    struct tm lt;
    localtime_s(&lt, &t);
    char b[16];
    snprintf(b, sizeof(b), "%02d:%02d", lt.tm_hour, lt.tm_min);
    return b;
}

std::string ago_text(long long unix_s)
{
    if (unix_s <= 0) return "offline";
    long long d = (long long)time(nullptr) - unix_s;
    char b[48];
    if (d < 3600) return "last online less than an hour ago";
    if (d < 86400) { snprintf(b, sizeof(b), "last online %lld h ago", d / 3600); return b; }
    if (d < 2 * 86400) return "last online yesterday";
    snprintf(b, sizeof(b), "last online %lld days ago", d / 86400);
    return b;
}

std::string region_label(const std::string &relay)
{
    int i = netservers_index_of_social(relay.c_str());
    return i >= 0 ? netservers_def(i)->name : "";
}

int server_of_region(const std::string &relay)
{
    return netservers_index_of_social(relay.c_str());
}

// What a friend does, as the FRIENDS list says it, and its colour.
std::string friend_state(const social::Friend &fr, ImU32 *col)
{
    std::string where = region_label(fr.relay);
    *col = LIVE;
    if (fr.state == "offline") { *col = DIM; return ago_text(fr.last_online); }
    if (fr.state == "menu") return "In the menu";
    if (fr.state == "room") {
        std::string s = "In a room";
        if (!fr.mode.empty()) s += " - " + fr.mode;
        int a = 0, b = 0;
        if (sscanf(fr.seats.c_str(), "%d/%d", &a, &b) == 2) s += " - " + std::to_string(a) + " of " + std::to_string(b);
        return s;
    }
    *col = ORANGE;
    std::string s = fr.state == "fighting" ? "Fighting" : "Watching";
    if (!fr.mode.empty()) s += " - " + fr.mode;
    if (!where.empty()) s += " - " + where;
    return s;
}

float text_height(const Frame &f, ImFont *font, float size, const char *s, float wrap)
{
    font = font_or_default(font);
    return font->CalcTextSizeA(size * f.s(), FLT_MAX, wrap * f.sx, textfold_display(s)).y / f.sy;
}

// A grey plate with a word on it (ENTER, L2, START), then its meaning, as the hints write it.
float plate_hint(ImDrawList *dl, const Frame &f, float x, float y, const char *plate, const char *word)
{
    float w = text_width(f, g_body, 10, plate) + 8;
    rect(dl, f, x - 2, y + 1, w, 14, IM_COL32(70, 70, 70, 255), 4);
    text(dl, f, g_body, 10, x - 2 + w / 2, y + 2, WHITE, plate, CENTER, 0);
    if (!word || !*word) return w + 4;
    text(dl, f, g_title, 13, x + w + 2, y + 1, WHITE, word, LEFT, 1.0f);
    return w + 4 + text_width(f, g_title, 13, word) + 12;
}

const char *back_button_name() { return ps_icons() ? "SHARE" : "BACK"; }
const char *start_button_name() { return ps_icons() ? "OPTIONS" : "START"; }
bool back_is_ptt() { return recomp_settings_get("online", "voice_pad", 0) == 1; }

// ---- the input of the chat window ----

struct ChatKeys { bool up, down, left, right, a, b, x, y, lb, rb, lt, rt, start, enter, esc, bksp, del, home, end_, live; };    // live: read from the keys this frame (list_nav.h may read them too)

ChatKeys chat_keys(bool typing)
{
    ChatKeys k = {};
    if (gallery_on()) return k;
    auto any = [](std::initializer_list<ImGuiKey> keys, bool repeat) {
        for (ImGuiKey key : keys) if (key != ImGuiKey_None && ImGui::IsKeyPressed(key, repeat)) return true;
        return false;
    };
    // While the text box takes typing, letters type: no WASD; Space types a space.
    auto letter = [&](ImGuiKey key) { return typing ? ImGuiKey_None : key; };
    bool shift = ImGui::GetIO().KeyShift;
    k.up = any({ ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow, letter(ImGuiKey_W) }, true);
    k.down = any({ ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow, letter(ImGuiKey_S) }, true);
    k.left = any({ ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow, letter(ImGuiKey_A) }, true);
    k.right = any({ ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow, letter(ImGuiKey_D) }, true);
    k.a = any({ ImGuiKey_GamepadFaceDown, letter(ImGuiKey_Space), letter(ImGuiKey_K) }, false);
    k.b = any({ ImGuiKey_GamepadFaceRight, letter(ImGuiKey_L) }, false);
    k.x = any({ ImGuiKey_GamepadFaceLeft, letter(ImGuiKey_J) }, false);
    k.y = any({ ImGuiKey_GamepadFaceUp, letter(ImGuiKey_I) }, false);
    k.lb = any({ ImGuiKey_GamepadL1, ImGuiKey_PageUp }, true) || (ImGui::IsKeyPressed(ImGuiKey_Tab, true) && shift);
    k.rb = any({ ImGuiKey_GamepadR1, ImGuiKey_PageDown }, true) || (ImGui::IsKeyPressed(ImGuiKey_Tab, true) && !shift);
    k.lt = any({ ImGuiKey_GamepadL2 }, false);
    k.rt = any({ ImGuiKey_GamepadR2 }, false);
    k.start = any({ ImGuiKey_GamepadStart }, false);
    k.enter = any({ ImGuiKey_Enter, ImGuiKey_KeypadEnter }, false);
    k.esc = any({ ImGuiKey_Escape }, false);
    k.bksp = any({ ImGuiKey_Backspace }, true);
    k.del = any({ ImGuiKey_Delete }, true);
    k.home = any({ ImGuiKey_Home }, false);
    k.end_ = any({ ImGuiKey_End }, false);
    k.live = true;
    return k;
}

// The tab has a text box (and so takes typing).
bool tab_types(int tab)
{
    const social::View &v = C.v;
    if (tab == TAB_ROOM) return room_chat_state() == 1;
    if (tab == TAB_GLOBAL) return true;
    if (tab == TAB_CREW) return v.crew != 0 && C.crew_view == 1;     // the crew's chat, not its page
    if (tab == TAB_MESSAGES) {
        for (auto &t : v.threads) if (t.with == C.dm_with) return t.can_message;
        return C.dm_with != 0;
    }
    return false;
}

std::string convo_name(long long id)
{
    for (auto &c : C.v.convos) if (c.with.id == id) return c.with.name;
    for (auto &f : C.v.friends) if (f.id == id) return f.name;
    return "";
}

const social::Friend *friend_of(long long id)
{
    for (auto &f : C.v.friends) if (f.id == id) return &f;
    return nullptr;
}

void chat_send()
{
    int t = C.tab;
    std::string text = C.draft[t];
    while (!text.empty() && text.back() == ' ') text.pop_back();
    size_t lead = text.find_first_not_of(' ');
    if (lead == std::string::npos) return;
    text = text.substr(lead);
    if (t == TAB_GLOBAL) {
        std::string region = region_id(C.region);
        if (region.empty()) region = social::region_of_server(connected_server());
        social::send_global(region.empty() ? "eu" : region.c_str(), text);
    } else if (t == TAB_MESSAGES && C.dm_with) {
        social::send_dm(C.dm_with, text);
    } else if (t == TAB_CREW && C.v.crew) {
        social::send_crew(text);
    } else if (t == TAB_ROOM) {
        if (text.size() > 200) {        // the relay's cap is 200 bytes: cut at a character's start
            size_t cut = 200;
            while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80) cut--;
            text.resize(cut);
        }
        if (!netplay_room_chat_send(text.c_str())) return;
        fprintf(stderr, "[SOCIAL-UI] room chat sent: %s\n", text.c_str());
    } else {
        return;
    }
    C.draft[t].clear();
    C.cursor[t] = 0;
    C.line_skip = 0;
    C.sel[t] = t == TAB_MESSAGES ? C.sel[t] : -1;
}

void open_dm(long long with)
{
    C.tab = TAB_MESSAGES;
    C.dm_with = with;
    social::open_thread(with);
    social::mark_read(with);
    for (size_t i = 0; i < C.v.convos.size(); i++)
        if (C.v.convos[i].with.id == with) C.sel[TAB_MESSAGES] = (int)i;
}

void join_friend(const social::Friend &fr, bool watch)
{
    if (fr.room.empty()) return;
    int server = server_of_region(fr.relay), here = connected_server();
    if (watch) {
        if (server >= 0 && server != here) {    // build 96: the hub moves to the friend's relay and watches there
            fprintf(stderr, "[SOCIAL-UI] watching %s's room %s on %s\n", fr.name.c_str(), fr.room.c_str(), fr.relay.c_str());
            netservers_spectate_on(server, fr.room.c_str(), hub_name().c_str());
            say("Moving to " + region_label(fr.relay) + " to watch " + fr.name + "...", 6000);
        } else {
            netplay_lobby_spectate(fr.room.c_str());
            say("Watching " + fr.name + "...");
        }
    } else if (server < 0 || server == here) {
        fprintf(stderr, "[SOCIAL-UI] joining %s's room %s\n", fr.name.c_str(), fr.room.c_str());
        netplay_lobby_join(fr.room.c_str());
        say("Joining " + fr.name + "...");
    } else {
        netservers_join_on(server, fr.room.c_str(), 0, hub_name().c_str());
        say("Joining " + fr.name + " on " + region_label(fr.relay) + "...");
    }
    C.open = false;
}

// ---- the window's frame: backdrop, title, panel, tabs ----

const float PX = 48, PY = 75, PW = 544, PH = 340, TABS_B = 108, BAR_Y = 373;

void chat_backdrop(ImDrawList *dl, ImVec2 display, float alpha)
{
    dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(10, 6, 6, (int)(255 * alpha)));
    // the design's haze: a warm glow low right, a red one high left (many faint discs: a soft edge)
    for (int i = 0; i < 40; i++) {
        float k = 1.0f - i / 40.0f;
        dl->AddCircleFilled(ImVec2(display.x * 0.78f, display.y * 0.62f), display.y * 0.60f * k,
                            IM_COL32(214, 92, 24, (int)(3 * alpha)), 64);
        dl->AddCircleFilled(ImVec2(display.x * 0.20f, display.y * 0.30f), display.y * 0.50f * k,
                            IM_COL32(160, 20, 30, (int)(2.5f * alpha)), 64);
    }
}

void chat_panel(ImDrawList *dl, const Frame &f, float x, float y, float w, float h, float alpha = 0.66f)
{
    glass(dl, f, x, y, w, h, 8, IM_COL32(18, 12, 14, 255), alpha);
}

void badge(ImDrawList *dl, const Frame &f, float x, float y, int n)
{
    char b[12];
    snprintf(b, sizeof(b), "%d", std::min(n, 99));
    float w = std::max(11.0f, text_width(f, g_body, 8.5f, b) + 7);
    rect(dl, f, x, y, w, 11, RED, 5.5f);
    text(dl, f, g_body, 8.5f, x + w / 2, y + 0.5f, IM_COL32(255, 245, 230, 255), b, CENTER, 0);
}

bool tab_shown(int t)
{
    if (room_only()) return t == TAB_ROOM;     // the service's social features off: room chat only
    return t != TAB_CREW || C.v.crews || C.v.crew;
}

void step_tab(int dir)
{
    for (int i = 0; i < TAB_COUNT; i++) {
        C.tab = (C.tab + dir + TAB_COUNT) % TAB_COUNT;
        if (tab_shown(C.tab)) break;
    }
    C.menu = false;
    C.line_skip = 0;
    C.confirm_remove = 0;
}

void chat_tabs(ImDrawList *dl, const Frame &f)
{
    float x = PX + 14, y = PY + 11;
    x += plate_hint(dl, f, x, y + 1, ps_icons() ? "L1" : "LB", "") + 8;
    for (int t = 0; t < TAB_COUNT; t++) {
        if (!tab_shown(t)) continue;
        bool on = t == C.tab;
        float w = text_width(f, g_title, 13, k_tab_names[t]);
        text(dl, f, g_title, 13, x, y, on ? CREAM : DIM, k_tab_names[t], LEFT, 0);
        int n = t == TAB_FRIENDS ? C.v.requests : t == TAB_MESSAGES ? C.v.unread : t == TAB_ROOM && !on ? room_unread() : 0;
        float bw = 0;
        if (n > 0) { badge(dl, f, x + w + 4, y + 2.5f, n); bw = 18; }
        if (on) rect(dl, f, x - 2, TABS_B - 2.5f, w + bw + 4, 2, RED);
        if (mouse_click(f, x - 4, PY + 4, w + bw + 8, TABS_B - PY - 4)) { C.tab = t; C.menu = false; C.line_skip = 0; }
        x += w + bw + 15;
    }
    plate_hint(dl, f, x, y + 1, ps_icons() ? "R1" : "RB", "");
    rect(dl, f, PX, TABS_B, PW, 0.5f, LINE_SEP);
}

// The text box and its button at the bottom of a tab, from x0 to the panel's right edge.
void input_bar(ImDrawList *dl, const Frame &f, float x0, const std::string &placeholder, const char *button)
{
    float x1 = PX + PW - 11, bw = text_width(f, g_title, 11, button) + 22, by = BAR_Y + 8, bh = 26;
    rect(dl, f, x0, BAR_Y, PX + PW - x0, 0.5f, LINE_SEP);
    const std::string &d = C.draft[C.tab];
    bool live = !d.empty() || C.sel[C.tab] < 0 || C.tab == TAB_MESSAGES;
    float boxw = x1 - x0 - 11 - bw - 7;
    rect(dl, f, x0 + 11, by, boxw, bh, IM_COL32(0, 0, 0, 115), 6);
    ImU32 edge = live ? RED : IM_COL32(255, 255, 255, 31);
    dl->AddRect(f.p(x0 + 11, by), f.p(x0 + 11 + boxw, by + bh), edge, 6 * f.s(), 0, 1.0f * f.s());
    if (live) dl->AddRect(f.p(x0 + 10, by - 1), f.p(x0 + 12 + boxw, by + bh + 1), with_alpha(RED, 0.25f), 7 * f.s(), 0, 2.0f * f.s());
    dl->PushClipRect(f.p(x0 + 13, by), f.p(x0 + 9 + boxw, by + bh), true);
    float tx = x0 + 19, ty = by + 6.5f;
    if (d.empty()) {
        text(dl, f, g_body, 11, tx, ty, DIM, placeholder.c_str(), LEFT, 0);
    } else {
        // the end of a long line stays in view
        std::string before = d.substr(0, (size_t)std::max(0, std::min(C.cursor[C.tab], (int)d.size())));
        float cw = text_width(f, g_body, 11, before.c_str()), shift = std::max(0.0f, cw - (boxw - 20));
        text(dl, f, g_body, 11, tx - shift, ty, CREAM, d.c_str(), LEFT, 0);
        if (live && (GetTickCount64() / 500) % 2 == 0) rect(dl, f, tx - shift + cw + 0.5f, by + 5, 1.2f, 16, GOLD_TEXT);
    }
    if (d.empty() && live && (GetTickCount64() / 500) % 2 == 0) rect(dl, f, tx - 1, by + 5, 1.2f, 16, GOLD_TEXT);
    dl->PopClipRect();
    float bx = x1 - bw;
    bool ready = !d.empty();
    rect(dl, f, bx, by, bw, bh, ready ? RED : IM_COL32(255, 255, 255, 20), 6);
    text(dl, f, g_title, 11, bx + bw / 2, by + 6.5f, ready ? IM_COL32(255, 245, 230, 255) : DIM, button, CENTER, 0);
    if (mouse_click(f, bx, by, bw, bh)) chat_send();
}

// ---- GLOBAL and CREW: lines, newest at the bottom ----

bool line_shown(const social::Line &l)
{
    if (C.tab != TAB_GLOBAL || C.region == 0) return true;
    return l.channel == region_id(C.region);
}

// Draws the lines from the bottom of the box up; sel (from the newest, -1 none) gets the marker.
// Returns the line the mouse clicked (from the newest), -1 none.
int draw_lines(ImDrawList *dl, const Frame &f, const std::vector<const social::Line *> &lines, float x0, float y0,
               float x1, float y1, bool stacked)
{
    int clicked = -1;
    int n = (int)lines.size(), sel = C.sel[C.tab];
    if (sel >= n) sel = C.sel[C.tab] = n - 1;
    if (sel >= 0 && sel < C.line_skip) C.line_skip = sel;
    C.line_skip = std::max(0, std::min(C.line_skip, std::max(0, n - 1)));
    dl->PushClipRect(f.p(x0 - 4, y0), f.p(x1 + 4, y1), true);
    float y = y1 - 6;
    bool sel_drawn = sel < 0;
    for (int i = C.line_skip; i < n && y > y0; i++) {
        const social::Line &l = *lines[(size_t)(n - 1 - i)];
        bool mine = l.mine || (l.from && l.from == C.v.me);
        std::string body = l.hidden ? "message hidden: you muted " + l.name : l.text;
        ImU32 name_col = mine ? GOLD_TEXT : l.from && friend_of(l.from) ? BLUE_NAME : CREAM;
        const social::Look *lk = l.system || room_only() ? nullptr : look_of(l.from);     // build 52: rewards
        name_col = look_col(lk, name_col);
        float iconw = look_tier(lk) >= 0 ? 14.0f : 0.0f;
        float h, top;
        if (stacked) {      // CREW: the picture, the name and time above the message, as ROOM in the design
            const float ax = room_only() ? 0.0f : 21.0f;     // the picture's column (none with the social features off)
            float mh = text_height(f, g_body, 11, body.c_str(), x1 - x0 - ax);
            h = 14 + mh + 8;
            top = y - h;
            if (l.system) {
                text(dl, f, g_body, 8.5f, (x0 + x1) / 2, top + 4, DIM, l.text.c_str(), CENTER, 0, x1 - x0);
            } else {
                if (ax > 0) {
                    draw_avatar(dl, f, x0 + 8, top + 8, 8, l.from, l.name, l.hidden ? 0.5f : 1.0f);
                    look_frame(dl, f, x0 + 8, top + 8, 8, lk, l.hidden ? 0.5f : 1.0f);
                }
                look_icon(dl, f, x0 + ax, top + 6, 12, lk);
                text(dl, f, g_hand, 14, x0 + ax + iconw, top - 3, name_col, l.name.c_str(), LEFT, 0.6f);
                text(dl, f, g_body, 8, x0 + ax + iconw + text_width(f, g_hand, 14, l.name.c_str()) + 6, top + 1, DIM,
                     clock_text(l.at).c_str(), LEFT, 0);
                text(dl, f, g_body, 11, x0 + ax, top + 14, l.hidden ? DIM : CREAM, body.c_str(), LEFT, 0, x1 - x0 - ax);
            }
        } else {            // GLOBAL: time, crew tag, name and message in one line
            float x = x0;
            std::string t = clock_text(l.at);
            float tw = text_width(f, g_body, 8, t.c_str()) + 5;
            float lead = tw, tagw = 0, namew = 0;
            if (!l.tag.empty()) tagw = text_width(f, g_body, 7.5f, l.tag.c_str()) + 10;
            if (l.system) namew = text_width(f, g_title, 8.5f, "SERVER") + 5;
            else namew = text_width(f, g_hand, 13, l.name.c_str()) + 6 + 15 + iconw;      // with the picture (and emblem)
            lead += tagw + namew;
            float mh = text_height(f, g_body, 11, body.c_str(), x1 - x0 - lead);
            h = std::max(14.0f, mh) + 7;
            top = y - h;
            if (l.system) rect(dl, f, x0 - 6, top - 2, x1 - x0 + 12, h + 1, IM_COL32(255, 205, 60, 20), 5);
            text(dl, f, g_body, 8, x, top + 3, DIM, t.c_str(), LEFT, 0);
            x += tw;
            if (tagw > 0) {
                dl->AddRect(f.p(x, top + 2), f.p(x + tagw - 4, top + 12.5f), IM_COL32(255, 205, 60, 150), 3 * f.s(), 0, 0.8f * f.s());
                text(dl, f, g_body, 7.5f, x + (tagw - 4) / 2, top + 2.5f, GOLD_TEXT, l.tag.c_str(), CENTER, 0);
                x += tagw;
            }
            if (l.system) text(dl, f, g_title, 8.5f, x, top + 2.5f, GOLD_TEXT, "SERVER", LEFT, 0);
            else {
                draw_avatar(dl, f, x + 6, top + 7, 6, l.from, l.name, l.hidden ? 0.5f : 1.0f);
                look_frame(dl, f, x + 6, top + 7, 6, lk, l.hidden ? 0.5f : 1.0f);
                look_icon(dl, f, x + 14, top + 7, 12, lk);
                text(dl, f, g_hand, 13, x + 15 + iconw, top - 1.5f, name_col, l.name.c_str(), LEFT, 0.6f);
            }
            x += namew;
            text(dl, f, g_body, 11, x, top, l.system ? IM_COL32(255, 231, 166, 255) : l.hidden ? DIM : CREAM, body.c_str(),
                 LEFT, 0, x1 - x);
        }
        if (i == sel) {
            dl->AddRect(f.p(x0 - 5, top - 3), f.p(x1 + 3, top + h - 3), with_alpha(RED, 0.8f), 5 * f.s(), 0, 1.2f * f.s());
            sel_drawn = true;
        }
        if (mouse_click(f, x0 - 5, top - 3, x1 - x0 + 8, h)) clicked = i;
        y = top;
    }
    dl->PopClipRect();
    if (!sel_drawn && sel >= 0) C.line_skip++;      // keep the marked line in view
    if (n == 0) text(dl, f, g_body, 10, (x0 + x1) / 2, (y0 + y1) / 2 - 6, DIM,
                     C.tab == TAB_CREW ? "No crew messages yet. Say hello." :
                     C.tab == TAB_ROOM ? "Nothing said in this room yet." : "No messages yet. Be the first.", CENTER, 0);
    // the mouse wheel scrolls
    if (mouse_in(f, x0, y0, x1 - x0, y1 - y0)) {
        float wheel = ImGui::GetIO().MouseWheel;
        if (wheel > 0) C.line_skip = std::min(n - 1, C.line_skip + 2);
        if (wheel < 0) C.line_skip = std::max(0, C.line_skip - 2);
    }
    return clicked;
}

void open_player_menu(long long id, const std::string &name)
{
    if (!id && name.empty()) return;
    if (id && id == C.v.me && !rewards_shown()) return;
    C.menu = true;
    C.menu_id = id;
    C.menu_name = name;
    C.menu_sel = 0;
    C.popup_frame = ImGui::GetFrameCount();
    C.menu_room = false;
    C.menu_account = 0;
    C.menu_channel.clear();
    C.menu_text.clear();
    C.menu_room_code.clear();
    C.menu_msg = 0;
    C.menu_context.clear();
    C.menu_crew = false;
    C.menu_role.clear();
    C.menu_online = false;
    C.menu_state.clear();
}

// What REPORT sends for the line at index i (oldest first) of a chat: its id where the service has the
// line, else (room) its text, and up to five lines before it.
void menu_report_line(const std::vector<const social::Line *> &lines, size_t i, const std::string &channel)
{
    if (i >= lines.size()) return;
    const social::Line &l = *lines[i];
    C.menu_channel = channel;
    C.menu_msg = channel == "room" ? 0 : l.seq;
    C.menu_text = channel == "room" ? l.text : "";
    C.menu_room_code.clear();
    if (channel == "room") {        // the account service takes the room's code with a room line
        NetRoom r;
        lobby_room(&r);
        if (r.in_room) C.menu_room_code = r.code;
    }
    C.menu_context.clear();
    if (channel == "room")
        for (size_t k = i >= 5 ? i - 5 : 0; k < i; k++)
            if (!lines[k]->system) C.menu_context.push_back(clock_text(lines[k]->at) + " " + lines[k]->name + ": " + lines[k]->text);
}

// REPORT on a player whose menu came from a list (the room's names, a conversation): their newest line.
void menu_report_newest(long long id, const std::string &name, bool room)
{
    if (room) {
        std::vector<social::Line> lines = room_lines();
        std::vector<const social::Line *> ptrs;
        for (auto &l : lines) ptrs.push_back(&l);
        for (size_t i = lines.size(); i-- > 0;)
            if (!lines[i].system && !lines[i].mine && (id ? lines[i].from == id : lines[i].name == name)) {
                menu_report_line(ptrs, i, "room");
                return;
            }
        return;
    }
    for (auto &t : C.v.threads)
        if (t.with == id)
            for (auto &m : t.msgs) if (m.from == id) { C.menu_channel = "dm:" + std::to_string(id); C.menu_msg = m.id; }
}

void draw_global(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    // the server chips
    float x = PX + 14, y = TABS_B + 8;
    for (int i = 0; i < REGION_COUNT; i++) {
        std::string chip = region_chip(i);
        float w = text_width(f, g_title, 8.5f, chip.c_str()) + 14;
        bool on = C.region == i;
        rect(dl, f, x, y, w, 17, on ? RED : IM_COL32(255, 255, 255, 18), 8.5f);
        text(dl, f, g_title, 8.5f, x + w / 2, y + 3.5f, on ? IM_COL32(255, 245, 230, 255) : DIM, chip.c_str(), CENTER, 0);
        if (mouse_click(f, x, y, w, 17)) C.region = i;
        x += w + 5;
    }
    char info[96];
    if (C.v.slow_mode > 0) snprintf(info, sizeof(info), "%d online - slow mode %d s", C.v.online, C.v.slow_mode);
    else snprintf(info, sizeof(info), "%d online", C.v.online);
    text(dl, f, g_body, 9, PX + PW - 14, y + 3, DIM, info, RIGHT, 0);
    if (k.lt) C.region = (C.region + REGION_COUNT - 1) % REGION_COUNT;
    if (k.rt) C.region = (C.region + 1) % REGION_COUNT;
    if (C.draft[TAB_GLOBAL].empty() && C.sel[TAB_GLOBAL] < 0) {
        if (k.left) C.region = (C.region + REGION_COUNT - 1) % REGION_COUNT;
        if (k.right) C.region = (C.region + 1) % REGION_COUNT;
    }
    std::vector<const social::Line *> lines;
    for (auto &l : C.v.global) if (line_shown(l)) lines.push_back(&l);
    int n = (int)lines.size();
    if (k.up) C.sel[TAB_GLOBAL] = std::min(n - 1, C.sel[TAB_GLOBAL] + 1);
    if (k.down) C.sel[TAB_GLOBAL] = std::max(-1, C.sel[TAB_GLOBAL] - 1);
    int clicked = draw_lines(dl, f, lines, PX + 15, y + 22, PX + PW - 15, BAR_Y, false);
    if (clicked >= 0) C.sel[TAB_GLOBAL] = clicked;
    int s = C.sel[TAB_GLOBAL];
    if ((k.a || clicked >= 0) && s >= 0 && s < n) {
        const social::Line &l = *lines[(size_t)(n - 1 - s)];
        if (!l.system) {
            open_player_menu(l.from, l.name);
            menu_report_line(lines, (size_t)(n - 1 - s), l.channel);
        }
    }
    std::string where = C.region ? region_chip(C.region) : "";
    for (auto &c : where) c = (char)tolower((unsigned char)c);
    std::string ph = C.region == 0 ? "Message everyone on your server" : "Message everyone on " +
                     region_label(region_id(C.region));
    input_bar(dl, f, PX, ph, "SEND");
}

// ---- CREW (stage 2c): the crew's page as the design has it, its chat, and making or joining one ----

void open_keyboard(int kind);       // the on-screen keyboard, below

std::string region_name(const std::string &r)
{
    int i = netservers_index_of_social(r.c_str());
    return i >= 0 ? netservers_def(i)->name : r;
}

std::string month_year(long long unix_s)
{
    if (unix_s <= 0) return "";
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (gmtime_s(&tm, &t)) return "";
    static const char *const m[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    return std::string(m[tm.tm_mon]) + " " + std::to_string(1900 + tm.tm_year);
}

// A crew's tag: gold once the crew reached level 5 (the first crew reward, stage 3), silver before.
void tag_chip(ImDrawList *dl, const Frame &f, float x, float y, float size, const std::string &tag)
{
    float tw = text_width(f, g_title, size, tag.c_str()) + size * 0.9f;
    bool gold = social::gold_tag(C.v, tag);
    ImU32 col = gold ? GOLD_TEXT : IM_COL32(205, 200, 190, 255);
    if (gold) dl->AddRectFilled(f.p(x, y), f.p(x + tw, y + size * 1.35f), IM_COL32(255, 205, 60, 40), 3 * f.s());
    dl->AddRect(f.p(x, y), f.p(x + tw, y + size * 1.35f), with_alpha(col, 0.86f), 3 * f.s(), 0, 1.0f * f.s());
    text(dl, f, g_title, size, x + tw / 2, y + size * 0.12f, col, tag.c_str(), CENTER, 0);
}

// The crew chat (the CREW CHAT button): the lines and the box, B back to the page.
void draw_crew_chat(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    const social::View &v = C.v;
    char head[160];
    snprintf(head, sizeof(head), "%d MEMBERS - %d ONLINE", v.crew_members, v.crew_online);
    float y = TABS_B + 9;
    float tw = text_width(f, g_body, 9, v.crew_tag.c_str()) + 10;
    dl->AddRect(f.p(PX + 16, y + 1), f.p(PX + 16 + tw, y + 13), IM_COL32(255, 205, 60, 150), 3 * f.s(), 0, 0.8f * f.s());
    text(dl, f, g_body, 9, PX + 16 + tw / 2, y + 1.5f, GOLD_TEXT, v.crew_tag.c_str(), CENTER, 0);
    text(dl, f, g_hand, 15, PX + 22 + tw, y - 3, CREAM, v.crew_name.c_str(), LEFT, 0.6f);
    text(dl, f, g_title, 9, PX + PW - 14, y + 2, DIM, head, RIGHT, 0);
    rect(dl, f, PX, y + 20, PW, 0.5f, LINE_SEP);
    std::vector<const social::Line *> lines;
    for (auto &l : v.crew_chat) lines.push_back(&l);
    int n = (int)lines.size();
    if (k.up) C.sel[TAB_CREW] = std::min(n - 1, C.sel[TAB_CREW] + 1);
    if (k.down) C.sel[TAB_CREW] = std::max(-1, C.sel[TAB_CREW] - 1);
    int clicked = draw_lines(dl, f, lines, PX + 22, y + 24, PX + PW - 22, BAR_Y, true);
    if (clicked >= 0) C.sel[TAB_CREW] = clicked;
    int s = C.sel[TAB_CREW];
    if ((k.a || clicked >= 0) && s >= 0 && s < n) {
        const social::Line &l = *lines[(size_t)(n - 1 - s)];
        if (!l.system) {
            open_player_menu(l.from, l.name);
            menu_report_line(lines, (size_t)(n - 1 - s), "crew:" + std::to_string(v.crew));
        }
    }
    input_bar(dl, f, PX, "Message your crew", "SEND");
}

// Not in a crew: the invites, and CREATE A CREW.
void draw_crew_none(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    const social::View &v = C.v;
    float y = TABS_B + 14;
    text(dl, f, g_title, 9, PX + 18, y, DIM, "CREW INVITES", LEFT, 0);
    y += 16;
    int n = (int)v.crew_invites.size();
    int &sel = C.sel[TAB_CREW];
    if (k.up) sel = std::max(0, sel - 1);
    if (k.down) sel = std::min(n, sel + 1);       // n: the CREATE A CREW button
    sel = std::max(0, std::min(sel, n));
    if (k.left || k.right) C.btn = C.btn ? 0 : 1;
    for (int i = 0; i < n; i++) {
        const social::CrewInvite &ci = v.crew_invites[(size_t)i];
        bool on = i == sel;
        rect(dl, f, PX + 13, y, PW - 26, 32, on ? IM_COL32(200, 16, 46, 26) : IM_COL32(255, 205, 60, 18), 6);
        if (on) dl->AddRect(f.p(PX + 13, y), f.p(PX + PW - 13, y + 32), with_alpha(RED, 0.75f), 6 * f.s(), 0, 1.0f * f.s());
        std::string line = (ci.tag.empty() ? "" : "[" + ci.tag + "] ") + (ci.text.empty() ? ci.from + " invites you" : ci.text);
        text(dl, f, g_body, 10, PX + 24, y + 9, CREAM, line.c_str(), LEFT, 0, 330);
        const char *labels[2] = { "JOIN", "DISMISS" };
        float bx = PX + PW - 22;
        for (int b = 1; b >= 0; b--) {
            float bw = text_width(f, g_title, 8.5f, labels[b]) + 14;
            bx -= bw;
            bool hot = on && C.btn == b;
            rect(dl, f, bx, y + 6, bw, 20, hot || b == 0 ? RED : IM_COL32(255, 255, 255, 20), 5);
            text(dl, f, g_title, 8.5f, bx + bw / 2, y + 11, CREAM, labels[b], CENTER, 0);
            bool click = mouse_click(f, bx, y + 6, bw, 20);
            if ((on && k.a && C.btn == b) || click) {
                if (b == 0) social::crew_join(ci.crew);
                else social::crew_dismiss(ci.crew);
            }
            bx -= 5;
        }
        y += 36;
    }
    if (!n)
        text(dl, f, g_body, 11, PX + PW / 2, y + 30, DIM,
             "You are not in a crew yet. When a crew invites you, the invite shows here.", CENTER, 0, 380);
    // CREATE A CREW: a name, then a tag of 2 to 4 letters (the on-screen keyboard twice)
    float by = std::max(y + 70, TABS_B + 150.0f), bw = 220, bx = PX + PW / 2 - bw / 2;
    bool on = sel == n;
    rect(dl, f, bx, by, bw, 30, on ? RED : IM_COL32(200, 16, 46, 150), 7);
    if (on) dl->AddRect(f.p(bx - 1, by - 1), f.p(bx + bw + 1, by + 31), IM_COL32(255, 90, 110, 255), 7 * f.s(), 0, 1.2f * f.s());
    text(dl, f, g_title, 13, bx + bw / 2, by + 7, IM_COL32(255, 245, 230, 255), "CREATE A CREW", CENTER, 0);
    text(dl, f, g_body, 9, PX + PW / 2, by + 38, DIM, "Pick a name and a tag. You become its Boss; invite your friends.",
         CENTER, 0, 380);
    if ((on && k.a) || mouse_click(f, bx, by, bw, 30)) open_keyboard(KB_CREW_NAME);
}

void crew_member_menu(const social::CrewMember &m)
{
    open_player_menu(m.id, m.name);
    C.menu_crew = true;
    C.menu_role = m.role;
}

// ---- crew battles (stage 3): JOIN BATTLE, the format picker of a challenge, the crew ladder ----

// JOIN BATTLE: the battle's room on the relay of its region (the hub moves there first when it is on
// another one; the player then presses JOIN BATTLE again).
void crew_join_battle()
{
    const social::Battle &bt = C.v.battle;
    if (!bt.id) return;
    if (!netplay_in_lobby()) { say("Connect to the online hub first."); return; }
    std::string here = social::region_of_server(connected_server());
    if (!bt.region.empty() && !here.empty() && here != bt.region) {
        int to = netservers_index_of_social(bt.region.c_str());     // build 91: no server choice; the hub moves
        if (to >= 0) { netservers_use(to); netservers_reconnect(hub_name().c_str()); }
        say("The battle runs on " + region_name(bt.region) + ": moving there, then press JOIN BATTLE again.");
        return;
    }
    if (!(lobby_caps() > 0 && (lobby_caps() & NETPLAY_CAP_CREW))) { say("This server does not run crew battles yet."); return; }
    netplay_lobby_crew_join((unsigned)bt.id);
    C.open = false;     // the battle's screen is the page under the chat
    fprintf(stderr, "[SOCIAL-UI] crew battle %lld: join\n", bt.id);
    say("Joining the crew battle...");
}

void open_picker(long long crew, const std::string &tag, const std::string &name)
{
    C.picker = true;
    C.picker_crew = crew;
    C.picker_tag = tag;
    C.picker_name = name;
    C.picker_sel = 0;
    C.crew_view = 0;
    C.popup_frame = ImGui::GetFrameCount();
}

// The challenge's format: 3 V 3 or 5 V 5 (the design's battles are 5 v 5).
void draw_crew_picker(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    float x = PX + 120, y = TABS_B + 40, w = PW - 240, h = 190;
    glass(dl, f, x, y, w, h, 10, IM_COL32(24, 12, 14, 255), 0.9f);
    text(dl, f, g_title, 10, x + w / 2, y + 14, DIM, "CHALLENGE A CREW", CENTER, 0);
    std::string who = C.picker_name.empty() ? C.picker_tag : C.picker_name;
    bool chip = !C.picker_tag.empty() && !C.picker_name.empty();     // by tag alone: the tag is the title
    text(dl, f, g_title, 20, x + w / 2 - (chip ? 18 : 0), y + 32, CREAM, upper(who.c_str()).c_str(), CENTER, 0, w - 60);
    if (chip)
        tag_chip(dl, f, x + w / 2 + text_width(f, g_title, 20, upper(who.c_str()).c_str()) / 2 - 10, y + 37, 10, C.picker_tag);
    text(dl, f, g_body, 9, x + w / 2, y + 62, DIM, "Winner stays on. Their Boss or a Lieutenant answers.", CENTER, 0, w - 30);
    static const char *const items[] = { "3 V 3", "5 V 5", "BACK" };
    if (k.up) C.picker_sel = std::max(0, C.picker_sel - 1);
    if (k.down) C.picker_sel = std::min(2, C.picker_sel + 1);
    bool fresh = ImGui::GetFrameCount() == C.popup_frame;
    for (int i = 0; i < 3; i++) {
        float bx = x + 40, by = y + 86 + i * 30, bw = w - 80;
        bool on = C.picker_sel == i;
        rect(dl, f, bx, by, bw, 24, on ? RED : i < 2 ? IM_COL32(200, 16, 46, 120) : IM_COL32(255, 255, 255, 22), 6);
        text(dl, f, g_title, 12, bx + bw / 2, by + 5, IM_COL32(255, 245, 230, 255), items[i], CENTER, 0);
        bool click = mouse_click(f, bx, by, bw, 24);
        if (click) C.picker_sel = i;
        if (!fresh && ((on && k.a) || click)) {
            if (i < 2) {
                int format = i == 0 ? 3 : 5;
                social::crew_challenge(C.picker_crew, C.picker_tag, format);
                fprintf(stderr, "[SOCIAL-UI] crew battle: challenge %s %d v %d\n", C.picker_tag.c_str(), format, format);
            }
            C.picker = false;
            C.sel[TAB_CREW] = -1;
            return;
        }
    }
    if (!fresh && k.b) C.picker = false;
}

// The crew ladder (the design's CrewLadder): the leagues on the left, the top crews on the right, this
// crew's row marked; A on a crew (officers) challenges it.
void draw_crew_ladder(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    const social::View &v = C.v;
    float lx = PX + 14, ly = TABS_B + 10, lw = 132;
    text(dl, f, g_title, 9, lx, ly, DIM, "LEAGUES", LEFT, 0);
    static const struct { const char *key, *name, *rule; } leagues[] = {
        { "kings", "KINGS OF NEW YORK", "TOP 5" }, { "city", "CITY CREW", "1,850+" }, { "borough", "BOROUGH CREW", "1,650+" },
        { "block", "BLOCK CREW", "1,450+" }, { "street", "STREET CREW", "START" } };
    std::string my_league = v.ladder_mine.place ? v.ladder_mine.league : "street";
    for (int i = 0; i < 5; i++) {
        float y = ly + 14 + i * 30;
        bool mine = leagues[i].key == my_league, kings = i == 0;
        rect(dl, f, lx, y, lw, 25, kings ? IM_COL32(120, 84, 14, 150) : mine ? IM_COL32(90, 12, 26, 210) : IM_COL32(255, 255, 255, 14), 6);
        if (mine) dl->AddRect(f.p(lx, y), f.p(lx + lw, y + 25), IM_COL32(255, 90, 110, 255), 6 * f.s(), 0, 1.2f * f.s());
        text(dl, f, g_title, 9.5f, lx + 7, y + 6.5f, kings ? GOLD_TEXT : CREAM, leagues[i].name, LEFT, 0, lw - 40);
        text(dl, f, g_title, 8, lx + lw - 6, y + 8, kings ? GOLD_TEXT : DIM, leagues[i].rule, RIGHT, 0);
    }
    text(dl, f, g_body, 8.5f, lx, ly + 172, DIM, "Top crews move up at the end of the season, the bottom ones down. "
         "Every crew starts in Street Crew.", LEFT, 0, lw);
    // the table
    float tx = lx + lw + 14, tw = PX + PW - 12 - tx;
    std::string head = v.ladder_mine.place ? upper(v.ladder_mine.league_name.c_str()) : "THE LADDER";
    text(dl, f, g_title, 15, tx, ly - 2, CREAM, head.c_str(), LEFT, 0);
    char sub[64];
    snprintf(sub, sizeof(sub), "season 1 - %d crews", v.ladder_total);
    text(dl, f, g_body, 9, tx + text_width(f, g_title, 15, head.c_str()) + 8, ly + 3, DIM, sub, LEFT, 0);
    float cols[4] = { tx + 6, tx + 26, tx + tw * 0.56f, tx + tw * 0.76f };
    text(dl, f, g_title, 8, cols[0], ly + 20, DIM, "#", LEFT, 0);
    text(dl, f, g_title, 8, cols[1], ly + 20, DIM, "CREW", LEFT, 0);
    text(dl, f, g_title, 8, cols[2], ly + 20, DIM, "RATING", LEFT, 0);
    text(dl, f, g_title, 8, cols[3], ly + 20, DIM, "BATTLES", LEFT, 0);
    text(dl, f, g_title, 8, tx + tw - 6, ly + 20, DIM, "LEVEL", RIGHT, 0);
    int n = (int)v.ladder.size();
    if (!v.ladder_loaded) text(dl, f, g_body, 10, tx + tw / 2, ly + 70, DIM, "Loading the ladder...", CENTER, 0);
    else if (!n) text(dl, f, g_body, 10, tx + tw / 2, ly + 70, DIM, "No crews yet.", CENTER, 0);
    const int shown = 7;
    {   // build 96 (list_nav.h): held up/down speeds up, LT/RT a page (LB/RB, PgUp/PgDn: the tabs)
        ListNavKeys nk;
        nk.keys = k.live;
        nk.letters = false;             // W/S may type in a tab; they still step once a press
        nk.page_keys = false;
        int delta = list_nav_delta(C.ladder_nav, k.up, k.down, nk, shown);
        if (delta) C.ladder_sel = list_nav_move(C.ladder_sel, std::max(1, n), delta, 0);
    }
    int first = std::max(0, std::min(n - shown, C.ladder_sel - shown + 2));
    bool officer = v.crew_role == "boss" || v.crew_role == "lieutenant";
    for (int i = first; i < n && i < first + shown; i++) {
        const social::LadderRow &row = v.ladder[(size_t)i];
        float y = ly + 34 + (i - first) * 24;
        bool mine = row.id == v.crew, on = i == C.ladder_sel;
        rect(dl, f, tx, y, tw, 21, mine ? IM_COL32(90, 12, 26, 200) : IM_COL32(255, 255, 255, 14), 5);
        if (mine || on) dl->AddRect(f.p(tx, y), f.p(tx + tw, y + 21), on ? IM_COL32(255, 245, 230, 200) : IM_COL32(255, 90, 110, 255),
                                    5 * f.s(), 0, 1.2f * f.s());
        char b[32];
        snprintf(b, sizeof(b), "%d", row.place);
        text(dl, f, g_title, 12, cols[0], y + 3, GOLD_TEXT, b, LEFT, 0);
        std::string nm = upper(row.name.c_str());
        text(dl, f, g_title, 11, cols[1], y + 4, CREAM, nm.c_str(), LEFT, 0, cols[2] - cols[1] - 40);
        tag_chip(dl, f, cols[1] + std::min(text_width(f, g_title, 11, nm.c_str()), cols[2] - cols[1] - 40) + 5, y + 5, 8, row.tag);
        snprintf(b, sizeof(b), "%d", row.rating);
        text(dl, f, g_title, 11, cols[2], y + 4, CREAM, b, LEFT, 0);
        if (row.trend) {      // the last rated battle: up or down
            float ax = cols[2] + text_width(f, g_title, 11, b) + 8, ay = y + 10.5f;
            ImU32 tc = row.trend > 0 ? LIVE : IM_COL32(255, 92, 118, 255);
            if (row.trend > 0) dl->AddTriangleFilled(f.p(ax - 4, ay + 3), f.p(ax + 4, ay + 3), f.p(ax, ay - 4), tc);
            else dl->AddTriangleFilled(f.p(ax - 4, ay - 3), f.p(ax + 4, ay - 3), f.p(ax, ay + 4), tc);
        }
        snprintf(b, sizeof(b), "%d-%d", row.wins, row.losses);
        text(dl, f, g_title, 11, cols[3], y + 4, CREAM, b, LEFT, 0);
        snprintf(b, sizeof(b), "%d", row.level);
        text(dl, f, g_title, 11, tx + tw - 6, y + 4, row.level >= 5 ? GOLD_TEXT : CREAM, b, RIGHT, 0);
        if (mouse_click(f, tx, y, tw, 21)) C.ladder_sel = i;
    }
    if (v.ladder_mine.place > first + shown || (v.ladder_mine.place && v.ladder_mine.place <= first)) {
        char b[96];
        snprintf(b, sizeof(b), "YOUR CREW: #%d - %d - %d-%d", v.ladder_mine.place, v.ladder_mine.rating, v.ladder_mine.wins, v.ladder_mine.losses);
        text(dl, f, g_title, 9, tx + tw / 2, ly + 34 + shown * 24 + 2, ORANGE, b, CENTER, 0);
    }
    // CHALLENGE <the selected crew> (officers, another crew, no battle open)
    const social::LadderRow *pick = n ? &v.ladder[(size_t)std::min(C.ladder_sel, n - 1)] : nullptr;
    bool open = v.battle.id && (v.battle.state == "proposed" || v.battle.state == "accepted" || v.battle.state == "live");
    float by = PY + PH - 34;
    if (pick && pick->id != v.crew && officer && !open) {
        std::string label = "CHALLENGE " + upper(pick->name.c_str());
        float bw = std::min(tw * 0.6f, text_width(f, g_title, 12, label.c_str()) + 24);
        rect(dl, f, tx, by, bw, 24, RED, 6);
        text(dl, f, g_title, 12, tx + bw / 2, by + 5, IM_COL32(255, 245, 230, 255), label.c_str(), CENTER, 0, bw - 8);
        text(dl, f, g_body, 9, tx + bw + 10, by + 7, DIM, "Battles also count for crew XP and rewards", LEFT, 0, tw - bw - 12);
        if (k.a || mouse_click(f, tx, by, bw, 24)) open_picker(pick->id, pick->tag, pick->name);
    } else {
        text(dl, f, g_body, 9, tx, by + 7, DIM, open ? "Your crew has a battle open." : "Battles also count for crew XP and rewards.", LEFT, 0, tw);
    }
}

void draw_crew(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    const social::View &v = C.v;
    if (!v.crew) { C.crew_view = 0; draw_crew_none(dl, f, k); return; }
    if (C.crew_view == 1) { draw_crew_chat(dl, f, k); return; }
    if (C.crew_view == 2) { draw_crew_ladder(dl, f, k); return; }
    if (C.picker) { draw_crew_picker(dl, f, k); return; }
    bool officer = v.crew_role == "boss" || v.crew_role == "lieutenant";

    // the left: emblem, name, tag, motto, the cards, the level and the rewards
    float lx = PX + 18, ly = TABS_B + 12, rx = PX + 372;
    rect(dl, f, rx - 10, TABS_B, 0.5f, PY + PH - TABS_B, LINE_SEP);
    float eb = 62;
    rect(dl, f, lx, ly, eb, eb, IM_COL32(0, 0, 0, 90), 9);
    if (v.crew_level >= 6) dl->AddRect(f.p(lx, ly), f.p(lx + eb, ly + eb), IM_COL32(255, 205, 60, 230), 9 * f.s(), 0, 2.0f * f.s());
    if (v.crew_level < 6) {     // before the crown emblem (level 6): the tag's first letter
        dl->AddRect(f.p(lx, ly), f.p(lx + eb, ly + eb), IM_COL32(205, 200, 190, 200), 9 * f.s(), 0, 2.0f * f.s());
        text(dl, f, g_stencil, 34, lx + eb / 2, ly + 10, CREAM, v.crew_tag.substr(0, 1).c_str(), CENTER, 1.2f);
    } else {   // the crown emblem (level 6)
        float cx = lx + eb / 2, cy = ly + eb / 2 + 2, u = 12;
        ImVec2 pts[7] = { f.p(cx - u, cy + u * 0.5f), f.p(cx - u, cy - u * 0.6f), f.p(cx - u * 0.45f, cy - u * 0.05f),
                          f.p(cx, cy - u * 0.85f), f.p(cx + u * 0.45f, cy - u * 0.05f), f.p(cx + u, cy - u * 0.6f),
                          f.p(cx + u, cy + u * 0.5f) };
        dl->AddTriangleFilled(pts[0], pts[1], pts[2], RED);
        dl->AddTriangleFilled(pts[2], pts[3], pts[4], RED);
        dl->AddTriangleFilled(pts[4], pts[5], pts[6], RED);
        dl->AddRectFilled(f.p(cx - u, cy - u * 0.05f), f.p(cx + u, cy + u * 0.5f), RED);
        dl->AddRectFilled(f.p(cx - u, cy + u * 0.65f), f.p(cx + u, cy + u * 0.95f), IM_COL32(255, 205, 60, 255), 1.5f * f.s());
    }
    float nx = lx + eb + 12;
    text(dl, f, g_title, 21, nx, ly - 2, CREAM, v.crew_name.c_str(), LEFT, 0);
    tag_chip(dl, f, nx + text_width(f, g_title, 21, v.crew_name.c_str()) + 8, ly + 3, 11, v.crew_tag);
    if (!v.crew_motto.empty()) text(dl, f, g_hand, 12, nx, ly + 24, CREAM, ("\"" + v.crew_motto + "\"").c_str(), LEFT, 0.5f);
    std::string info = std::to_string(v.crew_members) + (v.crew_members == 1 ? " member" : " members");
    if (!v.crew_region.empty()) info += " - " + region_name(v.crew_region);
    if (v.crew_founded) info += " - founded " + month_year(v.crew_founded);
    text(dl, f, g_body, 9.5f, nx, ly + 42, DIM, info.c_str(), LEFT, 0);
    // the cards
    float cy = ly + eb + 12, cw = (rx - 10 - lx - 16 - 12) / 3, ch = 66;
    char battles[32], streak[48], turf[32];
    snprintf(battles, sizeof(battles), "%d - %d", v.crew_wins, v.crew_losses);
    if (v.crew_streak > 1) snprintf(streak, sizeof(streak), "won %d in a row", v.crew_streak);
    else snprintf(streak, sizeof(streak), "%s", v.crew_wins + v.crew_losses ? "" : "no battles yet");
    snprintf(turf, sizeof(turf), "%d", v.crew_turf);
    char rating[32];
    if (v.ladder_mine.place && v.ladder_mine.id == v.crew)
        snprintf(rating, sizeof(rating), "division %s - %d", v.ladder_mine.division == 2 ? "II" : v.ladder_mine.division == 3 ? "III" :
                 v.ladder_mine.division == 1 ? "I" : std::to_string(v.ladder_mine.division).c_str(), v.crew_rating);
    else snprintf(rating, sizeof(rating), "rating %d", v.crew_rating);
    struct Card { const char *head; std::string big, sub; };
    Card cards[3] = { { "LEAGUE", v.crew_league.empty() ? std::string("STREET") : upper(v.crew_league.c_str()), rating },
                      { "CREW BATTLES", battles, streak },
                      { "TURF", v.crew_turf ? std::string(turf) + (v.crew_turf == 1 ? " VENUE" : " VENUES") : "NONE YET",
                        "Turf War: soon" } };
    for (int i = 0; i < 3; i++) {
        float x = lx + i * (cw + 6);
        rect(dl, f, x, cy, cw, ch, IM_COL32(255, 255, 255, 14), 8);
        text(dl, f, g_title, 8.5f, x + 9, cy + 7, DIM, cards[i].head, LEFT, 0);
        text(dl, f, g_title, 15, x + 9, cy + 20, i == 0 ? GOLD_TEXT : CREAM, cards[i].big.c_str(), LEFT, 0, cw - 14);
        text(dl, f, g_body, 8.5f, x + 9, cy + ch - 15, DIM, cards[i].sub.c_str(), LEFT, 0);
    }
    // the level
    float vy = cy + ch + 12;
    char lv[32], xp[48];
    snprintf(lv, sizeof(lv), "CREW LEVEL %d", std::max(1, v.crew_level));
    snprintf(xp, sizeof(xp), "%d / %d XP", v.crew_xp, v.crew_next_xp);
    text(dl, f, g_title, 11, lx, vy, CREAM, lv, LEFT, 0);
    text(dl, f, g_body, 9, lx + text_width(f, g_title, 11, lv) + 8, vy + 2, DIM, xp, LEFT, 0);
    float bw = rx - 10 - lx - 16;
    float span = (float)std::max(1, v.crew_next_xp - v.crew_level_xp);
    float part = std::max(0.0f, std::min(1.0f, (v.crew_xp - v.crew_level_xp) / span));
    rect(dl, f, lx, vy + 17, bw, 6, IM_COL32(255, 255, 255, 22), 3);
    if (part > 0) rect(dl, f, lx, vy + 17, bw * part, 6, GOLD_TEXT, 3);
    // the rewards
    float wy = vy + 32;
    text(dl, f, g_title, 9, lx, wy, DIM, "REWARDS", LEFT, 0);
    static const struct { const char *name; int level; } rewards[] = {
        { "GOLD TAG", 5 }, { "CROWN EMBLEM", 6 }, { "VERSUS CARD", 8 }, { "ROOM THEME", 10 } };
    float qw = (bw - 3 * 5) / 4;
    for (int i = 0; i < 4; i++) {
        float x = lx + i * (qw + 5);
        bool got = v.crew_level >= rewards[i].level;
        rect(dl, f, x, wy + 13, qw, 30, IM_COL32(255, 255, 255, got ? 22 : 12), 6);
        if (got) dl->AddRect(f.p(x, wy + 13), f.p(x + qw, wy + 43), IM_COL32(255, 205, 60, 160), 6 * f.s(), 0, 1.0f * f.s());
        text(dl, f, g_title, 8, x + qw / 2, wy + 17, got ? GOLD_TEXT : DIM, rewards[i].name, CENTER, 0);
        char l[16];
        snprintf(l, sizeof(l), "LEVEL %d", rewards[i].level);
        text(dl, f, g_title, 7.5f, x + qw / 2, wy + 29, DIM, l, CENTER, 0);
    }

    // the right: the members (and applications for officers), then the buttons
    struct Row { int kind; const social::CrewMember *m; const social::Ref *r; };   // 0 member, 1 application
    std::vector<Row> rows;
    for (auto &m : v.crew_roster) rows.push_back({ 0, &m, nullptr });
    if (officer) for (auto &a : v.crew_applied) rows.push_back({ 1, nullptr, &a });
    // stage 3: the battle's buttons in place of CHALLENGE A CREW while one is open, and the ladder
    enum { B_CHALLENGE, B_CHAT, B_INVITE, B_LEAVE, B_ACCEPT, B_DECLINE, B_CANCEL, B_JOIN, B_LADDER };
    const social::Battle &bt = v.battle;
    bool open = bt.id && (bt.state == "proposed" || bt.state == "accepted" || bt.state == "live");
    std::vector<int> buttons;
    if (!open) buttons.push_back(B_CHALLENGE);
    else if (bt.state == "proposed" && bt.can_answer) { buttons.push_back(B_ACCEPT); buttons.push_back(B_DECLINE); }
    else if (bt.state == "proposed") buttons.push_back(B_CANCEL);
    else buttons.push_back(B_JOIN);
    buttons.push_back(B_LADDER);
    buttons.push_back(B_CHAT);
    if (officer) buttons.push_back(B_INVITE);
    buttons.push_back(B_LEAVE);
    int total = (int)rows.size() + (int)buttons.size();
    int &sel = C.sel[TAB_CREW];
    if (sel < 0 || sel >= total) sel = (int)rows.size() + 1;      // CREW CHAT
    if (C.test_leave_sel) { sel = total - 1; C.test_leave_sel = false; }    // LEAVE CREW is the last button
    int before = sel;
    if (k.up) sel = std::max(0, sel - 1);
    if (k.down) sel = std::min(total - 1, sel + 1);
    if (sel != before) C.confirm_leave = false;
    char mh[48];
    snprintf(mh, sizeof(mh), "MEMBERS - %d ONLINE", v.crew_online);
    text(dl, f, g_title, 10, rx, TABS_B + 12, DIM, mh, LEFT, 0);
    // the members' rows fit above the buttons and the battle's line
    const int shown = std::max(3, std::min(8, (int)((PY + PH - 12 - (float)buttons.size() * 27 - 18 - (TABS_B + 30)) / 21)));
    int first = std::max(0, std::min((int)rows.size() - shown, (sel < (int)rows.size() ? sel : 0) - shown + 2));
    float ry = TABS_B + 30, rw = PX + PW - 12 - rx;
    for (int i = first; i < (int)rows.size() && i < first + shown; i++) {
        const Row &w = rows[(size_t)i];
        bool on = i == sel;
        if (on) dl->AddRect(f.p(rx - 5, ry - 3), f.p(rx + rw, ry + 17), with_alpha(RED, 0.8f), 5 * f.s(), 0, 1.2f * f.s());
        long long id = w.kind ? w.r->id : w.m->id;
        const std::string &name = w.kind ? w.r->name : w.m->name;
        std::string state = w.kind ? "wants in" : w.m->state;
        bool offline = !w.kind && state == "offline";
        draw_avatar(dl, f, rx + 8, ry + 7, 7.5f, id, name, offline ? 0.55f : 1.0f);
        ImU32 dot = offline ? IM_COL32(120, 112, 100, 255) : state == "fighting" || state == "watching" ? ORANGE : LIVE;
        if (!w.kind) {
            dl->AddCircleFilled(f.p(rx + 14, ry + 12.5f), 2.9f * f.s(), IM_COL32(18, 12, 14, 255));
            dl->AddCircleFilled(f.p(rx + 14, ry + 12.5f), 2.1f * f.s(), dot);
        }
        text(dl, f, g_hand, 13, rx + 21, ry - 2, with_alpha(id == v.me ? GOLD_TEXT : CREAM, offline ? 0.6f : 1.0f), name.c_str(),
             LEFT, 0.6f);
        if (w.kind) {
            const char *acc = "ACCEPT";
            float aw = text_width(f, g_title, 8, acc) + 10;
            rect(dl, f, rx + rw - aw - 3, ry, aw, 14, on ? RED : IM_COL32(200, 16, 46, 150), 4);
            text(dl, f, g_title, 8, rx + rw - 3 - aw / 2, ry + 2.5f, CREAM, acc, CENTER, 0);
        } else if (w.m->role == "boss" || w.m->role == "lieutenant") {
            bool boss = w.m->role == "boss";
            const char *label = boss ? "BOSS" : "LIEUTENANT";
            float tw = text_width(f, g_title, 8, label) + 9;
            rect(dl, f, rx + rw - tw - 3, ry + 0.5f, tw, 13, boss ? GOLD_TEXT : IM_COL32(142, 16, 36, 255), 3);
            text(dl, f, g_title, 8, rx + rw - 3 - tw / 2, ry + 2.5f, boss ? IM_COL32(26, 18, 8, 255) : CREAM, label, CENTER, 0);
        } else if (state == "fighting" || state == "watching" || state == "room") {
            text(dl, f, g_title, 8, rx + rw - 3, ry + 2.5f, state == "room" ? LIVE : ORANGE, upper(state.c_str()).c_str(), RIGHT, 0);
        }
        bool click = mouse_click(f, rx - 5, ry - 3, rw + 5, 20);
        if (click) sel = i;
        if ((on && k.a) || click) {
            if (w.kind) social::crew_accept(w.r->id);
            else if (w.m->id != v.me) crew_member_menu(*w.m);
        }
        ry += 21;
    }
    if ((int)rows.size() > shown) {
        char more[32];
        snprintf(more, sizeof(more), "%d of %d", std::min(first + shown, (int)rows.size()), (int)rows.size());
        text(dl, f, g_body, 8, rx + rw, TABS_B + 13, DIM, more, RIGHT, 0);
    }
    float by = PY + PH - 12 - (float)buttons.size() * 27;
    {   // the battle's line over the buttons
        std::string line;
        ImU32 lc = DIM;
        char b2[160];
        int me = bt.side == 2 ? 1 : 0;
        const std::string &them = bt.crews[1 - me].tag;
        if (bt.id && bt.state == "proposed")
            snprintf(b2, sizeof(b2), bt.side == 2 ? "%s CHALLENGES YOU: %d V %d" : "CHALLENGE TO %s SENT: %d V %d", them.c_str(), bt.format, bt.format);
        else if (bt.id && (bt.state == "accepted" || bt.state == "live"))
            snprintf(b2, sizeof(b2), "CREW BATTLE V %s: %d V %d - %s", them.c_str(), bt.format, bt.format,
                     bt.state == "live" ? "ROOM OPEN" : "ACCEPTED");
        else if (bt.id && bt.state == "over")
            snprintf(b2, sizeof(b2), "%s V %s %d-%d%s", bt.winner == 0 ? "DRAW" : bt.winner == bt.side ? "WON" : "LOST", them.c_str(),
                     bt.score[me], bt.score[1 - me], bt.rated ? (" - RATING " + std::string(bt.dx[me] >= 0 ? "+" : "") + std::to_string(bt.dx[me])).c_str() : " - NOT RATED");
        else if (bt.id && bt.state == "void")
            snprintf(b2, sizeof(b2), "CREW BATTLE V %s: %s", them.c_str(), upper(bt.void_why.c_str()).c_str());
        else b2[0] = 0;
        line = b2;
        // Turf War: the venue the battle is for, then what it did to the map (or why not)
        if (bt.id && bt.turf_venue && !line.empty()) {
            if (bt.state == "over" && !bt.turf_result.empty()) line += " - TURF: " + upper(bt.turf_result.c_str());
            else if (bt.state == "over" && !bt.turf_why.empty()) line += " - TURF UNCHANGED: " + upper(bt.turf_why.c_str());
            else if (!bt.turf_name.empty()) line += " - FOR " + upper(bt.turf_name.c_str());
        }
        if (bt.state == "proposed" || bt.state == "accepted" || bt.state == "live") lc = ORANGE;
        // build 76: LEAVE pressed once says what leaving costs (the service's CrewHopCooldown, 24 h; a Boss alone
        // ends the crew; a Boss with members is never asked: they hand over first, below)
        if (C.confirm_leave) {
            line = v.crew_role == "boss" ? "THE CREW ENDS - JOIN ANOTHER IN 24 H" : "YOU CAN JOIN ANOTHER CREW IN 24 H";
            lc = ORANGE;
        }
        if (!line.empty()) text(dl, f, g_title, 9, rx - 2 + rw / 2, by - 15, lc, line.c_str(), CENTER, 0, rw + 6);
    }
    for (size_t b = 0; b < buttons.size(); b++) {
        int idx = (int)rows.size() + (int)b;
        bool on = sel == idx, soon = buttons[b] == B_CHALLENGE && !officer;
        const char *label = buttons[b] == B_CHALLENGE ? "CHALLENGE A CREW" : buttons[b] == B_CHAT ? "CREW CHAT" :
                            buttons[b] == B_INVITE ? "INVITE A PLAYER" : buttons[b] == B_ACCEPT ? "ACCEPT CHALLENGE" :
                            buttons[b] == B_DECLINE ? (C.confirm_decline ? "SURE? DECLINE" : "DECLINE") :
                            buttons[b] == B_CANCEL ? (bt.can_cancel ? "CALL OFF CHALLENGE" : "WAITING FOR THEIR ANSWER") :
                            buttons[b] == B_JOIN ? "JOIN BATTLE" : buttons[b] == B_LADDER ? "CREW LADDER" :
                            C.confirm_leave ? "SURE? LEAVE" : "LEAVE CREW";
        bool primary = b == 0 && buttons[b] != B_CANCEL;
        ImU32 fill = on ? RED : primary ? IM_COL32(200, 16, 46, soon ? 70 : 200) : IM_COL32(255, 255, 255, 22);
        rect(dl, f, rx - 4, by, rw + 4, 23, fill, 6);
        if (on) dl->AddRect(f.p(rx - 5, by - 1), f.p(rx + rw + 1, by + 24), IM_COL32(255, 90, 110, 255), 6 * f.s(), 0, 1.2f * f.s());
        text(dl, f, g_title, 11, rx - 2 + rw / 2, by + 5, soon && !on ? DIM : IM_COL32(255, 245, 230, 255), label, CENTER, 0);
        bool click = mouse_click(f, rx - 4, by, rw + 4, 23);
        if (click) sel = idx;
        if ((on && k.a) || click) {
            if (buttons[b] != B_DECLINE) C.confirm_decline = false;
            switch (buttons[b]) {
            case B_CHALLENGE:
                if (!officer) say("Only the Boss or a Lieutenant can challenge a crew.");
                else open_keyboard(KB_CREW_CHALLENGE);
                break;
            case B_ACCEPT: social::battle_answer("accept"); fprintf(stderr, "[SOCIAL-UI] crew battle: accept\n"); break;
            case B_DECLINE:
                if (!C.confirm_decline) C.confirm_decline = true;
                else { social::battle_answer("decline"); C.confirm_decline = false; fprintf(stderr, "[SOCIAL-UI] crew battle: decline\n"); }
                break;
            case B_CANCEL: if (bt.can_cancel) social::battle_answer("cancel"); break;
            case B_JOIN: crew_join_battle(); break;
            case B_LADDER: C.crew_view = 2; C.ladder_sel = 0; social::ladder(); break;
            case B_CHAT: C.crew_view = 1; C.sel[TAB_CREW] = -1; C.line_skip = 0; break;
            case B_INVITE: open_keyboard(KB_CREW_INVITE); break;
            case B_LEAVE:
                if (v.crew_role == "boss" && v.crew_roster.size() > 1)      // the service's rule: hand over first
                    say("The Boss leaves last: make another member the Boss first (pick them, MAKE BOSS).", 5000);
                else if (!C.confirm_leave) C.confirm_leave = true;
                else { social::crew_leave(); C.confirm_leave = false; fprintf(stderr, "[SOCIAL-UI] crew: leave\n"); }
                break;
            }
        }
        by += 27;
    }
}

// ---- ROOM: who is in it, and the room's chat (stage 2b: through the relay, netplay.c) ----

void draw_room_tab(ImDrawList *dl, const Frame &f, const ChatKeys &k, const NetRoom &r)
{
    float lw = 150;
    rect(dl, f, PX + lw, TABS_B, 0.5f, PY + PH - TABS_B, LINE_SEP);
    int count = r.in_room ? r.player_count + r.spectator_count : 0;
    char head[48];
    snprintf(head, sizeof(head), "IN THIS ROOM - %d", count);
    text(dl, f, g_title, 9, PX + 12, TABS_B + 12, DIM, r.in_room ? head : "NOT IN A ROOM", LEFT, 0);
    if (k.up) C.sel[TAB_ROOM] = std::max(0, C.sel[TAB_ROOM] - 1);
    if (k.down) C.sel[TAB_ROOM] = std::min(count - 1, C.sel[TAB_ROOM] + 1);
    if (C.sel[TAB_ROOM] >= count) C.sel[TAB_ROOM] = count - 1;
    float y = TABS_B + 32;
    for (int i = 0; i < count; i++) {
        bool watcher = i >= r.player_count;
        const char *name = watcher ? r.spectators[i - r.player_count] : r.players[i].name;
        bool host = !watcher && r.players[i].slot == r.host, you = !watcher && r.players[i].slot == r.you;
        bool on = i == C.sel[TAB_ROOM];
        if (on) dl->AddRect(f.p(PX + 7, y - 4), f.p(PX + lw - 7, y + 15), with_alpha(RED, 0.8f), 5 * f.s(), 0, 1.2f * f.s());
        if (room_only()) dl->AddCircleFilled(f.p(PX + 15, y + 5.5f), 3 * f.s(), watcher ? IM_COL32(242, 230, 200, 90) : LIVE);
        else draw_avatar(dl, f, PX + 16, y + 5.5f, 6.5f, room_account_of(name), name, watcher ? 0.7f : 1.0f);
        text(dl, f, g_hand, 13, PX + (room_only() ? 24 : 26), y - 2, host ? GOLD_TEXT : watcher ? IM_COL32(242, 230, 200, 205) : BLUE_NAME, name,
             LEFT, 0.6f);
        const char *what = room_name_muted(name) ? "MUTED" : watcher ? "WATCHING" : host ? "HOST" : you ? "YOU" : "";
        text(dl, f, g_body, 7.5f, PX + lw - 12, y + 2, host && !room_name_muted(name) ? GOLD_TEXT : DIM, what, RIGHT, 0);
        bool click = mouse_click(f, PX + 7, y - 4, lw - 14, 19);
        if (click) C.sel[TAB_ROOM] = i;
        if (on && (k.a || click) && !you && !(watcher && r.you == NETPLAY_SLOT_SPECTATOR && !strcmp(name, hub_name().c_str()))) {
            long long acc = room_only() ? 0 : room_account_of(name);
            open_player_menu(acc, name);
            C.menu_room = true;
            C.menu_account = (unsigned)acc;
            menu_report_newest(acc, name, true);
        }
        y += 17;
    }
    text(dl, f, g_body, 8.5f, PX + 12, PY + PH - 34, DIM, room_only() ? "Pick a name: mute their voice and chat." :
         "Pick a name: add friend or mute.", LEFT, 0, lw - 24);

    // the room's chat, newest at the bottom, the name and time above each line as the design has it
    std::string why;
    int state = room_chat_state(&why);
    unsigned last = 0;
    std::vector<social::Line> lines = room_lines(&last);
    C.room_seen = last;     // shown: read
    float x0 = PX + lw + 22, x1 = PX + PW - 22;
    if (state < 0) {
        float cx = PX + lw + (PW - lw) / 2;
        text(dl, f, g_title, 13, cx, PY + 140, CREAM, r.in_room ? "NO ROOM CHAT HERE" : "NOT IN A ROOM", CENTER, 0);
        text(dl, f, g_body, 10, cx, PY + 162, DIM, r.in_room ? (why.empty() ? "This server has no room chat yet." : why.c_str())
                                                             : "Join or open a room to talk with its players.", CENTER, 0, PW - lw - 40);
        text(dl, f, g_body, 10, cx, PY + 186, DIM, "Voice chat works in rooms.", CENTER, 0);
        return;
    }
    std::vector<const social::Line *> ptrs;
    for (auto &l : lines) ptrs.push_back(&l);
    int keep = C.sel[TAB_ROOM];
    C.sel[TAB_ROOM] = -1;           // the marker belongs to the list on the left
    int clicked = draw_lines(dl, f, ptrs, x0, TABS_B + 6, x1, BAR_Y, true);
    C.sel[TAB_ROOM] = keep;
    if (clicked >= 0 && clicked < (int)ptrs.size()) {
        const social::Line &l = *ptrs[ptrs.size() - 1 - (size_t)clicked];
        if (!l.system && !l.mine) {
            open_player_menu(room_only() ? 0 : l.from, l.name);
            C.menu_room = true;
            C.menu_account = (unsigned)l.from;
            menu_report_line(ptrs, ptrs.size() - 1 - (size_t)clicked, "room");
        }
    }
    input_bar(dl, f, PX + lw, state == 1 ? std::string("Message the room") : why, "SEND");
}

// ---- FRIENDS ----

struct FriendRow {
    int kind = 0;                   // 0 a section title, 1 a request to you, 2 a request you sent, 3 a friend
    std::string title;
    social::Ref ref;
    const social::Friend *fr = nullptr;
    std::vector<int> acts;
};

std::vector<FriendRow> friend_rows(const NetRoom &r)
{
    const social::View &v = C.v;
    std::vector<FriendRow> rows;
    auto section = [&](const char *t, size_t n) {
        FriendRow h;
        h.title = std::string(t) + " - " + std::to_string(n);
        rows.push_back(h);
    };
    if (!v.in.empty()) {
        section("REQUESTS", v.in.size());
        for (auto &x : v.in) { FriendRow w; w.kind = 1; w.ref = x; w.acts = { ACT_ACCEPT, ACT_DECLINE }; rows.push_back(w); }
    }
    std::vector<const social::Friend *> on, off;
    for (auto &x : v.friends) (x.state == "offline" ? off : on).push_back(&x);
    auto by_name = [](const social::Friend *a, const social::Friend *b) { return _stricmp(a->name.c_str(), b->name.c_str()) < 0; };
    std::sort(on.begin(), on.end(), by_name);
    std::sort(off.begin(), off.end(), [](const social::Friend *a, const social::Friend *b) { return a->last_online > b->last_online; });
    if (!on.empty()) section("ONLINE", on.size());
    for (auto *x : on) {
        FriendRow w;
        w.kind = 3; w.fr = x; w.ref.id = x->id; w.ref.name = x->name; w.ref.tag = x->tag;
        if (x->joinable && !x->room.empty() && x->state == "room" && !(r.in_room && x->room == r.code)) w.acts.push_back(ACT_JOIN);
        else if ((x->state == "fighting" || x->state == "room") && !x->room.empty() && can_watch()) w.acts.push_back(ACT_WATCH);
        else if (x->state == "menu" && r.in_room) w.acts.push_back(ACT_INVITE);
        w.acts.push_back(ACT_MESSAGE);
        w.acts.push_back(C.confirm_remove == x->id ? ACT_SURE : ACT_REMOVE);
        rows.push_back(w);
    }
    if (!off.empty()) section("OFFLINE", off.size());
    for (auto *x : off) {
        FriendRow w;
        w.kind = 3; w.fr = x; w.ref.id = x->id; w.ref.name = x->name; w.ref.tag = x->tag;
        w.acts = { ACT_MESSAGE, C.confirm_remove == x->id ? ACT_SURE : ACT_REMOVE };
        rows.push_back(w);
    }
    if (!v.out.empty()) {
        section("SENT", v.out.size());
        for (auto &x : v.out) { FriendRow w; w.kind = 2; w.ref = x; rows.push_back(w); }
    }
    return rows;
}

const char *act_label(int a)
{
    static const char *const l[] = { "ACCEPT", "DECLINE", "JOIN ROOM", "WATCH", "INVITE", "MESSAGE", "REMOVE", "SURE?" };
    return l[a];
}

void do_friend_act(const FriendRow &row, int act, const NetRoom &r)
{
    long long id = row.ref.id;
    switch (act) {
    case ACT_ACCEPT: social::friend_accept(id); break;
    case ACT_DECLINE: social::friend_decline(id); break;
    case ACT_JOIN: if (row.fr) join_friend(*row.fr, false); break;
    case ACT_WATCH: if (row.fr) join_friend(*row.fr, true); break;
    case ACT_INVITE:
        if (r.in_room) {
            social::send_dm(id, std::string("Join my room: code ") + r.code);
            say("Invite sent to " + row.ref.name + ".");
        }
        break;
    case ACT_MESSAGE: open_dm(id); break;
    case ACT_REMOVE: C.confirm_remove = id; break;
    case ACT_SURE: social::friend_remove(id); C.confirm_remove = 0; say(row.ref.name + " is no longer your friend."); break;
    }
}

void draw_friends(ImDrawList *dl, const Frame &f, const ChatKeys &k, const NetRoom &r)
{
    std::vector<FriendRow> rows = friend_rows(r);
    std::vector<int> pick;          // the rows that can be chosen
    for (int i = 0; i < (int)rows.size(); i++) if (rows[(size_t)i].kind) pick.push_back(i);
    int &sel = C.sel[TAB_FRIENDS];
    int before = sel;
    if (k.up) sel--;
    if (k.down) sel++;
    sel = pick.empty() ? 0 : std::max(0, std::min(sel, (int)pick.size() - 1));
    if (sel != before) { C.btn = 0; C.confirm_remove = 0; }
    const FriendRow *cur = pick.empty() ? nullptr : &rows[(size_t)pick[(size_t)sel]];
    if (cur && !cur->acts.empty()) {
        if (k.left) C.btn = std::max(0, C.btn - 1);
        if (k.right) C.btn = std::min((int)cur->acts.size() - 1, C.btn + 1);
        C.btn = std::min(C.btn, (int)cur->acts.size() - 1);
    }
    // the list, scrolled so the chosen row stays in view
    float top = TABS_B + 6, bottom = PY + PH - 8, total = 0, sel_y = 0, sel_h = 0;
    for (int i = 0; i < (int)rows.size(); i++) {
        float h = rows[(size_t)i].kind ? 32 : 18;
        if (cur && &rows[(size_t)i] == cur) { sel_y = total; sel_h = h; }
        total += h + 2;
    }
    if (sel_y - C.scroll_y < 0) C.scroll_y = sel_y - 20;
    if (sel_y + sel_h - C.scroll_y > bottom - top) C.scroll_y = sel_y + sel_h - (bottom - top);
    C.scroll_y = std::max(0.0f, std::min(C.scroll_y, std::max(0.0f, total - (bottom - top))));
    if (mouse_in(f, PX, top, PW, bottom - top)) C.scroll_y = std::max(0.0f, std::min(C.scroll_y - ImGui::GetIO().MouseWheel * 24,
                                                                                    std::max(0.0f, total - (bottom - top))));
    dl->PushClipRect(f.p(PX, top), f.p(PX + PW, bottom), true);
    float y = top - C.scroll_y;
    int pi = 0;
    for (int i = 0; i < (int)rows.size(); i++) {
        const FriendRow &w = rows[(size_t)i];
        if (!w.kind) {
            text(dl, f, g_title, 9, PX + 22, y + 6, DIM, w.title.c_str(), LEFT, 0);
            y += 20;
            continue;
        }
        bool on = &w == cur, offline = w.kind == 3 && w.fr->state == "offline";
        float x0 = PX + 13, x1 = PX + PW - 13, h = 32;
        if (w.kind == 1) rect(dl, f, x0, y, x1 - x0, h, IM_COL32(255, 205, 60, 18), 6);
        if (on) {
            rect(dl, f, x0, y, x1 - x0, h, IM_COL32(200, 16, 46, 26), 6);
            dl->AddRect(f.p(x0, y), f.p(x1, y + h), with_alpha(RED, 0.75f), 6 * f.s(), 0, 1.0f * f.s());
        }
        float a = offline && !on ? 0.55f : 1.0f, x = x0 + 9;
        const social::Look *lk = look_of(w.ref.id);        // build 52: the rewards worn
        draw_avatar(dl, f, x + 10, y + h / 2, 10, w.ref.id, w.ref.name, a);
        look_frame(dl, f, x + 10, y + h / 2, 10, lk, a);
        if (w.kind == 3) {      // the state's dot on the picture's edge
            ImU32 dot = offline ? IM_COL32(120, 112, 100, 255) : w.fr->state == "fighting" || w.fr->state == "watching" ? ORANGE : LIVE;
            dl->AddCircleFilled(f.p(x + 17, y + h / 2 + 7), 3.6f * f.s(), IM_COL32(18, 12, 14, 255));
            dl->AddCircleFilled(f.p(x + 17, y + h / 2 + 7), 2.6f * f.s(), with_alpha(dot, a));
        }
        x += 26;
        x += look_icon(dl, f, x, y + h / 2, 13, lk, a);
        text(dl, f, g_hand, 14, x, y + 7, with_alpha(look_col(lk, CREAM), a), w.ref.name.c_str(), LEFT, 0.6f);
        x += text_width(f, g_hand, 14, w.ref.name.c_str()) + 8;
        if (!w.ref.tag.empty()) {
            float tw = text_width(f, g_body, 7.5f, w.ref.tag.c_str()) + 6;
            dl->AddRect(f.p(x, y + 10), f.p(x + tw, y + 21), with_alpha(IM_COL32(255, 205, 60, 150), a), 3 * f.s(), 0, 0.8f * f.s());
            text(dl, f, g_body, 7.5f, x + tw / 2, y + 10.5f, with_alpha(GOLD_TEXT, a), w.ref.tag.c_str(), CENTER, 0);
            x += tw + 7;
        }
        std::string state;
        ImU32 scol = DIM;
        if (w.kind == 1) state = "wants to be your friend";
        else if (w.kind == 2) state = "request sent";
        else state = friend_state(*w.fr, &scol);
        text(dl, f, g_body, 9.5f, x, y + 10, with_alpha(scol, a), state.c_str(), LEFT, 0);
        // the buttons, right to left; an offline friend's only on the chosen row
        if (!w.acts.empty() && (on || !offline)) {
            float bx = x1 - 7;
            for (int b = (int)w.acts.size() - 1; b >= 0; b--) {
                const char *label = act_label(w.acts[(size_t)b]);
                float bw = text_width(f, g_title, 8.5f, label) + 14;
                bx -= bw;
                bool hot = on && C.btn == b, primary = w.acts[(size_t)b] == ACT_ACCEPT || w.acts[(size_t)b] == ACT_JOIN ||
                                                       w.acts[(size_t)b] == ACT_SURE;
                ImU32 fill = hot ? RED : primary ? IM_COL32(200, 16, 46, 170) : IM_COL32(255, 255, 255, 20);
                rect(dl, f, bx, y + 6, bw, 20, fill, 5);
                if (hot) dl->AddRect(f.p(bx - 1, y + 5), f.p(bx + bw + 1, y + 27), IM_COL32(255, 90, 110, 255), 5 * f.s(), 0,
                                     1.0f * f.s());
                text(dl, f, g_title, 8.5f, bx + bw / 2, y + 11, hot || primary ? IM_COL32(255, 245, 230, 255) : CREAM, label,
                     CENTER, 0);
                if (mouse_click(f, bx, y + 6, bw, 20)) { sel = pi; C.btn = b; do_friend_act(w, w.acts[(size_t)b], r); }
                bx -= 5;
            }
        }
        if (mouse_click(f, x0, y, x1 - x0, h) && sel != pi) { sel = pi; C.btn = 0; C.confirm_remove = 0; }
        y += h + 2;
        pi++;
    }
    dl->PopClipRect();
    if (rows.empty())
        text(dl, f, g_body, 11, PX + PW / 2, PY + 150, DIM, pad_text("No friends yet. Press {y} to add one by name.").c_str(),
             CENTER, 0, 380);
    if (cur && k.a && !cur->acts.empty()) do_friend_act(*cur, cur->acts[(size_t)C.btn], r);
    if (cur && k.x && cur->kind == 3) open_dm(cur->ref.id);
}

// ---- ONLINE (build 76): everyone online on every server ----
//
// A player's wish: who is on, from a room, while waiting or between fights, not only on the hub's
// PLAYERS ONLINE page. The list is the account service's (GET /api/social/online, the presence every
// signed-in game reports, the FRIENDS tab's source): it covers every server, carries the account (so
// MESSAGE, ADD FRIEND, INVITE TO MY CREW and the rest of the player menu work), and it is asked on the
// social thread over HTTP, at most every 10 s and only while this tab shows, so nothing goes over the
// relay's session or near a fight's traffic. Names and states only. A service before build 76 has no such
// list: then the relays' WHO / PLAYERLIST lists stand in (names only: the menu offers ADD FRIEND by name).
// Like every tab, the window is drawn only over the online screens, never over a fight.

struct OnlineRow { long long id = 0; std::string name, tag, state; bool is_friend = false; };

int online_state_order(const std::string &s) { return s == "menu" ? 0 : s == "room" ? 1 : s == "fighting" ? 2 : 3; }

const char *online_state_label(const std::string &s, ImU32 *col)
{
    *col = s == "fighting" || s == "watching" ? ORANGE : LIVE;
    return s == "menu" ? "HUB" : s == "room" ? "IN A ROOM" : s == "fighting" ? "FIGHTING" : s == "watching" ? "WATCHING" : "ONLINE";
}

// The rows: friends first, then everyone else; in each the hub before rooms before fights, then by name.
std::vector<OnlineRow> online_rows(int *total)
{
    std::vector<OnlineRow> rows;
    const social::View &v = C.v;
    *total = -1;
    if (!v.online_missing) {
        if (v.online_loaded) *total = v.online_total;
        for (auto &p : v.online_list) {
            OnlineRow r;
            r.id = p.id; r.name = p.name; r.tag = p.tag; r.state = p.state;
            r.is_friend = p.is_friend || friend_of(p.id);
            rows.push_back(r);
        }
    } else if (!gallery_on()) {       // the relays' lists (names only)
        static NetServerPlayer list[NETSERVER_COUNT * 40];
        netservers_fetch_players_all();
        int online = -1, n = netservers_players(list, NETSERVER_COUNT * 40, &online);
        *total = n < 0 ? -1 : online;
        std::string me = hub_name();
        static const char *const states[] = { "menu", "room", "fighting" };
        for (int i = 0; i < n; i++) {
            const NetPlayer &p = list[i].player;
            if (me == p.name) continue;
            bool blocked = false;
            for (auto &b : v.blocked) blocked |= b.name == p.name;
            if (blocked) continue;
            OnlineRow r;
            r.name = p.name;
            r.state = states[p.state >= 0 && p.state <= 2 ? p.state : 0];
            for (auto &fr : v.friends) if (fr.name == r.name) { r.id = fr.id; r.tag = fr.tag; r.is_friend = true; }
            rows.push_back(r);
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const OnlineRow &a, const OnlineRow &b) {
        if (a.is_friend != b.is_friend) return a.is_friend;
        int sa = online_state_order(a.state), sb = online_state_order(b.state);
        if (sa != sb) return sa < sb;
        return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    return rows;
}

void open_online_menu(const OnlineRow &w)
{
    open_player_menu(w.id, w.name);
    C.menu_online = true;
    C.menu_state = w.state;
}

void draw_online(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    social::online_want();          // at most every 10 s (social.cpp)
    int total = -1;
    std::vector<OnlineRow> rows = online_rows(&total);
    int nf = 0;
    for (auto &w : rows) nf += w.is_friend;
    // the log names the list when it changes (tests)
    std::string logged;
    for (auto &w : rows) logged += " " + w.name + "=" + w.state + (w.is_friend ? "(friend)" : "");
    if (logged != C.online_logged) {
        C.online_logged = logged;
        fprintf(stderr, "[SOCIAL-UI] online tab: %d players%s%s\n", (int)rows.size(), C.v.online_missing ? " (relays)" : "",
                logged.c_str());
    }
    int &sel = C.sel[TAB_ONLINE];
    {   // build 96 (list_nav.h): held up/down speeds up, LT/RT a page (LB/RB, PgUp/PgDn: the tabs; the wheel scrolls)
        ListNavKeys nk;
        nk.keys = k.live;
        nk.letters = false;             // W/S may type in a tab; they still step once a press
        nk.page_keys = false;
        int delta = list_nav_delta(C.online_nav, k.up, k.down, nk, 10);
        if (delta) sel = list_nav_move(sel, std::max(1, (int)rows.size()), delta, 0);
    }
    sel = rows.empty() ? 0 : std::max(0, std::min(sel, (int)rows.size() - 1));
    // the head: how many, on every server
    char head[64];
    if (total >= 0) snprintf(head, sizeof(head), "%d ONLINE ON ALL SERVERS", std::max(total, (int)rows.size() + 1));
    else snprintf(head, sizeof(head), "ALL SERVERS");
    text(dl, f, g_title, 9, PX + PW - 22, TABS_B + 9, DIM, head, RIGHT, 0);
    // the list: section titles, then rows, scrolled so the chosen row stays in view
    const float top = TABS_B + 6, bottom = PY + PH - 8, RH = 24, SH = 20;
    float total_h = 0, sel_y = 0;
    for (int i = 0; i < (int)rows.size(); i++) {
        if (i == 0 || rows[(size_t)i].is_friend != rows[(size_t)i - 1].is_friend) total_h += SH;
        if (i == sel) sel_y = total_h;
        total_h += RH + 2;
    }
    float view = bottom - top;
    if (sel_y - C.online_scroll < SH) C.online_scroll = sel_y - SH;
    if (sel_y + RH - C.online_scroll > view) C.online_scroll = sel_y + RH - view;
    if (mouse_in(f, PX, top, PW, view)) C.online_scroll -= ImGui::GetIO().MouseWheel * 24;
    C.online_scroll = std::max(0.0f, std::min(C.online_scroll, std::max(0.0f, total_h - view)));
    dl->PushClipRect(f.p(PX, top), f.p(PX + PW, bottom), true);
    float y = top - C.online_scroll;
    for (int i = 0; i < (int)rows.size(); i++) {
        const OnlineRow &w = rows[(size_t)i];
        if (i == 0 || w.is_friend != rows[(size_t)i - 1].is_friend) {
            char t[48];
            snprintf(t, sizeof(t), w.is_friend ? "FRIENDS - %d" : "PLAYERS - %d", w.is_friend ? nf : (int)rows.size() - nf);
            text(dl, f, g_title, 9, PX + 22, y + 6, DIM, t, LEFT, 0);
            y += SH;
        }
        bool on = i == sel;
        float x0 = PX + 13, x1 = PX + PW - 13;
        if (on) {
            rect(dl, f, x0, y, x1 - x0, RH, IM_COL32(200, 16, 46, 26), 6);
            dl->AddRect(f.p(x0, y), f.p(x1, y + RH), with_alpha(RED, 0.75f), 6 * f.s(), 0, 1.0f * f.s());
        }
        float x = x0 + 9;
        ImU32 scol;
        const char *st = online_state_label(w.state, &scol);
        draw_avatar(dl, f, x + 8, y + RH / 2, 8, w.id, w.name);
        dl->AddCircleFilled(f.p(x + 14, y + RH / 2 + 5.5f), 3.2f * f.s(), IM_COL32(18, 12, 14, 255));
        dl->AddCircleFilled(f.p(x + 14, y + RH / 2 + 5.5f), 2.3f * f.s(), scol);
        x += 22;
        text(dl, f, g_hand, 14, x, y + 3, w.id && w.id == C.v.me ? GOLD_TEXT : CREAM, w.name.c_str(), LEFT, 0.6f);
        x += text_width(f, g_hand, 14, w.name.c_str()) + 8;
        if (!w.tag.empty()) {
            float tw = text_width(f, g_body, 7.5f, w.tag.c_str()) + 6;
            dl->AddRect(f.p(x, y + 6.5f), f.p(x + tw, y + 17.5f), IM_COL32(255, 205, 60, 150), 3 * f.s(), 0, 0.8f * f.s());
            text(dl, f, g_body, 7.5f, x + tw / 2, y + 7.5f, GOLD_TEXT, w.tag.c_str(), CENTER, 0);
            x += tw + 6;
        }
        if (w.is_friend) {
            float fw = text_width(f, g_title, 7.5f, "FRIEND") + 8;
            rect(dl, f, x, y + 6.5f, fw, 11, IM_COL32(255, 205, 60, 210), 3);
            text(dl, f, g_title, 7.5f, x + fw / 2, y + 8, IM_COL32(26, 18, 8, 255), "FRIEND", CENTER, 0);
        }
        text(dl, f, g_title, 9, x1 - 9, y + 7, scol, st, RIGHT, 0);
        bool click = mouse_click(f, x0, y, x1 - x0, RH) && mouse_in(f, PX, top, PW, view);
        if (click) sel = i;
        if ((on && k.a) || click) open_online_menu(w);
        y += RH + 2;
    }
    dl->PopClipRect();
    if (rows.empty())
        text(dl, f, g_body, 11, PX + PW / 2, PY + 150, DIM, total < 0 ? "Asking who is online..." : "Nobody else is online right now.",
             CENTER, 0, 380);
    if (!rows.empty() && k.x && rows[(size_t)sel].id && !C.menu) open_dm(rows[(size_t)sel].id);
}

// ---- MESSAGES ----

void draw_messages(ImDrawList *dl, const Frame &f, const ChatKeys &k, const NetRoom &r)
{
    const social::View &v = C.v;
    float lw = 165;
    rect(dl, f, PX + lw, TABS_B, 0.5f, PY + PH - TABS_B, LINE_SEP);
    int n = (int)v.convos.size();
    int &sel = C.sel[TAB_MESSAGES];
    // the shown conversation stays chosen when the list's order changes (or is not in it yet: a first
    // message to a friend)
    sel = -1;
    for (int i = 0; i < n; i++) if (C.dm_with && v.convos[(size_t)i].with.id == C.dm_with) sel = i;
    bool moved = k.up || k.down;
    if (k.up) sel = sel < 0 ? 0 : sel - 1;
    if (k.down) sel++;
    sel = n ? std::max(0, std::min(sel, n - 1)) : 0;
    if (n && (moved || !C.dm_with) && v.convos[(size_t)sel].with.id != C.dm_with) {
        C.dm_with = v.convos[(size_t)sel].with.id;
        social::open_thread(C.dm_with);
    }
    float y = TABS_B + 7;
    for (int i = 0; i < n && y < PY + PH - 50; i++) {
        const social::Convo &c = v.convos[(size_t)i];
        bool on = i == sel;
        if (on) {
            rect(dl, f, PX + 7, y, lw - 14, 32, IM_COL32(200, 16, 46, 26), 6);
            dl->AddRect(f.p(PX + 7, y), f.p(PX + lw - 7, y + 32), with_alpha(RED, 0.75f), 6 * f.s(), 0, 1.0f * f.s());
        }
        draw_avatar(dl, f, PX + 23, y + 16, 9, c.with.id, c.with.name);
        text(dl, f, g_hand, 13, PX + 37, y + 1, CREAM, c.with.name.c_str(), LEFT, 0.6f);
        if (c.unread) badge(dl, f, PX + lw - 26, y + 4, c.unread);
        std::string snip = (c.last_from == v.me ? "You: " : "") + c.last;
        dl->PushClipRect(f.p(PX + 36, y), f.p(PX + lw - 12, y + 32), true);
        text(dl, f, g_body, 9, PX + 37, y + 18, IM_COL32(242, 230, 200, 140), snip.c_str(), LEFT, 0);
        dl->PopClipRect();
        if (mouse_click(f, PX + 7, y, lw - 14, 32)) { sel = i; C.dm_with = c.with.id; social::open_thread(c.with.id); }
        y += 35;
    }
    // who may message you (stage 2c): LT/RT or a click change it; the service keeps it
    {
        static const char *const ids[3] = { "friends", "everyone", "off" };
        static const char *const names[3] = { "FRIENDS", "EVERYONE", "NOBODY" };
        int cur = v.dms == "everyone" ? 1 : v.dms == "off" ? 2 : 0;
        float py = PY + PH - 44;
        text(dl, f, g_title, 8, PX + 12, py, DIM, "MESSAGES FROM", LEFT, 0);
        float cw = text_width(f, g_title, 9, names[cur]) + 26;
        rect(dl, f, PX + 12, py + 12, cw, 16, IM_COL32(255, 255, 255, 20), 8);
        text(dl, f, g_title, 9, PX + 18, py + 15, CREAM, "<", LEFT, 0);
        text(dl, f, g_title, 9, PX + 12 + cw / 2, py + 15, GOLD_TEXT, names[cur], CENTER, 0);
        text(dl, f, g_title, 9, PX + 6 + cw, py + 15, CREAM, ">", RIGHT, 0);
        plate_hint(dl, f, PX + 18 + cw, py + 14, ps_icons() ? "L2/R2" : "LT/RT", "");
        int next = -1;
        if (k.lt) next = (cur + 2) % 3;
        if (k.rt || mouse_click(f, PX + 12, py + 12, cw, 16)) next = (cur + 1) % 3;
        if (next >= 0) {
            social::set_dms(ids[next]);
            fprintf(stderr, "[SOCIAL-UI] messages from: %s\n", ids[next]);
        }
        const char *policy = cur == 1 ? "Anyone can message you." : cur == 2 ? "Nobody can message you." :
                             "Only friends can message you.";
        text(dl, f, g_body, 7.5f, PX + 12, py + 31, IM_COL32(242, 230, 200, 110), policy, LEFT, 0, lw - 24);
    }
    float rx = PX + lw, rw = PW - lw;
    if (!C.dm_with) {
        text(dl, f, g_body, 11, rx + rw / 2, PY + 150, DIM,
             pad_text("No messages yet. Pick a friend in FRIENDS and press {x} to write.").c_str(), CENTER, 0, 300);
        return;
    }
    // the header: who, and what they do
    const social::Friend *fr = friend_of(C.dm_with);
    std::string name = convo_name(C.dm_with);
    float hy = TABS_B + 8;
    ImU32 scol = DIM;
    std::string state = fr ? friend_state(*fr, &scol) : "not your friend";
    draw_avatar(dl, f, rx + 20, hy + 7, 8.5f, C.dm_with, name);
    dl->AddCircleFilled(f.p(rx + 26, hy + 13), 3.2f * f.s(), IM_COL32(18, 12, 14, 255));
    dl->AddCircleFilled(f.p(rx + 26, hy + 13), 2.3f * f.s(), fr && fr->state != "offline" ? LIVE : IM_COL32(120, 112, 100, 255));
    text(dl, f, g_hand, 16, rx + 33, hy - 2, CREAM, name.c_str(), LEFT, 0.6f);
    float nx = rx + 39 + text_width(f, g_hand, 16, name.c_str());
    if (fr && !fr->tag.empty()) {
        float tw = text_width(f, g_body, 7.5f, fr->tag.c_str()) + 6;
        dl->AddRect(f.p(nx, hy + 2), f.p(nx + tw, hy + 13), IM_COL32(255, 205, 60, 150), 3 * f.s(), 0, 0.8f * f.s());
        text(dl, f, g_body, 7.5f, nx + tw / 2, hy + 2.5f, GOLD_TEXT, fr->tag.c_str(), CENTER, 0);
        nx += tw + 6;
    }
    text(dl, f, g_body, 9, nx, hy + 2, scol, state.c_str(), LEFT, 0);
    // BLOCK - REPORT, as the design has it: X or a click opens the player's menu with both
    {
        const char *opts = "BLOCK - REPORT";
        float ow = text_width(f, g_title, 9, opts);
        bool hot = mouse_in(f, rx + rw - 12 - ow, hy, ow, 14);
        text(dl, f, g_title, 9, rx + rw - 12, hy + 2, hot ? CREAM : DIM, opts, RIGHT, 0);
        if (k.x || mouse_click(f, rx + rw - 12 - ow, hy, ow, 14)) {
            open_player_menu(C.dm_with, name);
            menu_report_newest(C.dm_with, name, false);
        }
    }
    rect(dl, f, rx, hy + 21, rw, 0.5f, IM_COL32(255, 255, 255, 15));
    // the bubbles, newest at the bottom
    const social::Thread *t = nullptr;
    for (auto &x : v.threads) if (x.with == C.dm_with) t = &x;
    float top = hy + 24, y1 = BAR_Y - 6, by = y1;
    dl->PushClipRect(f.p(rx, top), f.p(rx + rw, BAR_Y), true);
    if (t && t->loaded) {
        // "Seen 21:44" under my newest message once they read it
        long long last_mine = 0;
        for (auto &m : t->msgs) if (m.from == v.me) last_mine = m.id;
        bool seen = last_mine && t->seen_up_to >= last_mine && (t->msgs.empty() || t->msgs.back().from == v.me);
        if (seen) {
            std::string s = "Seen " + clock_text(t->seen_at);
            by -= 12;
            text(dl, f, g_body, 8, rx + rw / 2, by, DIM, s.c_str(), CENTER, 0);
            by -= 3;
        }
        for (int i = (int)t->msgs.size() - 1; i >= 0 && by > top; i--) {
            const social::Dm &m = t->msgs[(size_t)i];
            bool mine = m.from == v.me;
            float maxw = 230, tw = std::min(maxw - 16, text_width(f, g_body, 10.5f, m.text.c_str()) + 1);
            float th = text_height(f, g_body, 10.5f, m.text.c_str(), tw + 0.5f);
            float bw = tw + 16, bh = th + 12, bx = mine ? rx + rw - 13 - bw : rx + 13;
            by -= bh;
            // round but for the speaker's lower corner, as in the design
            dl->AddRectFilled(f.p(bx, by), f.p(bx + bw, by + bh), mine ? BUBBLE_ME : IM_COL32(255, 255, 255, 20), 8 * f.s(),
                              ImDrawFlags_RoundCornersTop | (mine ? ImDrawFlags_RoundCornersBottomLeft : ImDrawFlags_RoundCornersBottomRight));
            text(dl, f, g_body, 10.5f, bx + 8, by + 6, mine ? IM_COL32(255, 245, 230, 255) : CREAM, m.text.c_str(), LEFT, 0,
                 tw + 0.5f);
            by -= 5;
        }
        if (t->msgs.empty())
            text(dl, f, g_body, 10, rx + rw / 2, PY + 160, DIM, ("Say hi to " + name + ".").c_str(), CENTER, 0);
    } else {
        text(dl, f, g_body, 10, rx + rw / 2, PY + 160, DIM, "Loading...", CENTER, 0);
    }
    dl->PopClipRect();
    // viewing it reads it
    for (auto &c : v.convos) if (c.with.id == C.dm_with && c.unread) social::mark_read(C.dm_with);
    if (t && t->loaded && !t->can_message) {
        rect(dl, f, rx, BAR_Y, rw, 0.5f, LINE_SEP);
        text(dl, f, g_body, 10, rx + rw / 2, BAR_Y + 14, DIM, (name + " takes no messages from you right now.").c_str(), CENTER, 0);
        return;
    }
    // with a room and an empty box the button invites (the design's INVITE TO ROOM; chat_draw sends it)
    input_bar(dl, f, rx, "Message " + name, r.in_room && C.draft[TAB_MESSAGES].empty() ? "INVITE TO ROOM" : "SEND");
}

// ---- REPORT PLAYER: a small form over the player menu ----
//
// A player this PC shared a room or a match with: the room's code while in one, and the last room
// match's report key, go with it; the account service decides whether it takes the report and says so
// (its answer is shown here). Signed-in players only (the social features), never on yourself.

const char *const k_rp_reasons[4] = { "cheating", "quitting", "abuse", "other" };
const char *const k_rp_labels[4] = { "CHEATING", "QUITTING OR STALLING", "ABUSE", "OTHER" };
const int RP_NOTE_MAX = 200;

// Where this PC played with others lately: the room's code (in one) and the last match's key.
void report_context(std::string &room, std::string &match)
{
    NetRoom r;
    lobby_room(&r);
    room = r.in_room ? r.code : "";
    char key[48];
    netplay_last_match_key(key, sizeof(key));
    match = key;
}

bool report_offered(long long id)
{
    if (!id || id == C.v.me || !C.v.me || room_only()) return false;
    std::string room, match;
    report_context(room, match);
    return !room.empty() || !match.empty();
}

void open_report_form(long long id, const std::string &name)
{
    C.menu = true;
    C.rp = true;
    C.rp_sent = false;
    C.rp_id = id;
    C.rp_name = name;
    C.rp_note.clear();
    C.rp_reason = -1;
    C.rp_sel = 0;
    C.popup_frame = ImGui::GetFrameCount();
    report_context(C.rp_room, C.rp_match);
}

void send_report_form()
{
    if (C.rp_reason < 0 || C.rp_sent) return;
    C.rp_sent = true;
    C.rp_seq = C.v.report_seq;
    social::report_player(C.rp_id, k_rp_reasons[C.rp_reason], C.rp_note, C.rp_room, C.rp_match);
    fprintf(stderr, "[SOCIAL-UI] report player %s (%s, room %s, match %s)\n", C.rp_name.c_str(), k_rp_reasons[C.rp_reason],
            C.rp_room.c_str(), C.rp_match.c_str());
}

void close_report_form() { C.rp = C.rp_sent = false; C.menu = false; }

// rows: 0..3 the reasons, 4 the note, 5 SEND / CANCEL (rp_sel 5 SEND, 6 CANCEL)
void draw_report_form(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    float w = 300, h = 252, x = 320 - w / 2, y = 196 - h / 2;
    rect(dl, f, PX, PY, PW, PH, IM_COL32(0, 0, 0, 140), 8);
    glass(dl, f, x, y, w, h, 10, IM_COL32(24, 12, 14, 255), 0.94f);
    text(dl, f, g_title, 10, x + w / 2, y + 10, DIM, "REPORT PLAYER", CENTER, 0);
    text(dl, f, g_hand, 17, x + w / 2, y + 24, CREAM, C.rp_name.c_str(), CENTER, 0.6f, w - 30);
    bool fresh = ImGui::GetFrameCount() == C.popup_frame;
    if (C.rp_sent) {        // the service's answer, or the wait for it
        bool answered = C.v.report_seq != C.rp_seq;
        const char *say = answered ? C.v.report_answer.c_str() : "Sending...";
        text(dl, f, g_hand, 15, x + w / 2, y + 96, answered && !C.v.report_ok ? ORANGE : CREAM, say, CENTER, 0.8f, w - 40);
        if (answered) {
            float bx = x + w / 2 - 50, by = y + h - 44;
            rect(dl, f, bx, by, 100, 26, RED, 6);
            text(dl, f, g_title, 12, bx + 50, by + 6, IM_COL32(255, 245, 230, 255), "OK", CENTER, 0);
            if (!fresh && (k.a || k.enter || k.b || k.esc || mouse_click(f, bx, by, 100, 26))) close_report_form();
        } else if (!fresh && (k.b || k.esc)) {
            close_report_form();    // the answer still comes, as the view's note
        }
        return;
    }
    if (!fresh) {       // the reasons two by two, the note, then SEND / CANCEL side by side
        int s = C.rp_sel;
        if (k.down) s = s < 2 ? s + 2 : s < 4 ? 4 : s == 4 ? 5 : s;
        if (k.up) s = s >= 5 ? 4 : s == 4 ? 2 : s >= 2 ? s - 2 : s;
        if (k.left && (s == 1 || s == 3 || s == 6)) s--;
        if (k.right && (s == 0 || s == 2 || s == 5)) s++;
        C.rp_sel = s;
    }
    bool choose = !fresh && (k.a || k.enter);
    text(dl, f, g_title, 8.5f, x + 20, y + 48, DIM, "REASON", LEFT, 0);
    for (int i = 0; i < 4; i++) {
        float bx = x + 20 + (i % 2) * 133, by = y + 62 + (i / 2) * 28, bw = 127;
        bool on = C.rp_sel == i, picked = C.rp_reason == i;
        rect(dl, f, bx, by, bw, 23, picked ? IM_COL32(200, 16, 46, 200) : IM_COL32(255, 255, 255, 20), 6);
        if (on) dl->AddRect(f.p(bx, by), f.p(bx + bw, by + 23), IM_COL32(255, 245, 230, 230), 6 * f.s(), 0, 1.4f * f.s());
        text(dl, f, g_title, 9, bx + bw / 2, by + 6, IM_COL32(255, 245, 230, 255), k_rp_labels[i], CENTER, 0, bw - 8);
        bool click = mouse_click(f, bx, by, bw, 23);
        if (click) C.rp_sel = i;
        if ((on && choose) || click) { C.rp_reason = i; choose = false; }
    }
    text(dl, f, g_title, 8.5f, x + 20, y + 124, DIM, "NOTE (OPTIONAL)", LEFT, 0);
    {
        float bx = x + 20, by = y + 138, bw = w - 40;
        bool on = C.rp_sel == 4;
        rect(dl, f, bx, by, bw, 34, IM_COL32(0, 0, 0, 110), 6);
        if (on) dl->AddRect(f.p(bx, by), f.p(bx + bw, by + 34), IM_COL32(255, 245, 230, 230), 6 * f.s(), 0, 1.4f * f.s());
        text(dl, f, g_body, 9.5f, bx + 8, by + 6, C.rp_note.empty() ? DIM : CREAM,
             C.rp_note.empty() ? "What happened? A to write (200 characters)" : C.rp_note.c_str(), LEFT, 0, bw - 16);
        bool click = mouse_click(f, bx, by, bw, 34);
        if (click) C.rp_sel = 4;
        if ((on && choose) || click) {
            open_keyboard(KB_REPORT);
            C.friend_name = C.rp_note;
            C.friend_cursor = (int)C.rp_note.size();
            choose = false;
        }
    }
    for (int i = 0; i < 2; i++) {
        float bw = 110, bx = x + w / 2 - bw - 6 + i * (bw + 12), by = y + h - 44;
        bool on = C.rp_sel == 5 + i, can = i == 1 || C.rp_reason >= 0;
        rect(dl, f, bx, by, bw, 26, on ? RED : i == 0 && can ? IM_COL32(200, 16, 46, 120) : IM_COL32(255, 255, 255, 22), 6);
        text(dl, f, g_title, 12, bx + bw / 2, by + 6, can ? IM_COL32(255, 245, 230, 255) : DIM, i == 0 ? "SEND" : "CANCEL", CENTER, 0);
        bool click = mouse_click(f, bx, by, bw, 26);
        if (click) C.rp_sel = 5 + i;
        if ((on && choose) || click) {
            if (i == 1) { close_report_form(); return; }
            if (can) send_report_form();
        }
    }
    if (C.rp_reason < 0 && C.rp_sel == 5)
        text(dl, f, g_body, 8.5f, x + w / 2, y + h - 14, ORANGE, "Pick a reason first.", CENTER, 0);
    else
        text(dl, f, g_body, 8.5f, x + w / 2, y + h - 14, DIM, "The team reads every report. People decide, not the game.", CENTER, 0, w - 20);
    if (!fresh && (k.b || k.esc)) close_report_form();
}

// ---- the player menu: A on a name ----

void draw_player_menu(ImDrawList *dl, const Frame &f, const ChatKeys &k)
{
    if (C.rp) { draw_report_form(dl, f, k); return; }
    // 0 add friend, 1 message, 2 mute, 3 unmute, 4/5 room mute/unmute, 6/7 block/unblock, 8 report,
    // 9 invite to my crew
    std::vector<std::pair<std::string, int>> items;
    bool self = C.menu_id && C.menu_id == C.v.me;       // build 52: your own name opens your Locker
    if (self) items.push_back({ "MY LOCKER", 14 });
    bool is_friend = C.menu_id && friend_of(C.menu_id), muted = false, asked = false, blocked = false;
    for (auto &m : C.v.muted) muted |= m.id == C.menu_id;
    for (auto &b : C.v.blocked) blocked |= C.menu_id && b.id == C.menu_id;
    for (auto &o : C.v.out) asked |= C.menu_id ? o.id == C.menu_id : o.name == C.menu_name;
    if (C.menu_room) {      // the ROOM tab: hide this player's room lines on this PC
        bool rm = vmute_is_muted(C.menu_name.c_str(), C.menu_account);
        items.push_back({ rm ? "UNMUTE IN ROOM" : "MUTE IN ROOM", rm ? 5 : 4 });
    }
    if (!room_only() && !self) {
        if (!is_friend && !asked && !blocked) items.push_back({ "ADD FRIEND", 0 });
        if (C.menu_id && !blocked && C.tab != TAB_MESSAGES) items.push_back({ "MESSAGE", 1 });
        // build 76, the ONLINE tab: a player on the hub, invited to my room as the FRIENDS tab does it (a message with
        // the room's code: their message settings decide whether it arrives)
        NetRoom mr;
        lobby_room(&mr);
        if (C.menu_online && C.menu_id && !blocked && mr.in_room && C.menu_state == "menu") items.push_back({ "INVITE TO MY ROOM", 16 });
        if (C.menu_id && !C.menu_room && !blocked && C.tab != TAB_MESSAGES) items.push_back({ muted ? "UNMUTE" : "MUTE", muted ? 3 : 2 });
        bool officer = C.v.crew_role == "boss" || C.v.crew_role == "lieutenant";
        bool in_mine = false;
        for (auto &m : C.v.crew_roster) in_mine |= m.id == C.menu_id;
        if (C.menu_id && officer && !in_mine && !blocked) items.push_back({ "INVITE TO MY CREW", 9 });
        if (C.menu_crew && C.v.crew_role == "boss") {       // 10 lieutenant, 11 member, 12 boss, 13 remove
            if (C.menu_role == "member") items.push_back({ "MAKE LIEUTENANT", 10 });
            if (C.menu_role == "lieutenant") items.push_back({ "MAKE MEMBER", 11 });
            items.push_back({ "MAKE BOSS", 12 });
            items.push_back({ "REMOVE FROM CREW", 13 });
        } else if (C.menu_crew && C.v.crew_role == "lieutenant" && C.menu_role == "member") {
            items.push_back({ "REMOVE FROM CREW", 13 });
        }
        if (C.menu_id) items.push_back({ blocked ? "UNBLOCK" : "BLOCK", blocked ? 7 : 6 });
        if (C.menu_id && !C.menu_channel.empty() && (C.menu_msg || !C.menu_text.empty())) items.push_back({ "REPORT", 8 });
    }
    if (!self && report_offered(C.menu_id)) items.push_back({ "REPORT PLAYER", 15 });
    if (items.empty()) items.push_back({ "FRIEND REQUEST SENT", -1 });
    float w = 160, h = 34 + items.size() * 22.0f, x = 320 - w / 2, y = 200 - h / 2;
    rect(dl, f, PX, PY, PW, PH, IM_COL32(0, 0, 0, 120), 8);
    chat_panel(dl, f, x, y, w, h, 0.95f);
    text(dl, f, g_hand, 15, x + w / 2, y + 6, CREAM, C.menu_name.c_str(), CENTER, 0.6f);
    if (k.up) C.menu_sel = std::max(0, C.menu_sel - 1);
    if (k.down) C.menu_sel = std::min((int)items.size() - 1, C.menu_sel + 1);
    for (int i = 0; i < (int)items.size(); i++) {
        float iy = y + 28 + i * 22.0f;
        bool on = i == C.menu_sel;
        rect(dl, f, x + 10, iy, w - 20, 19, on ? RED : IM_COL32(255, 255, 255, 20), 5);
        text(dl, f, g_title, 9.5f, x + w / 2, iy + 4, on ? IM_COL32(255, 245, 230, 255) : CREAM, items[(size_t)i].first.c_str(),
             CENTER, 0);
        bool click = mouse_click(f, x + 10, iy, w - 20, 19);
        if (click) C.menu_sel = i;
        if ((on && k.a) || click) {
            int what = items[(size_t)i].second;
            if (what == 0) social::friend_request(C.menu_id, C.menu_name);
            else if (what == 1) open_dm(C.menu_id);
            else if (what == 2 || what == 3) social::mute(C.menu_id, what == 2);
            else if (what == 4 || what == 5) room_mute(C.menu_name, C.menu_account, what == 4);
            else if (what == 6 || what == 7) {
                social::block(C.menu_id, C.menu_name, what == 6);
                fprintf(stderr, "[SOCIAL-UI] %s %s\n", what == 6 ? "block" : "unblock", C.menu_name.c_str());
            } else if (what == 8) {
                social::report(C.menu_id, C.menu_channel, C.menu_msg, C.menu_text, C.menu_context,
                               C.menu_channel == "room" ? C.menu_room_code : std::string());
                fprintf(stderr, "[SOCIAL-UI] report %s (%s%s%s)\n", C.menu_name.c_str(), C.menu_channel.c_str(),
                        C.menu_channel == "room" && !C.menu_room_code.empty() ? ", room " : "",
                        C.menu_channel == "room" ? C.menu_room_code.c_str() : "");
            } else if (what == 9) social::crew_invite(C.menu_id, C.menu_name);
            else if (what >= 10 && what <= 12) {
                const char *role = what == 10 ? "lieutenant" : what == 11 ? "member" : "boss";
                social::crew_role(C.menu_id, role);
                fprintf(stderr, "[SOCIAL-UI] crew: %s -> %s\n", C.menu_name.c_str(), role);
            } else if (what == 13) {
                social::crew_kick(C.menu_id);
                fprintf(stderr, "[SOCIAL-UI] crew: remove %s\n", C.menu_name.c_str());
            } else if (what == 14) {
                C.open = false;
                open_locker();
            } else if (what == 15) {
                open_report_form(C.menu_id, C.menu_name);
                return;     // the form keeps the menu open
            } else if (what == 16) {
                NetRoom ir;
                lobby_room(&ir);
                if (ir.in_room) {
                    social::send_dm(C.menu_id, std::string("Join my room: code ") + ir.code);
                    say("Invite sent to " + C.menu_name + ".");
                    fprintf(stderr, "[SOCIAL-UI] online: invited %s to room %s\n", C.menu_name.c_str(), ir.code);
                }
            }
            C.menu = false;
        }
    }
    if (k.b || k.esc) C.menu = false;
}

// ---- the on-screen keyboard ----

struct Key { std::string label; int kind; float span; };     // kind: 0 a character (label), 1.. the specials below
enum { K_CHAR, K_SHIFT, K_BKSP, K_SYM, K_DOT, K_SPACE, K_GG, K_SEND };

const std::vector<std::vector<Key>> &key_rows(bool sym)
{
    static std::vector<std::vector<Key>> letters, symbols;
    if (letters.empty()) {
        auto row = [](const char *chars) {
            std::vector<Key> r;
            for (const char *c = chars; *c; c++) r.push_back({ std::string(1, *c), K_CHAR, 1 });
            return r;
        };
        auto bottom = [](const char *sym_label) {
            return std::vector<Key>{ { sym_label, K_SYM, 1.2f }, { ",  .", K_DOT, 1 }, { "SPACE", K_SPACE, 4 },
                                     { "GG", K_GG, 1 }, { "SEND", K_SEND, 1.6f } };
        };
        letters.push_back(row("1234567890"));
        letters.push_back(row("QWERTYUIOP"));
        letters.push_back(row("ASDFGHJKL'"));
        std::vector<Key> r3 = row("ZXCVBNM?");
        r3.insert(r3.begin(), Key{ "SHIFT", K_SHIFT, 1 });
        r3.push_back(Key{ "DEL", K_BKSP, 1 });
        letters.push_back(r3);
        letters.push_back(bottom("@#!"));
        symbols.push_back(row("1234567890"));
        symbols.push_back(row("!@#$%&*()-"));
        symbols.push_back(row("_+=/:;\"<>'"));
        std::vector<Key> s3 = row("[]{}^|~?");
        s3.insert(s3.begin(), Key{ "SHIFT", K_SHIFT, 1 });
        s3.push_back(Key{ "DEL", K_BKSP, 1 });
        symbols.push_back(s3);
        symbols.push_back(bottom("ABC"));
    }
    return sym ? symbols : letters;
}

// A spectator's room line over a fight (KB_FIGHT): the fight chat's own bar, below.
std::string &fight_draft();
int &fight_cursor();
void fight_send();

std::string &kb_text() { return C.kb_kind == KB_FIGHT ? fight_draft() : C.kb_kind != KB_CHAT ? C.friend_name : C.draft[C.tab]; }
int &kb_cursor() { return C.kb_kind == KB_FIGHT ? fight_cursor() : C.kb_kind != KB_CHAT ? C.friend_cursor : C.cursor[C.tab]; }
int kb_max()
{
    return C.kb_kind == KB_FIGHT || C.kb_kind == KB_QUICK ? 200 : C.kb_kind == KB_CREW_TAG || C.kb_kind == KB_CREW_CHALLENGE ? 4 : C.kb_kind == KB_CREW_NAME ? 24 :
           C.kb_kind == KB_REPORT ? RP_NOTE_MAX : C.kb_kind != KB_CHAT ? 32 : std::max(1, C.v.max_chars);
}

void open_keyboard(int kind)
{
    C.kb = true;
    C.popup_frame = ImGui::GetFrameCount();
    C.kb_kind = kind;
    C.kr = 2;
    C.kc = 7;
    C.symbols = false;
    if (kind != KB_CHAT && kind != KB_FIGHT) { C.friend_name.clear(); C.friend_cursor = 0; }
    if (kind == KB_CREW_TAG || kind == KB_CREW_CHALLENGE) C.caps = true;     // tags are capitals
}

void kb_submit()
{
    if (C.kb_kind == KB_FIGHT) { fight_send(); C.kb = false; return; }
    if (C.kb_kind == KB_REPORT) {       // REPORT PLAYER's note: back to the form
        C.rp_note = C.friend_name;
        C.kb = false;
        C.rp_sel = 5;
        return;
    }
    if (C.kb_kind == KB_QUICK) {        // a quick-chat line (an empty one: the default again)
        quick_line_set(QW.editing, C.friend_name);
        C.kb = false;
        QW.editing = -1;
        return;
    }
    if (C.kb_kind != KB_CHAT) {
        std::string n = C.friend_name;
        while (!n.empty() && n.back() == ' ') n.pop_back();
        while (!n.empty() && n.front() == ' ') n.erase(n.begin());
        int kind = C.kb_kind;
        C.kb = false;
        if (n.empty()) return;
        if (kind == KB_FRIEND) social::friend_request(0, n);
        else if (kind == KB_CREW_INVITE) {
            social::crew_invite(0, n);
            fprintf(stderr, "[SOCIAL-UI] crew: invite %s\n", n.c_str());
        } else if (kind == KB_CREW_NAME) {      // then the tag
            C.crew_new_name = n;
            open_keyboard(KB_CREW_TAG);
        } else if (kind == KB_CREW_CHALLENGE) {     // then 3 V 3 or 5 V 5
            for (auto &c : n) c = (char)toupper((unsigned char)c);
            open_picker(0, n, "");
            C.caps = false;
        } else if (kind == KB_CREW_TAG) {
            for (auto &c : n) c = (char)toupper((unsigned char)c);
            std::string region = social::region_of_server(connected_server());
            social::crew_create(C.crew_new_name, n, region);
            fprintf(stderr, "[SOCIAL-UI] crew: create %s [%s] %s\n", C.crew_new_name.c_str(), n.c_str(), region.c_str());
            C.caps = false;
        }
        return;
    }
    chat_send();
    C.kb = false;
}

// Word completions from what the chat shows, then quick phrases.
std::vector<std::string> suggestions()
{
    const std::string &s = kb_text();
    int cur = std::max(0, std::min(kb_cursor(), (int)s.size()));
    int a = cur;
    while (a > 0 && s[(size_t)a - 1] != ' ') a--;
    std::string part = s.substr((size_t)a, (size_t)(cur - a));
    std::vector<std::string> out;
    if (!part.empty()) {
        std::string lp = part;
        for (auto &c : lp) c = (char)tolower((unsigned char)c);
        auto offer = [&](const std::string &text) {
            for (size_t i = 0; i < text.size() && out.size() < 2;) {
                size_t j = text.find(' ', i);
                std::string w = text.substr(i, j == std::string::npos ? std::string::npos : j - i);
                std::string lw = w;
                for (auto &c : lw) c = (char)tolower((unsigned char)c);
                while (!lw.empty() && strchr(",.!?", lw.back())) { lw.pop_back(); w.pop_back(); }
                if (lw.size() > lp.size() && !lw.compare(0, lp.size(), lp) &&
                    std::find(out.begin(), out.end(), w) == out.end())
                    out.push_back(w);
                if (j == std::string::npos) break;
                i = j + 1;
            }
        };
        for (auto &fr : C.v.friends) offer(fr.name);
        for (int i = (int)C.v.global.size() - 1; i >= 0 && out.size() < 2; i--) offer(C.v.global[(size_t)i].text);
        for (int i = (int)C.v.crew_chat.size() - 1; i >= 0 && out.size() < 2; i--) offer(C.v.crew_chat[(size_t)i].text);
        // then the words a fight chat uses most
        static const char *const common[] = {
            "back", "backup", "again", "anyone", "around", "best", "better", "came", "close", "come", "crew", "down",
            "every", "fight", "first", "friend", "from", "game", "good", "great", "have", "here", "join", "just",
            "king", "know", "later", "lets", "like", "match", "maybe", "more", "next", "nice", "night", "online",
            "play", "player", "please", "quick", "ready", "really", "rematch", "right", "room", "round", "run",
            "server", "show", "sorry", "start", "still", "thanks", "that", "there", "think", "time", "today",
            "tomorrow", "tonight", "wait", "want", "watch", "well", "what", "when", "where", "winner", "with",
            "would", "yeah", "your" };
        for (const char *w : common) if (out.size() < 2) offer(w);
    }
    if (C.kb_kind == KB_CHAT || C.kb_kind == KB_FIGHT)
        for (const char *p : { "GG", "Rematch?", "One more", "Ready?", "Nice" })
            if (out.size() < 5) out.push_back(p);
    return out;
}

void apply_suggestion(const std::string &word, bool completion)
{
    std::string &s = kb_text();
    int &cur = kb_cursor();
    cur = std::max(0, std::min(cur, (int)s.size()));
    if (completion) {
        int a = cur;
        while (a > 0 && s[(size_t)a - 1] != ' ') a--;
        s.erase((size_t)a, (size_t)(cur - a));
        cur = a;
        insert_text(s, cur, word + " ", kb_max());
    } else {
        std::string add = word;
        if (cur > 0 && s[(size_t)cur - 1] != ' ') add = " " + add;
        insert_text(s, cur, add, kb_max());
    }
}

void kb_press(const Key &key)
{
    std::string &s = kb_text();
    int &cur = kb_cursor();
    switch (key.kind) {
    case K_CHAR: {
        std::string c = key.label;
        if (!C.symbols && isalpha((unsigned char)c[0]) && !(C.shift || C.caps)) c[0] = (char)tolower((unsigned char)c[0]);
        insert_text(s, cur, c, kb_max());
        C.shift = false;
        break;
    }
    case K_SHIFT: C.shift = !C.shift; break;
    case K_BKSP: erase_back(s, cur); break;
    case K_SYM: C.symbols = !C.symbols; break;
    case K_DOT: {
        unsigned long long now = GetTickCount64();
        if (now - C.last_dot < 800 && cur > 0 && s[(size_t)cur - 1] == '.') { s[(size_t)cur - 1] = ','; C.last_dot = 0; }
        else { insert_text(s, cur, ".", kb_max()); C.last_dot = now; }
        break;
    }
    case K_SPACE: insert_text(s, cur, " ", kb_max()); break;
    case K_GG: insert_text(s, cur, cur > 0 && s[(size_t)cur - 1] != ' ' ? " GG" : "GG", kb_max()); break;
    case K_SEND: kb_submit(); break;
    }
}

void draw_keyboard(ImDrawList *dl, const Frame &f, ImVec2 display)
{
    bool fresh = C.popup_frame == ImGui::GetFrameCount();
    ChatKeys k = fresh ? ChatKeys() : chat_keys(true);
    std::string &s = kb_text();
    int &cur = kb_cursor();
    // typing on a real keyboard works here too
    std::string typed = fresh ? std::string() : typed_chars();
    if (!typed.empty()) insert_text(s, cur, typed, kb_max());
    if (k.bksp) erase_back(s, cur);
    if (k.home) cur = 0;
    if (k.end_) cur = (int)s.size();
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, true)) cur = utf8_prev(s, cur);
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, true)) cur = utf8_next(s, cur);
    if (k.x) erase_back(s, cur);
    if (k.y) insert_text(s, cur, " ", kb_max());
    if (k.lt) C.caps = !C.caps;
    const auto &rows = key_rows(C.symbols);
    // moving: up and down keep the column under the same place
    auto centre = [&](int r, int c) {
        float total = 0, x = 0;
        for (auto &key : rows[(size_t)r]) total += key.span;
        for (int i = 0; i < c; i++) x += rows[(size_t)r][(size_t)i].span;
        return (x + rows[(size_t)r][(size_t)c].span / 2) / total;
    };
    auto nearest = [&](int r, float at) {
        int best = 0;
        float bd = 2;
        for (int c = 0; c < (int)rows[(size_t)r].size(); c++) {
            float d = fabsf(centre(r, c) - at);
            if (d < bd) { bd = d; best = c; }
        }
        return best;
    };
    C.kr = std::max(0, std::min(C.kr, (int)rows.size() - 1));
    C.kc = std::max(0, std::min(C.kc, (int)rows[(size_t)C.kr].size() - 1));
    if (k.left) C.kc = (C.kc + (int)rows[(size_t)C.kr].size() - 1) % (int)rows[(size_t)C.kr].size();
    if (k.right) C.kc = (C.kc + 1) % (int)rows[(size_t)C.kr].size();
    if (k.up || k.down) {
        float at = centre(C.kr, C.kc);
        C.kr = (C.kr + (k.up ? (int)rows.size() - 1 : 1)) % (int)rows.size();
        C.kc = nearest(C.kr, at);
    }

    // the picture: the chat dimmed under a glass panel
    dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(0, 0, 0, 140));
    float x = 75, y = 66, w = 490, h = 318, in = 17;
    glass(dl, f, x, y, w, h, 9, IM_COL32(18, 12, 14, 255), 0.85f);
    std::string who, head;
    if (C.kb_kind == KB_FRIEND) { head = "ADD FRIEND"; who = ""; }
    else if (C.kb_kind == KB_CREW_INVITE) { head = "INVITE TO"; who = C.v.crew_name; }
    else if (C.kb_kind == KB_FIGHT) { head = "MESSAGE TO"; who = rts_dock_live() ? rts_dock_target() : "the room"; }
    else if (C.kb_kind == KB_CREW_NAME) { head = "NEW CREW - ITS NAME"; who = ""; }
    else if (C.kb_kind == KB_CREW_TAG) { head = "NEW CREW - ITS TAG"; who = C.crew_new_name; }
    else if (C.kb_kind == KB_QUICK) { head = "QUICK CHAT - LINE"; who = std::to_string(QW.editing + 1); }
    else if (C.kb_kind == KB_CREW_CHALLENGE) { head = "CHALLENGE A CREW - ITS TAG"; who = ""; }
    else if (C.tab == TAB_MESSAGES) { head = "MESSAGE TO"; who = convo_name(C.dm_with); }
    else if (C.tab == TAB_CREW) { head = "MESSAGE TO"; who = "your crew"; }
    else { head = "MESSAGE TO"; who = C.region ? region_chip(C.region) : "everyone"; }
    text(dl, f, g_title, 13, x + in, y + 14, IM_COL32(242, 230, 200, 180), head.c_str(), LEFT, 0);
    if (!who.empty())
        text(dl, f, g_hand, 17, x + in + text_width(f, g_title, 13, head.c_str()) + 6, y + 12, CREAM, who.c_str(), LEFT, 0.6f);
    char count[24];
    snprintf(count, sizeof(count), "%d / %d", utf8_runes(s), kb_max());
    text(dl, f, g_body, 9, x + w - in, y + 17, DIM, count, RIGHT, 0);
    // the text and its cursor
    float fy = y + 37, fw = w - 2 * in;
    rect(dl, f, x + in, fy, fw, 32, IM_COL32(0, 0, 0, 128), 6);
    dl->AddRect(f.p(x + in, fy), f.p(x + in + fw, fy + 32), with_alpha(RED, 0.8f), 6 * f.s(), 0, 1.0f * f.s());
    cur = std::max(0, std::min(cur, (int)s.size()));
    std::string before = s.substr(0, (size_t)cur);
    float cw = text_width(f, g_body, 14, before.c_str()), shift = std::max(0.0f, cw - (fw - 24));
    dl->PushClipRect(f.p(x + in + 4, fy), f.p(x + in + fw - 4, fy + 32), true);
    if (s.empty() && C.kb_kind == KB_QUICK && QW.editing >= 0 && QW.editing < QUICK_LINES)
        text(dl, f, g_body, 14, x + in + 9, fy + 7, DIM, (std::string("Empty: the default, ") + k_quick_defaults[QW.editing]).c_str(),
             LEFT, 0);
    else if (s.empty() && C.kb_kind != KB_CHAT)
        text(dl, f, g_body, 14, x + in + 9, fy + 7, DIM, C.kb_kind == KB_CREW_NAME ? "3 to 24 letters, digits and spaces" :
             C.kb_kind == KB_CREW_TAG ? "2 to 4 letters or digits" : C.kb_kind == KB_CREW_CHALLENGE ? "Their crew's tag, e.g. RHR" :
             "Their name, exactly", LEFT, 0);
    text(dl, f, g_body, 14, x + in + 9 - shift, fy + 7, CREAM, s.c_str(), LEFT, 0);
    rect(dl, f, x + in + 9 - shift + cw + 1, fy + 8, 1.5f, 16, GOLD_TEXT);
    dl->PopClipRect();
    // suggestions: R2 takes the first
    std::vector<std::string> sug = suggestions();
    float sx = x + in, sy = fy + 41;
    int completions = 0;
    {
        const std::string &t = s;
        int a = std::min(cur, (int)t.size());
        while (a > 0 && t[(size_t)a - 1] != ' ') a--;
        if (a < cur) for (auto &w2 : sug) {
            std::string lw = w2;
            for (auto &c : lw) c = (char)tolower((unsigned char)c);
            std::string part = t.substr((size_t)a, (size_t)(cur - a));
            for (auto &c : part) c = (char)tolower((unsigned char)c);
            if (lw.size() > part.size() && !lw.compare(0, part.size(), part)) completions++;
        }
    }
    if (!sug.empty()) sx += plate_hint(dl, f, sx, sy + 2, ps_icons() ? "R2" : "RT", "") + 2;
    for (int i = 0; i < (int)sug.size(); i++) {
        float cwid = text_width(f, g_title, 9.5f, sug[(size_t)i].c_str()) + 16;
        if (sx + cwid > x + w - in) break;
        bool first = i == 0;
        rect(dl, f, sx, sy, cwid, 20, first ? GOLD_TEXT : IM_COL32(255, 205, 60, 30), 10);
        text(dl, f, g_title, 9.5f, sx + cwid / 2, sy + 4.5f, first ? IM_COL32(26, 18, 8, 255) : IM_COL32(255, 231, 166, 255),
             sug[(size_t)i].c_str(), CENTER, 0);
        if (mouse_click(f, sx, sy, cwid, 20)) apply_suggestion(sug[(size_t)i], i < completions);
        sx += cwid + 5;
    }
    if (k.rt && !sug.empty()) apply_suggestion(sug[0], completions > 0);
    // the keys
    float ky = sy + 31, kh = 31, gap = 4;
    for (int r = 0; r < (int)rows.size(); r++) {
        float total = 0;
        for (auto &key : rows[(size_t)r]) total += key.span;
        float unit = (fw - gap * (rows[(size_t)r].size() - 1)) / total, kx = x + in;
        for (int c = 0; c < (int)rows[(size_t)r].size(); c++) {
            const Key &key = rows[(size_t)r][(size_t)c];
            float kw = unit * key.span;
            bool on = r == C.kr && c == C.kc, wide = key.kind != K_CHAR;
            ImU32 fill = on ? RED : key.kind == K_SEND ? BUBBLE_ME : wide ? IM_COL32(255, 255, 255, 31) : IM_COL32(255, 255, 255, 20);
            if (key.kind == K_SHIFT && (C.shift || C.caps)) fill = on ? RED : IM_COL32(255, 205, 60, 70);
            if (on) {
                for (int g = 3; g >= 1; g--)
                    dl->AddRect(f.p(kx - g, ky + r * (kh + gap) - g), f.p(kx + kw + g, ky + r * (kh + gap) + kh + g),
                                IM_COL32(200, 16, 46, 40 * (4 - g)), (5 + g) * f.s(), 0, 1.5f * f.s());
            }
            rect(dl, f, kx, ky + r * (kh + gap), kw, kh, fill, 5);
            if (on) dl->AddRect(f.p(kx, ky + r * (kh + gap)), f.p(kx + kw, ky + r * (kh + gap) + kh), IM_COL32(255, 90, 110, 255),
                                5 * f.s(), 0, 1.5f * f.s());
            std::string label = key.label;      // capitals on the keys, as the design draws them
            if (key.kind == K_SEND && C.kb_kind == KB_FRIEND) label = "ADD";
            if (key.kind == K_SEND && C.kb_kind == KB_CREW_INVITE) label = "INVITE";
            if (key.kind == K_SEND && C.kb_kind == KB_CREW_NAME) label = "NEXT";
            if (key.kind == K_SEND && C.kb_kind == KB_CREW_TAG) label = "CREATE";
            if (key.kind == K_SEND && C.kb_kind == KB_QUICK) label = "SAVE";
            if (key.kind == K_SEND && C.kb_kind == KB_CREW_CHALLENGE) label = "NEXT";
            if (key.kind == K_SHIFT && C.caps) label = "CAPS";
            float size = wide ? 10 : 13;
            if (key.kind == K_BKSP) {       // a backspace arrow
                ImVec2 c0 = f.p(kx + kw / 2, ky + r * (kh + gap) + kh / 2);
                float u = 4.5f * f.s();
                dl->AddTriangleFilled(ImVec2(c0.x - u * 1.6f, c0.y), ImVec2(c0.x - u * 0.6f, c0.y - u), ImVec2(c0.x - u * 0.6f, c0.y + u), CREAM);
                dl->AddRectFilled(ImVec2(c0.x - u * 0.6f, c0.y - u), ImVec2(c0.x + u * 1.6f, c0.y + u), CREAM, 1.5f * f.s());
                dl->AddLine(ImVec2(c0.x, c0.y - u * 0.5f), ImVec2(c0.x + u, c0.y + u * 0.5f), on ? RED : IM_COL32(40, 30, 30, 255), 1.2f * f.s());
                dl->AddLine(ImVec2(c0.x, c0.y + u * 0.5f), ImVec2(c0.x + u, c0.y - u * 0.5f), on ? RED : IM_COL32(40, 30, 30, 255), 1.2f * f.s());
            } else if (key.kind == K_SHIFT && !C.caps) {     // an up arrow
                ImVec2 c0 = f.p(kx + kw / 2, ky + r * (kh + gap) + kh / 2);
                float u = 5 * f.s();
                dl->AddTriangle(ImVec2(c0.x, c0.y - u), ImVec2(c0.x - u, c0.y), ImVec2(c0.x + u, c0.y), CREAM, 1.3f * f.s());
                dl->AddRect(ImVec2(c0.x - u * 0.45f, c0.y), ImVec2(c0.x + u * 0.45f, c0.y + u * 0.9f), CREAM, 0, 0, 1.3f * f.s());
            } else {
                text(dl, f, g_title, size, kx + kw / 2, ky + r * (kh + gap) + (kh - size * 1.15f) / 2, on ? IM_COL32(255, 245, 230, 255) : CREAM,
                     label.c_str(), CENTER, 0);
            }
            if (mouse_click(f, kx, ky + r * (kh + gap), kw, kh)) { C.kr = r; C.kc = c; kb_press(key); }
            kx += kw + gap;
        }
    }
    if (k.a) kb_press(rows[(size_t)C.kr][(size_t)C.kc]);
    if (k.start || k.enter) kb_submit();
    // the hints, as the design has them
    float hx = 75, hy = 420;
    hx += hint(dl, f, hx, hy, "a", "TYPE");
    hx += hint(dl, f, hx, hy, "x", "DELETE");
    hx += hint(dl, f, hx, hy, "y", "SPACE");
    hx += plate_hint(dl, f, hx, hy, ps_icons() ? "L2" : "LT", C.caps ? "CAPS OFF" : "CAPS");
    hx += plate_hint(dl, f, hx, hy, ps_icons() ? "L1" : "LB", "") - 2;
    hx += plate_hint(dl, f, hx, hy, ps_icons() ? "R1" : "RB", "CURSOR");
    hx += plate_hint(dl, f, hx, hy, start_button_name(), C.kb_kind == KB_FRIEND ? "ADD" : C.kb_kind == KB_CREW_INVITE ? "INVITE" :
                     C.kb_kind == KB_CREW_NAME || C.kb_kind == KB_CREW_CHALLENGE ? "NEXT" : C.kb_kind == KB_CREW_TAG ? "CREATE" :
                     C.kb_kind == KB_QUICK ? "SAVE" : "SEND");
    hint(dl, f, hx, hy, "b", "CLOSE");
    if (k.b || k.esc) C.kb = false;
}

// ---- the toasts ----

void draw_toasts(ImDrawList *dl, const Frame &f)
{
    for (auto &t : social::take_toasts()) {
        // the conversation on screen needs no toast
        if (t.kind == social::TOAST_DM && C.open && C.tab == TAB_MESSAGES && C.dm_with == t.dm_from) continue;
        if (gallery_on()) continue;
        C.toasts.push_back(t);
    }
    unsigned long long now = GetTickCount64();
    C.toasts.erase(std::remove_if(C.toasts.begin(), C.toasts.end(), [&](const social::Toast &t) { return now - t.at > 6000; }),
                   C.toasts.end());
    // TURF WAR's header (the season and its days left, 76..118) sits where the column starts on the other
    // pages: there the toasts go above it, beside the tabs, one at a time (the newest; the chat keeps them all)
    const bool turf = S.page == TURF;
    while (C.toasts.size() > (turf ? 1u : 3u)) C.toasts.erase(C.toasts.begin());
    float y = turf ? 4.0f : 50.0f;
    for (auto &t : C.toasts) {
        float age = (now - t.at) / 1000.0f, a = age < 0.25f ? age / 0.25f : age > 5.4f ? (6 - age) / 0.6f : 1;
        float w = 190, x = 606 - w + (1 - std::min(1.0f, age / 0.25f)) * 30;
        const char *kind = t.kind == social::TOAST_DM ? "MESSAGE" : t.kind == social::TOAST_REQUEST ? "FRIEND REQUEST" :
                           t.kind == social::TOAST_FRIEND ? "NEW FRIEND" : t.kind == social::TOAST_CREW ? "CREW" : "NOTICE";
        glass(dl, f, x, y, w, 38, 6, IM_COL32(18, 12, 14, 255), 0.92f * a);
        rect(dl, f, x, y, 3, 38, with_alpha(t.kind == social::TOAST_DM ? RED : GOLD_TEXT, a), 1.5f);
        text(dl, f, g_title, 8, x + 10, y + 4, with_alpha(t.kind == social::TOAST_DM ? IM_COL32(255, 110, 120, 255) : GOLD_TEXT, a),
             kind, LEFT, 0);
        text(dl, f, g_hand, 12, x + 10 + text_width(f, g_title, 8, kind) + 6, y + 1, with_alpha(CREAM, a), t.title.c_str(), LEFT, 0.5f);
        dl->PushClipRect(f.p(x + 8, y), f.p(x + w - 6, y + 38), true);
        text(dl, f, g_body, 9.5f, x + 10, y + 19, with_alpha(CREAM, a), t.text.c_str(), LEFT, 0);
        dl->PopClipRect();
        if (t.kind == social::TOAST_DM && S.page != CODE && S.page != NAME && mouse_click(f, x, y, w, 38)) {
            C.open = true;
            C.opened_at = GetTickCount64();
            open_dm(t.dm_from);
        }
        y += 43;
    }
}

// ---- tests: RECOMP_TEST_SOCIAL_UI ----
//
// "SECONDS:action;..." from the moment the social lists are loaded: chat=TAB (open the chat on that
// tab: room, global, friends, messages, crew), keyboard=TEXT (the on-screen keyboard over the tab with
// that text), friend=NAME (the keyboard of ADD FRIEND with that name), dm=NAME (MESSAGES with that
// friend), type=TEXT (the tab's text box), send, close, mute=NAME / unmute=NAME (MUTE IN ROOM); pad=BUTTON (a, b, x, y, lb, rb, start, back,
// up, down, left, right) and key=KEY (enter, escape, backspace, tab) press it for a frame as the pad's
// or keyboard's own press arrives, text=TEXT types it; room=create opens a room. Stage 2c:
// crewcreate=NAME:TAG (CREATE A CREW through its two keyboards), crewinvite=NAME (INVITE A PLAYER's
// keyboard), menu=NAME (the player menu on a friend, crew mate or sender). Stage 4 (turf_ui.inc):
// turfhub (the hub's TURF WAR picked, or why not; then pad=a opens it), turf (the page), turfsel=ID (a
// venue by feID), turfpick=TAG (CLAIM's crew), turflog=ID (the venue and what this crew may do there);
// leaveroom. hubtourn: the hub on TOURNAMENTS. Each step writes a [SOCIAL-UI] line.

ImGuiKey test_key(const std::string &name)
{
    static const struct { const char *name; ImGuiKey key; } keys[] = {
        { "a", ImGuiKey_GamepadFaceDown }, { "b", ImGuiKey_GamepadFaceRight }, { "x", ImGuiKey_GamepadFaceLeft },
        { "y", ImGuiKey_GamepadFaceUp }, { "lb", ImGuiKey_GamepadL1 }, { "rb", ImGuiKey_GamepadR1 },
        { "start", ImGuiKey_GamepadStart }, { "back", ImGuiKey_GamepadBack }, { "up", ImGuiKey_GamepadDpadUp },
        { "down", ImGuiKey_GamepadDpadDown }, { "left", ImGuiKey_GamepadDpadLeft }, { "right", ImGuiKey_GamepadDpadRight },
        { "enter", ImGuiKey_Enter }, { "escape", ImGuiKey_Escape }, { "backspace", ImGuiKey_Backspace }, { "tab", ImGuiKey_Tab },
    };
    for (auto &k : keys) if (name == k.name) return k.key;
    return ImGuiKey_None;
}

bool turf_test_action(const std::string &what, const std::string &arg);    // turf_ui.inc

void chat_test_step()
{
    static std::vector<std::pair<float, std::string>> steps;
    static size_t next = 0;
    static bool parsed = false;
    static ImGuiKey held = ImGuiKey_None;      // a test press: down one frame, up the next
    if (held != ImGuiKey_None) { ImGui::GetIO().AddKeyEvent(held, false); held = ImGuiKey_None; }
    if (!parsed) {
        parsed = true;
        if (const char *e = getenv("RECOMP_TEST_SOCIAL_UI")) {
            std::string s = e;
            size_t a = 0;
            while (a < s.size()) {
                size_t b = s.find(';', a);
                std::string step = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
                size_t c = step.find(':');
                if (c != std::string::npos) steps.push_back({ (float)atof(step.substr(0, c).c_str()), step.substr(c + 1) });
                if (b == std::string::npos) break;
                a = b + 1;
            }
        }
    }
    // RECOMP_TEST_SOCIAL's ui:ACTION step (social.cpp): one of these at a point of that script (after a crew
    // battle, whenever it ends), else the timed ones
    std::string step = social::test_ui_take();
    if (step.empty()) {
        if (next >= steps.size() || !C.ready_at) return;
        if ((GetTickCount64() - C.ready_at) / 1000.0f < steps[next].first) return;
        step = steps[next++].second;
    }
    std::string what = step.substr(0, step.find('=')), arg = step.find('=') == std::string::npos ? "" : step.substr(step.find('=') + 1);
    if (what == "chat") {
        C.open = C.opened_once = true;
        C.kb = C.menu = false;
        for (int t = 0; t < TAB_COUNT; t++) {
            std::string n = k_tab_names[t];
            for (auto &c : n) c = (char)tolower((unsigned char)c);
            if (n == arg) C.tab = t;
        }
    } else if (what == "keyboard") {
        C.open = true;
        open_keyboard(KB_CHAT);
        C.draft[C.tab] = arg;
        C.cursor[C.tab] = (int)arg.size();
    } else if (what == "friend") {
        C.open = true;
        C.tab = TAB_FRIENDS;
        open_keyboard(KB_FRIEND);
        C.friend_name = arg;
        C.friend_cursor = (int)arg.size();
    } else if (what == "dm") {
        for (auto &fr : C.v.friends) if (fr.name == arg) { C.open = true; C.kb = false; open_dm(fr.id); }
    } else if (what == "type") {
        C.draft[C.tab] = arg;
        C.cursor[C.tab] = (int)arg.size();
    } else if (what == "send") {
        if (C.kb) kb_submit(); else chat_send();
    } else if (what == "close") {
        C.open = C.kb = C.menu = C.rp = false;
    } else if (what == "hubcrew") {                 // build 77: the window shut, the hub on MY CREW (then pad=a)
        C.open = C.kb = C.menu = C.rp = false;
        S.page = HUB;
        S.hub_sel = HUB_CREW;
    } else if (what == "hubtourn") {                // build 129: the hub on TOURNAMENTS (then pad=a)
        C.open = C.kb = C.menu = C.rp = false;
        S.page = HUB;
        S.hub_sel = HUB_TSET;
    } else if (what == "mycrew") {                  // build 77: what A on MY CREW does (in a room: no hub)
        open_my_crew();
    } else if (what == "pad" || what == "key") {    // as the pad's or the keyboard's own press arrives
        held = test_key(arg);
        if (held != ImGuiKey_None) ImGui::GetIO().AddKeyEvent(held, true);
    } else if (what == "text") {
        ImGui::GetIO().AddInputCharactersUTF8(arg.c_str());
    } else if (what == "mute" || what == "unmute") {    // the ROOM tab's MUTE IN ROOM on that player
        room_mute(arg, room_only() ? 0 : (unsigned)room_account_of(arg), what == "mute");     // as the ROOM tab does
    } else if (what == "crewcreate") {              // the keyboard's name, NEXT, its tag, CREATE
        C.open = true;
        C.tab = TAB_CREW;
        open_keyboard(KB_CREW_NAME);
        C.friend_name = arg.substr(0, arg.find(':'));
        kb_submit();
        C.friend_name = arg.find(':') == std::string::npos ? "" : arg.substr(arg.find(':') + 1);
        kb_submit();
    } else if (what == "crewinvite") {
        C.open = true;
        C.tab = TAB_CREW;
        C.crew_view = 0;
        open_keyboard(KB_CREW_INVITE);
        C.friend_name = arg;
        kb_submit();
    } else if (what == "menu") {
        long long id = 0;
        for (auto &fr : C.v.friends) if (fr.name == arg) id = fr.id;
        for (auto &m : C.v.crew_roster) if (m.name == arg) id = m.id;
        for (auto &l : C.v.global) if (l.name == arg && l.from) id = l.from;
        C.open = true;
        for (auto &m : C.v.crew_roster) if (m.id == id && C.tab == TAB_CREW) { crew_member_menu(m); id = 0; }
        if (id) {
            open_player_menu(id, arg);
            if (C.tab == TAB_GLOBAL) {
                std::vector<const social::Line *> lines;
                for (auto &l : C.v.global) lines.push_back(&l);
                for (size_t i = lines.size(); i-- > 0;) if (lines[i]->from == id) { menu_report_line(lines, i, lines[i]->channel); break; }
            }
        }
    } else if (what == "quickedit") {               // the QUICK CHAT page's keyboard on line N: TEXT, SAVE
        QW.editing = atoi(arg.c_str()) - 1;
        open_keyboard(KB_QUICK);
        C.friend_name = arg.find(':') == std::string::npos ? "" : arg.substr(arg.find(':') + 1);
        C.friend_cursor = (int)C.friend_name.size();
        kb_submit();
        fprintf(stderr, "[SOCIAL-UI] quick chat line %d is now: %s\n", atoi(arg.c_str()), quick_line(atoi(arg.c_str()) - 1).c_str());
    } else if (what == "reportroom") {              // the ROOM tab's menu on NAME, then REPORT (their newest room line)
        long long id = 0;
        for (auto &l : room_lines()) if (l.name == arg && l.from) id = l.from;
        C.open = true;
        C.tab = TAB_ROOM;
        open_player_menu(id, arg);
        C.menu_room = true;
        menu_report_newest(id, arg, true);
        if (id && C.menu_channel == "room") {
            social::report(C.menu_id, C.menu_channel, C.menu_msg, C.menu_text, C.menu_context, C.menu_room_code);
            fprintf(stderr, "[SOCIAL-UI] report %s (room, room %s)\n", arg.c_str(), C.menu_room_code.c_str());
        }
        C.menu = false;
    } else if (what == "reportplayer") {            // REPORT PLAYER on NAME:REASON[:NOTE] (REASON 0..3), then SEND
        std::vector<std::string> parts;
        for (size_t a = 0;;) {
            size_t b = arg.find(':', a);
            parts.push_back(arg.substr(a, b == std::string::npos ? std::string::npos : b - a));
            if (b == std::string::npos || parts.size() == 2) {
                if (b != std::string::npos) parts.push_back(arg.substr(b + 1));     // the note may hold ':'
                break;
            }
            a = b + 1;
        }
        long long id = parts.empty() ? 0 : room_account_of(parts[0]);
        for (auto &fr : C.v.friends) if (!parts.empty() && fr.name == parts[0]) id = fr.id;
        C.open = true;
        C.tab = TAB_ROOM;
        if (id && report_offered(id)) {
            open_report_form(id, parts[0]);
            C.rp_reason = parts.size() > 1 ? std::max(0, std::min(3, atoi(parts[1].c_str()))) : 0;
            if (parts.size() > 2) C.rp_note = parts[2].substr(0, RP_NOTE_MAX);
            send_report_form();
        } else {
            fprintf(stderr, "[SOCIAL-UI] report player %s: not offered (no account, no room or match)\n", arg.c_str());
        }
    } else if (what == "crewladder") {              // stage 3: CREW LADDER
        C.open = true;
        C.kb = C.menu = false;
        C.tab = TAB_CREW;
        C.crew_view = 2;
        social::ladder();
    } else if (what == "crewpicker") {              // stage 3: CHALLENGE A CREW's format picker on a tag (no challenge sent)
        C.open = true;
        C.kb = C.menu = false;
        C.tab = TAB_CREW;
        open_picker(0, arg, "");
        for (auto &row : C.v.ladder) if (row.tag == arg) { C.picker_crew = row.id; C.picker_name = row.name; }
    } else if (what == "crewleave1") {              // build 76: LEAVE CREW chosen and pressed once (its warning shows)
        C.open = true;
        C.kb = C.menu = C.picker = false;
        C.tab = TAB_CREW;
        C.crew_view = 0;
        C.test_leave_sel = true;
        C.confirm_leave = !(C.v.crew_role == "boss" && C.v.crew_roster.size() > 1);
        fprintf(stderr, "[SOCIAL-UI] crew: leave pressed once (%s)\n", C.confirm_leave ? "asks to be sure" : "Boss: hand over first");
    } else if (what == "onlinemenu") {              // build 76: the ONLINE tab's player menu on NAME
        int total;
        C.open = true;
        C.kb = false;
        C.tab = TAB_ONLINE;
        for (auto &w : online_rows(&total)) if (w.name == arg) open_online_menu(w);
    } else if (what == "crewpage") {                // stage 3: the crew's page (its battle line and buttons)
        C.open = true;
        C.kb = C.menu = C.picker = false;
        C.tab = TAB_CREW;
        C.crew_view = 0;
    } else if (what == "room") {                    // a room of this copy's own (a presence other than the menu)
        NetRoomSettings rs;
        default_settings(rs);
        netplay_lobby_create(&rs);
    } else if (what == "locker") {                  // build 104: the Locker on a slot (locker_ui.inc)
        C.open = C.kb = C.menu = false;
        locker_test(arg);
    } else if (what == "hub") {                     // build 104: back on the hub (from the Locker)
        C.open = C.kb = C.menu = false;
        S.page = HUB;
        locker_test("");
    } else if (what == "leaveroom") {               // out of the room (a crew battle's, after it): the hub
        C.open = C.kb = C.menu = false;
        NetRoom r;
        lobby_room(&r);
        if (r.in_room) netplay_lobby_leave();
        S.page = HUB;
        g_open_req = 1;     // leaving the crew battle's screen closes the online screens: open them on the hub
        fprintf(stderr, "[SOCIAL-UI] leaveroom: %s\n", r.in_room ? "left the room" : "not in a room");
    } else if (turf_test_action(what, arg)) {       // stage 4: turfhub, turf, turfsel=ID, turfpick=TAG, turflog=ID
        C.open = C.kb = C.menu = false;
    }
    fprintf(stderr, "[SOCIAL-UI] %s (tab %s, keyboard %d)\n", step.c_str(), k_tab_names[C.tab], (int)C.kb);
}

// Sends line i where the wheel was opened; true when it went out.
bool quick_send(int where, int tab, int i)
{
    std::string text = quick_line(i);
    if (text.empty()) return false;
    const char *to = "room";
    bool ok = false;
    if (where != QW_TAB || tab == TAB_ROOM) {
        ok = room_chat_state() == 1 && netplay_room_chat_send(text.c_str());
    } else if (tab == TAB_GLOBAL) {
        std::string region = region_id(C.region);
        if (region.empty()) region = social::region_of_server(connected_server());
        social::send_global(region.empty() ? "eu" : region.c_str(), text);
        to = "global";
        ok = true;
    } else if (tab == TAB_MESSAGES && C.dm_with) {
        social::send_dm(C.dm_with, text);
        to = "messages";
        ok = true;
    } else if (tab == TAB_CREW && C.v.crew) {
        social::send_crew(text);
        to = "crew";
        ok = true;
    }
    if (ok) fprintf(stderr, "[SOCIAL-UI] quick chat %d sent to %s: %s\n", i + 1, to, text.c_str());
    return ok;
}

void quick_open(int where, int tab)
{
    QW.open = true;
    QW.where = where;
    QW.tab = tab;
    QW.sel = -1;
    QW.sticky = false;
    QW.button = quick_button();
    QW.opened = GetTickCount64();
    QW.opened_frame = ImGui::GetFrameCount();
    QW.gallery = false;
    fprintf(stderr, "[SOCIAL-UI] quick chat: wheel opened (%s)\n",
            where == QW_FIGHT ? "over the fight" : where == QW_ROOM ? "room" : k_tab_names[tab]);
}

void quick_close(const char *why)
{
    if (!QW.open) return;
    QW.open = false;
    if (!QW.gallery) fprintf(stderr, "[SOCIAL-UI] quick chat: wheel closed (%s)\n", why);
    QW.gallery = false;
}

// The keys 1-8 (top row or keypad): the line's index, -1 none. plain: without Ctrl too.
int quick_number_key(bool plain)
{
    if (gallery_on()) return -1;
    bool ctrl = ImGui::GetIO().KeyCtrl;
    if (!plain && !ctrl) return -1;
    for (int i = 0; i < QUICK_LINES; i++)
        if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_1 + i), false) || ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_Keypad1 + i), false))
            return i;
    return -1;
}

// Tests: RECOMP_TEST_QUICK_CHAT="WHERE:SECONDS:LINE[:a];..." presses the wheel's button on this copy's
// pad as a player would (through the overlay's pad input, test_pad below): WHERE room (seconds after
// this copy came into a room), fight (after its fight started) or chat (after the chat window was
// ready). It holds the button, points the left stick at LINE (1-8) and lets go; ":a" taps the button
// (the wheel stays open), points and presses A.
struct QuickTest { std::string where; float at = 0; int line = 0; bool tap = false; };
struct QuickTestRun {
    std::vector<QuickTest> steps;
    size_t next = 0;
    bool parsed = false;
    int phase = 0;
    unsigned long long t = 0;
    int buttons = 0;                // bit 0 the wheel's button, bit 1 A
    float lx = 0, ly = 0;
    unsigned long long room_at = 0, fight_at = 0;
} QT;

void quick_test_tick()
{
    if (!QT.parsed) {
        QT.parsed = true;
        if (const char *e = getenv("RECOMP_TEST_QUICK_CHAT")) {
            std::string s = e;
            size_t a = 0;
            while (a < s.size()) {
                size_t b = s.find(';', a);
                std::string step = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
                QuickTest q;
                size_t c1 = step.find(':'), c2 = c1 == std::string::npos ? c1 : step.find(':', c1 + 1);
                if (c2 != std::string::npos) {
                    q.where = step.substr(0, c1);
                    q.at = (float)atof(step.substr(c1 + 1, c2 - c1 - 1).c_str());
                    q.line = atoi(step.c_str() + c2 + 1);
                    q.tap = step.find(":a", c2 + 1) != std::string::npos;
                    if (q.line >= 1 && q.line <= QUICK_LINES) QT.steps.push_back(q);
                }
                if (b == std::string::npos) break;
                a = b + 1;
            }
        }
    }
    if (QT.steps.empty()) return;
    unsigned long long now = GetTickCount64();
    NetRoom r;
    lobby_room(&r);
    if (r.in_room && !QT.room_at) QT.room_at = now;
    if (!r.in_room && !(net_state() == NETPLAY_CONNECTED && net_in_lobby())) QT.room_at = 0;
    if (netplay_in_fight() && !QT.fight_at) QT.fight_at = now;
    if (QT.next >= QT.steps.size()) return;
    const QuickTest &q = QT.steps[QT.next];
    // the line's direction: 1 up, then clockwise in eighths
    float ang = (q.line - 1) * 3.14159265f / 4;
    float dx = sinf(ang), dy = -cosf(ang);
    switch (QT.phase) {
    case 0: {
        unsigned long long base = q.where == "room" ? QT.room_at : q.where == "fight" ? QT.fight_at : C.ready_at;
        if (q.where == "chat" && !C.open) base = 0;
        if (!base || (now - base) / 1000.0f < q.at) return;
        fprintf(stderr, "[SOCIAL-UI] quick chat test: %s %.1f s, line %d%s: the pad's %s\n", q.where.c_str(), q.at, q.line,
                q.tap ? " (tap, A)" : "", quick_button_name());
        QT.buttons = 1;
        QT.phase = 1;
        QT.t = now;
        return;
    }
    case 1:     // held a moment (a tap: let go at once), then point
        if (q.tap) {       // let go, then point only once the wheel has seen the release (a slow copy)
            if (now - QT.t < 120) return;
            if (QT.buttons) { QT.buttons = 0; QT.t = now; return; }
            if (now - QT.t < 800) return;
        } else if (now - QT.t < 300) {
            return;
        }
        QT.lx = dx;
        QT.ly = dy;
        QT.phase = 2;
        QT.t = now;
        return;
    case 2:     // pointed long enough for a capture, then let go (or A)
        {   // RECOMP_TEST_QUICK_CHAT_HOLD_MS: longer, for a slow copy's captures (a spectator)
            static const unsigned long long hold = getenv("RECOMP_TEST_QUICK_CHAT_HOLD_MS") ?
                                                   (unsigned long long)atoi(getenv("RECOMP_TEST_QUICK_CHAT_HOLD_MS")) : 2200;
            if (now - QT.t < hold) return;
        }
        if (q.tap) QT.buttons |= 2;
        else QT.buttons = 0;
        QT.phase = 3;
        QT.t = now;
        return;
    default:
        if (now - QT.t < 150) return;
        QT.buttons = 0;
        QT.lx = QT.ly = 0;
        QT.phase = 0;
        QT.next++;
        fprintf(stderr, "[SOCIAL-UI] quick chat test: step done (wheel %s)\n", QW.open ? "still open" : "closed");
        return;
    }
}

// The line the stick (either) or the D-pad points at; -1 none.
int quick_aim()
{
    auto an = [](ImGuiKey k) { return ImGui::GetKeyData(k)->AnalogValue; };
    float x = an(ImGuiKey_GamepadLStickRight) - an(ImGuiKey_GamepadLStickLeft) + an(ImGuiKey_GamepadRStickRight) -
              an(ImGuiKey_GamepadRStickLeft);
    float y = an(ImGuiKey_GamepadLStickDown) - an(ImGuiKey_GamepadLStickUp) + an(ImGuiKey_GamepadRStickDown) -
              an(ImGuiKey_GamepadRStickUp);
    if (x * x + y * y < 0.5f * 0.5f) {
        auto down = [](ImGuiKey a, ImGuiKey b) { return ImGui::IsKeyDown(a) || ImGui::IsKeyDown(b); };
        x = (float)(down(ImGuiKey_GamepadDpadRight, ImGuiKey_RightArrow) - down(ImGuiKey_GamepadDpadLeft, ImGuiKey_LeftArrow));
        y = (float)(down(ImGuiKey_GamepadDpadDown, ImGuiKey_DownArrow) - down(ImGuiKey_GamepadDpadUp, ImGuiKey_UpArrow));
        if (x == 0 && y == 0) return -1;
    }
    float deg = atan2f(x, -y) * 180.0f / 3.14159265f;      // 0 up, clockwise
    if (deg < 0) deg += 360;
    return ((int)floorf((deg + 22.5f) / 45.0f)) % QUICK_LINES;
}

// The wheel's places in the menu's 640x480 (the design's 1280x960, halved): clockwise from the top.
const float QW_CX = 320, QW_CY = 235, QW_OW = 100, QW_OH = 37;
const float k_qw_pos[QUICK_LINES][2] = { { 320, 105 }, { 433, 145 }, { 480, 235 }, { 433, 325 },
                                          { 320, 365 }, { 207, 325 }, { 160, 235 }, { 207, 145 } };

// Input and picture; returns true while it is open (then nothing under it takes input).
bool quick_wheel(ImDrawList *dl, const Frame &f, ImVec2 display)
{
    if (!QW.open) return false;
    bool fresh = QW.opened_frame == ImGui::GetFrameCount();
    if (!QW.gallery && !fresh) {
        unsigned long long age = GetTickCount64() - QW.opened;
        int aim = quick_aim();
        if (aim >= 0) QW.sel = aim;
        for (int i = 0; i < QUICK_LINES; i++)
            if (mouse_pick(f, k_qw_pos[i][0] - QW_OW / 2, k_qw_pos[i][1] - QW_OH / 2, QW_OW, QW_OH)) QW.sel = i;
        int send = -1;
        const char *why = nullptr;
        int num = quick_number_key(true);
        if (num >= 0) send = num;
        for (int i = 0; i < QUICK_LINES && send < 0; i++)
            if (mouse_click(f, k_qw_pos[i][0] - QW_OW / 2, k_qw_pos[i][1] - QW_OH / 2, QW_OW, QW_OH)) send = i;
        bool cancel = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (send < 0 && !cancel) {
            if (!QW.sticky) {
                if (!ImGui::IsKeyDown(QW.button)) {     // let go
                    if (QW.sel >= 0) send = QW.sel;
                    else if (age < 350 || ImGui::GetFrameCount() - QW.opened_frame <= 2) QW.sticky = true;   // a tap
                    else why = "let go without a line";
                }
            } else {
                bool choose = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                              ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
                if (choose && QW.sel >= 0) send = QW.sel;
                else if (ImGui::IsKeyPressed(QW.button, false)) why = "the button again";
            }
        }
        if (cancel) why = "cancelled";
        if (send >= 0) {
            quick_send(QW.where, QW.tab, send);
            quick_close("sent");
            return false;
        }
        if (why) {
            quick_close(why);
            return false;
        }
    }

    // the picture, as the design has it: the screen dimmed, a dashed ring, QUICK CHAT in the middle,
    // the eight lines around it, the one pointed at red with a line to it
    if (QW.where != QW_FIGHT) {     // the design's own ground: the haze, the page's title faint under the dim
        chat_backdrop(dl, display, 1.0f);
        text(dl, f, g_stencil, 30, 50, 24, with_alpha(CREAM, 0.5f), QW.where == QW_ROOM ? "ROOM" : k_tab_names[QW.tab], LEFT, 0);
    }
    dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(0, 0, 0, QW.where == QW_FIGHT ? 140 : 128));
    ImVec2 c = f.p(QW_CX, QW_CY);
    {
        float rr = 105 * f.s();
        const int dashes = 72;
        for (int i = 0; i < dashes; i += 2) {
            float a0 = i * 6.2831853f / dashes, a1 = (i + 1) * 6.2831853f / dashes;
            dl->AddLine(ImVec2(c.x + cosf(a0) * rr, c.y + sinf(a0) * rr), ImVec2(c.x + cosf(a1) * rr, c.y + sinf(a1) * rr),
                        IM_COL32(242, 230, 200, 31), 1.0f * f.s());
        }
    }
    dl->AddCircleFilled(c, 37.5f * f.s(), IM_COL32(18, 12, 14, 230), 64);
    dl->AddCircle(c, 37.5f * f.s(), IM_COL32(255, 255, 255, 26), 64, 1.0f * f.s());
    text(dl, f, g_title, 12, QW_CX, QW_CY - 15, GOLD_TEXT, "QUICK", CENTER, 0);
    text(dl, f, g_title, 12, QW_CX, QW_CY + 0.5f, GOLD_TEXT, "CHAT", CENTER, 0);
    if (QW.sel >= 0) {     // to the edge of the line's box nearest the middle
        float ox = k_qw_pos[QW.sel][0], oy = k_qw_pos[QW.sel][1], dx = ox - QW_CX, dy = oy - QW_CY;
        float s = 1e9f;
        if (fabsf(dx) > 0.01f) s = std::min(s, (QW_OW / 2) / fabsf(dx));
        if (fabsf(dy) > 0.01f) s = std::min(s, (QW_OH / 2) / fabsf(dy));
        float t = std::max(0.0f, 1.0f - s);
        dl->AddLine(c, f.p(QW_CX + dx * t, QW_CY + dy * t), with_alpha(RED, 0.8f), 2.0f * f.s());
    }
    for (int i = 0; i < QUICK_LINES; i++) {
        float x = k_qw_pos[i][0] - QW_OW / 2, y = k_qw_pos[i][1] - QW_OH / 2;
        bool on = i == QW.sel;
        // a soft shadow under each, the design's glow on the one pointed at
        rect(dl, f, x + 1, y + 5, QW_OW, QW_OH, IM_COL32(0, 0, 0, 70), 7);
        if (on)
            for (int g = 4; g >= 1; g--)
                dl->AddRect(f.p(x - g, y - g), f.p(x + QW_OW + g, y + QW_OH + g), IM_COL32(200, 16, 46, 36 * (5 - g)), (7 + g) * f.s(), 0,
                            1.5f * f.s());
        rect(dl, f, x, y, QW_OW, QW_OH, on ? RED : IM_COL32(18, 12, 14, 217), 7);
        if (on) dl->AddRect(f.p(x, y), f.p(x + QW_OW, y + QW_OH), IM_COL32(255, 90, 110, 255), 7 * f.s(), 0, 1.5f * f.s());
        else dl->AddLine(f.p(x + 6, y + 0.5f), f.p(x + QW_OW - 6, y + 0.5f), IM_COL32(255, 255, 255, 20), 1.0f * f.s());
        std::string label = quick_line(i);
        for (auto &ch : label) ch = (char)toupper((unsigned char)ch);
        float size = 14;
        while (size > 9 && text_width(f, g_title, size, label.c_str()) > QW_OW - 12) size -= 0.5f;
        if (text_width(f, g_title, size, label.c_str()) > QW_OW - 12) {     // still too long: cut, with dots
            while (!label.empty() && text_width(f, g_title, size, (label + "...").c_str()) > QW_OW - 12) {
                label.pop_back();
                while (!label.empty() && ((unsigned char)label.back() & 0xC0) == 0x80) label.pop_back();
            }
            label += "...";
        }
        text(dl, f, g_title, size, x + QW_OW / 2, y + (QW_OH - size * 1.2f) / 2, on ? IM_COL32(255, 245, 230, 255) : CREAM,
             label.c_str(), CENTER, 0);
        char num[4];
        snprintf(num, sizeof(num), "%d", i + 1);   // the keyboard's key for it
        text(dl, f, g_body, 7, x + 6, y + 3, on ? IM_COL32(255, 245, 230, 150) : IM_COL32(242, 230, 200, 70), num, LEFT, 0);
    }
    // the hints: aim, send, cancel; how it works on the right
    float hx = 48, hy = 438;
    dl->AddCircleFilled(f.p(hx + 8, hy + 8), 8 * f.s(), IM_COL32(85, 85, 85, 255));
    text(dl, f, g_body, 11, hx + 8, hy + 2, WHITE, "L", CENTER, 0);
    text(dl, f, g_title, 13, hx + 20, hy + 1, CREAM, "AIM", LEFT, 1.0f);
    hx += 20 + text_width(f, g_title, 13, "AIM") + 15;
    if (QW.sticky) hx += hint(dl, f, hx, hy, "a", "SEND") + 3;
    else hx += plate_hint(dl, f, hx, hy, quick_button_name(), "RELEASE TO SEND") + 3;
    hint(dl, f, hx, hy, "b", "CANCEL");
    std::string how = std::string("Hold ") + quick_button_name() +
                      ", point, let go - change the eight lines in Voice Chat";
    text(dl, f, g_body, 9, 592, hy + 3, IM_COL32(242, 230, 200, 128), how.c_str(), RIGHT, 0);
    return true;
}

// The online screens (chat_begin): the button opens the wheel in a room (the window shut) or on a
// tab of the window that takes writing.
void quick_online_open(const NetRoom &r)
{
    if (QW.open || gallery_on() || C.kb || C.menu) return;
    if (S.page == CODE || S.page == NAME || S.page == QUICK) return;
    if (!ImGui::IsKeyPressed(quick_button(), false)) return;
    if (C.open) {
        if (!C.v.ready && !room_only()) return;
        if (tab_types(C.tab)) quick_open(QW_TAB, C.tab);
    } else if (r.in_room && room_chat_state() == 1) {
        quick_open(QW_ROOM, TAB_ROOM);
    }
}

// The QUICK CHAT page: the eight lines (A edits one on the on-screen keyboard), RESET, BACK.
void draw_quick_page(ImDrawList *dl, const Frame &f, const Pad &pad, ImVec2 display)
{
    const int rows = QUICK_LINES + 2;       // the lines, RESET ALL, BACK
    int &sel = QW.quick_page_sel;
    bool editing = C.kb && C.kb_kind == KB_QUICK;
    if (!editing) {
        if (pad.up) sel = (sel + rows - 1) % rows;
        if (pad.down) sel = (sel + 1) % rows;
    }
    page_title(dl, f, "QUICK CHAT");
    float row_step = 300.0f / rows, row_h = row_step - 4;
    for (int i = 0; i < rows; i++) {
        float x = 50, y = 80 + i * row_step, w = 270, h = row_h;
        if (!editing && mouse_pick(f, x, y, w, h)) sel = i;
        bool on = sel == i;
        glass(dl, f, x, y, w, h, 7, on ? IM_COL32(44, 32, 22, 255) : IM_COL32(10, 10, 13, 255), on ? 0.78f : 0.6f);
        if (on) selector(dl, f, x, y, w, h);
        if (!editing && mouse_click(f, x, y, w, h)) const_cast<Pad &>(pad).a = true;
        if (i >= QUICK_LINES) {
            text(dl, f, g_title, 13, x + w / 2, y + (row_h - 14) / 2, on ? CREAM : GREY, i == QUICK_LINES ? "RESET ALL EIGHT" : "BACK",
                 CENTER);
            continue;
        }
        char num[8];
        snprintf(num, sizeof(num), "%d", i + 1);
        text(dl, f, g_title, 10, x + 12, y + (row_h - 11) / 2, ORANGE, num, LEFT, 0);
        std::string line = quick_line(i);
        dl->PushClipRect(f.p(x + 26, y), f.p(x + w - 10, y + h), true);
        text(dl, f, g_title, 12, x + 26, y + (row_h - 13) / 2, on ? WHITE : GREY, line.c_str(), LEFT, 0);
        dl->PopClipRect();
    }
    door_panel(dl, f);
    std::string how = std::string("In a room, on the results, as a spectator and in the chat: hold ") + quick_button_name() +
                      " (the stick's click), point at a line and let go. On a keyboard, 1 to 8 send them while the chat is "
                      "open. A changes a line; an empty one is the default again.";
    door_text(dl, f, &tex("ui/online_icon.png"), "QUICK CHAT", "EIGHT LINES ON A WHEEL", how.c_str());
    float hx = 50, hy = 438;
    if (!editing) {
        hx += hint(dl, f, hx, hy, "a", sel < QUICK_LINES ? "CHANGE" : "CHOOSE");
        hint(dl, f, hx, hy, "b", "BACK");
    }
    if (editing) {
        draw_keyboard(dl, f, display);
        if (!C.kb) QW.editing = -1;
        return;
    }
    if (pad.a) {
        if (sel < QUICK_LINES) {
            QW.editing = sel;
            open_keyboard(KB_QUICK);
            C.friend_name = quick_line(sel);
            C.friend_cursor = (int)C.friend_name.size();
            C.caps = false;
        } else if (sel == QUICK_LINES) {
            for (int i = 0; i < QUICK_LINES; i++) quick_line_set(i, "");
            say("The eight lines are the defaults again.");
        } else {
            S.page = VOICE;
        }
    } else if (pad.b) {
        S.page = VOICE;
    }
}

// ---- the window ----

// Every frame of the online screens, before the page: the copy of the social state, and ENTER or BACK
// opening the window. Returns true while the window has the input (the page then gets none).
bool chat_begin()
{
    if (!social_enabled()) {
        // room chat is the relay's: with the service's social features off the window still opens
        // in a room whose relay carries it, with the ROOM tab alone
        C.have = false;
        C.v = social::View();
        if (room_chat_state() < 0) {
            C.open = C.menu = false;
            if (C.kb_kind != KB_QUICK) C.kb = false;    // the QUICK CHAT page's keyboard is not the chat's
            C.ready_at = 0;
            if (QW.where != QW_FIGHT) quick_close("no room chat here");
            return false;
        }
        C.tab = TAB_ROOM;
        if (!C.ready_at) C.ready_at = GetTickCount64();
    } else {
        if (social::snapshot(C.v, C.have ? C.v.version : 0xFFFFFFFFu)) C.have = true;
        if (C.v.ready && !C.ready_at) C.ready_at = GetTickCount64();
        if (!C.v.ready) C.ready_at = 0;
        avatars_update();
    }
    chat_test_step();
    NetRoom r;
    lobby_room(&r);
    if (r.in_room) {        // the presence heartbeat names the room's mode (social.cpp)
        const char *mode = NETPLAY_IS_KOTH(r.settings.mode) ? "King of the Hill" : mode_name(r.settings.mode);
        social::set_mode_name(mode ? mode : "");
    }
    bool text_page = S.page == CODE || S.page == NAME || S.page == QUICK;
    if (!C.open && !QW.open && !gallery_on() && !text_page) {
        bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
        bool back = !back_is_ptt() && ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false);
        if (enter || back) {
            C.open = true;
            C.kb = C.menu = false;
            C.opened_at = GetTickCount64();
            if (r.in_room && !C.opened_once) C.tab = TAB_ROOM;      // the first time in a room: the room's tab
            C.opened_once = true;
            fprintf(stderr, "[SOCIAL-UI] chat opened (%s)\n", enter ? "Enter" : "Back");
        }
    }
    // the quick-chat wheel: its button in a room or on a tab that takes writing
    quick_test_tick();
    quick_online_open(r);
    C.mouse_off = C.open || QW.open;
    return C.open || QW.open;
}

// MY CREW in the hub (build 77, online_screen.cpp draw_hub). Signed in it shows while the CREW tab would
// (the service's social features on, its crews switch on: tab_shown), once the first snapshot is in;
// signed out it shows too and A asks for the sign-in (the crew is the account's). RECOMP_SOCIAL=off and
// the builds without the social service (those without online play): never.
bool my_crew_shown()
{
    if (gallery_on()) return G.my_crew;
#if defined(_WIN32) || DEFJAM_ONLINE_POSIX
    static const bool off = [] {
        const char *e = getenv("RECOMP_SOCIAL");
        return e && (!_stricmp(e, "off") || !strcmp(e, "0"));
    }();
    if (off) return false;
    enum AccountState acc = acc_state();
    if (acc != ACCOUNT_IN && acc != ACCOUNT_CHECKING) return true;
    return social_enabled() && C.v.ready && (C.v.crews || C.v.crew);
#else
    return false;
#endif
}

// A on MY CREW: the chat window on the CREW tab, on the crew's page (not its chat or the ladder); with no
// crew the tab's own page (the invites, CREATE A CREW). B closes the window as ever: back on the hub.
void open_my_crew()
{
    C.open = C.opened_once = true;
    C.kb = C.menu = C.rp = C.picker = false;
    C.tab = TAB_CREW;
    C.crew_view = 0;
    C.sel[TAB_CREW] = -1;
    C.line_skip = 0;
    C.confirm_leave = C.confirm_decline = false;
    C.opened_at = GetTickCount64();     // the A that chose it is still down: the window takes no press yet
    fprintf(stderr, "[SOCIAL-UI] chat opened (MY CREW, %s)\n", C.v.crew ? "the crew's page" : "no crew");
}

// Build 90: where the chips (chat_chip) end on the right, 0 when none show: page_title's corner notice keeps clear.
float chat_chips_right(const Frame &f)
{
    if (!social_enabled() && room_chat_state() < 0) return 0;
    if (C.open || S.page == CODE || S.page == NAME || S.page == QUICK) return 0;
    int n = C.v.unread + C.v.requests + room_unread();
    float w = text_width(f, g_title, 10, "CHAT") + text_width(f, g_body, 9, "ENTER") + 26 + (n ? 16 : 0);
    float right = 320 + w / 2;
    NetRoom r;
    lobby_room(&r);
    if (r.in_room && room_chat_state() == 1)
        right += 5 + text_width(f, g_title, 10, "QUICK CHAT") + text_width(f, g_body, 9, quick_button_name()) + 23;
    return right;
}

// The small CHAT chip on every online page while the window is shut: what opens it, and what is new.
void chat_chip(ImDrawList *dl, const Frame &f)
{
    // top centre: the corners carry the page title, the room's code and the vote's clock
    int n = C.v.unread + C.v.requests + room_unread();
    // where nobody has an Enter key (a Steam Deck in Gaming Mode) the pad's button
    const char *key = voice_no_keyboard() && !back_is_ptt() ? back_button_name() : "ENTER";
    float w = text_width(f, g_title, 10, "CHAT") + text_width(f, g_body, 9, key) + 26 + (n ? 16 : 0);
    float x = 320 - w / 2, y = 5;
    glass(dl, f, x, y, w, 17, 8, IM_COL32(10, 10, 13, 255), 0.62f);
    float px = x + 6;
    float pw = text_width(f, g_body, 9, key) + 6;
    rect(dl, f, px, y + 3, pw, 11, IM_COL32(70, 70, 70, 255), 3);
    text(dl, f, g_body, 9, px + pw / 2, y + 3.5f, WHITE, key, CENTER, 0);
    text(dl, f, g_title, 10, px + pw + 5, y + 3, CREAM, "CHAT", LEFT, 0.8f);
    if (n) badge(dl, f, px + pw + 9 + text_width(f, g_title, 10, "CHAT"), y + 3, n);
    if (!C.open && mouse_click(f, x, y, w, 17)) { C.open = true; C.opened_at = GetTickCount64(); }
    NetRoom r;
    lobby_room(&r);
    if (r.in_room && room_chat_state() == 1) {      // the quick-chat wheel's button, beside it
        const char *qk = quick_button_name();
        float qw = text_width(f, g_title, 10, "QUICK CHAT") + text_width(f, g_body, 9, qk) + 23, qx = x + w + 5;
        glass(dl, f, qx, y, qw, 17, 8, IM_COL32(10, 10, 13, 255), 0.62f);
        float qpw = text_width(f, g_body, 9, qk) + 6;
        rect(dl, f, qx + 6, y + 3, qpw, 11, IM_COL32(70, 70, 70, 255), 3);
        text(dl, f, g_body, 9, qx + 6 + qpw / 2, y + 3.5f, WHITE, qk, CENTER, 0);
        text(dl, f, g_title, 10, qx + 11 + qpw, y + 3, CREAM, "QUICK CHAT", LEFT, 0.8f);
    }
}

// After the page: the window over it (when open), the toasts and the chip. Returns false when the
// player closed the online screens from here (never: B closes the window only).
void chat_draw(ImDrawList *dl, const Frame &f, ImVec2 display)
{
    if (!social_enabled() && room_chat_state() < 0) return;
    C.mouse_off = false;
    if (!C.open) {
        social_set_typing(C.kb && C.kb_kind == KB_QUICK);    // the QUICK CHAT page's keyboard types
        if (S.page != CODE && S.page != NAME && S.page != QUICK) chat_chip(dl, f);     // those pages type: no chat over them
        draw_toasts(dl, f);
        return;
    }
    NetRoom r;
    lobby_room(&r);
    if (!tab_shown(C.tab)) C.tab = TAB_GLOBAL;
    bool typing = (tab_types(C.tab) && !C.menu) || C.kb;
    social_set_typing(typing);
    ChatKeys k = C.kb || C.menu || QW.open ? ChatKeys() : chat_keys(tab_types(C.tab));
    // the first frame takes no press: the ENTER that opened the window is still down
    if (GetTickCount64() - C.opened_at < 150) k = ChatKeys();

    chat_backdrop(dl, display, 1.0f);
    // the title: the room's code and server on ROOM, else ONLINE
    if (C.tab == TAB_ROOM && r.in_room) {
        page_title(dl, f, "ROOM");
        char code[32];
        snprintf(code, sizeof(code), "CODE %s", r.code);
        text(dl, f, g_title, 13, 592, 46, ORANGE, code, RIGHT, 0.8f);
        int cs = connected_server();
        NetServerInfo sv[NETSERVER_COUNT];
        servers(sv);
        if (cs >= 0) text(dl, f, g_title, 9, 592, 62, DIM, (upper(sv[cs].name) + " SERVER").c_str(), RIGHT, 0);
    } else {
        page_title(dl, f, "ONLINE");
    }
    chat_panel(dl, f, PX, PY, PW, PH);
    C.mouse_off = C.kb || C.menu;       // the keyboard or the player menu is over the tab
    if (!C.v.ready && !room_only()) {
        chat_tabs(dl, f);
        text(dl, f, g_body, 11, PX + PW / 2, PY + 160, DIM, "Connecting to the chat...", CENTER, 0);
    } else {
        if (k.lb) step_tab(-1);
        if (k.rb) step_tab(1);
        chat_tabs(dl, f);
        // typing into the tab's box
        if (tab_types(C.tab) && !C.kb && !C.menu) {
            std::string typed = typed_chars();
            std::string &d = C.draft[C.tab];
            int &cur = C.cursor[C.tab];
            // the keys 1-8: a quick-chat line (the box empty; with Ctrl always), not a digit typed
            int qn = QW.open ? -1 : quick_number_key(d.empty());
            if (qn >= 0) {
                quick_send(QW_TAB, C.tab, qn);
                typed.clear();
            }
            if (QW.open) typed.clear();
            if (!typed.empty()) { insert_text(d, cur, typed, std::max(1, C.v.max_chars)); C.sel[C.tab] = C.tab == TAB_MESSAGES ? C.sel[C.tab] : -1; }
            if (k.bksp) erase_back(d, cur);
            if (k.del && cur >= 0 && cur < (int)d.size()) d.erase((size_t)cur, (size_t)(utf8_next(d, cur) - cur));
            if (k.home) cur = 0;
            if (k.end_) cur = (int)d.size();
            if (!d.empty() && (C.sel[C.tab] < 0 || C.tab == TAB_MESSAGES)) {    // the arrows move the cursor in the text
                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) { cur = utf8_prev(d, cur); k.left = false; }
                if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) { cur = utf8_next(d, cur); k.right = false; }
            }
            if (k.enter) {
                if (!d.empty()) chat_send();
                else C.open = false;        // ENTER on an empty box closes, as in most games
                k.enter = false;
            }
        } else if (k.enter && !C.kb && !C.menu) {
            k.a = true;     // without a box ENTER chooses
        }
        // MESSAGES: an empty box with a room: the button invites
        if (C.tab == TAB_MESSAGES && C.dm_with && r.in_room && C.draft[C.tab].empty() && !C.kb && !C.menu &&
            mouse_click(f, PX + PW - 11 - (text_width(f, g_title, 11, "INVITE TO ROOM") + 22), BAR_Y + 8,
                        text_width(f, g_title, 11, "INVITE TO ROOM") + 22, 26)) {
            social::send_dm(C.dm_with, std::string("Join my room: code ") + r.code);
            say("Invite sent.");
        }
        switch (C.tab) {
        case TAB_ROOM: draw_room_tab(dl, f, k, r); break;
        case TAB_GLOBAL: draw_global(dl, f, k); break;
        case TAB_FRIENDS: draw_friends(dl, f, k, r); break;
        case TAB_ONLINE: draw_online(dl, f, k); break;
        case TAB_MESSAGES: draw_messages(dl, f, k, r); break;
        default: draw_crew(dl, f, k); break;
        }
        C.mouse_off = false;
        if (C.menu) draw_player_menu(dl, f, C.popup_frame == ImGui::GetFrameCount() || C.kb ? ChatKeys() : chat_keys(false));
        // the keyboard: Y, or A on the text box
        if (!C.kb && !C.menu) {
            if (k.y && C.tab == TAB_FRIENDS) open_keyboard(KB_FRIEND);
            else if (k.y && tab_types(C.tab)) open_keyboard(KB_CHAT);
            else if (k.a && tab_types(C.tab) && (C.sel[C.tab] < 0 || C.tab == TAB_MESSAGES)) open_keyboard(KB_CHAT);
        }
    }
    // the service's refusal ("slow mode: ..."), a few seconds
    if (!C.v.note.empty() && GetTickCount64() - C.v.note_at < 5000)
        text(dl, f, g_hand, 12, PX + 6, PY + PH + 4, ORANGE, C.v.note.c_str(), LEFT, 0.8f, PW);
    // the hints, per tab, as the design has them (the keyboard has its own)
    float hx = PX, hy = 438;
    if (C.kb) {
    } else if (C.tab == TAB_FRIENDS) {
        hx += hint(dl, f, hx, hy, "a", "JOIN / ACCEPT");
        hx += hint(dl, f, hx, hy, "x", "MESSAGE");
        hx += hint(dl, f, hx, hy, "y", "ADD FRIEND");
        hint(dl, f, hx, hy, "b", "CLOSE");
    } else if (C.tab == TAB_ONLINE) {
        hx += hint(dl, f, hx, hy, "a", "PLAYER");
        if (!C.v.online_missing) hx += hint(dl, f, hx, hy, "x", "MESSAGE");
        hint(dl, f, hx, hy, "b", "CLOSE");
        text(dl, f, g_body, 9, 592, hy + 3, IM_COL32(242, 230, 200, 128), "Everyone online on every server - names and states only",
             RIGHT, 0);
    } else if (C.tab == TAB_MESSAGES) {
        hx += hint(dl, f, hx, hy, "a", "OPEN");
        hx += hint(dl, f, hx, hy, "y", "KEYBOARD");
        if (C.dm_with) hx += hint(dl, f, hx, hy, "x", "BLOCK / REPORT");
        hx += plate_hint(dl, f, hx, hy, ps_icons() ? "L2/R2" : "LT/RT", "WHO CAN MESSAGE YOU");
        hint(dl, f, hx, hy, "b", "CLOSE");
    } else if (C.tab == TAB_GLOBAL) {
        hx += plate_hint(dl, f, hx, hy, "ENTER", "TYPE");
        hx += hint(dl, f, hx, hy, "a", "PLAYER");
        hx += plate_hint(dl, f, hx, hy, ps_icons() ? "L2/R2" : "LT/RT", "SERVER");
        hx += hint(dl, f, hx, hy, "y", "KEYBOARD");
        hint(dl, f, hx, hy, "b", "CLOSE");
        text(dl, f, g_body, 9, 592, hy + 3, IM_COL32(242, 230, 200, 128), "Signed-in players only - reports go to the team",
             RIGHT, 0);
    } else {
        if (tab_types(C.tab)) hx += plate_hint(dl, f, hx, hy, "ENTER", "TYPE");
        hx += hint(dl, f, hx, hy, "a", "SELECT");
        hx += hint(dl, f, hx, hy, "b", "CLOSE");
        if (tab_types(C.tab)) hx += hint(dl, f, hx, hy, "y", "KEYBOARD");
        if (tab_types(C.tab)) plate_hint(dl, f, hx, hy, quick_button_name(), "QUICK CHAT");
        std::string how = std::string("Chat opens with ENTER") + (back_is_ptt() ? "" : std::string(" or ") + back_button_name()) +
                          ", in every online screen";
        if (!tab_types(C.tab)) text(dl, f, g_body, 9, 592, hy + 3, IM_COL32(242, 230, 200, 128), how.c_str(), RIGHT, 0);
    }
    if (C.kb) draw_keyboard(dl, f, display);
    draw_toasts(dl, f);
    if (!C.kb && !C.menu && (k.b || k.esc)) {
        if (C.tab == TAB_CREW && C.picker) { /* the picker takes its own B */ }
        else if (C.tab == TAB_CREW && (C.crew_view == 1 || C.crew_view == 2) && C.v.crew) { C.crew_view = 0; C.sel[TAB_CREW] = -1; }
        else C.open = false;
    }
    if (!C.open) social_set_typing(0);
}

const char *chat_shot_label()
{
    if (QW.open && QW.where != QW_FIGHT) return "quickchat";
    if (C.kb && C.kb_kind == KB_QUICK) return "quick-keyboard";
    if (!C.open || (!social_enabled() && room_chat_state() < 0)) return nullptr;
    if (C.kb) return "social-keyboard";
    if (C.menu && C.rp) return "social-report";
    if (C.menu) return "social-menu";
    if (C.tab == TAB_CREW && C.crew_view == 1) return "social-crewchat";
    if (C.tab == TAB_CREW && C.crew_view == 2) return "social-crewladder";
    if (C.tab == TAB_CREW && C.picker) return "social-crewchallenge";
    return k_tab_shots[C.tab];
}

// ---- chat during a fight (stage 2b; the design's "Chat during a fight") ----
//
// Over a room's match (the online screens closed): the room's last lines at the bottom left for a
// few seconds each, the newest brightest. Who may type, and why: only a spectator. A fighter's pad
// and keyboard feed the lockstep and rollback input every step, so a text box over the fight would
// have to take that input away from the fight mid-match, and any slip would put key presses into the
// fight or change what the match's input is. A spectator's PC sends nothing into the match (the relay
// forwards no spectator DATA), so its keys can go to a text box: ENTER opens the bar, ENTER sends, ESC
// cancels, and while it is open the game gets no input on that PC (pc_ui.cpp holds it, as for the
// overlay). Fighters see the lines and write in the room once the match is over. Nothing here is in
// the match's input or its checksums: the lines arrive on the network thread as T_CHAT and are only
// read here.

const unsigned long long FIGHT_LINE_MS = 8000;     // a line stays this long
const int FIGHT_LINES = 3;

// spectate_ui.inc: this PC watches a fight with the spectator overlay (`hidden`: switched off by the watcher), and how
// far the chat goes from the menu's corner then (false: no overlay)
bool spec_up();
bool spec_hidden();
bool spec_chat_place(ImVec2 display, float *dx, float *dy);
const char *spec_chat_note();       // who reads a watcher's line; nullptr without the overlay

struct FightChat {
    bool typing = false;
    bool pad = false;               // opened with the pad: the on-screen keyboard is up
    std::string draft;
    int cursor = 0;
    unsigned long long opened = 0, fight_at = 0;
    // RECOMP_TEST_FIGHT_CHAT="S:TEXT": a spectator opens the bar S seconds into its fight, types TEXT
    // and sends it 1.5 s later (tests: the real bar and the held input)
    float test_s = -1;
    std::string test_text;
    int test_step = 0;
    bool parsed = false;
} FC;

bool fight_spectator(const NetRoom &r) { return r.in_room && r.you == NETPLAY_SLOT_SPECTATOR; }

std::string &fight_draft() { return FC.draft; }
int &fight_cursor() { return FC.cursor; }

// Sends the bar's line (ENTER, or SEND on the on-screen keyboard) and closes the bar.
void fight_send()
{
    if (rts_dock_live()) { rts_dock_send(); return; }     // Run the Streets: the dock's tab, which stays open
    std::string t = FC.draft;
    while (!t.empty() && t.back() == ' ') t.pop_back();
    if (t.size() > 200) {
        size_t cut = 200;
        while (cut > 0 && ((unsigned char)t[cut] & 0xC0) == 0x80) cut--;
        t.resize(cut);
    }
    if (!t.empty() && netplay_room_chat_send(t.c_str())) fprintf(stderr, "[SOCIAL-UI] fight chat sent: %s\n", t.c_str());
    FC.draft.clear();
    FC.cursor = 0;
    FC.typing = false;
    FC.pad = false;
}

// The pad's button for the bar: BACK, or R3 when BACK is push-to-talk.
bool fight_pad_opens()
{
    return back_is_ptt() ? ImGui::IsKeyPressed(ImGuiKey_GamepadR3, false) : ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false);
}
const char *fight_pad_name() { return back_is_ptt() ? (ps_icons() ? "R3" : "RS") : back_button_name(); }

// In a room's match, the online screens closed.
bool fight_chat_live()
{
    if (gallery_on()) return false;
    if (!(net_state() == NETPLAY_CONNECTED && net_in_lobby())) return false;
    return room_chat_state() >= 0;
}

// The quick-chat wheel over the match: a spectator's any time, a fighter's on its results only.
bool fight_quick_allowed(const NetRoom &r)
{
    if (room_chat_state() != 1 || FC.typing) return false;
    return fight_spectator(r) || (netplay_on_results() && !netplay_in_fight());
}

bool fight_chat_wanted_impl()
{
    if (!fight_chat_live()) {
        FC.typing = FC.pad = false;
        FC.fight_at = 0;
        if (C.kb && C.kb_kind == KB_FIGHT) C.kb = false;
        if (QW.where == QW_FIGHT) quick_close("the match is over");
        rts_dock_gone();
        return false;
    }
    if (rts_dock_live()) return true;       // Run the Streets: the docked chat, always (its chip at the least)
    rts_dock_gone();
    quick_test_tick();
    if (FC.typing) return true;
    NetRoom r;
    lobby_room(&r);
    if (QW.open && QW.where == QW_FIGHT) return true;
    // a fighter's button in the fight opens nothing: the pad is the fight's (the same rule as typing)
    // (read before the frame's NewFrame: each press is seen once)
    if (!fight_spectator(r) && netplay_in_fight() && ImGui::IsKeyPressed(quick_button(), false))
        fprintf(stderr, "[SOCIAL-UI] quick chat: not in a fighter's own fight (the wheel stays shut)\n");
    if (fight_spectator(r) && (room_chat_state() == 1 || spec_up())) return true;     // its ENTER opens the bar
    if (fight_quick_allowed(r)) return true;                            // a fighter on the results: the wheel's button
    static NetChatLine buf[NETPLAY_CHAT_LINES];
    int n = netplay_room_chat(buf, NETPLAY_CHAT_LINES, nullptr);
    unsigned long long now = GetTickCount64();
    for (int i = n - 1; i >= 0; i--)
        if (now - buf[i].at < FIGHT_LINE_MS && !room_muted(buf[i])) return true;
    return false;
}

void fight_chat_test(const NetRoom &r)
{
    if (!FC.parsed) {
        FC.parsed = true;
        if (const char *e = getenv("RECOMP_TEST_FIGHT_CHAT")) {
            const char *c = strchr(e, ':');
            if (c) { FC.test_s = (float)atof(e); FC.test_text = c + 1; }
        }
    }
    if (FC.test_s < 0 || FC.test_step == 2 || !fight_spectator(r)) return;
    static const bool by_pad = getenv("RECOMP_TEST_FIGHT_CHAT_PAD") != nullptr;   // the pad's button and the keyboard
    if (netplay_in_fight() && !FC.fight_at) FC.fight_at = GetTickCount64();
    if (!FC.fight_at) return;
    float t = (GetTickCount64() - FC.fight_at) / 1000.0f;
    if (FC.test_step == 0 && t >= FC.test_s && room_chat_state() == 1) {
        if (by_pad) {       // press the pad's button as a player would; the bar opens below
            ImGui::GetIO().AddKeyEvent(back_is_ptt() ? ImGuiKey_GamepadR3 : ImGuiKey_GamepadBack, true);
            FC.test_step = 3;
            return;
        }
        FC.typing = true;
        FC.opened = GetTickCount64();
        FC.draft = FC.test_text;
        FC.cursor = (int)FC.draft.size();
        FC.test_step = 1;
        fprintf(stderr, "[SOCIAL-UI] fight chat: test opened the bar\n");
    } else if (FC.test_step == 3) {
        ImGui::GetIO().AddKeyEvent(back_is_ptt() ? ImGuiKey_GamepadR3 : ImGuiKey_GamepadBack, false);
        if (FC.typing) {
            FC.draft = FC.test_text;
            FC.cursor = (int)FC.draft.size();
            FC.test_step = 1;
            fprintf(stderr, "[SOCIAL-UI] fight chat: test opened the bar with the pad (keyboard %d)\n", (int)C.kb);
        }
    } else if (FC.test_step == 1 && t >= FC.test_s + 1.5f) {
        if (FC.pad) {       // SEND on the on-screen keyboard
            fight_send();
            C.kb = false;
            FC.test_step = 2;
            return;
        }
        if (netplay_room_chat_send(FC.draft.c_str())) fprintf(stderr, "[SOCIAL-UI] fight chat sent: %s\n", FC.draft.c_str());
        FC.draft.clear();
        FC.cursor = 0;
        FC.typing = false;
        FC.test_step = 2;
    }
}

// The lines, the newest first and at the bottom, each fading as it goes. `over`: under the spectator overlay.
void fight_lines_draw(ImDrawList *dl, const Frame &f, const std::vector<const NetChatLine *> &show, bool typing, bool over)
{
    unsigned long long now = GetTickCount64();
    float y = typing ? 418 : 440;
    for (size_t i = 0; i < show.size(); i++) {
        const NetChatLine &l = *show[i];
        float age = (float)(now - l.at);
        float a = i == 0 ? 1.0f : i == 1 ? 0.75f : over ? (i == 2 ? 0.6f : 0.45f) : 0.45f;
        if (!typing && age > FIGHT_LINE_MS - 1500) a *= std::max(0.0f, (FIGHT_LINE_MS - age) / 1500.0f);
        if (a <= 0.01f) continue;
        const char *name = l.system ? "" : l.name;
        float nw = l.system ? 0 : text_width(f, g_hand, 11, name) + 5;
        float tw = std::min(250.0f, text_width(f, g_body, 12, l.text));
        float th = std::max(14.0f, text_height(f, g_body, 12, l.text, 250));
        float h = th + 7, w = nw + tw + 14;
        y -= h;
        rect(dl, f, 20, y, w, h, IM_COL32(0, 0, 0, (int)(107 * a)), 5);
        ImU32 ncol = l.mine ? GOLD_TEXT : l.slot >= 0 && l.slot < 32 ? BLUE_NAME : IM_COL32(242, 230, 200, 217);
        if (!l.system) text(dl, f, g_hand, 11, 27, y + 2, with_alpha(ncol, a), name, LEFT, 0);
        text(dl, f, g_body, 12, 27 + nw, y + 2.5f, with_alpha(l.system ? ORANGE : CREAM, a), l.text, LEFT, 0, 250);
        y -= 4;
    }
}

// The text bar, as the design has it. `note`: under the spectator overlay it says who reads the line (the relay
// decides that: in a tournament set the two players do not get the watchers' lines until the set is decided, in every
// other room the fighters get them and their games show them over the fight); nullptr without the overlay.
void fight_bar_draw(ImDrawList *dl, const Frame &f, const std::string &draft, int cursor, const char *note)
{
    float bx = 20, by = 430, bw = 280, bh = 27;
    rect(dl, f, bx, by, bw, bh, IM_COL32(0, 0, 0, 166), 6);
    dl->AddRect(f.p(bx, by), f.p(bx + bw, by + bh), with_alpha(RED, 0.85f), 6 * f.s(), 0, 1.0f * f.s());
    text(dl, f, g_title, 9, bx + 8, by + 8, GOLD_TEXT, "ROOM", LEFT, 0);
    float lx = bx + 12 + text_width(f, g_title, 9, "ROOM");
    const char *keys = "ENTER SENDS - ESC CANCELS";
    float kw = text_width(f, g_body, 7.5f, keys);
    dl->PushClipRect(f.p(lx, by), f.p(bx + bw - kw - 14, by + bh), true);
    std::string before = draft.substr(0, (size_t)std::max(0, std::min(cursor, (int)draft.size())));
    float cw = text_width(f, g_body, 11, before.c_str()), shift = std::max(0.0f, cw - (bw - kw - 40 - (lx - bx)));
    text(dl, f, g_body, 11, lx - shift, by + 6.5f, CREAM, draft.c_str(), LEFT, 0);
    if ((GetTickCount64() / 500) % 2 == 0) rect(dl, f, lx - shift + cw + 1, by + 6, 1.5f, 14, GOLD_TEXT);
    dl->PopClipRect();
    text(dl, f, g_body, 7.5f, bx + bw - 8, by + 10, IM_COL32(242, 230, 200, 153), keys, RIGHT, 0);
    if (note) rect(dl, f, bx + bw + 5, by + 5, text_width(f, g_body, 8.5f, note) + 10, 17, IM_COL32(0, 0, 0, 150), 4);
    text(dl, f, g_body, 8.5f, bx + bw + 10, by + 9, IM_COL32(242, 230, 200, note ? 225 : 140),
         note ? note : "While you type, the keyboard does not control the game", LEFT, 0);
}

// Draws the lines (and a spectator's bar); returns true while the bar takes the keyboard.
bool fight_chat_draw_impl(ImDrawList *dl, ImVec2 display)
{
    if (rts_dock_live()) return rts_dock_draw(dl, display);
    Frame f = menu_frame(display), g = f;
    // the spectator overlay (spectate_ui.inc): the lines and the bar at the HUD's own edge, its hints instead of the
    // chips here; hidden, nothing but the bar while it is open
    float chat_dx = 0, chat_dy = 0;
    bool over = spec_chat_place(display, &chat_dx, &chat_dy), hidden = spec_hidden();
    g.o = f.p(chat_dx, chat_dy);
    NetRoom r;
    lobby_room(&r);
    bool spectator = fight_spectator(r);
    fight_chat_test(r);
    if (!spectator || room_chat_state() != 1) FC.typing = false;
    if (!FC.typing && FC.pad) FC.pad = false;
    // the quick-chat wheel: the online screens are shut, so a wheel of theirs is gone
    if (QW.open && QW.where != QW_FIGHT) quick_close("the online screens closed");
    bool quick_ok = fight_quick_allowed(r);
    if (QW.open && !quick_ok) quick_close(netplay_in_fight() && !spectator ? "the fight started" : "not here");
    if (!QW.open && quick_ok && ImGui::IsKeyPressed(quick_button(), false)) quick_open(QW_FIGHT, TAB_ROOM);
    if (spectator && !FC.typing && !QW.open && room_chat_state() == 1 &&
        (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || fight_pad_opens())) {
        FC.typing = true;
        FC.pad = !ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        FC.opened = GetTickCount64();
        FC.draft.clear();
        FC.cursor = 0;
        if (FC.pad) {       // the pad has no letters: the on-screen keyboard (B closes it and the bar)
            open_keyboard(KB_FIGHT);
            C.caps = false;
        }
        fprintf(stderr, "[SOCIAL-UI] fight chat: bar opened (spectator, %s)\n", FC.pad ? "pad: on-screen keyboard" : "keyboard");
    }
    if (FC.pad && FC.typing) {      // the on-screen keyboard has the input; it sends or closes
        if (!C.kb || C.kb_kind != KB_FIGHT) { FC.typing = FC.pad = false; }
    } else if (FC.typing && GetTickCount64() - FC.opened > 150) {
        std::string typed = typed_chars();
        int qn = quick_number_key(FC.draft.empty());      // the keys 1-8: a quick-chat line, and the bar closes
        if (qn >= 0) {
            quick_send(QW_FIGHT, TAB_ROOM, qn);
            typed.clear();
            FC.draft.clear();
            FC.cursor = 0;
            FC.typing = false;
        }
        if (!typed.empty()) insert_text(FC.draft, FC.cursor, typed, 200);
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, true)) erase_back(FC.draft, FC.cursor);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
            FC.typing = false;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            fight_send();
        }
    }
    social_set_typing(FC.typing);

    // the lines: the newest at the bottom, each a few seconds
    static NetChatLine buf[NETPLAY_CHAT_LINES];
    int n = netplay_room_chat(buf, NETPLAY_CHAT_LINES, nullptr);
    unsigned long long now = GetTickCount64();
    std::vector<const NetChatLine *> show;
    for (int i = n - 1; i >= 0 && (int)show.size() < (FC.typing ? 5 : over ? FIGHT_LINES + 1 : FIGHT_LINES); i--) {
        if (room_muted(buf[i])) continue;
        if (!FC.typing && now - buf[i].at >= FIGHT_LINE_MS) break;
        show.push_back(&buf[i]);
    }
    if (!hidden || FC.typing) fight_lines_draw(dl, g, show, FC.typing, over);
    if (FC.typing && FC.pad && C.kb && C.kb_kind == KB_FIGHT) {
        draw_keyboard(dl, f, display);
        if (!C.kb && FC.typing) { FC.typing = FC.pad = false; }     // B closed it without sending
    } else if (FC.typing) {    // the bar, as the design has it
        fight_bar_draw(dl, g, FC.draft, FC.cursor, spec_chat_note());
    } else if (!over && !QW.open && (spectator || quick_ok) && room_chat_state() == 1) {
        // ENTER, or the pad's BACK (R3 when BACK is push-to-talk: the hint says so); the wheel's button
        auto chip = [&](float x, const std::string &keys, const char *what) {
            float yy = 452, pw = text_width(f, g_body, 8, keys.c_str()) + 6, w = pw + text_width(f, g_title, 8, what) + 12;
            rect(dl, f, x, yy, w, 13, IM_COL32(0, 0, 0, 110), 4);
            rect(dl, f, x + 3, yy + 2, pw, 9, IM_COL32(70, 70, 70, 220), 2);
            text(dl, f, g_body, 8, x + 3 + pw / 2, yy + 2, WHITE, keys.c_str(), CENTER, 0);
            text(dl, f, g_title, 8, x + 7 + pw, yy + 2.5f, IM_COL32(242, 230, 200, 200), what, LEFT, 0);
            return w;
        };
        float x = 20;
        if (spectator)
            x += chip(x, std::string("ENTER / ") + fight_pad_name(), back_is_ptt() ? "ROOM CHAT  (BACK IS PUSH-TO-TALK)" : "ROOM CHAT") + 5;
        if (quick_ok) x += chip(x, quick_button_name(), "QUICK CHAT") + 5;
        // ticket #264: ENTER is the chat's alone, so the keyboard's way out is ESC
        if (spectator && netplay_in_fight()) chip(x, pc_ui_button_icons() == 2 ? "ESC / OPTIONS" : "ESC / START", "STOP WATCHING");
    }
    if (QW.open && QW.where == QW_FIGHT) quick_wheel(dl, f, display);
    return FC.typing || (QW.open && QW.where == QW_FIGHT);
}

const char *fight_chat_shot_label()
{
    return QW.open && QW.where == QW_FIGHT ? "fightchat-quickchat" : FC.typing ? "fightchat-typing"
           : spec_hidden() ? "fightchat-spectate-hidden" : spec_up() ? "fightchat-spectate" : "fightchat";
}
