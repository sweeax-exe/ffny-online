// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// TOURNAMENTS (build 129): the hub's entry, the list of tournaments and a tournament's page with its live bracket.
// The account service's answers are read and laid out by tournament_bracket.c (pure C, tested natively); this file
// asks for them on threads of their own, draws them and enters matches. Included by online_screen.cpp after
// tset_ui.inc (a match's room, the set's colours) and hub_tiles.inc.
//
// Entering a match works across the relays: GET /api/me/tournament (with this PC's pings) names the relay the match is
// on, the hub moves there and sends TJOIN with the match's number (netservers_tset_on). A relay that cannot be reached
// is said plainly and the hub goes back to the one it came from; a refusal is asked about once more, never in a loop.
//
// Pad: the list: up/down, A OPEN. A tournament: LB/RB the tabs; BRACKET: the stick or the D-pad from match to match,
// LT/RT zoom, the right stick (or dragging) moves the view, the wheel zooms; A on a match: PLAY (the own one), WATCH LIVE,
// or its games; Y the next step (PLAY MY MATCH, CHECK IN, SIGN UP); X WITHDRAW (twice); B back.
//
// Gallery pages (RECOMP_TEST_ONLINE_GALLERY with RECOMP_TEST_ONLINE_GALLERY_ONLY=hub-tourn,tourn): see tn_gallery.
// RECOMP_TEST_TOURNAMENT_BANNER=<a PNG>: the sample banner's picture instead of the one made in code.
//
// YOUR MATCH IS READY (tb_note_step says when): a box over any online page, a room's too, and over the main menu, then a
// line at the foot until the match is entered or decided. START (P on the keyboard) goes into the match.

enum TnTab { TN_BRACKET, TN_PLAYERS, TN_RULES, TN_TABS };
enum TnGoStep { TNGO_IDLE, TNGO_ASK, TNGO_MOVE, TNGO_JOIN };
const float TN_TOP = 100, TN_BOTTOM = 382;     // the panel under the tabs

typedef std::shared_ptr<TbDoc> TbDocP;

// What the threads bring (under mu); the pages use the copies in TnUi.
struct TnNet {
    std::mutex mu;
    std::atomic<int> list_busy{0}, doc_busy{0}, mine_busy{0}, post_busy{0};
    TbDocP list, doc;
    long long doc_id = 0;
    int list_status = -1, doc_status = -1, mine_status = -1;    // the last answers' HTTP statuses, -1 not asked yet
    unsigned list_seq = 0, doc_seq = 0, mine_seq = 0;           // counts the answers
    TbMine mine = {};
    std::string post_note;
    bool post_ok = false;
    unsigned post_seq = 0;
} TNN;

struct TnUi {
    // the pages' data
    TbDocP list, doc;
    std::unique_ptr<TbLayout> lay;
    unsigned list_seq = 0, doc_seq = 0, mine_seq = 0, post_seq = 0;
    unsigned long long list_at = 0, doc_at = 0, mine_at = 0;    // last asked
    unsigned long long clock_at = 0;        // the service's clock: `clock_now` as of then
    long long clock_now = 0;
    bool offers = false, list_stale = false, doc_stale = false, mine_known = false;
    TbMine mine = {};
    long long account = 0;                  // whose data this is
    // the pages
    int list_sel = 0, tab = TN_BRACKET, rows_sel = 0, rows_top = 0, detail_top = 0;
    long long open_id = 0, sel_match = 0, detail = 0;
    bool placed = false;                    // the view has its first place
    float vx = 0, vy = 0, tx = 0, ty = 0, zoom = 0.86f, tzoom = 0.86f;
    bool drag = false;
    unsigned long long withdraw_armed = 0;
    // entering a match
    int go = TNGO_IDLE, go_tries = 0, go_from = -1, go_to = -1;
    unsigned go_mine_seq = 0, go_refusal = 0;
    unsigned long long go_at = 0;
    long long go_match = 0;
    // WATCH LIVE: the match asked for, until its room is left again
    long long watch = 0;
    unsigned long long watch_at = 0;
    unsigned watch_ver = 0;
    int watch_from = -1, watch_to = -1;
    bool watch_in = false, watch_refused = false;
    // coming back
    long long room_tournament = 0;
    bool was_in_room = false;
    // the match of the room this PC is in, as the bracket has it: the host may decide it or open it again meanwhile
    long long room_match = 0;
    int room_word = 0, room_hits = 0;       // 1 decided, 2 opened again; said after two answers in a row
    bool room_live = false;
    unsigned long long room_word_at = 0;
    // YOUR MATCH IS READY
    TbNote note = {};
    int note_show = TB_NOTE_NONE;           // this frame's
    unsigned note_seq = 0;                  // answers up to this one are from before the match's room was left
    unsigned long long noshow_at = 0;       // the no-show deadline (GetTickCount64), 0 not known
    unsigned long long press_at = 0;        // START pressed once where it leaves something
    // the gallery
    bool sample = false, sample_banner = false, sample_ready = false;
    int sample_note = TB_NOTE_NONE;
    long long sample_me = 0;
} TN;

const float k_tn_zoom[] = { 0.5f, 0.68f, 0.86f, 1.05f, 1.3f };
const ImU32 TN_LIVE = IM_COL32(226, 40, 48, 255), TN_LINE = IM_COL32(255, 255, 255, 70);

long long tn_me() { return gallery_on() ? TN.sample_me : C.v.me; }

long long tn_now()
{
    if (gallery_on()) return TN.clock_now;
    return TN.clock_now ? TN.clock_now + (long long)((GetTickCount64() - TN.clock_at) / 1000) : (long long)time(nullptr);
}

// ---- words ----

// Capitals, the accented Latin letters too (upper() knows ASCII only).
std::string tn_upper(const std::string &in)
{
    std::string s = upper(textfold_display(in.c_str()));     // fancy letters to plain ones first: they have no capitals
    if (in.size() && in.back() != '?') while (s.size() > 2 && s.back() == '?' && s[s.size() - 2] == ' ') s.resize(s.size() - 2);     // an emoji after the name: left out
    for (size_t i = 0; i + 1 < s.size(); i++) {
        unsigned char a = (unsigned char)s[i], b = (unsigned char)s[i + 1];
        if (a == 0xC3 && b >= 0xA0 && b <= 0xBE && b != 0xB7) s[i + 1] = (char)(b - 0x20);
    }
    return s;
}

// `s` at `size`, smaller where it is too wide, cut with "..." where it would go below `least`.
std::string tn_fit(const Frame &f, ImFont *font, float &size, float least, const std::string &s, float w)
{
    size = fit_size(f, font, size, s.c_str(), w);
    if (size >= least) return s;
    size = least;
    std::string cut = s;
    while (!cut.empty()) {
        while (!cut.empty() && ((unsigned char)cut.back() & 0xC0) == 0x80) cut.pop_back();
        if (!cut.empty()) cut.pop_back();
        while (!cut.empty() && cut.back() == ' ') cut.pop_back();
        if (text_width(f, font, size, (cut + "...").c_str()) <= w) break;
    }
    return cut + "...";
}

void tn_text(ImDrawList *dl, const Frame &f, ImFont *font, float size, float least, float x, float y, float w, ImU32 col,
             const std::string &s, Align al = LEFT, float outline = 0.8f)
{
    float at = size;
    std::string t = tn_fit(f, font, at, least, s, w);
    text(dl, f, font, at, x, y + (size - at) * 0.55f, col, t.c_str(), al, outline);
}

bool tn_clock24()
{
    static int h24 = -1;
#if !defined(_WIN32)
    if (h24 < 0) {      // the desktop's own locale: the program itself runs in the "C" one
        locale_t loc = newlocale(LC_TIME_MASK, "", (locale_t)0);
        const char *f = loc ? nl_langinfo_l(T_FMT, loc) : "";
        h24 = strstr(f, "%r") || strstr(f, "%I") || strstr(f, "%l") || strstr(f, "%p") ? 0 : 1;
        if (loc) freelocale(loc);
    }
#else
    if (h24 < 0) {
        DWORD v = 1;
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_ITIME | LOCALE_RETURN_NUMBER, (LPWSTR)&v, sizeof(v) / sizeof(wchar_t));
        h24 = v ? 1 : 0;
    }
#endif
    return h24 != 0;
}

// A moment on this PC's clock: "SUN 27 DEC, 21:00".
std::string tn_when(long long unix_s)
{
    static const char *const days[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    static const char *const months[] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
    if (unix_s <= 0 || unix_s > 32000000000ll) return "";
    time_t t = (time_t)unix_s;
    struct tm lt = {};
    if (localtime_s(&lt, &t) || lt.tm_wday < 0 || lt.tm_mon < 0) return "";
    char b[48];
    if (tn_clock24()) snprintf(b, sizeof(b), "%s %d %s, %02d:%02d", days[lt.tm_wday % 7], lt.tm_mday, months[lt.tm_mon % 12], lt.tm_hour, lt.tm_min);
    else snprintf(b, sizeof(b), "%s %d %s, %d:%02d %s", days[lt.tm_wday % 7], lt.tm_mday, months[lt.tm_mon % 12],
                  lt.tm_hour % 12 ? lt.tm_hour % 12 : 12, lt.tm_min, lt.tm_hour < 12 ? "AM" : "PM");
    return b;
}

// "IN 2 H 14 MIN" until then, "" once it is past.
std::string tn_until(long long unix_s)
{
    long long s = unix_s - tn_now(), m = (s + 59) / 60;
    if (unix_s <= 0 || s <= 0) return "";
    char b[48];
    if (m >= 2880) snprintf(b, sizeof(b), "IN %lld DAYS", m / 1440);
    else if (m >= 1440 || (m >= 60 && m % 60 == 0)) snprintf(b, sizeof(b), "IN %lld H", m / 60);
    else if (m >= 60) snprintf(b, sizeof(b), "IN %lld H %lld MIN", m / 60, m % 60);
    else snprintf(b, sizeof(b), "IN %lld MIN", m);
    return b;
}

const char *tn_status_word(const TbTourney &t)
{
    switch (t.status) {
    case TB_RUNNING: return "RUNNING";
    case TB_CHECKIN: return "CHECK-IN OPEN";
    case TB_OPEN: return "SIGN-UP OPEN";
    case TB_CLOSED: return "SIGN-UP CLOSED";
    case TB_FINISHED: return "FINISHED";
    default: return "COMING UP";
    }
}

ImU32 tn_status_colour(const TbTourney &t)
{
    return t.status == TB_RUNNING ? TN_LIVE : t.status == TB_CHECKIN ? TSET_GOLD : t.status == TB_OPEN ? GREEN : GREY;
}

// This player's own state in a tournament; "" none.
std::string tn_my_word(const TbTourney &t)
{
    switch (t.me) {
    case TB_ME_PENDING: return "SIGNED UP: THE HOST CONFIRMS IT";
    case TB_ME_ACCEPTED: return t.status == TB_RUNNING ? "YOU ARE IN" : t.status == TB_CHECKIN ? "CHECK IN NOW" : t.status == TB_FINISHED ? "YOU PLAYED" : "YOU ARE SIGNED UP";
    case TB_ME_IN: return t.status == TB_FINISHED ? "YOU PLAYED" : "YOU ARE IN";
    case TB_ME_WAITLIST: return "ON THE WAITING LIST";
    case TB_ME_DECLINED: return "SIGN-UP DECLINED";
    case TB_ME_CHECKEDIN: return t.status == TB_FINISHED ? "YOU PLAYED" : t.status == TB_RUNNING ? "YOU ARE IN" : "CHECKED IN";
    case TB_ME_OUT: return t.status == TB_FINISHED ? "YOU PLAYED" : "YOU ARE OUT";
    default: return "";
    }
}

const char *tn_format_word(int f) { return f == TB_SINGLE ? "SINGLE ELIMINATION" : f == TB_ROUNDROBIN ? "ROUND ROBIN" : "DOUBLE ELIMINATION"; }

std::string tn_players_word(const TbTourney &t)
{
    std::string s = std::to_string(t.accepted);
    if (t.max > 0 && t.status != TB_RUNNING && t.status != TB_FINISHED) s += " OF " + std::to_string(t.max);
    return s + (t.accepted == 1 && t.max <= 0 ? " PLAYER" : " PLAYERS");
}

std::string tn_relay_name(const char *id)
{
    int i = netservers_index_of_id(id);
    return i >= 0 ? netservers_name(i) : "";
}

bool tn_mine(const TbMatch &m)
{
    long long me = tn_me();
    return (me > 0 && (m.acct[0] == me || m.acct[1] == me)) ||
           (!gallery_on() && TN.mine_known && TN.mine.match > 0 && m.id == TN.mine.match);
}

// The own match that can be played now: 0 none.
long long tn_playable()
{
    if (gallery_on()) {
        int i = TN.doc ? tb_open_match(TN.doc.get(), TN.sample_me) : -1;
        return i >= 0 ? TN.doc->m[i].id : 0;
    }
    return TN.mine_known && TN.mine.match > 0 && TN.mine.state != TB_WAITING ? TN.mine.match : 0;
}

const TbTourney *tn_tourney() { return TN.doc && TN.doc->tourneys > 0 ? &TN.doc->t[0] : nullptr; }

// ---- the tournaments' pictures (a banner a tournament, the service's PNG) ----
//
// As the avatars: fetched and decoded on a thread (WIC), a texture here, in memory only. Kept by tournament and version,
// the least recently drawn of more than TN_BANNERS goes. A picture is far larger than it is shown, so it is kept at half
// sizes too and the one nearest above the wanted size is drawn. What is not a PNG of at most 1024x512 is never decoded.

struct TnPixels { int w = 0, h = 0; std::vector<unsigned char> px; };
struct TnBannerDone { std::string key; int status = 0; std::vector<TnPixels> sizes; };
struct TnBannerTex { std::vector<Tex> sizes; bool busy = false; int status = -1; unsigned long long at = 0, used = 0; };
const size_t TN_BANNERS = 8;
std::map<std::string, TnBannerTex> g_tn_banners;
std::mutex g_tn_banner_mu;
std::vector<TnBannerDone> g_tn_banner_done;

bool tn_decode_banner(const unsigned char *data, int len, TnPixels &out)
{
    int hw = 0, hh = 0;
    if (!tb_png_size(data, len, &hw, &hh)) return false;
#if !defined(_WIN32)
    int w = 0, h = 0, n = 0;
    unsigned char *px = stbi_load_from_memory(data, len, &w, &h, &n, 4);
    bool ok = px && w == hw && h == hh;
    if (ok) {
        out.w = hw;
        out.h = hh;
        out.px.assign(px, px + (size_t)hw * hh * 4);
    }
    if (px) stbi_image_free(px);
    return ok;
#else
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory *factory = nullptr;
    IWICStream *stream = nullptr;
    IWICBitmapDecoder *decoder = nullptr;
    IWICBitmapFrameDecode *frame = nullptr;
    IWICFormatConverter *conv = nullptr;
    UINT w = 0, h = 0;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory((BYTE *)data, (DWORD)len)) &&
        SUCCEEDED(factory->CreateDecoder(GUID_ContainerFormatPng, nullptr, &decoder)) &&
        SUCCEEDED(decoder->Initialize(stream, WICDecodeMetadataCacheOnDemand)) && SUCCEEDED(decoder->GetFrame(0, &frame)) &&
        SUCCEEDED(frame->GetSize(&w, &h)) && (int)w == hw && (int)h == hh && SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        out.w = hw;
        out.h = hh;
        out.px.assign((size_t)hw * hh * 4, 0);
        ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)out.px.size(), out.px.data()));
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(com)) CoUninitialize();
    return ok;
#endif
}

// The picture and its halves down to about 100 pixels (a clear pixel's colour does not bleed into the edge).
std::vector<TnPixels> tn_banner_sizes(TnPixels full)
{
    std::vector<TnPixels> out;
    out.push_back(std::move(full));
    while (out.size() < 4 && out.back().w >= 200 && out.back().h >= 24) {
        const TnPixels &a = out.back();
        TnPixels b;
        b.w = a.w / 2;
        b.h = a.h / 2;
        b.px.resize((size_t)b.w * b.h * 4);
        for (int y = 0; y < b.h; y++)
            for (int x = 0; x < b.w; x++) {
                unsigned sum[3] = {}, al = 0;
                for (int k = 0; k < 4; k++) {
                    const unsigned char *p = &a.px[((size_t)(y * 2 + k / 2) * a.w + x * 2 + k % 2) * 4];
                    for (int c = 0; c < 3; c++) sum[c] += p[c] * p[3];
                    al += p[3];
                }
                unsigned char *q = &b.px[((size_t)y * b.w + x) * 4];
                for (int c = 0; c < 3; c++) q[c] = (unsigned char)(al ? (sum[c] + al / 2) / al : 0);
                q[3] = (unsigned char)((al + 2) / 4);
            }
        out.push_back(std::move(b));
    }
    return out;
}

// The gallery's banner: a ring in the game's red and gold with see-through corners, or the test's file.
TnPixels tn_sample_banner()
{
    TnPixels p;
    if (const char *path = getenv("RECOMP_TEST_TOURNAMENT_BANNER")) {
        if (FILE *f = fopen(path, "rb")) {
            std::vector<unsigned char> data(TB_BANNER_BYTES + 1);
            int n = (int)fread(data.data(), 1, data.size(), f);
            fclose(f);
            if (tn_decode_banner(data.data(), n, p)) return p;
            fprintf(stderr, "[TOURNAMENT] test banner refused (%d bytes)\n", n);
        }
    }
    p.w = 640;
    p.h = 280;
    p.px.assign((size_t)p.w * p.h * 4, 0);
    for (int y = 0; y < p.h; y++)
        for (int x = 0; x < p.w; x++) {
            float dx = (x - 320) / 316.0f, dy = (y - 140) / 136.0f, d = sqrtf(dx * dx + dy * dy);
            unsigned char *q = &p.px[((size_t)y * p.w + x) * 4];
            if (d > 1) continue;
            bool rim = d > 0.88f, bar = fabsf(dy) < 0.3f && fabsf(dx) < 0.7f && ((x / 40) & 1);
            q[0] = rim || bar ? 255 : (unsigned char)(150 - 80 * d);
            q[1] = rim || bar ? 205 : 14;
            q[2] = rim || bar ? 60 : 30;
            q[3] = (unsigned char)(std::min(1.0f, (1 - d) * 60) * 255);
        }
    return p;
}

void tn_banner_drop(TnBannerTex &b)
{
    for (Tex &t : b.sizes) if (t.srv) t.srv->Release();
    b.sizes.clear();
}

// Once a frame of the pages: the pictures that arrived become textures, the oldest too many go.
void tn_banners_update()
{
    std::vector<TnBannerDone> done;
    {
        std::lock_guard<std::mutex> lock(g_tn_banner_mu);
        done.swap(g_tn_banner_done);
    }
    for (TnBannerDone &d : done) {
        TnBannerTex &b = g_tn_banners[d.key];
        tn_banner_drop(b);
        b.busy = false;
        b.status = d.status;
        b.at = GetTickCount64();
        for (TnPixels &p : d.sizes) {
            Tex t;
            if (make_texture(p.px, p.w, p.h, t)) b.sizes.push_back(t);
        }
    }
    while (g_tn_banners.size() > TN_BANNERS) {
        auto oldest = g_tn_banners.end();
        for (auto it = g_tn_banners.begin(); it != g_tn_banners.end(); ++it)
            if (!it->second.busy && (oldest == g_tn_banners.end() || it->second.used < oldest->second.used)) oldest = it;
        if (oldest == g_tn_banners.end()) break;
        tn_banner_drop(oldest->second);
        g_tn_banners.erase(oldest);
    }
}

// The tournament's banner, asked for the first time it is wanted; nullptr: none (yet).
TnBannerTex *tn_banner(const TbTourney &t)
{
    if (!t.banner[0]) return nullptr;
    std::string key = std::to_string(t.id) + "/" + t.banner;
    TnBannerTex &b = g_tn_banners[key];
    b.used = GetTickCount64();
    if (!b.sizes.empty()) return &b;
    // asked once; an unreachable service or its own fault again a minute later
    if (b.busy || (b.status >= 0 && !((b.status == 0 || b.status >= 500) && b.used - b.at > 60000))) return nullptr;
    b.busy = true;
    if (gallery_on()) {
        TnBannerDone d;
        d.key = key;
        d.status = 200;
        d.sizes = tn_banner_sizes(tn_sample_banner());
        std::lock_guard<std::mutex> lock(g_tn_banner_mu);
        g_tn_banner_done.push_back(std::move(d));
        return nullptr;
    }
    std::string path = "/api/game/tournaments/" + std::to_string(t.id) + "/banner?v=" + t.banner;
    std::thread([key, path]() {
        TnBannerDone d;
        d.key = key;
        std::vector<unsigned char> buf(TB_BANNER_BYTES + 2);
        int len = 0;
        TnPixels p;
        d.status = account_fetch(path.c_str(), buf.data(), (int)buf.size(), &len);
        if (d.status == 200 && tn_decode_banner(buf.data(), len, p)) d.sizes = tn_banner_sizes(std::move(p));
        fprintf(stderr, "[TOURNAMENT] banner %s: %s (HTTP %d, %d bytes)\n", key.c_str(), d.sizes.empty() ? "none" : "picture", d.status, len);
        std::lock_guard<std::mutex> lock(g_tn_banner_mu);
        g_tn_banner_done.push_back(std::move(d));
    }).detach();
    return nullptr;
}

// The banner as large as the box allows at its own proportions, against the box's right edge or centred; its size, 0 none.
ImVec2 tn_draw_banner(ImDrawList *dl, const Frame &f, const TbTourney &t, float x, float y, float w, float h, bool right)
{
    TnBannerTex *b = tn_banner(t);
    if (!b || b->sizes.empty() || w <= 0 || h <= 0) return ImVec2(0, 0);
    const Tex &full = b->sizes[0];
    float k = std::min(w * f.sx / full.w, h * f.sy / full.h);      // pixels a pixel
    float bw = full.w * k / f.sx, bh = full.h * k / f.sy;
    const Tex *use = &full;
    for (const Tex &s : b->sizes) if (s.w >= bw * f.sx * 0.95f) use = &s;
    image(dl, f, *use, right ? x + w - bw : x + (w - bw) / 2, y + (h - bh) / 2, bw, bh);
    return ImVec2(bw, bh);
}

// ---- asking the service ----

std::string tn_pings()
{
    NetServerInfo sv[NETSERVER_COUNT];
    int n = netservers_get(sv, NETSERVER_COUNT);
    std::string out;
    for (int i = 0; i < n; i++) {
        if (sv[i].state != NETSERVER_UP || sv[i].ping_ms < 0 || !sv[i].id) continue;
        out += (out.empty() ? "" : ",") + std::string(sv[i].id) + ":" + std::to_string(std::min(sv[i].ping_ms, 999));
    }
    return out;
}

void tn_fetch_mine()
{
    if (gallery_on() || TNN.mine_busy.exchange(1)) return;
    TN.mine_at = GetTickCount64();
    std::string pings = tn_pings(), path = "/api/me/tournament" + (pings.empty() ? "" : "?pings=" + pings);
    std::thread([path]() {
        char buf[2048] = {};
        int status = account_call("GET", path.c_str(), nullptr, buf, (int)sizeof(buf), 0, nullptr);
        TbMine m = {};
        if (status == 200) tb_parse_mine(buf, &m);
        {
            std::lock_guard<std::mutex> lock(TNN.mu);
            if (status != TNN.mine_status || m.match != TNN.mine.match || m.state != TNN.mine.state)
                fprintf(stderr, "[TOURNAMENT] my match: %lld (%s, server %s, HTTP %d)\n", m.match,
                        m.state == TB_LIVE ? "live" : m.state == TB_READY ? "ready" : "none", m.relay[0] ? m.relay : "-", status);
            TNN.mine_status = status;
            if (status == 200) TNN.mine = m;
            TNN.mine_seq++;
        }
        TNN.mine_busy = 0;
    }).detach();
}

const int TN_ANSWER = 160 * 1024;      // the service's answers are at most 128 KiB

void tn_fetch_list()
{
    if (gallery_on() || TNN.list_busy.exchange(1)) return;
    TN.list_at = GetTickCount64();
    std::thread([]() {
        std::vector<char> buf(TN_ANSWER);
        int status = account_call("GET", "/api/game/tournaments", nullptr, buf.data(), (int)buf.size(), 0, nullptr);
        TbDocP d;
        if (status == 200) {
            d = std::make_shared<TbDoc>();
            if (!tb_parse(buf.data(), (int)strnlen(buf.data(), buf.size()), d.get())) { d.reset(); status = 0; }
        }
        {
            std::lock_guard<std::mutex> lock(TNN.mu);
            if (status != TNN.list_status)
                fprintf(stderr, "[TOURNAMENT] list: %d tournaments (HTTP %d)\n", d ? d->tourneys : 0, status);
            TNN.list_status = status;
            if (d) TNN.list = d;
            TNN.list_seq++;
        }
        TNN.list_busy = 0;
    }).detach();
}

void tn_fetch_doc(long long id)
{
    if (gallery_on() || id <= 0 || TNN.doc_busy.exchange(1)) return;
    TN.doc_at = GetTickCount64();
    std::thread([id]() {
        std::vector<char> buf(TN_ANSWER);
        std::string path = "/api/game/tournaments/" + std::to_string(id);
        int status = account_call("GET", path.c_str(), nullptr, buf.data(), (int)buf.size(), 0, nullptr);
        TbDocP d;
        if (status == 200) {
            d = std::make_shared<TbDoc>();
            if (!tb_parse(buf.data(), (int)strnlen(buf.data(), buf.size()), d.get()) || !d->tourneys) { d.reset(); status = 0; }
        }
        {
            std::lock_guard<std::mutex> lock(TNN.mu);
            if (status != TNN.doc_status || id != TNN.doc_id)
                fprintf(stderr, "[TOURNAMENT] %lld: %d players, %d matches (HTTP %d)\n", id, d ? d->players : 0, d ? d->matches : 0, status);
            TNN.doc_status = status;
            TNN.doc_id = id;
            if (d) TNN.doc = d;
            TNN.doc_seq++;
        }
        TNN.doc_busy = 0;
    }).detach();
}

// signup, withdraw or checkin; the answer comes back as a line, then everything is asked again.
void tn_post(long long id, const char *what)
{
    if (gallery_on() || id <= 0 || TNN.post_busy.exchange(1)) return;
    std::string path = "/api/game/tournaments/" + std::to_string(id) + "/" + what, verb = what;
    std::thread([path, verb]() {
        char buf[1024] = {}, why[200] = {};
        int status = account_call("POST", path.c_str(), "{}", buf, (int)sizeof(buf), 0, nullptr);
        std::string note;
        bool ok = status == 200;
        if (ok) {
            bool wait = strstr(buf, "waitlist") != nullptr, pending = strstr(buf, "pending") != nullptr;
            note = verb == "checkin" ? "You are checked in. Your match shows here when it is ready."
                 : verb == "withdraw" ? "You are no longer signed up."
                 : wait ? "It is full: you are on the waiting list." : pending ? "Signed up. The host confirms it." : "You are signed up.";
        } else {
            tb_error(buf, why, sizeof(why));
            note = why[0] ? why : status == 0 ? "The tournament service did not answer. Try again." : "That did not work. Try again.";
        }
        fprintf(stderr, "[TOURNAMENT] %s: HTTP %d\n", verb.c_str(), status);
        {
            std::lock_guard<std::mutex> lock(TNN.mu);
            TNN.post_note = note;
            TNN.post_ok = ok;
            TNN.post_seq++;
        }
        TNN.post_busy = 0;
    }).detach();
}

// ---- entering a match ----

// This player's match has begun already (they left its room, or the game was closed).
bool tn_own_live()
{
    long long own = tn_playable();
    if (own && TN.doc) for (int i = 0; i < TN.doc->matches; i++) if (TN.doc->m[i].id == own) return TN.doc->m[i].state == TB_LIVE;
    return own && !gallery_on() && TN.mine.state == TB_LIVE;
}
const char *tn_own_words() { return tn_own_live() ? "YOUR MATCH IS LIVE" : "YOUR MATCH IS READY"; }

const char *tn_go_words()
{
    return TN.go == TNGO_ASK ? "Looking for your match..." : TN.go == TNGO_MOVE ? "Moving to your match's server..."
         : TN.go == TNGO_JOIN ? "Entering your match..." : "";
}

void tn_go_stop() { TN.go = TNGO_IDLE; TN.go_from = TN.go_to = -1; }

// PLAY MY MATCH: asks where it is, moves there, enters it.
void tn_go()
{
    if (TN.go != TNGO_IDLE || TN.watch) return;
    if (gallery_on()) return;
    TN.watch_refused = false;
    TN.go = TNGO_ASK;
    TN.go_tries = 1;
    TN.go_at = GetTickCount64();
    TN.go_mine_seq = TN.mine_seq + (TNN.mine_busy ? 1 : 0);     // an answer on its way was asked before: the next one
    TN.go_from = -1;
    TN.mine_at = 0;
    netservers_probe();
    say(tn_go_words(), 20000);
}

// WATCH LIVE: to the match's server, then into its room as a watcher.
void tn_watch(const TbMatch &m, long long tournament)
{
    if (gallery_on() || TN.go != TNGO_IDLE || TN.watch || !m.room[0]) return;
    NetRoom room;
    netplay_lobby_room(&room);
    TN.watch = m.id;
    TN.watch_at = GetTickCount64();
    TN.watch_ver = room.version;
    TN.watch_from = netservers_connected();
    TN.watch_to = netservers_index_of_id(m.relay);
    TN.watch_in = TN.watch_refused = false;
    TN.room_tournament = tournament;
    fprintf(stderr, "[TOURNAMENT] watch match %lld: room %s on %s\n", m.id, m.room, TN.watch_to >= 0 ? netservers_name(TN.watch_to) : "this server");
    netservers_spectate_on(TN.watch_to, m.room, hub_name().c_str());
    say("Going to the match...", 15000);
}

void tn_watch_stop()
{
    TN.watch = 0;
    TN.watch_in = false;
    TN.doc_at = 0;
}

// The room service's refusal of a WATCH LIVE in this page's words.
const char *tn_note_words(const char *error)
{
    if (strstr(error, "is full")) return "This match has no more places to watch.";
    if (strstr(error, "with that code")) return "This match is over. The bracket has its result in a moment.";
    return error;
}
const char *tn_note(const char *error)
{
    return TN.watch_refused && (S.page == TOURNAMENT || S.page == TOURNAMENTS) ? tn_note_words(error) : error;
}

void tn_watch_tick(const NetRoom &room, int moved)
{
    if (!TN.watch) return;
    unsigned long long now = GetTickCount64();
    if (TN.watch_in) {
        if (!room.in_room && net_in_lobby()) {
            fprintf(stderr, "[TOURNAMENT] watch match %lld: back from its room\n", TN.watch);
            tn_watch_stop();
        }
        return;
    }
    if (room.in_room) {
        if (room.you != NETPLAY_SLOT_SPECTATOR) { tn_watch_stop(); return; }
        TN.watch_in = true;
        fprintf(stderr, "[TOURNAMENT] watch match %lld: in its room (phase %d)\n", TN.watch, room.phase);
        say("You are watching.", 3000);
    } else if (moved == -4) tn_watch_stop();
    else if (moved < 0 || now - TN.watch_at > 40000) {
        int back = TN.watch_from;
        std::string name = TN.watch_to >= 0 ? netservers_name(TN.watch_to) : "match's";
        fprintf(stderr, "[TOURNAMENT] watch match %lld: %s was not reached\n", TN.watch, name.c_str());
        netservers_move_cancel();
        tn_watch_stop();
        if (back >= 0 && netservers_connected() != back) {
            netservers_use(back);
            netservers_reconnect(hub_name().c_str());
        }
        say("The match is on the " + name + " server, and it does not answer. Try again.", 9000);
    } else if (!netservers_moving() && room.error[0] && room.version != TN.watch_ver) {
        TN.watch_refused = true;        // tn_note words it
        fprintf(stderr, "[TOURNAMENT] watch match %lld: refused: %s (shown: %s)\n", TN.watch, room.error, tn_note_words(room.error));
        tn_watch_stop();
    }
}

void tn_go_enter()
{
    const TbMine &m = TN.mine;
    int here = netservers_connected(), to = netservers_index_of_id(m.relay);
    TN.go_match = m.match;
    if (m.tournament) TN.room_tournament = m.tournament;
    TN.go_refusal = netplay_lobby_tset_refusal(nullptr, 0);
    TN.go_at = GetTickCount64();
    if (to < 0 || here < 0 || to == here) {     // no server named, a server of one's own (tests), or already there
        TN.go = TNGO_JOIN;
        TN.go_to = here;
        netplay_lobby_tset_join((unsigned)m.match);
    } else {
        TN.go = TNGO_MOVE;
        TN.go_from = here;
        TN.go_to = to;
        netservers_tset_on(to, (unsigned)m.match, hub_name().c_str());
    }
    fprintf(stderr, "[TOURNAMENT] match %lld: %s %s (try %d)\n", m.match, TN.go == TNGO_MOVE ? "moving to" : "entering on",
            to >= 0 ? netservers_name(to) : "this server", TN.go_tries);
    std::string where = to >= 0 ? std::string(" on the ") + netservers_name(to) + " server..." : "...";
    say((TN.go == TNGO_MOVE ? "Going to your match" : "Entering your match") + where, 30000);
}

// Each frame outside a fight; `moved` is what netservers_tick said this frame.
void tn_go_tick(const NetRoom &room, int moved)
{
    unsigned long long now = GetTickCount64();
    if (TN.go == TNGO_IDLE) return;
    if (room.in_room) {
        NetTSet t;
        if (tset_room(room, &t)) say("You are in. Good luck!", 4000);
        tn_go_stop();
        return;
    }
    if (TN.go == TNGO_ASK) {
        if (TN.mine_seq > TN.go_mine_seq) {
            int status;
            { std::lock_guard<std::mutex> lock(TNN.mu); status = TNN.mine_status; }
            if (status == 200 && TN.mine.match > 0 && TN.mine.state != TB_WAITING) { tn_go_enter(); return; }
            say(status == 200 ? "No match of yours is ready right now." : "The tournament service did not answer. Try again.", 7000);
            tn_go_stop();
        } else if (now - TN.go_at > 25000) {
            say("The tournament service did not answer. Try again.", 7000);
            tn_go_stop();
        } else if (!TN.mine_at && (!tn_pings().empty() || now - TN.go_at > 2500)) tn_fetch_mine();
        return;
    }
    if (TN.go == TNGO_MOVE) {
        if (moved == 6 || (!netservers_moving() && netservers_connected() == TN.go_to)) {
            TN.go = TNGO_JOIN;
            TN.go_at = now;
        } else if (moved < 0 || !netservers_moving()) {
            // not there in time: say which server, and back to where the hub was
            int back = TN.go_from;
            std::string name = TN.go_to >= 0 ? netservers_name(TN.go_to) : "match's";
            fprintf(stderr, "[TOURNAMENT] match %lld: %s was not reached; back to %s\n", TN.go_match, name.c_str(), back >= 0 ? netservers_name(back) : "-");
            tn_go_stop();
            if (back >= 0 && netservers_connected() != back) {
                netservers_use(back);
                netservers_reconnect(hub_name().c_str());
            }
            say("Your match is on the " + name + " server, and this PC cannot reach it. Tell the host, or try again.", 15000);
        }
        return;
    }
    // TNGO_JOIN: seated (the room above), refused, or no answer
    char why[80];
    unsigned seq = netplay_lobby_tset_refusal(why, sizeof(why));
    if (seq != TN.go_refusal) {
        fprintf(stderr, "[TOURNAMENT] match %lld refused: %s\n", TN.go_match, why);
        // open on another server after all (the other player was first): ask once more where
        if (TN.go_tries < 2 && strstr(why, "server")) {
            TN.go_tries++;
            TN.go = TNGO_ASK;
            TN.go_at = now;
            TN.go_mine_seq = TN.mine_seq + (TNN.mine_busy ? 1 : 0);
            TN.mine_at = 0;
            return;
        }
        say(why[0] ? why : "No tournament match is ready for you.", 9000);
        tn_go_stop();
    } else if (now - TN.go_at > 45000) {
        say("The server did not open your match. Try again.", 9000);
        tn_go_stop();
    }
}

void tn_open(long long id)
{
    S.page = TOURNAMENT;
    TN.detail = 0;
    TN.withdraw_armed = 0;
    if (id != TN.open_id || !TN.doc) {
        TN.open_id = id;
        TN.doc.reset();
        TN.lay.reset();
        TN.doc_stale = false;
        TN.tab = TN_BRACKET;
        TN.rows_sel = TN.rows_top = 0;
    }
    TN.placed = false;      // opens on the own or the live match
    TN.sel_match = 0;
    TN.doc_at = 0;
}

// The hub's entry. With a match ready its tournament's page at once.
void open_tournaments()
{
    TN.list_at = 0;
    TN.note.until = 0;
    long long at = tn_playable() ? TN.mine.tournament : 0;
    if (at > 0) tn_open(at);
    else S.page = TOURNAMENTS;
}

// Out of a tournament match's room (over, left, or closed): the page it belongs to.
void tn_back()
{
    TN.was_in_room = false;
    TN.mine_at = 0;
    if (TN.room_tournament > 0) tn_open(TN.room_tournament);
    else if (TN.offers) { S.page = TOURNAMENTS; TN.list_at = 0; }
    else S.page = HUB;
}

// In a match's room, between its games: the bracket is asked every 10 s. The room's server learns only with the next
// game that the host decided the match or opened it again; whoever waits there alone would wait for nothing.
void tn_room_tick(const NetRoom &room, const NetTSet &set, bool fresh)
{
    if ((long long)set.match != TN.room_match) {
        TN.room_match = set.match;
        TN.room_word = TN.room_hits = 0;
        TN.room_live = false;
    }
    if (TN.room_tournament <= 0) return;
    if (TN.open_id != TN.room_tournament) {
        TN.open_id = TN.room_tournament;
        TN.doc.reset();
        TN.lay.reset();
        TN.placed = false;
        TN.doc_at = 0;
    }
    unsigned long long now = GetTickCount64();
    if (set.state == NETTSET_OVER || room.phase == 2) { TN.room_hits = 0; return; }
    if (!TN.doc_at || now - TN.doc_at > 10000) tn_fetch_doc(TN.open_id);
    if (!fresh || !TN.doc || TN.doc_stale) return;
    int word = 0;
    for (int i = 0; i < TN.doc->matches; i++) {
        const TbMatch &m = TN.doc->m[i];
        if (m.id != TN.room_match) continue;
        if (m.state == TB_LIVE) TN.room_live = true;
        else if (m.state == TB_CONFIRMED || m.state == TB_VOID) word = 1;
        else if (m.state == TB_READY && TN.room_live) word = 2;
    }
    TN.room_hits = word ? TN.room_hits + 1 : 0;
    if (!word) TN.room_word = 0;
    else if (TN.room_hits >= 2 && TN.room_word != word) {
        TN.room_word = word;
        TN.room_word_at = now;
        fprintf(stderr, "[TOURNAMENT] match %lld: the host %s; told in the room\n", TN.room_match, word == 1 ? "has decided it" : "opened it again");
    }
}
// What the room says about it ("" nothing).
std::string tn_room_words(unsigned match)
{
    if (gallery_on() || TN.room_match != (long long)match || !TN.room_word) return "";
    if (TN.room_word == 2) return "The host opened this match again. Leave the room and enter it once more.";
    if (TN.doc)
        for (int i = 0; i < TN.doc->matches; i++) {
            const TbMatch &m = TN.doc->m[i];
            if (m.id == TN.room_match && m.state == TB_CONFIRMED && (m.winner == 1 || m.winner == 2))
                return "The host has decided this match: " + tn_upper(m.name[m.winner - 1]) + " wins. You can leave the room.";
        }
    return "The host has decided this match. You can leave the room.";
}

// The bracket's matches count at once; one made by hand waits for the host (as does one of an unknown tournament).
bool tn_host_confirms(unsigned match)
{
    if (gallery_on()) return false;
    if (TN.doc)
        for (int i = 0; i < TN.doc->matches; i++) if (TN.doc->m[i].id == (long long)match) return TN.doc->m[i].side == TB_H;
    return !TN.offers;
}

// The hub shows TOURNAMENTS while signed in and the service has them (404: it has none); a service older than the menu
// (404 on the list, but a match of this player) still shows it, and the entry then enters the match.
bool tset_shown()
{
    if (gallery_on()) return TS.gallery_entry;
    return acc_state() == ACCOUNT_IN && (TN.offers || (TN.mine_known && TN.mine.match > 0));
}

void tset_join()
{
    if (TN.offers || gallery_on()) open_tournaments();
    else tn_go();
}

// The hub tile's live line.
std::string tn_hub_live(bool *on)
{
    *on = false;
    if (gallery_on() ? TN.sample_ready : tn_playable() != 0) { *on = true; return tn_own_words(); }
    if (!TN.list) return "";
    const TbTourney *run = nullptr, *next = nullptr;
    for (int i = 0; i < TN.list->tourneys; i++) {
        const TbTourney &t = TN.list->t[i];
        if (t.status == TB_RUNNING && !run) run = &t;
        if (t.status != TB_RUNNING && t.status != TB_FINISHED && t.start > tn_now() && (!next || t.start < next->start)) next = &t;
    }
    if (run) {
        *on = true;
        return run->live > 0 ? std::to_string(run->live) + (run->live == 1 ? " MATCH LIVE" : " MATCHES LIVE") : "RUNNING NOW";
    }
    if (next) { *on = next->status == TB_CHECKIN; return *on ? "CHECK-IN IS OPEN" : "NEXT: " + tn_when(next->start); }
    return "";
}

void tn_forget()
{
    std::lock_guard<std::mutex> lock(TNN.mu);
    TNN.list.reset();
    TNN.doc.reset();
    TNN.doc_id = 0;
    TNN.list_status = TNN.doc_status = TNN.mine_status = -1;
    TNN.mine = TbMine();
    TN.list.reset();
    TN.doc.reset();
    TN.lay.reset();
    TN.mine = TbMine();
    TN.offers = TN.mine_known = false;
    TN.list_at = TN.doc_at = TN.mine_at = 0;
    TN.note = TbNote();
    TN.note_show = TB_NOTE_NONE;
    TN.noshow_at = 0;
}

// Every frame of the online screens, and of the main menu (`menu`: no page is up). Never during a fight: neither is drawn
// then. What is due is asked, answers are taken over, a match that became ready is announced.
void tn_tick(const NetRoom &room, int moved, bool menu = false)
{
    if (gallery_on()) return;
    tn_banners_update();
    unsigned long long now = GetTickCount64();
    if (acc_state() != ACCOUNT_IN) {        // signed out: the next account asks afresh
        if (TN.list || TN.mine_known) tn_forget();
        tn_go_stop();
        if (S.page == TOURNAMENTS || S.page == TOURNAMENT) S.page = HUB;
        return;
    }
    if (C.v.me > 0 && TN.account != C.v.me) {
        if (TN.account) tn_forget();
        TN.account = C.v.me;
    }
    NetTSet set;
    bool in_set = tset_room(room, &set);
    const bool my_set = in_set && room.you != NETPLAY_SLOT_SPECTATOR;     // who only watches a match still waits for the own one
    // take over the answers
    int list_status, doc_status;
    bool fresh = false;
    {
        std::lock_guard<std::mutex> lock(TNN.mu);
        list_status = TNN.list_status;
        doc_status = TNN.doc_status;
        if (TNN.list_seq != TN.list_seq) {
            TN.list_seq = TNN.list_seq;
            if (list_status == 200) {
                TN.list = TNN.list;
                TN.clock_now = TN.list->now;
                TN.clock_at = now;
            }
            if (list_status == 200 || list_status == 404) TN.offers = list_status == 200;
            TN.list_stale = list_status != 200;
        }
        if (TNN.doc_seq != TN.doc_seq) {
            TN.doc_seq = TNN.doc_seq;
            fresh = TNN.doc_id == TN.open_id && doc_status == 200;
            if (TNN.doc_id == TN.open_id) {
                TN.doc_stale = doc_status != 200;
                if (doc_status == 200 && TNN.doc) {
                    TN.doc = TNN.doc;
                    TN.lay.reset(new TbLayout);
                    tb_layout(TN.doc.get(), TN.lay.get());
                    TN.clock_now = TN.doc->now;
                    TN.clock_at = now;
                } else if (doc_status == 404 && S.page == TOURNAMENT) {
                    say("This tournament is no longer there.", 6000);
                    TN.doc.reset();
                    TN.lay.reset();
                    S.page = TN.offers ? TOURNAMENTS : HUB;
                }
            }
        }
        if (TNN.mine_seq != TN.mine_seq) {
            TN.mine_seq = TNN.mine_seq;
            if (TNN.mine_status == 200 || TNN.mine_status == 404) {
                TN.mine = TNN.mine_status == 200 ? TNN.mine : TbMine();
                TN.mine_known = TNN.mine_status == 200;
                TN.noshow_at = TN.mine.noshow > 0 ? now + TN.mine.noshow * 1000ull : 0;
            }
        }
        if (TNN.post_seq != TN.post_seq) {
            TN.post_seq = TNN.post_seq;
            say(TNN.post_note, 7000);
            TN.list_at = TN.doc_at = TN.mine_at = 0;
        }
    }
    // ask what is due
    // the own match: only for who is in a tournament; without a list (a service older than it) as before
    int soon = 0, mine_every = TN.list ? tb_mine_every(TN.list.get(), tn_now(), &soon) : list_status < 0 ? 0 : 30000;
    auto due = [&](unsigned long long at, unsigned every) { return !at || now - at > every; };
    // on the main menu the list is asked once, and again only while a tournament of theirs is near
    if (menu ? !TN.list_at || (list_status == 200 ? soon && due(TN.list_at, 60000) : list_status != 404 && due(TN.list_at, 120000))
             : due(TN.list_at, S.page == TOURNAMENTS && !room.in_room ? 15000 : list_status == 200 || list_status < 0 ? 60000 : 120000)) tn_fetch_list();
    if (mine_every && !my_set && TN.go == TNGO_IDLE && due(TN.mine_at, mine_every)) tn_fetch_mine();
    if (!mine_every && TN.list && TN.go == TNGO_IDLE) TN.mine = TbMine();      // nobody asks any more: no old match stays
    if (!menu && S.page == TOURNAMENT && !room.in_room && due(TN.doc_at, 5000)) tn_fetch_doc(TN.open_id);
    if (!menu) {
        tn_go_tick(room, moved);
        tn_watch_tick(room, moved);
    } else if (TN.go == TNGO_ASK) tn_go_stop();     // the screens were closed on the way: no seat is taken behind the main menu
    {   // tests: RECOMP_TEST_TOURNAMENT_WATCH=<match, 0: the first live one> opens the first running tournament and
        // watches as WATCH LIVE does; once per match. "late": only while a game is being played (the room then says from
        // when this PC is in); "gone": asks for the room of a match that is over by then
        static const char *want = getenv("RECOMP_TEST_TOURNAMENT_WATCH");
        static std::vector<long long> seen;
        if (want && *want && !menu && !room.in_room && net_in_lobby() && TN.go == TNGO_IDLE && !TN.watch) {
            if (S.page == HUB && TN.list) {
                for (int i = 0; i < TN.list->tourneys; i++) if (TN.list->t[i].status == TB_RUNNING) { tn_open(TN.list->t[i].id); break; }
                if (S.page == HUB) TN.list_at = std::min(TN.list_at, now > 55000 ? now - 55000 : 0);     // asked again in 5 s
            } else if (S.page == TOURNAMENT && TN.doc && TN.doc->tourneys && TN.doc->t[0].id == TN.open_id) {
                for (int i = 0; i < TN.doc->matches; i++) {
                    const TbMatch &m = TN.doc->m[i];
                    static TbMatch old;
                    if (!strcmp(want, "gone") && old.id == m.id && m.state == TB_CONFIRMED) { old.id = 0; seen.push_back(m.id); tn_watch(old, TN.open_id); TN.watch = m.id; break; }
                    if (m.state != TB_LIVE || !m.room[0] || (atoll(want) && atoll(want) != m.id) || std::count(seen.begin(), seen.end(), m.id)) continue;
                    if (!strcmp(want, "gone")) { if (!old.id) old = m; continue; }
                    bool on = false;
                    for (int g = 0; g < TN.doc->games; g++) if (TN.doc->g[g].match == m.id && !TN.doc->g[g].winner && TN.doc->g[g].no == m.game) on = true;
                    if (!strncmp(want, "late", 4)) {        // "late:30": that many seconds after this PC saw the game begin
                        static long long on_key;
                        static unsigned long long on_at;
                        if (!on) continue;
                        if (on_key != m.id * 64 + m.game) { on_key = m.id * 64 + m.game; on_at = now; }
                        if (want[4] == ':' && now - on_at < (unsigned long long)atoi(want + 5) * 1000) break;
                    }
                    seen.push_back(m.id);
                    TN.sel_match = m.id;
                    tn_watch(m, TN.open_id);
                    break;
                }
            }
        }
    }
    {   // tests: RECOMP_TEST_TOURNAMENT_AUTO=1 enters every match that becomes ready, as PLAY MY MATCH does
        static int automatic = -1;
        static unsigned long long next;
        if (automatic < 0) { const char *v = getenv("RECOMP_TEST_TOURNAMENT_AUTO"); automatic = v && *v == '1'; }
        static const char *skip = getenv("RECOMP_TEST_TOURNAMENT_SKIP");    // a match this player never comes to
        if (skip && tn_playable() == atoll(skip)) next = now + 1000;
        if (automatic && !menu && TN.go == TNGO_IDLE && !room.in_room && net_in_lobby() && tn_playable() && now > next) { next = now + 6000; tn_go(); }
    }
    // the room of a match: where to go once it is left
    if (TN.watch_in) TN.was_in_room = true;
    else if (in_set) {
        TN.was_in_room = true;
        if (TN.mine_known && TN.mine.match == (long long)set.match && TN.mine.tournament) TN.room_tournament = TN.mine.tournament;
    } else if (!menu && TN.was_in_room && !room.in_room && net_in_lobby() && netplay_state() == NETPLAY_LOBBY) {
        if (S.page == HUB) tn_back();
        else TN.was_in_room = false;
    }
    if (in_set) tn_room_tick(room, set, fresh);
    else if (!room.in_room) TN.room_match = 0;
    {   // tests: the room is left once the host's word was shown (as a player would)
        static int automatic = -1;
        if (automatic < 0) { const char *v = getenv("RECOMP_TEST_TOURNAMENT_AUTO"); automatic = v && *v == '1'; }
        if (automatic && in_set && TN.room_word && now - TN.room_word_at > 8000) { TN.room_word_at = now; netplay_lobby_leave(); }
    }
    // a match became ready: tb_note_step says what shows. Its own page has PLAY MY MATCH already
    if (my_set) TN.note_seq = TN.mine_seq + (TNN.mine_busy ? 1 : 0);
    const bool own_page = !menu && S.page == TOURNAMENT && !room.in_room && (!TN.mine.tournament || TN.open_id == TN.mine.tournament);
    TbMine none = {};
    int rang = 0, was = TN.note.match != 0;
    TN.note_show = tb_note_step(&TN.note, now, TN.mine_known ? &TN.mine : &none, TN.noshow_at ? std::max(0ll, (long long)(TN.noshow_at - now)) : -1,
                                my_set ? (long long)set.match : 0,
                                own_page || my_set || TN.go != TNGO_IDLE || TN.mine_seq <= TN.note_seq, &rang);
    if (rang) {
        fprintf(stderr, "[TOURNAMENT] match %lld is ready: told the player (%s%s)\n", TN.note.match, TN.note.reminded ? "late" : "first",
                menu ? ", main menu" : room.in_room ? ", in a room" : "");
        if (!room.in_room && !netplay_active()) towers_play_sfx(1);       // the front end's own landing hit, as FACTION WAR has it
    } else if (was && !TN.note.match) fprintf(stderr, "[TOURNAMENT] no match is ready any more: the notice is gone\n");
}

// ---- YOUR MATCH IS READY ----

bool fw_searching();        // faction_ui.inc
bool fw_seated();
void fw_queue_stop();

// START may leave this room for the match. Not a room whose leaving costs something (a ranked set, a crew battle, a
// faction match) or whose fight is about to start: there the player decides with B.
bool tn_room_free(const NetRoom &r)
{
    NetRankInfo ri;
    NetCrew crew;
    if (!r.in_room || r.you == NETPLAY_SLOT_SPECTATOR) return true;
    return r.phase != 1 && !ranked_room(r, &ri) && !crew_room(r, &crew) && !fw_seated();
}

// START on any online page while the notice is up: into the match. Twice where it ends something.
void tn_press(const NetRoom &room)
{
    if (gallery_on() || TN.note_show == TB_NOTE_NONE || net_state() != NETPLAY_LOBBY || netservers_moving() || !tn_room_free(room)) return;
    unsigned long long now = GetTickCount64();
    bool ends = room.in_room || S.page == RANKED || fw_searching();
    if (ends && (!TN.press_at || now - TN.press_at > 4000)) {
        TN.press_at = now;
        say(std::string("Press ") + start_button_name() + " (P) again to leave this and play your match.", 4000);
        return;
    }
    TN.press_at = 0;
    if (fw_searching()) fw_queue_stop();
    if (TN.watch) tn_watch_stop();
    netplay_lobby_leave();          // the room, or a search
    S.quick_wanted = S.ranked_pick = S.rts_pick = S.eight_pick = S.towers_pick = false;
    fprintf(stderr, "[TOURNAMENT] match %lld: opened from the notice\n", TN.mine.match);
    if (TN.mine.tournament > 0) tn_open(TN.mine.tournament);
    else S.page = HUB;
    tn_go();
}

// The no-show timer in words, "" while none runs. `brief`: the line's.
std::string tn_noshow_words(bool brief, bool *late)
{
    long long left = -1;
    if (gallery_on()) left = TN.mine.noshow > 0 ? TN.mine.noshow : -1;
    else if (TN.noshow_at) left = std::max(0ll, (long long)(TN.noshow_at - GetTickCount64())) / 1000;
    *late = left >= 0 && left <= TB_NOTE_LATE_S;
    if (left >= 0) {
        char b[48];
        snprintf(b, sizeof(b), brief ? "%lld:%02lld LEFT" : "%lld:%02lld left, then you lose by no-show", left / 60, left % 60);
        return b;
    }
    if (TN.mine.state != TB_LIVE) return "";
    return brief ? "THE NO-SHOW TIMER RUNS" : "The match room is open: the no-show timer runs.";
}

// A key's plate; its width.
float tn_plate(ImDrawList *dl, const Frame &f, float x, float y, float size, const char *key)
{
    float w = text_width(f, g_body, size, key) + 7;
    rect(dl, f, x, y, w, size + 2, IM_COL32(70, 70, 70, 255), 3);
    text(dl, f, g_body, size, x + w / 2, y + 0.8f, WHITE, key, CENTER, 0);
    return w;
}

// The box over the page's top, then the line at the foot (under every page's hints and status). `menu`: over the main menu.
void tn_ready_banner(ImDrawList *dl, const Frame &f, const NetRoom &room, bool menu = false)
{
    int show = gallery_on() ? (TN.sample ? TN.sample_note : TB_NOTE_NONE) : TN.note_show;
    if (show == TB_NOTE_NONE) return;
    const char *head = TN.note.entered ? "YOUR MATCH IS LIVE" : "YOUR MATCH IS READY";
    bool late = false;
    const bool box = show == TB_NOTE_BOX;
    std::string timer = tn_noshow_words(!box, &late), who = TN.mine.opponent[0] ? (box ? "AGAINST " : "VS ") + tn_upper(TN.mine.opponent) : "";
    // what opens it: the button, or why not from here
    const char *how = menu ? "Choose ONLINE to play it."
                    : !gallery_on() && net_state() != NETPLAY_LOBBY ? "Play it once you are connected."
                    : !gallery_on() && !tn_room_free(room) ? "Leave this room to play it."
                    : C.open ? "Close the chat to play it." : nullptr;
    const char *what = room.in_room ? "LEAVE AND PLAY" : "PLAY IT NOW";
    const ImU32 alarm = IM_COL32(255, 120, 96, 255);
    auto button = [&](float x, float y, float size) {     // START / P and the word; drawn at x, or measured only (x < 0)
        const char *start = start_button_name();
        float w = text_width(f, g_body, size, start) + 7 + 3 + text_width(f, g_body, size, "P") + 7 + 5 + text_width(f, g_title, size + 1, what);
        if (x < 0) return w;
        x += tn_plate(dl, f, x, y, size, start) + 3;
        x += tn_plate(dl, f, x, y, size, "P") + 5;
        text(dl, f, g_title, size + 1, x, y, WHITE, what, LEFT, 0.8f);
        return w;
    };
    if (box) {
        unsigned long long now = GetTickCount64();
        float left = (float)(long long)(TN.note.until - now), in = gallery_on() ? 1.0f : std::max(0.0f, std::min(1.0f, std::min(left, TB_NOTE_MS - left) / 250.0f));
        std::string cup = tn_upper(TN.mine.name), round = tn_upper(TN.mine.round);
        if (!round.empty()) cup += (cup.empty() ? "" : "  -  ") + round;
        const float w = 340, h = timer.empty() ? 64.0f : 77.0f, x = 150, y = -h + (h + 6) * in, cx = x + w / 2;
        rect(dl, f, x, y, w, h, IM_COL32(64, 40, 4, 250), 8);
        glass(dl, f, x, y, w, h, 8, IM_COL32(120, 76, 6, 255), 0.5f);
        dl->AddRect(f.p(x, y), f.p(x + w, y + h), late ? alarm : TSET_GOLD, 8 * f.s(), 0, 1.4f * f.s());
        text(dl, f, g_title, 17, cx, y + 4, WHITE, head, CENTER, 1.2f);
        tn_text(dl, f, g_title, 12, 8, cx, y + 23, w - 20, CREAM, who, CENTER, 0.8f);
        tn_text(dl, f, g_title, 9.5f, 7, cx, y + 37, w - 20, with_alpha(CREAM, 0.8f), cup, CENTER, 0.7f);
        if (!timer.empty()) text(dl, f, g_hand, 10.5f, cx, y + 48, late ? alarm : TSET_GOLD, timer.c_str(), CENTER, 0.7f);
        if (how) text(dl, f, g_hand, 10, cx, y + h - 15, TSET_GOLD, how, CENTER, 0.7f);
        else button(cx - button(-1, 0, 9) / 2, y + h - 15, 9);
        return;
    }
    const float size = 8, y = 467, h = 12, most = 560;
    float tail = how ? text_width(f, g_hand, 9, how) : button(-1, 0, size - 1);
    std::string line = head;
    if (!timer.empty()) line += "  -  " + timer;
    if (!who.empty()) {     // the name takes what is left: cut before the timer or the button would go
        float at = size, room_for = most - 24 - tail - text_width(f, g_title, size, (line + "  -  ").c_str());
        if (room_for > 40) line = std::string(head) + "  -  " + tn_fit(f, g_title, at, size, who, room_for) + (timer.empty() ? "" : "  -  " + timer);
    }
    float tw = text_width(f, g_title, size, line.c_str()), w = tw + tail + 24, x = 320 - w / 2;
    rect(dl, f, x, y, w, h, IM_COL32(64, 40, 4, 235), 4);
    dl->AddRect(f.p(x, y), f.p(x + w, y + h), late ? alarm : TSET_GOLD, 4 * f.s(), 0, 0.8f * f.s());
    text(dl, f, g_title, size, x + 7, y + 1.5f, late ? alarm : TSET_GOLD, line.c_str(), LEFT, 0.6f);
    if (how) text(dl, f, g_hand, 9, x + tw + 17, y + 1, CREAM, how, LEFT, 0.6f);
    else button(x + tw + 17, y + 1.5f, size - 1);
}

// ---- drawing: shared pieces ----

// The window's left and right edge in menu units: the bracket uses the whole width of a wide window.
void tn_edges(const Frame &f, ImVec2 display, float &x0, float &x1)
{
    x0 = std::min(36.0f, -f.o.x / f.sx + 24);
    x1 = std::max(604.0f, (display.x - f.o.x) / f.sx - 24);
}

float tn_pill(ImDrawList *dl, const Frame &f, float x, float y, const std::string &s, ImU32 col, bool dot = false, float size = 10)
{
    float w = text_width(f, g_title, size, s.c_str()) + (dot ? 22 : 12), h = size + 5;
    rect(dl, f, x, y, w, h, IM_COL32(0, 0, 0, 180), 4);
    dl->AddRect(f.p(x, y), f.p(x + w, y + h), with_alpha(col, 0.75f), 4 * f.s(), 0, 1.0f * f.s());
    if (dot) {
        float t = (float)(GetTickCount64() % 1400) / 1400.0f, pulse = gallery_on() ? 1.0f : 0.45f + 0.55f * (t < 0.5f ? t * 2 : 2 - t * 2);
        dl->AddCircleFilled(f.p(x + 9, y + h / 2), 2.8f * f.s(), with_alpha(col, pulse));
    }
    text(dl, f, g_title, size, x + (dot ? 16 : 6), y + 2, col == GREY ? CREAM : col, s.c_str(), LEFT, 0.6f);
    return w;
}

// Two trigger buttons and their word (hint() knows LB and RB only).
float tn_trigger_hint(ImDrawList *dl, const Frame &f, float x, float y, const char *word)
{
    bool ps = ps_icons();
    for (int i = 0; i < 2; i++) {
        rect(dl, f, x + i * 24, y + 1, 22, 14, IM_COL32(70, 70, 70, 255), 4);
        text(dl, f, g_body, 10, x + i * 24 + 11, y + 2, WHITE, ps ? (i ? "R2" : "L2") : (i ? "RT" : "LT"), CENTER, 0);
    }
    text(dl, f, g_title, 13, x + 52, y + 1, WHITE, word, LEFT, 1.0f);
    return 52 + text_width(f, g_title, 13, word) + 12;
}

void tn_scroll_bar(ImDrawList *dl, const Frame &f, float x, float y, float h, int top, int shown, int count)
{
    if (count <= shown) return;
    rect(dl, f, x, y, 3, h, IM_COL32(255, 255, 255, 24), 1.5f);
    rect(dl, f, x, y + h * top / count, 3, h * shown / count, with_alpha(ORANGE, 0.8f), 1.5f);
}

// ---- the list ----

// The chosen tournament's card on the right: its picture, when, what, how many, what this player can do.
void tn_card(ImDrawList *dl, const Frame &f, const TbTourney &t)
{
    const float x = 376, w = 228, y0 = 74, h = 322, cx = x + w / 2;
    glass(dl, f, x, y0, w, h, 14, IM_COL32(10, 10, 13, 255), 0.58f);
    float y = y0 + 14;
    ImVec2 b = tn_draw_banner(dl, f, t, x + 14, y, w - 28, 92, false);
    if (b.y > 0) y += 100;
    else {      // without one: the tournament sign of the game's hub
        const Tex &icon = tex("ui/online_icon.png");
        if (icon.srv) { image_fit(dl, f, icon, cx - 40, y, 80, 60, IM_COL32(255, 255, 255, 225)); y += 68; }
    }
    float size = 20;
    std::string name = tn_fit(f, g_title, size, 13, tn_upper(t.name), w - 24);
    text(dl, f, g_title, size, cx, y, CREAM, name.c_str(), CENTER, 1.4f);
    y += 26;
    if (t.host[0]) tn_text(dl, f, g_hand, 11, 8, cx, y, w - 24, ORANGE, std::string("hosted by ") + t.host, CENTER);
    y += 22;
    auto row = [&](const char *k, const std::string &v, ImU32 col = WHITE) {
        if (v.empty()) return;
        text(dl, f, g_title, 10, x + 16, y + 1.5f, GREY, k, LEFT, 0.6f);
        tn_text(dl, f, g_title, 12, 8, x + w - 16, y, w - 32 - text_width(f, g_title, 10, k) - 10, col, v, RIGHT);
        y += 18;
    };
    row("START", tn_when(t.start));
    std::string in = tn_until(t.start);
    if (t.status != TB_RUNNING && t.status != TB_FINISHED && !in.empty()) row("", in, ORANGE);
    row("FORMAT", tn_format_word(t.format));
    row("PLAYERS", std::to_string(t.accepted) + (t.max > 0 && t.status != TB_RUNNING && t.status != TB_FINISHED ? " OF " + std::to_string(t.max) : ""));
    if (t.status == TB_RUNNING && t.live > 0) row("LIVE", std::to_string(t.live) + (t.live == 1 ? " MATCH" : " MATCHES"), TN_LIVE);
    if (t.status != TB_RUNNING && t.status != TB_FINISHED && t.checkin) row("CHECK-IN", t.status == TB_CHECKIN ? "OPEN NOW" : tn_when(t.checkin), t.status == TB_CHECKIN ? TSET_GOLD : WHITE);
    std::string my = tn_my_word(t);
    if (my.empty() && t.status != TB_RUNNING && t.status != TB_FINISHED)
        my = t.signup == TB_SIGN_HERE ? "OPEN IT TO SIGN UP" : t.signup == TB_SIGN_STARTGG ? "SIGN-UP ON START.GG" : "";
    if (!my.empty()) {
        rect(dl, f, x + 14, y0 + h - 34, w - 28, 22, IM_COL32(96, 64, 6, 215), 5);
        tn_text(dl, f, g_title, 12, 8, cx, y0 + h - 30, w - 40, t.me ? TSET_GOLD : WHITE, my, CENTER);
    }
}

void draw_tournaments(ImDrawList *dl, const Frame &f, const Pad &pad)
{
    page_title(dl, f, "TOURNAMENTS");
    int n = TN.list ? TN.list->tourneys : 0;
    float hx = 54;
    const float hy = 408;
    if (!n) {
        glass(dl, f, 36, 74, 568, 120, 12);
        bool wait = !TN.list && !TN.list_stale;
        text(dl, f, g_hand, 18, 320, 108, ORANGE, wait ? "Loading the tournaments..." : TN.list_stale ? "The tournament service does not answer." : "No tournament is planned right now.", CENTER, 1.0f);
        if (!wait) text(dl, f, g_title, 12, 320, 138, WHITE, TN.list_stale ? "This page tries again by itself." : "New ones are announced on the FFNY Online Discord.", CENTER, 0.8f);
        hint(dl, f, hx, hy, "b", "BACK");
        if (pad.b) S.page = HUB;
        return;
    }
    TN.list_sel = std::max(0, std::min(n - 1, TN.list_sel));
    if (pad.down && TN.list_sel < n - 1) TN.list_sel++;
    if (pad.up && TN.list_sel > 0) TN.list_sel--;
    const float x = 36, w = 332, top = 80, rh = 52;
    const int rows = 6;
    static int first = 0;
    float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0 && mouse_in(f, x, top, w, rows * rh)) TN.list_sel = std::max(0, std::min(n - 1, TN.list_sel + (wheel < 0 ? 1 : -1)));
    first = std::max(0, std::min(std::max(0, n - rows), first));
    if (TN.list_sel < first) first = TN.list_sel;
    if (TN.list_sel >= first + rows) first = TN.list_sel - rows + 1;
    bool open = pad.a;
    for (int i = first; i < std::min(n, first + rows); i++) {
        const TbTourney &t = TN.list->t[i];
        float y = top + (i - first) * rh, h = rh - 6;
        if (mouse_pick(f, x, y, w, h)) TN.list_sel = i;
        bool sel = i == TN.list_sel;
        glass(dl, f, x, y, w, h, 8, sel ? IM_COL32(44, 32, 22, 255) : IM_COL32(10, 10, 13, 255), sel ? 0.80f : 0.62f);
        float pw = 0;
        {   // the state at the right
            std::string st = t.status == TB_RUNNING && t.live > 0 ? std::to_string(t.live) + " LIVE" : tn_status_word(t);
            pw = text_width(f, g_title, 10, st.c_str()) + (t.status == TB_RUNNING ? 22 : 12);
            tn_pill(dl, f, x + w - pw - 8, y + 7, st, tn_status_colour(t), t.status == TB_RUNNING);
        }
        tn_text(dl, f, g_title, 17, 11, x + 12, y + 4, w - pw - 32, sel ? CREAM : with_alpha(CREAM, 0.8f), tn_upper(t.name), LEFT, 1.2f);
        std::string line = tn_when(t.start) + "  -  " + tn_players_word(t);
        std::string my = tn_my_word(t);
        float mw = my.empty() ? 0 : std::min(140.0f, text_width(f, g_title, 9, my.c_str()));
        tn_text(dl, f, g_title, 10, 7, x + 13, y + 28, w - 34 - mw, sel ? ORANGE : with_alpha(ORANGE, 0.6f), line, LEFT, 0.7f);
        if (!my.empty()) tn_text(dl, f, g_title, 9, 6.5f, x + w - 10, y + 29, 140, TSET_GOLD, my, RIGHT, 0.7f);
        if (sel) selector(dl, f, x, y, w, h);
        if (mouse_click(f, x, y, w, h)) open = true;
    }
    tn_scroll_bar(dl, f, x + w + 2, top, rows * rh - 6, first, rows, n);
    tn_card(dl, f, TN.list->t[TN.list_sel]);
    if (TN.list_stale) text(dl, f, g_hand, 10, 604, 58, ORANGE, "No answer from the service: this is the last state.", RIGHT, 0.7f);
    hx += hint(dl, f, hx, hy, "a", "OPEN");
    hint(dl, f, hx, hy, "b", "BACK");
    if (open) tn_open(TN.list->t[TN.list_sel].id);
    else if (pad.b) S.page = HUB;
}

// ---- the bracket ----

struct TnPanel { float x, y, w, h; };

float tn_px(const TnPanel &p, float cx) { return p.x + p.w / 2 + (cx - TN.vx) * TN.zoom; }
float tn_py(const TnPanel &p, float cy) { return p.y + p.h / 2 + (cy - TN.vy) * TN.zoom; }

// Keeps a view's middle inside the bracket (centred where all of it fits).
float tn_clamp(float v, float size, float half)
{
    const float m = 24 / TN.tzoom;
    if (size + 2 * m <= 2 * half) return size / 2;
    return std::max(half - m, std::min(size + m - half, v));
}

const float TN_STRIP = 21;      // the panel's top line belongs to the rounds' titles: no match is drawn under it

// The view moves up or down a little, so that rows start whole under the titles (as far as the columns' rows agree).
void tn_snap(const TnPanel &p, const TbBox &sel)
{
    const float z = TN.tzoom, hw = p.w / 2 / z, hh = p.h / 2 / z, strip = TN_STRIP / z, tag = 7 / z;
    const TbLayout &l = *TN.lay;
    const float lo = tn_clamp(-1e6f, l.h, hh), hi = tn_clamp(1e6f, l.h, hh);
    if (hi - lo < 1) return;
    float best = TN.ty, cost = 1e9f;
    for (int c = -1; c < l.n; c++) {
        float ty = c < 0 ? TN.ty : l.box[c].y - tag + hh - strip, top = ty - hh + strip;
        if (c >= 0 && (fabsf(ty - TN.ty) > TB_ROW || fabsf(l.box[c].x + TB_BOX_W / 2 - TN.tx) > hw)) continue;
        if (ty < lo || ty > hi || sel.y - tag < top - 0.5f || sel.y + TB_BOX_H > ty + hh) continue;
        float n = fabsf(ty - TN.ty) / (TB_ROW * 4);
        for (int i = 0; i < l.n; i++) {
            const TbBox &b = l.box[i];
            if (fabsf(b.x + TB_BOX_W / 2 - TN.tx) < hw + TB_BOX_W / 2 && b.y < top - 0.5f && b.y + TB_BOX_H > top + 0.5f) n += 1;
        }
        if (n < cost) { cost = n; best = ty; }
    }
    TN.ty = best;
}

void tn_show_box(const TnPanel &p, const TbBox &b, bool centre)
{
    float hw = p.w / 2 / TN.tzoom, hh = p.h / 2 / TN.tzoom;
    float mx = std::min(60.0f, std::max(0.0f, hw - TB_BOX_W / 2)), my = std::min(34.0f, std::max(0.0f, hh - TB_BOX_H / 2));
    if (centre) { TN.tx = b.x + TB_BOX_W / 2; TN.ty = b.y + TB_BOX_H / 2; }
    else {
        TN.tx = std::max(b.x + TB_BOX_W + mx - hw, std::min(b.x - mx + hw, TN.tx));
        TN.ty = std::max(b.y + TB_BOX_H + my - hh, std::min(b.y - my + hh - TN_STRIP / TN.tzoom, TN.ty));
    }
    TN.tx = tn_clamp(TN.tx, TN.lay->w, hw);
    TN.ty = tn_clamp(TN.ty, TN.lay->h, hh);
    tn_snap(p, b);
}

const char *tn_state_word(const TbMatch &m)
{
    switch (m.state) {
    case TB_LIVE: return "LIVE";
    case TB_READY: return "READY";
    case TB_CONFIRMED: return "FINISHED";
    case TB_REPORTED: return "THE HOST CONFIRMS IT";
    case TB_VOID: return "NOT PLAYED";
    default: return "NOT YET";
    }
}

// The path a player's wins took and take: gold for the own, light for a decided match.
void tn_link(ImDrawList *dl, const Frame &f, const TnPanel &p, const TbBox &a, const TbBox &b, ImU32 col, float thick)
{
    float x0 = tn_px(p, a.x + TB_BOX_W), y0 = tn_py(p, a.y + TB_BOX_H / 2), x1 = tn_px(p, b.x), y1 = tn_py(p, b.y + TB_BOX_H / 2);
    float mid = x1 - (TB_COL - TB_BOX_W) / 2 * TN.zoom;
    if (fabsf(y0 - y1) < 0.6f) { dl->AddLine(f.p(x0, y1), f.p(x1, y1), col, thick * f.s()); return; }     // a polyline without a bend draws badly
    ImVec2 pts[4] = { f.p(x0, y0), f.p(mid, y0), f.p(mid, y1), f.p(x1, y1) };
    dl->AddPolyline(pts, 4, col, 0, thick * f.s());
}

// The grand final's second set is only played when the losers' side won the first.
bool tn_if_needed(const TbMatch &m) { return m.side == TB_F && m.round == 2 && (m.state == TB_WAITING || !m.acct[0] || !m.acct[1]); }
std::string tn_side(const TbMatch &m, int s)
{
    if (tn_if_needed(m)) return s ? "" : m.state == TB_VOID ? "Not needed" : "If needed";
    return m.name[s];
}

void tn_match_box(ImDrawList *dl, const Frame &f, const TbMatch &m, float x, float y, float z, bool sel)
{
    float w = TB_BOX_W * z, h = TB_BOX_H * z;
    bool mine = tn_mine(m), live = m.state == TB_LIVE, done = m.state == TB_CONFIRMED || m.state == TB_REPORTED;
    ImU32 fill = mine ? IM_COL32(58, 38, 10, 235) : live ? IM_COL32(40, 14, 18, 235) : IM_COL32(14, 14, 18, 225);
    rect(dl, f, x, y, w, h, fill, 5 * z);
    rect(dl, f, x + w - 24 * z, y + 1 * z, 23 * z, h - 2 * z, IM_COL32(0, 0, 0, 110), 4 * z);
    dl->AddLine(f.p(x + 6 * z, y + h / 2), f.p(x + w - 28 * z, y + h / 2), IM_COL32(255, 255, 255, 26), std::max(1.0f, 0.6f * f.s()));
    for (int s = 0; s < 2; s++) {
        bool won = m.winner == s + 1, lost = m.winner && !won, known = m.name[s][0] && m.acct[s];
        long long me = tn_me();
        ImU32 col = me > 0 && m.acct[s] == me ? ORANGE : won ? WHITE : lost ? with_alpha(GREY, 0.85f) : known ? CREAM : with_alpha(CREAM, 0.5f);
        float ty = y + (s ? h / 2 : 0) + (s ? 3.2f : 4.2f) * z;
        if (won) rect(dl, f, x + 1.5f * z, y + (s ? h / 2 : 0) + 3 * z, 2.5f * z, h / 2 - 6 * z, TSET_GOLD, 1 * z);
        std::string name = tn_side(m, s);
        known = known && !tn_if_needed(m);
        tn_text(dl, f, known || !m.name[s][0] ? g_title : g_body, (known ? 11.5f : 9.5f) * z, (known ? 8.5f : 7.5f) * z, x + 8 * z, ty + (known ? 0 : 1.2f * z),
                w - 36 * z, col, known ? tn_upper(name) : name, LEFT, 0.5f * z);
        if (live || done) {
            std::string sc = std::to_string(m.score[s]);
            text(dl, f, g_title, 12 * z, x + w - 12.5f * z, ty - 0.3f * z, won ? TSET_GOLD : live ? WHITE : col, sc.c_str(), CENTER, 0.5f * z);
        }
    }
    ImU32 edge = mine ? ORANGE : live ? TN_LIVE : m.state == TB_READY ? with_alpha(GREEN, 0.7f) : IM_COL32(255, 255, 255, 40);
    dl->AddRect(f.p(x, y), f.p(x + w, y + h), edge, 5 * z * f.s(), 0, (mine || live ? 1.5f : 0.9f) * f.s());
    if (sel) selector(dl, f, x, y, w, h);
    if (z < 0.6f && live) {     // no room for a word between the rows: the red box and a light
        float t = (float)(GetTickCount64() % 1200) / 1200.0f;
        dl->AddCircleFilled(f.p(x + w - 30 * z, y), 3.0f * f.s(), TN_LIVE);
        dl->AddCircleFilled(f.p(x + w - 30 * z, y), 1.5f * f.s(), with_alpha(WHITE, gallery_on() || t < 0.5f ? 1 : 0.35f));
    } else if (z >= 0.6f && (live || m.state == TB_READY)) {      // the mark on the top edge, clear of the box above
        const char *word = live ? "LIVE" : "READY";
        float ts = std::max(6.0f, 8 * z), tw = text_width(f, g_title, ts, word) + (live ? 15 : 8), tx = x + w - tw - 28 * z, th = ts + 3;
        const float py = y - std::min(th * 0.72f, (TB_ROW - TB_BOX_H) * z - 1.2f);
        rect(dl, f, tx, py, tw, th, live ? IM_COL32(170, 18, 30, 255) : IM_COL32(24, 84, 34, 255), 3);
        if (live) {
            float t = (float)(GetTickCount64() % 1200) / 1200.0f, a = gallery_on() ? 1 : t < 0.5f ? 1 : 0.35f;
            dl->AddCircleFilled(f.p(tx + 6, py + th / 2), ts * 0.24f * f.s(), with_alpha(WHITE, a));
        }
        text(dl, f, g_title, ts, tx + (live ? 11 : 4), py + 1.6f, WHITE, word, LEFT, 0);
    }
}

void draw_tn_bracket(ImDrawList *dl, const Frame &f, const Pad &pad, const TnPanel &p, bool *chosen)
{
    const TbDoc &d = *TN.doc;
    const TbLayout &l = *TN.lay;
    glass(dl, f, p.x, p.y, p.w, p.h, 10, IM_COL32(8, 8, 11, 255), 0.55f);
    if (!l.n) {
        const TbTourney &t = d.t[0];
        text(dl, f, g_title, 18, 320, p.y + 96, CREAM, "THE BRACKET IS NOT MADE YET", CENTER, 1.2f);
        std::string s = t.status == TB_FINISHED ? "This tournament had no bracket here." : "The host starts it when everyone is in.";
        std::string in = tn_until(t.start);
        text(dl, f, g_hand, 14, 320, p.y + 122, ORANGE, s.c_str(), CENTER, 0.8f);
        if (!in.empty()) text(dl, f, g_title, 13, 320, p.y + 146, WHITE, ("START " + tn_when(t.start) + "  -  " + in).c_str(), CENTER, 0.8f);
        return;
    }
    int cur = tb_box_of(&d, &l, TN.sel_match);
    bool fresh = !TN.placed;
    if (cur < 0) {
        cur = tb_start(&d, &l, tn_me());
        long long own = tn_playable();
        if (own && tb_box_of(&d, &l, own) >= 0) cur = tb_box_of(&d, &l, own);
    }
    int z = 2;
    for (int i = 0; i < 5; i++) if (fabsf(k_tn_zoom[i] - TN.tzoom) < 0.01f) z = i;
    int zoom = (pad.rt ? 1 : 0) - (pad.lt ? 1 : 0);
    ImGuiIO &io = ImGui::GetIO();
    bool over = mouse_in(f, p.x, p.y, p.w, p.h) && !TN.detail;
    if (over && io.MouseWheel != 0) zoom = io.MouseWheel > 0 ? 1 : -1;
    if (zoom) { TN.tzoom = k_tn_zoom[std::max(0, std::min(4, z + zoom))]; tn_show_box(p, l.box[cur], false); }
    int dx = (pad.right ? 1 : 0) - (pad.left ? 1 : 0), dy = (pad.down ? 1 : 0) - (pad.up ? 1 : 0);
    if (dx) dy = 0;
    if (dx || dy) {
        cur = tb_move(&d, &l, cur, dx, dy);
        tn_show_box(p, l.box[cur], false);
    }
    // the right stick and dragging move the view alone
    if (!gallery_on() && !TN.detail && pad.keys) {
        auto an = [](ImGuiKey k) { return ImGui::GetKeyData(k)->AnalogValue; };
        float rx = an(ImGuiKey_GamepadRStickRight) - an(ImGuiKey_GamepadRStickLeft), ry = an(ImGuiKey_GamepadRStickDown) - an(ImGuiKey_GamepadRStickUp);
        float dt = std::min(io.DeltaTime, 0.05f);
        if (fabsf(rx) > 0.2f) TN.tx += rx * 620 * dt / TN.zoom;
        if (fabsf(ry) > 0.2f) TN.ty += ry * 620 * dt / TN.zoom;
    }
    if (over && ImGui::IsMouseClicked(0)) TN.drag = true;
    if (TN.drag && ImGui::IsMouseDown(0) && io.MouseDragMaxDistanceSqr[0] > 36) {
        TN.tx -= io.MouseDelta.x / f.sx / TN.zoom;
        TN.ty -= io.MouseDelta.y / f.sy / TN.zoom;
        TN.vx = TN.tx;
        TN.vy = TN.ty;
    }
    bool click = over && TN.drag && ImGui::IsMouseReleased(0) && io.MouseDragMaxDistanceSqr[0] <= 36;
    if (!ImGui::IsMouseDown(0)) TN.drag = false;
    if (fresh) { tn_show_box(p, l.box[cur], true); TN.placed = true; }
    TN.tx = tn_clamp(TN.tx, l.w, p.w / 2 / TN.tzoom);
    TN.ty = tn_clamp(TN.ty, l.h, p.h / 2 / TN.tzoom);
    float k = fresh || gallery_on() ? 1.0f : 1.0f - expf(-std::min(io.DeltaTime, 0.1f) * 14.0f);
    TN.vx = ease_to(TN.vx, TN.tx, k);
    TN.vy = ease_to(TN.vy, TN.ty, k);
    TN.zoom = ease_to(TN.zoom, TN.tzoom, k);

    dl->PushClipRect(f.p(p.x + 2, p.y + TN_STRIP), f.p(p.x + p.w - 2, p.y + p.h - 2), true);
    long long me = tn_me();
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < l.links; i++) {
            const TbBox &a = l.box[l.link[i].from], &b = l.box[l.link[i].to];
            const TbMatch &m = d.m[a.match];
            bool own = me > 0 && m.winner && m.acct[m.winner - 1] == me;
            if (own != (pass == 1)) continue;
            tn_link(dl, f, p, a, b, own ? with_alpha(ORANGE, 0.9f) : m.winner ? IM_COL32(255, 255, 255, 120) : TN_LINE, own ? 2.0f : 1.2f);
        }
    for (int i = 0; i < l.n; i++) {
        const TbBox &b = l.box[i];
        float x = tn_px(p, b.x), y = tn_py(p, b.y), w = TB_BOX_W * TN.zoom, h = TB_BOX_H * TN.zoom;
        if (x > p.x + p.w + 10 || x + w < p.x - 10 || y > p.y + p.h + 10 || y + h < p.y - 10) continue;
        if (click && mouse_in(f, x, std::max(y, p.y + TN_STRIP), w, y + h - std::max(y, p.y + TN_STRIP))) { if (i == cur) *chosen = true; cur = i; tn_show_box(p, b, false); }
        if (i != cur) tn_match_box(dl, f, d.m[b.match], x, y, TN.zoom, false);
    }
    {
        const TbBox &b = l.box[cur];
        tn_match_box(dl, f, d.m[b.match], tn_px(p, b.x), tn_py(p, b.y), TN.zoom, true);
        TN.sel_match = d.m[b.match].id;
    }
    dl->PopClipRect();
    dl->PushClipRect(f.p(p.x + 2, p.y + 2), f.p(p.x + p.w - 2, p.y + p.h - 2), true);
    // each round's title, kept in sight at the panel's top while its matches are
    for (int i = 0; i < l.heads; i++) {
        const TbHead &hd = l.head[i];
        const TbMatch &m = d.m[hd.match];
        float x = tn_px(p, hd.x), w = TB_BOX_W * TN.zoom, y = tn_py(p, hd.y0 + TB_HEAD_H) - 14 - 6 * TN.zoom, end = tn_py(p, hd.y1) - 14;
        if (x > p.x + p.w || x + w < p.x || end < p.y + 2) continue;
        y = std::min(end, std::max(p.y + 4, y));
        std::string s = tn_upper(m.label[0] ? m.label : "Match");
        if (m.best_of > 0 && w > 90) s += "  -  BO" + std::to_string(m.best_of);
        ImU32 bg = hd.side == TB_L ? IM_COL32(34, 30, 44, 245) : hd.side == TB_F ? IM_COL32(96, 64, 6, 245) : IM_COL32(92, 12, 24, 245);
        rect(dl, f, x, y, w, 14, bg, 3);
        tn_text(dl, f, g_title, 9.5f, 6, x + w / 2, y + 1.5f, w - 8, WHITE, s, CENTER, 0.5f);
    }
    dl->PopClipRect();
}

// ---- the players ----

struct TnRow { int p, w, l, gw, gl; };

std::vector<TnRow> tn_rows(const TbDoc &d)
{
    std::vector<TnRow> r;
    for (int i = 0; i < d.players; i++) {
        TnRow e = { i, 0, 0, 0, 0 };
        tb_record(&d, d.p[i].account, &e.w, &e.l, &e.gw, &e.gl);
        r.push_back(e);
    }
    bool rr = d.tourneys && d.t[0].format == TB_ROUNDROBIN && d.matches;
    std::stable_sort(r.begin(), r.end(), [&](const TnRow &a, const TnRow &b) {
        int pa = d.p[a.p].place ? d.p[a.p].place : 9999, pb = d.p[b.p].place ? d.p[b.p].place : 9999;
        if (pa != pb) return pa < pb;
        if (rr && a.w != b.w) return a.w > b.w;
        if (rr && a.gw - a.gl != b.gw - b.gl) return a.gw - a.gl > b.gw - b.gl;
        return false;
    });
    return r;
}

void draw_tn_players(ImDrawList *dl, const Frame &f, const Pad &pad, const TnPanel &p)
{
    const TbDoc &d = *TN.doc;
    glass(dl, f, p.x, p.y, p.w, p.h, 10, IM_COL32(8, 8, 11, 255), 0.6f);
    std::vector<TnRow> r = tn_rows(d);
    int n = (int)r.size();
    if (!n) { text(dl, f, g_hand, 16, 320, p.y + 110, ORANGE, "Nobody has signed up yet.", CENTER, 0.8f); return; }
    const float rh = 21;
    const int rows = (int)((p.h - 30) / rh);
    float wheel = mouse_in(f, p.x, p.y, p.w, p.h) ? ImGui::GetIO().MouseWheel : 0;
    TN.rows_top += (pad.down ? 1 : 0) - (pad.up ? 1 : 0) + (wheel < 0 ? 3 : wheel > 0 ? -3 : 0);
    if (pad.right) TN.rows_top += rows;
    if (pad.left) TN.rows_top -= rows;
    TN.rows_top = std::max(0, std::min(std::max(0, n - rows), TN.rows_top));
    bool started = d.matches > 0, placed = d.t[0].status == TB_FINISHED || d.t[0].format == TB_ROUNDROBIN;
    const float x = p.x + 14, xr = p.x + p.w - 16;
    text(dl, f, g_title, 9, x + 4, p.y + 8, GREY, placed && started ? "PLACE" : "SEED", LEFT, 0.5f);
    text(dl, f, g_title, 9, x + 50, p.y + 8, GREY, "PLAYER", LEFT, 0.5f);
    if (started) {
        text(dl, f, g_title, 9, xr - 170, p.y + 8, GREY, "MATCHES", CENTER, 0.5f);
        text(dl, f, g_title, 9, xr - 104, p.y + 8, GREY, "GAMES", CENTER, 0.5f);
    }
    for (int i = TN.rows_top; i < std::min(n, TN.rows_top + rows); i++) {
        const TbPlayer &e = d.p[r[i].p];
        float y = p.y + 24 + (i - TN.rows_top) * rh;
        bool me = tn_me() > 0 && e.account == tn_me(), out = e.state == TB_ME_OUT || e.state == TB_ME_WAITLIST;
        rect(dl, f, x, y, p.w - 28, rh - 2, me ? IM_COL32(70, 44, 10, 220) : i & 1 ? IM_COL32(255, 255, 255, 10) : IM_COL32(0, 0, 0, 90), 4);
        int no = d.t[0].status == TB_FINISHED ? e.place : placed && started ? i + 1 : e.seed;
        std::string num = no ? std::to_string(no) : "-";
        text(dl, f, g_title, 12, x + 20, y + 2, no >= 1 && no <= 3 && placed && started ? TSET_GOLD : GREY, num.c_str(), CENTER, 0.6f);
        tn_text(dl, f, g_title, 13, 9, x + 50, y + 1.5f, p.w - 330, me ? ORANGE : out ? GREY : CREAM, tn_upper(e.name[0] ? e.name : "?"));
        if (started) {
            std::string m = std::to_string(r[i].w) + " - " + std::to_string(r[i].l), g = std::to_string(r[i].gw) + " - " + std::to_string(r[i].gl);
            text(dl, f, g_title, 12, xr - 170, y + 2, out ? GREY : WHITE, m.c_str(), CENTER, 0.6f);
            text(dl, f, g_title, 12, xr - 104, y + 2, GREY, g.c_str(), CENTER, 0.6f);
        }
        const char *st = e.state == TB_ME_PENDING ? "WAITING" : e.state == TB_ME_WAITLIST ? "WAITING LIST" : e.state == TB_ME_CHECKEDIN ? (started ? "IN" : "CHECKED IN")
                       : e.state == TB_ME_OUT ? "OUT" : e.state == TB_ME_IN || started ? "IN" : "SIGNED UP";
        if (d.t[0].status != TB_FINISHED)
            tn_text(dl, f, g_title, 10, 7, xr - 6, y + 3.5f, 64, !strcmp(st, "OUT") ? with_alpha(RED, 0.9f) : !strcmp(st, "IN") || !strcmp(st, "CHECKED IN") ? GREEN : GREY, st, RIGHT, 0.6f);
        else if (e.place == 1) text(dl, f, g_title, 10, xr - 6, y + 3.5f, TSET_GOLD, "WINNER", RIGHT, 0.6f);
    }
    tn_scroll_bar(dl, f, p.x + p.w - 9, p.y + 24, rows * rh, TN.rows_top, rows, n);
}

// ---- the rules ----

void draw_tn_rules(ImDrawList *dl, const Frame &f, const Pad &pad, const TnPanel &p)
{
    const TbDoc &d = *TN.doc;
    const TbTourney &t = d.t[0];
    glass(dl, f, p.x, p.y, p.w, p.h, 10, IM_COL32(8, 8, 11, 255), 0.6f);
    std::vector<std::pair<std::string, std::string>> facts;
    facts.push_back({ "FORMAT", tn_format_word(t.format) });
    if (d.has_info) {
        std::string len = "BEST OF " + std::to_string(std::max(1, d.set_len));
        if (d.top8_len > 0 && d.top8_len != d.set_len && t.format != TB_ROUNDROBIN) len += ", TOP 8 BEST OF " + std::to_string(d.top8_len);
        if (d.gf_len > 0 && d.gf_len != d.set_len && t.format != TB_ROUNDROBIN) len += ", FINAL BEST OF " + std::to_string(d.gf_len);
        facts.push_back({ "MATCHES", len });
        if (t.format == TB_DOUBLE) facts.push_back({ "GRAND FINAL", d.gf_reset ? "THE LOSERS' SIDE MUST WIN TWO SETS" : "ONE SET" });
        facts.push_back({ "FIGHTERS", d.stock_only ? "THE GAME'S OWN FIGHTERS ONLY" : "CREATED FIGHTERS ALLOWED" });
        if (d.region[0]) facts.push_back({ "SERVER", tn_upper(d.region) });
    }
    facts.push_back({ "START", tn_when(t.start) });
    if (d.page[0]) facts.push_back({ "ON THE WEB", d.page });
    if (d.startgg[0]) facts.push_back({ "START.GG", d.startgg });
    dl->PushClipRect(f.p(p.x + 2, p.y + 4), f.p(p.x + p.w - 2, p.y + p.h - 4), true);
    // the facts, then the host's words, in one scrolled column
    float wrap = p.w - 40, y = p.y + 12, line_h = 17;
    std::vector<float> hs;
    float total = facts.size() * line_h + 10;
    for (int i = 0; i < d.lines; i++) {
        float h = d.line[i][0] ? font_or_default(g_body)->CalcTextSizeA(12.5f * f.s(), FLT_MAX, wrap * f.sx, textfold_display(d.line[i])).y / f.sy + 3 : 8;
        hs.push_back(h);
        total += h;
    }
    int most = std::max(0, (int)ceilf((total - (p.h - 24)) / line_h));
    float wheel = mouse_in(f, p.x, p.y, p.w, p.h) ? ImGui::GetIO().MouseWheel : 0;
    TN.rows_sel += (pad.down ? 2 : 0) - (pad.up ? 2 : 0) + (wheel < 0 ? 3 : wheel > 0 ? -3 : 0);
    TN.rows_sel = std::max(0, std::min(most, TN.rows_sel));
    y -= TN.rows_sel * line_h;
    for (auto &k : facts) {
        text(dl, f, g_title, 10, p.x + 20, y + 1.5f, GREY, k.first.c_str(), LEFT, 0.6f);
        bool web = k.first == "ON THE WEB" || k.first == "START.GG";
        tn_text(dl, f, web ? g_body : g_title, 12.5f, 8, p.x + 120, y, p.w - 140, web ? ORANGE : CREAM, k.second);
        y += line_h;
    }
    y += 10;
    for (int i = 0; i < d.lines; i++) {
        if (d.line[i][0]) text(dl, f, g_body, 12.5f, p.x + 20, y, WHITE, d.line[i], LEFT, 0.7f, wrap);
        y += hs[i];
    }
    dl->PopClipRect();
    if (most) tn_scroll_bar(dl, f, p.x + p.w - 9, p.y + 10, p.h - 20, TN.rows_sel, 10, 10 + most);
}

// ---- a match's games ----

void draw_tn_detail(ImDrawList *dl, const Frame &f, const Pad &pad, ImVec2 display)
{
    const TbDoc &d = *TN.doc;
    const TbMatch *m = nullptr;
    for (int i = 0; i < d.matches; i++) if (d.m[i].id == TN.detail) m = &d.m[i];
    if (!m) { TN.detail = 0; return; }
    dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(0, 0, 0, 170));
    const float x = 110, w = 420, y = 84, h = 296, cx = x + w / 2;
    rect(dl, f, x, y, w, h, IM_COL32(12, 12, 16, 250), 12);
    glass(dl, f, x, y, w, h, 12, IM_COL32(20, 16, 12, 255), 0.5f);
    std::string head = tn_upper(m->label[0] ? m->label : "Match");
    if (m->best_of) head += "  -  BEST OF " + std::to_string(m->best_of);
    text(dl, f, g_title, 13, cx, y + 10, TSET_GOLD, head.c_str(), CENTER, 1.0f);
    bool score = m->state != TB_WAITING && m->state != TB_READY;
    for (int s = 0; s < 2; s++) {
        std::string n = m->name[s][0] ? tn_upper(m->name[s]) : "?";
        tn_text(dl, f, g_title, 17, 9, s ? cx + 38 : cx - 38, y + 34, w / 2 - 54, m->winner == s + 1 ? WHITE : m->winner ? GREY : CREAM, n, s ? LEFT : RIGHT, 1.2f);
    }
    text(dl, f, g_stencil, 24, cx, y + 28, WHITE, score ? (std::to_string(m->score[0]) + "-" + std::to_string(m->score[1])).c_str() : "VS", CENTER, 1.4f);
    std::string st = m->state == TB_CONFIRMED && m->winner ? tn_upper(m->name[m->winner - 1]) + " WON" : tn_state_word(*m);
    tn_text(dl, f, g_hand, 13, 8, cx, y + 60, w - 40, m->state == TB_LIVE ? TN_LIVE : ORANGE, st, CENTER);
    std::vector<const TbGame *> g;
    for (int i = 0; i < d.games; i++) if (d.g[i].match == m->id) g.push_back(&d.g[i]);
    const int rows = 7;
    TN.detail_top = std::max(0, std::min(std::max(0, (int)g.size() - rows), TN.detail_top + (pad.down ? 1 : 0) - (pad.up ? 1 : 0)));
    if (g.empty()) text(dl, f, g_hand, 13, cx, y + 130, with_alpha(CREAM, 0.8f), score ? "No games were noted for this match." : "It has not been played yet.", CENTER, 0.8f);
    for (int i = TN.detail_top; i < std::min((int)g.size(), TN.detail_top + rows); i++) {
        const TbGame &e = *g[i];
        float ry = y + 84 + (i - TN.detail_top) * 26;
        rect(dl, f, x + 14, ry, w - 28, 23, IM_COL32(0, 0, 0, 130), 5);
        text(dl, f, g_title, 11, x + 22, ry + 5, GREY, ("G" + std::to_string(e.no ? e.no : i + 1)).c_str(), LEFT, 0.6f);
        tn_text(dl, f, g_title, 11, 8, x + 46, ry + 5, 108, CREAM, tn_upper(e.venue ? online_venue_name(e.venue) : "?"));
        for (int s = 0; s < 2; s++) {
            std::string who = e.fighter[s] < 0 ? "?" : e.fighter[s] == NETPLAY_CREATED_FIGHTER ? "CREATED FIGHTER" : tn_upper(online_fighter_name(e.fighter[s]));
            tn_text(dl, f, g_title, 11, 7.5f, s ? x + 292 : x + 272, ry + 5, 106, e.winner == s + 1 ? TSET_GOLD : GREY, who, s ? LEFT : RIGHT);
        }
        text(dl, f, g_title, 8, x + 282, ry + 7, with_alpha(GREY, 0.8f), "V", CENTER, 0.4f);
        bool now = !e.winner && m->state == TB_LIVE && e.no == m->game;
        if (!e.winner) text(dl, f, g_title, 9, x + w - 20, ry + 6, now ? TN_LIVE : GREY, now ? "NOW" : "DRAW", RIGHT, 0.5f);
    }
    tn_scroll_bar(dl, f, x + w - 9, y + 84, rows * 26 - 3, TN.detail_top, rows, (int)g.size());
    hint(dl, f, x + 16, y + h - 24, "b", "CLOSE");
    if (pad.b || pad.a || (ImGui::IsMouseClicked(0) && !gallery_on() && !mouse_in(f, x, y, w, h))) TN.detail = 0;
}

// ---- a tournament's page ----

// What Y does here: the player's next step. 0 nothing.
enum TnStep { TNS_NONE, TNS_PLAY, TNS_CHECKIN, TNS_SIGNUP };
int tn_step(const TbTourney &t)
{
    long long own = tn_playable();
    if (own && (gallery_on() || TN.mine.tournament == t.id || (TN.doc && tb_box_of(TN.doc.get(), TN.lay.get(), own) >= 0))) return TNS_PLAY;
    if (t.status == TB_CHECKIN && t.me == TB_ME_ACCEPTED) return TNS_CHECKIN;
    if (t.signup == TB_SIGN_HERE && (t.status == TB_OPEN || t.status == TB_CHECKIN || t.status == TB_SOON) && (t.me == TB_ME_NONE || t.me == TB_ME_OUT)) return TNS_SIGNUP;
    return TNS_NONE;
}

void draw_tournament(ImDrawList *dl, const Frame &f, const Pad &pad_in, ImVec2 display)
{
    Pad pad = pad_in;
    const TbTourney *tp = tn_tourney();
    if (!tp || !TN.lay) {
        page_title(dl, f, "TOURNAMENT");
        glass(dl, f, 36, 74, 568, 100, 12);
        text(dl, f, g_hand, 18, 320, 112, ORANGE, TN.doc_stale ? "The tournament service does not answer. Trying again..." : "Loading the tournament...", CENTER, 1.0f);
        hint(dl, f, 54, 408, "b", "BACK");
        if (pad.b) S.page = TN.offers ? TOURNAMENTS : HUB;
        return;
    }
    const TbTourney &t = *tp;
    const TbDoc &d = *TN.doc;
    Pad under = pad;                    // the page below an open window takes no input
    if (TN.detail) under = Pad();
    // the header: the name, the state, and the banner at the right, below the corner notice where there is one
    page_title(dl, f, "");
    float by = std::max(20.0f, g_corner_notice_bottom + 2);
    ImVec2 ban = tn_draw_banner(dl, f, t, 404, by, 200, 94 - by, true);
    float hw = (ban.x > 0 ? 604 - ban.x - 14 : 604) - 50;
    {
        float size = 27;
        std::string name = tn_fit(f, g_stencil, size, 17, tn_upper(t.name), hw);
        text(dl, f, g_stencil, size, 50, 24 + (27 - size) * 0.6f, CREAM, name.c_str(), LEFT, 1.6f);
    }
    {
        float x = 50 + tn_pill(dl, f, 50, 55, t.status == TB_RUNNING && t.live > 0 ? std::to_string(t.live) + " LIVE" : tn_status_word(t), tn_status_colour(t), t.status == TB_RUNNING) + 10;
        std::string line = std::string(tn_format_word(t.format)) + "  -  " + tn_players_word(t);
        std::string in = tn_until(t.start);
        if (t.status == TB_FINISHED || (t.status != TB_RUNNING && in.empty())) line += "  -  " + tn_when(t.start);
        else if (t.status != TB_RUNNING) line += "  -  " + tn_when(t.start) + " (" + in + ")";
        tn_text(dl, f, g_title, 11, 7.5f, x, 57, 50 + hw - x, WHITE, line);
    }
    // the tabs
    const char *tabs[TN_TABS] = { t.format == TB_ROUNDROBIN ? "MATCHES" : "BRACKET", t.format == TB_ROUNDROBIN ? "STANDINGS" : "PLAYERS", "RULES" };
    int want = TN.tab;
    if (under.rb) want = (want + 1) % TN_TABS;
    if (under.lb) want = (want + TN_TABS - 1) % TN_TABS;
    float tx = 50;
    hint(dl, f, tx, 77, "lb", "");
    tx += 26;
    for (int i = 0; i < TN_TABS; i++) {
        float tw = text_width(f, g_title, 13, tabs[i]) + 20;
        if (!TN.detail && mouse_click(f, tx, 75, tw, 20)) want = i;
        rect(dl, f, tx, 75, tw, 20, i == TN.tab ? IM_COL32(120, 12, 26, 230) : IM_COL32(0, 0, 0, 150), 5);
        text(dl, f, g_title, 13, tx + tw / 2, 77, i == TN.tab ? WHITE : GREY, tabs[i], CENTER, 0.8f);
        tx += tw + 4;
    }
    hint(dl, f, tx + 2, 77, "rb", "");
    tx += 32;
    if (want != TN.tab) { TN.tab = want; TN.rows_sel = TN.rows_top = 0; }
    std::string my = tn_step(t) == TNS_PLAY ? tn_own_words() : tn_my_word(t);
    if (TN.doc_stale) tn_text(dl, f, g_hand, 10, 7, tx + 6, 79, 50 + hw - tx - 6, ORANGE, "No answer from the service: this is the last state.");
    else if (!my.empty()) tn_text(dl, f, g_title, 12, 7.5f, tx + 6, 78, 50 + hw - tx - 6, TSET_GOLD, my);

    float x0, x1;
    tn_edges(f, display, x0, x1);
    TnPanel wide = { x0, TN_TOP, x1 - x0, TN_BOTTOM - TN_TOP }, panel = { 36, TN_TOP, 568, TN_BOTTOM - TN_TOP };
    bool chosen = false;
    if (TN.tab == TN_BRACKET) draw_tn_bracket(dl, f, under, wide, &chosen);
    else if (TN.tab == TN_PLAYERS) draw_tn_players(dl, f, under, panel);
    else draw_tn_rules(dl, f, under, panel);

    // the chosen match in words, and what A does with it
    const TbMatch *m = nullptr;
    if (TN.tab == TN_BRACKET && TN.lay->n) {
        int b = tb_box_of(&d, TN.lay.get(), TN.sel_match);
        if (b >= 0) m = &d.m[TN.lay->box[b].match];
    }
    long long own = tn_playable();
    enum { A_NONE, A_PLAY, A_WATCH, A_GAMES } act = A_NONE;
    if (m) {
        if (own && m->id == own) act = A_PLAY;
        else if (m->state == TB_LIVE && m->room[0]) act = A_WATCH;
        else if (m->state == TB_CONFIRMED || m->state == TB_REPORTED || m->state == TB_LIVE) act = A_GAMES;
        std::string s = tn_upper(m->label[0] ? m->label : "Match") + (m->best_of ? "  -  BEST OF " + std::to_string(m->best_of) : "") + ":  ";
        auto nm = [&](int k) { return m->name[k][0] ? tn_upper(m->name[k]) : std::string("?"); };
        if (tn_if_needed(*m)) s += m->state == TB_VOID ? "NOT NEEDED" : "PLAYED IF THE LOSERS' SIDE WINS THE GRAND FINAL";
        else if (m->state == TB_CONFIRMED && m->winner)
            s += nm(m->winner - 1) + " BEAT " + nm(2 - m->winner) +
                 (m->score[0] || m->score[1] ? "  " + std::to_string(m->score[m->winner - 1]) + "-" + std::to_string(m->score[2 - m->winner]) : "");
        else {
            s += nm(0) + "  V  " + nm(1) + "  -  " + tn_state_word(*m);
            if (m->state == TB_LIVE) {
                s += "  " + std::to_string(m->score[0]) + "-" + std::to_string(m->score[1]);
                std::string where = tn_relay_name(m->relay);
                if (!where.empty()) s += "  -  " + tn_upper(where);
            }
        }
        tn_text(dl, f, g_title, 11, 7.5f, 320, 387, 560, m->state == TB_LIVE ? WHITE : CREAM, s, CENTER, 0.8f);
    } else if (TN.tab == TN_BRACKET && t.signup == TB_SIGN_STARTGG && t.me == TB_ME_NONE && d.startgg[0] && t.status != TB_RUNNING && t.status != TB_FINISHED)
        tn_text(dl, f, g_title, 12, 8, 320, 387, 560, TSET_GOLD, std::string("SIGN UP AT  ") + d.startgg, CENTER);

    int step = tn_step(t);
    bool can_leave = t.signup != TB_SIGN_STARTGG && (t.me == TB_ME_PENDING || t.me == TB_ME_ACCEPTED || t.me == TB_ME_WAITLIST || t.me == TB_ME_CHECKEDIN) &&
                     t.status != TB_RUNNING && t.status != TB_FINISHED;
    float hx = 54;
    const float hy = 406;
    auto click_hint = [&](const char *b, const char *word, bool &flag) {
        float w = hint(dl, f, hx, hy, b, word);
        if (!TN.detail && mouse_click(f, hx, hy - 2, w - 6, 20)) flag = true;
        hx += w;
    };
    if (act) click_hint("a", act == A_PLAY ? "PLAY MY MATCH" : act == A_WATCH ? "WATCH LIVE" : "GAMES", under.a);
    if (step && !(step == TNS_PLAY && act == A_PLAY)) click_hint("y", step == TNS_PLAY ? "PLAY MY MATCH" : step == TNS_CHECKIN ? "CHECK IN" : "SIGN UP", under.y);
    if (can_leave) click_hint("x", "WITHDRAW", under.x);
    if (TN.tab == TN_BRACKET && TN.lay->n) hx += tn_trigger_hint(dl, f, hx, hy, "ZOOM");
    click_hint("b", TN.go != TNGO_IDLE || TN.watch ? "STOP" : "BACK", under.b);

    if (TN.detail) { draw_tn_detail(dl, f, pad, display); return; }
    if ((chosen || under.a) && act == A_NONE && m) say(m->state == TB_READY ? "This match waits for its two players." : "This match has no players yet.");
    if ((under.y && step == TNS_PLAY) || ((under.a || chosen) && act == A_PLAY)) {
        // an older public build starts no matches: the server would refuse it
        int newer = gallery_on() ? 0 : updater_public_build();
        if (updater_local_build() > 0 && newer > updater_local_build()) say("Build " + std::to_string(newer) + " is out: close the game and update in the launcher to play.", 8000);
        else tn_go();
    } else if ((under.a || chosen) && act == A_WATCH) {
        tn_watch(*m, t.id);
    } else if ((under.a || chosen) && act == A_GAMES) {
        TN.detail = m->id;
        TN.detail_top = 0;
    } else if (under.y && step == TNS_CHECKIN) {
        tn_post(t.id, "checkin");
        say("Checking in...", 15000);
    } else if (under.y && step == TNS_SIGNUP) {
        tn_post(t.id, "signup");
        say("Signing up...", 15000);
    } else if (under.x && can_leave) {
        unsigned long long now = GetTickCount64();
        if (TN.withdraw_armed && now - TN.withdraw_armed < 5000) {
            TN.withdraw_armed = 0;
            tn_post(t.id, "withdraw");
            say("Withdrawing...", 15000);
        } else {
            TN.withdraw_armed = now;
            say(pad_text("Press {x} again to give up your place."), 5000);
        }
    } else if (under.b) {
        if (TN.go != TNGO_IDLE || TN.watch) {
            netservers_move_cancel();
            tn_go_stop();
            tn_watch_stop();
            say("Stopped.");
        } else S.page = TN.offers || gallery_on() ? TOURNAMENTS : HUB;
    }
}

// The control channel's state (tests): numbers only.
void tn_state(std::string &s)
{
    auto put = [&](const char *key, long long v) { s += ",\"" + std::string(key) + "\":" + std::to_string(v); };
    put("tn_offers", TN.offers); put("tn_list", TN.list ? TN.list->tourneys : 0); put("tn_open", TN.open_id);
    put("tn_matches", TN.doc ? TN.doc->matches : 0); put("tn_sel", TN.sel_match); put("tn_mine", tn_playable()); put("tn_go", TN.go);
    put("tn_status", tn_tourney() ? tn_tourney()->status : 0); put("tn_me", tn_tourney() ? tn_tourney()->me : 0);
    put("tn_stale", TN.doc_stale || TN.list_stale); put("tn_note", TN.note_show);
}

// ---- gallery samples ----

const char *const k_tn_names[] = { "RicoBrooklyn", "Mo", "Vandal_77", "DeeDee", "xX_ShadowStriker_Xx", "Big Tone", "Jules", "KingOfQueens",
                                   "Snapback \xF0\x9F\x94\xA5", "Ren\xC3\xA9", "The Magnificent Mr. Knockout", "Lex", "Carver", "Ghost Dog", "nightshift", "Bam",
                                   "Tariq", "OneTwoPunch", "Suplex City Mayor", "Zee", "Harlem Heat", "Ox", "Mercury", "Silent Joe",
                                   "1...2...FIVE!", "MIDNIGHTBOULEVARDFIGHTER77 \xF0\x9F\x87\xA8\xF0\x9F\x87\xA6\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7", "Papi", "Twin", "Moss", "Ironjaw", "Cass", "Last Call" };

// A bracket of n players with `done` matches decided and `live` running, as the service would send it.
std::string tn_sample_text(int n, int format, int done, int live, const char *status, const char *me, const char *signup, const char *name,
                           bool banner, long long start_in, bool matches = true)
{
    struct M { char side; int r, p; std::string label; int a[2], win, lose, state, w, s[2]; int from[2]; bool from_loser[2]; };
    std::vector<M> ms;
    std::map<int, int> key;
    const long long now = 1798398000;       // 2026-12-27 19:00 UTC
    int size = 2;
    while (size < n) size *= 2;
    int k = 0;
    for (int v = size; v > 1; v /= 2) k++;
    auto add = [&](char side, int r, int p, const std::string &label) {
        key[side * 100000 + r * 1000 + p] = (int)ms.size();
        ms.push_back(M{ side, r, p, label, { 0, 0 }, -1, -1, 0, 0, { 0, 0 }, { -1, -1 }, { false, false } });
    };
    auto at = [&](char side, int r, int p) { auto it = key.find(side * 100000 + r * 1000 + p); return it == key.end() ? -1 : it->second; };
    char w = format == TB_DOUBLE ? 'W' : 'S';
    if (matches && format == TB_ROUNDROBIN) {
        std::vector<int> ids;
        for (int i = 1; i <= n + (n & 1); i++) ids.push_back(i <= n ? i : 0);
        int c = (int)ids.size();
        for (int r = 1; r < c; r++) {
            int p = 0;
            for (int i = 0; i < c / 2; i++)
                if (ids[i] && ids[c - 1 - i]) { add('R', r, ++p, "Round " + std::to_string(r)); ms.back().a[0] = ids[i]; ms.back().a[1] = ids[c - 1 - i]; }
            ids.insert(ids.begin() + 1, ids.back());
            ids.pop_back();
        }
    } else if (matches) {
        for (int r = 1; r <= k; r++)
            for (int p = 1; p <= size >> r; p++)
                add(w, r, p, r == k ? (w == 'W' ? "Winners final" : "Final") : r == k - 1 && w == 'W' ? "Winners semi-final" : (w == 'W' ? "Winners round " : "Round ") + std::to_string(r));
        int lr = w == 'W' ? 2 * (k - 1) : 0;
        for (int r = 1; r <= lr; r++)
            for (int p = 1; p <= size >> ((r + 1) / 2 + 1); p++) add('L', r, p, r == lr ? "Losers final" : "Losers round " + std::to_string(r));
        if (w == 'W') { add('F', 1, 1, "Grand final"); add('F', 2, 1, "Grand final reset"); }
        std::vector<int> order = { 1 };
        while ((int)order.size() < size) {
            std::vector<int> o;
            for (int s : order) { o.push_back(s); o.push_back((int)order.size() * 2 + 1 - s); }
            order = o;
        }
        for (int p = 1; p <= size / 2; p++)
            for (int s = 0; s < 2; s++) { int v = order[(p - 1) * 2 + s]; ms[at(w, 1, p)].a[s] = v <= n ? v : -1; }
        for (M &m : ms) {
            if (m.side == w) {
                m.win = at(w, m.r + 1, (m.p + 1) / 2);
                if (m.win < 0 && w == 'W') m.win = at('F', 1, 1);
                if (w == 'W') m.lose = !lr ? at('F', 1, 1) : m.r == 1 ? at('L', 1, (m.p + 1) / 2) : at('L', 2 * (m.r - 1), (size >> m.r) + 1 - m.p);
            } else if (m.side == 'L') {
                m.win = at('L', m.r + 1, m.r % 2 ? m.p : (m.p + 1) / 2);
                if (m.win < 0) m.win = at('F', 1, 1);
            } else if (m.r == 1) m.win = at('F', 2, 1);
        }
    }
    // play it: a side of -1 is nobody (a bye passes the other on)
    auto put = [&](int to, int who, int from, bool loser) {
        if (to < 0) return;
        M &t = ms[to];
        int s = t.a[0] ? 1 : 0;
        if (t.a[s]) return;
        t.a[s] = who;
        t.from[s] = from;
        t.from_loser[s] = loser;
    };
    std::vector<int> seq;
    for (const char *o = "WSLFR"; *o; o++) for (int i = 0; i < (int)ms.size(); i++) if (ms[i].side == *o) seq.push_back(i);
    std::stable_sort(seq.begin(), seq.end(), [&](int a, int b) {
        auto rank = [&](const M &m) { return m.side == 'L' ? (m.r / 2 + 1) * 4 + 1 + m.r % 2 : m.side == 'F' ? 900 + m.r : m.r * 4; };
        return rank(ms[a]) < rank(ms[b]);
    });
    static const char *const st[] = { "waiting", "ready", "live", "confirmed", "bye", "void" };
    int decided = 0, running = 0;
    for (int i : seq) {
        M &m = ms[i];
        if (m.side == 'F' && m.r == 2) { m.state = decided < done ? 5 : 0; continue; }
        if (m.a[0] == -1 || m.a[1] == -1) {
            m.state = 4;
            int who = std::max(m.a[0], m.a[1]);
            if (who == 0) continue;
            put(m.win, who, i, false);
            put(m.lose, -1, i, true);
            continue;
        }
        if (m.a[0] <= 0 || m.a[1] <= 0) continue;
        if (decided < done) {
            decided++;
            int win = ((m.a[0] < m.a[1]) != (decided % 4 == 0)) ? 0 : 1;
            m.state = 3;
            m.w = win + 1;
            m.s[win] = m.r >= k - 1 ? 3 : 2;
            m.s[1 - win] = decided % 3 == 0 ? 0 : 1;
            put(m.win, m.a[win], i, false);
            put(m.lose, m.a[1 - win], i, true);
        } else if (running < live) {
            running++;
            m.state = 2;
            m.s[running % 2] = 1;
        } else m.state = 1;
    }
    char b[600];
    std::string out = "V\t1\t" + std::to_string(now) + "\n";
    snprintf(b, sizeof(b), "T\t7\t%s\t%lld\t%d\t32\t%s\t%s\t%d\t%s\t%lld\t%s\tDex\t%s\n", status, now + start_in, n,
             format == TB_DOUBLE ? "double" : format == TB_SINGLE ? "single" : "roundrobin", me, running, signup, now + start_in - 1800, name, banner ? "0a1b2c3d4e5f" : "");
    out += b;
    out += "I\t3\t5\t5\t1\t1\tBest for both players\thttps://ffny.example/tournaments/7\t" + std::string(!strcmp(signup, "startgg") ? "https://www.start.gg/tournament/new-york-nights/details" : "") + "\n";
    static const char *const words[] = { "Check in on this page in the last 30 minutes before the start. Who has not checked in is not seeded.",
                                         "Be in the room within 5 minutes of your match getting ready: after 10 minutes the match is lost.", "",
                                         "Stages: Club Murder first, then the loser picks. You cannot pick a stage you already won on in this set.",
                                         "The winner of a game keeps the fighter for the next one.", "",
                                         "Every match is streamed or can be watched live from the bracket. Be fair, have fun." };
    for (const char *l : words) out += std::string("D\t") + l + "\n";
    const char *names[33];
    names[0] = "";
    for (int i = 1; i <= 32; i++) names[i] = k_tn_names[i - 1];
    std::map<int, int> lost;
    for (M &m : ms) if (m.state == 3) lost[m.a[2 - m.w]] += 1;
    std::vector<int> rank;
    if (!strcmp(status, "finished")) {      // the places, from the last decided match back
        for (int j = (int)seq.size() - 1; j >= 0; j--) {
            const M &m = ms[seq[j]];
            if (m.state != 3) continue;
            for (int s : { m.w - 1, 2 - m.w }) if (std::find(rank.begin(), rank.end(), m.a[s]) == rank.end()) rank.push_back(m.a[s]);
        }
    }
    for (int i = 1; i <= std::min(n, 32); i++) {
        int place = (int)(std::find(rank.begin(), rank.end(), i) - rank.begin()) + 1;
        bool out_now = format != TB_ROUNDROBIN && lost[i] >= (format == TB_DOUBLE ? 2 : 1);
        const char *state = matches ? (out_now ? "out" : "in") : i % 5 == 4 ? "pending" : i % 3 ? "checkedin" : "accepted";
        snprintf(b, sizeof(b), "P\t%d\t%d\t%s\t%d\t%s\n", i, i, state, rank.empty() || place > (int)rank.size() ? 0 : place, names[i]);
        out += b;
    }
    auto side = [&](const M &m, int s) -> std::string {
        if (m.a[s] > 0) return names[std::min(m.a[s], 32)];
        std::vector<std::string> feed;
        for (const M &x : ms) {
            if (x.win >= 0 && &ms[x.win] == &m && x.state != 4) feed.push_back("Winner of " + x.label + " #" + std::to_string(x.p));
            if (x.lose >= 0 && &ms[x.lose] == &m && x.state != 4) feed.push_back("Loser of " + x.label + " #" + std::to_string(x.p));
        }
        int idx = m.a[0] > 0 || m.a[1] > 0 ? (int)feed.size() - 1 : s;
        return idx >= 0 && idx < (int)feed.size() ? feed[idx] : "";
    };
    auto fid = [&](int i) { const auto &r = roster(); return r.empty() ? 0 : r[(i * 7 + 3) % r.size()].id; };
    static const int pool[] = { 10, 4, 13, 7, 2 };
    for (int i = 0; i < (int)ms.size(); i++) {
        const M &m = ms[i];
        bool late = m.r >= k - 1 || m.side == 'F' || (m.side == 'L' && m.r >= 2 * (k - 1) - 2);
        snprintf(b, sizeof(b), "M\t%d\t%c\t%d\t%d\t%s\t%d\t%s\t%d\t%d\t%s\t%s\t%d\t%d\t%d\t%d\t%d\t%s\t%s\t%d\n", 101 + i, m.side, m.r, m.p, m.label.c_str(),
                 late && m.side != 'R' ? 5 : 3, st[m.state], std::max(0, m.a[0]), std::max(0, m.a[1]), side(m, 0).c_str(), side(m, 1).c_str(), m.s[0], m.s[1], m.w,
                 m.win >= 0 ? 101 + m.win : 0, m.lose >= 0 ? 101 + m.lose : 0, m.state == 2 ? "eu" : "", m.state == 2 ? "K7PXQ2" : "", 1 + m.s[0] + m.s[1]);
        out += b;
        if (m.state == 3 && m.side != 'R') {
            int won[2] = { 0, 0 }, total = m.s[0] + m.s[1];
            for (int g = 0; g < total; g++) {
                int win = g == total - 1 ? m.w - 1 : won[2 - m.w] < m.s[2 - m.w] && g % 2 ? 2 - m.w : won[m.w - 1] < m.s[m.w - 1] - 1 ? m.w - 1 : 2 - m.w;
                won[win]++;
                snprintf(b, sizeof(b), "G\t%d\t%d\t%d\t%d\t%d\t%d\n", 101 + i, g + 1, pool[g % 5], fid(m.a[0] + g), fid(m.a[1]), win + 1);
                out += b;
            }
        }
    }
    return out;
}

void tn_sample(const std::string &txt)
{
    TN.doc = std::make_shared<TbDoc>();
    tb_parse(txt.data(), (int)txt.size(), TN.doc.get());
    TN.lay.reset(new TbLayout);
    tb_layout(TN.doc.get(), TN.lay.get());
    TN.clock_now = TN.doc->now;
}

// hub-tourn, hub-tourn-ready (the notice too), hub-tourn-late, hub-tourn-line, hub-tourn-line-long, tourn-list, tourn-list-banner, tourn-list-empty, tourn-list-off;
// tourn-open, tourn-startgg, tourn-checkin, tourn-checkedin (before the start); tourn-4, tourn-20, tourn-20-banner,
// tourn-20-mine (the own match is ready), tourn-20-far (zoomed out), tourn-32, tourn-64 (names repeat), tourn-single,
// tourn-robin, tourn-robin-table, tourn-done, tourn-games (a match's games), tourn-players, tourn-rules, tourn-stale.
bool tn_gallery(const std::string &p)
{
    tn_banners_update();
    bool hub = p.compare(0, 9, "hub-tourn") == 0;
    static std::string built;
    bool again = built == p;
    if (!hub && p.compare(0, 6, "tourn-") != 0) { TN.sample = false; built.clear(); return false; }
    built = p;
    if (hub || p.compare(0, 10, "tourn-list") == 0) {       // set back each frame by the pages asked before
        TS.gallery_entry = G.ranked = true;
        TS.sample_on = false;
        S.page = hub ? HUB : TOURNAMENTS;
        S.hub_sel = HUB_TSET;
    }
    if (again) return true;
    TN = TnUi();
    TN.sample = true;
    TN.offers = true;
    TN.sample_me = 6;
    TS.sample_on = false;
    const long long H = 3600;
    if (hub || p.compare(0, 10, "tourn-list") == 0) {
        // the notice: as it comes, late with the longest names, and the line that stays (with a timer, and long)
        const bool longest = p == "hub-tourn-late" || p == "hub-tourn-line-long";
        TN.sample_ready = hub && p != "hub-tourn";
        TN.sample_note = p == "hub-tourn-ready" || p == "hub-tourn-late" ? TB_NOTE_BOX : TN.sample_ready ? TB_NOTE_LINE : TB_NOTE_NONE;
        snprintf(TN.mine.opponent, sizeof(TN.mine.opponent), "%s", longest ? "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW" : "xX_ShadowStriker_Xx");
        snprintf(TN.mine.name, sizeof(TN.mine.name), "%s", longest ? "The Five Boroughs Invitational Winter Edition 2027 of New York City" : "Harlem Night Cup");
        snprintf(TN.mine.round, sizeof(TN.mine.round), "Winners round 2");
        TN.mine.noshow = longest ? 83 : p == "hub-tourn-line" ? 412 : 0;
        TN.list = std::make_shared<TbDoc>();
        long long now = 1798398000;
        auto row = [&](int id, const char *st, long long in, int acc, int max, const char *fmt, const char *me, int live, const char *su, const char *name, const char *host, const char *ban) {
            char b[400];
            snprintf(b, sizeof(b), "T\t%d\t%s\t%lld\t%d\t%d\t%s\t%s\t%d\t%s\t%lld\t%s\t%s\t%s\n", id, st, now + in, acc, max, fmt, me, live, su, now + in - 1800, name, host, ban);
            return std::string(b);
        };
        std::string txt = "V\t1\t" + std::to_string(now) + "\n";
        const char *ban = p == "tourn-list-banner" ? "0a1b2c3d4e5f" : "";
        if (p != "tourn-list-empty" && p != "tourn-list-off") {
            if (p != "tourn-list-banner" && !hub) txt += row(3, "running", -2 * H, 20, 32, "double", "checkedin", 4, "none", "New York Nights 1v1", "Dex", "");
            txt += row(7, p == "tourn-list-banner" ? "checkin" : "open", H, 23, 32, "double", "accepted", 0, "here", "Harlem Night Cup", "Dex", ban);
            txt += row(8, "soon", 6 * 24 * H, 0, 16, "single", "", 0, "startgg", "Five Boroughs Invitational Winter Edition 2027", "Yonkers", "");
            txt += row(9, "closed", 9 * 24 * H, 8, 8, "roundrobin", "waitlist", 0, "none", "Crew Captains League", "Lex", "");
            txt += row(5, "finished", -5 * 24 * H, 16, 16, "double", "out", 0, "none", "Sunday Scrap #4", "Mo", "");
            txt += row(4, "finished", -12 * 24 * H, 12, 16, "double", "", 0, "none", "Sunday Scrap #3", "Mo", "");
        }
        tb_parse(txt.data(), (int)txt.size(), TN.list.get());
        TN.clock_now = now;
        if (p == "tourn-list-off") { TN.list.reset(); TN.list_stale = true; }
        return true;
    }
    S.page = TOURNAMENT;
    TN.placed = false;
    const char *cup = "Harlem Night Cup";
    if (p == "tourn-open") tn_sample(tn_sample_text(14, TB_DOUBLE, 0, 0, "open", "", "here", cup, true, 26 * H, false));
    else if (p == "tourn-startgg") tn_sample(tn_sample_text(14, TB_DOUBLE, 0, 0, "open", "", "startgg", "Five Boroughs Invitational Winter Edition 2027", false, 26 * H, false));
    else if (p == "tourn-checkin") tn_sample(tn_sample_text(23, TB_DOUBLE, 0, 0, "checkin", "accepted", "here", cup, true, 1140, false));
    else if (p == "tourn-checkedin") { tn_sample(tn_sample_text(23, TB_DOUBLE, 0, 0, "checkin", "checkedin", "here", cup, true, 1140, false)); TN.tab = TN_PLAYERS; }
    else if (p == "tourn-4") { TN.sample_me = 2; tn_sample(tn_sample_text(4, TB_DOUBLE, 2, 1, "running", "in", "none", "Friday Four", false, -H)); }
    else if (p == "tourn-32") { TN.sample_me = 0; tn_sample(tn_sample_text(32, TB_DOUBLE, 21, 5, "running", "", "none", cup, true, -H)); }
    else if (p == "tourn-64") { TN.sample_me = 0; tn_sample(tn_sample_text(64, TB_DOUBLE, 30, 8, "running", "", "none", "Sixty-Four", false, -H)); }
    else if (p == "tourn-single") tn_sample(tn_sample_text(11, TB_SINGLE, 5, 2, "running", "in", "none", "Single Night", false, -H));
    else if (p == "tourn-robin" || p == "tourn-robin-table") {
        tn_sample(tn_sample_text(6, TB_ROUNDROBIN, 8, 2, "running", "in", "none", "Crew Captains League", false, -H));
        if (p == "tourn-robin-table") TN.tab = TN_PLAYERS;
    } else if (p == "tourn-done" || p == "tourn-done-places") {
        tn_sample(tn_sample_text(20, TB_DOUBLE, 99, 0, "finished", "out", "none", cup, true, -5 * H));
        if (p == "tourn-done-places") TN.tab = TN_PLAYERS;
    } else {
        bool banner = p != "tourn-20" && p != "tourn-stale";
        TN.sample_me = p == "tourn-20-mine" ? 14 : p == "tourn-20-far" ? 5 : 6;
        tn_sample(tn_sample_text(20, TB_DOUBLE, 17, 3, "running", "in", "none", cup, banner, -H));
        if (p == "tourn-20-far") TN.zoom = TN.tzoom = 0.5f;
        if (p == "tourn-players") TN.tab = TN_PLAYERS;
        if (p == "tourn-rules") TN.tab = TN_RULES;
        if (p == "tourn-stale") TN.doc_stale = true;
        if (p == "tourn-games") {
            for (int i = 0; i < TN.doc->matches && !TN.detail; i++) if (TN.doc->m[i].state == TB_CONFIRMED && TN.doc->m[i].score[0] + TN.doc->m[i].score[1] > 2) TN.detail = TN.doc->m[i].id;
            TN.sel_match = TN.detail;
        }
    }
    return true;
}
