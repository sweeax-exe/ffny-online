// "Where do you want to play?": the setup's start page and the pages after it for Xbox (Dev Mode), for
// Linux / Steam Deck and for the Mac. Part of wizard.cpp (included there, inside its namespace) and only compiled with
// -DFFNY_PLATFORMS=ON (setup/CMakeLists.txt, OFF by default): without it the setup starts at "Your game".
//
// What works: the start page, and the Windows path after it. The Xbox and Linux pages are drawn, with
// sample values, and nothing is behind their buttons yet. PLATFORM_READY keeps players out of them: a platform that
// is not ready shows IN DEVELOPMENT and NEXT stays off. Set its entry to true once its path works.
// The Mac page only explains, so it always opens; whether there is a Mac setup to download comes from
// setup/platforms.json (macos-arm64: "status": "published", "page"), read by setup/CMakeLists.txt.
//
// The icons are our own line drawings: no maker's logo or mark.

constexpr bool PLATFORM_READY[P_COUNT] = {true, false, false, MAC_SETUP_PUBLISHED != 0};

struct PlatformText { const wchar_t* title; const wchar_t* setup; const wchar_t* needs; const wchar_t* notReady; const wchar_t* state; };
const PlatformText PLATFORMS[P_COUNT] = {
    {L"WINDOWS PC", L"SETUP", L"Windows 10 or 11.\nOnline and offline.", L"", L""},
    {L"XBOX (DEV MODE)", L"XBOX SETUP", L"An Xbox Series X or S.\nThis PC builds the game.",
     L"The Xbox version is still in development.", L"IN DEVELOPMENT"},
    {L"LINUX / STEAM DECK", L"LINUX SETUP", L"A Steam Deck or a Linux PC.\nIt shows up in Steam.",
     L"The Linux version is still in development.", L"IN DEVELOPMENT"},
    {L"MAC", L"MAC SETUP", L"An Apple chip, M1 or newer.\nOffline for now.", L"", L"IN TESTING"},
};

bool platformReady(int p) { return st.showAsReady || PLATFORM_READY[p]; }
bool platformOpens(int p) { return p == P_MAC || platformReady(p); }

// ---- Icons: a 120 x 90 box, `w` wide, its centre at (cx, cy) ------------------------------------
struct Icon {
    float x, y, k; D2D1_COLOR_F ink, accent; float width;
    Icon(float cx, float cy, float w, D2D1_COLOR_F ink_, D2D1_COLOR_F accent_, float stroke = 3.f)
        : x(cx - w / 2), y(cy - w * 0.375f), k(w / 120), ink(ink_), accent(accent_), width(stroke * w / 120) {}
    D2D1_POINT_2F at(float u, float v) const { return {x + u * k, y + v * k}; }
    void box(float u0, float v0, float u1, float v1, float r) const {
        cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + u0 * k, y + v0 * k, x + u1 * k, y + v1 * k), r * k, r * k), paint(ink), width);
    }
    void line(float u0, float v0, float u1, float v1) const { cv.rt->DrawLine(at(u0, v0), at(u1, v1), paint(ink), width, roundStroke()); }
    void ring(float u, float v, float r) const { cv.rt->DrawEllipse(D2D1::Ellipse(at(u, v), r * k, r * k), paint(ink), width); }
    void dot(float u, float v, float r, D2D1_COLOR_F c) const { cv.rt->FillEllipse(D2D1::Ellipse(at(u, v), r * k, r * k), paint(c)); }
    void play(float u, float v, float r) const {
        auto g = path({at(u - r * 0.75f, v - r), at(u + r, v), at(u - r * 0.75f, v + r)}, true);
        cv.rt->FillGeometry(g, paint(accent)); cv.rt->DrawGeometry(g, paint(accent), width, roundStroke()); g->Release();
    }
    void cross(float u, float v, float r) const { line(u - r, v, u + r, v); line(u, v - r, u, v + r); }
};

void pcIcon(const Icon& i) {
    i.box(14, 6, 106, 64, 6);
    i.line(60, 64, 60, 80); i.line(40, 81, 80, 81);
    i.play(60, 35, 10);
}

void consoleIcon(const Icon& i) {
    i.box(10, 4, 110, 32, 6);
    i.line(22, 18, 62, 18);
    i.dot(97, 18, 4, i.accent);
    // The pad in front of it.
    ID2D1PathGeometry* g = nullptr; ID2D1GeometrySink* sink = nullptr;
    d2d->CreatePathGeometry(&g); g->Open(&sink);
    sink->BeginFigure(i.at(42, 46), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(i.at(78, 46));
    auto curve = [&](float a, float b, float c, float d, float e, float f) { sink->AddBezier(D2D1::BezierSegment(i.at(a, b), i.at(c, d), i.at(e, f))); };
    curve(91, 46, 97, 64, 98, 75); curve(99, 87, 88, 88, 82, 78); curve(79, 73, 77, 71, 72, 71);
    sink->AddLine(i.at(48, 71));
    curve(43, 71, 41, 73, 38, 78); curve(32, 88, 21, 87, 22, 75); curve(23, 64, 29, 46, 42, 46);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED); sink->Close(); sink->Release();
    cv.rt->DrawGeometry(g, paint(i.ink), i.width, roundStroke()); g->Release();
    i.cross(44, 58, 4.5f);
    i.dot(74, 54.5f, 2.4f, i.ink); i.dot(80, 60, 2.4f, i.ink); i.dot(68, 60, 2.4f, i.ink); i.dot(74, 65.5f, 2.4f, i.ink);
}

void handheldIcon(const Icon& i) {
    i.box(2, 16, 118, 74, 17);
    i.box(31, 24, 89, 66, 3);
    i.play(60, 45, 9);
    i.ring(17, 36, 5.5f); i.ring(103, 36, 5.5f);
    i.cross(17, 56, 4.5f);
    i.dot(103, 51.5f, 2, i.ink); i.dot(107.5f, 56, 2, i.ink); i.dot(98.5f, 56, 2, i.ink); i.dot(103, 60.5f, 2, i.ink);
}

void laptopIcon(const Icon& i) {
    i.box(22, 12, 98, 64, 5);
    i.line(8, 75, 112, 75);
    i.line(50, 68, 70, 68);
    i.play(60, 37, 9);
}

void stickIcon(const Icon& i) {
    i.box(38, 24, 106, 66, 8);
    i.box(14, 32, 38, 58, 2);
    i.dot(24, 40, 2.4f, i.ink); i.dot(24, 50, 2.4f, i.ink);
    i.line(72, 36, 72, 53);                                       // an arrow down: copied onto it
    i.line(64, 46, 72, 54); i.line(80, 46, 72, 54);
}

void windowIcon(const Icon& i) {
    i.box(16, 8, 104, 78, 6);
    i.line(16, 24, 104, 24);
    i.dot(25, 16, 2.2f, i.ink); i.dot(33, 16, 2.2f, i.ink);
    i.play(60, 51, 11);
}

void discBoxIcon(const Icon& i) {
    i.ring(60, 45, 36); i.ring(60, 45, 10);
    i.dot(60, 45, 3, i.accent);
}

void platformIcon(int p, const Icon& i) { p == P_XBOX ? consoleIcon(i) : p == P_LINUX ? handheldIcon(i) : p == P_MAC ? laptopIcon(i) : pcIcon(i); }

// A small outlined pill; returns its width. x is its left edge, or its centre.
float tag(const std::wstring& label, float x, float cy, D2D1_COLOR_F c, bool centred, float size = 12.5f) {
    Style s{BODY, size, DWRITE_FONT_WEIGHT_BOLD, 0.1f};
    auto m = measure(label, s);
    float w = m.width + size * 1.9f, h = size * 2.05f;
    auto r = R(centred ? x - w / 2 : x, cy - h / 2, w, h);
    auto soft = c; soft.a = 0.12f; fillRound(r, h / 2, soft);
    soft.a = 0.55f; cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(grow(r, -0.5f), h / 2, h / 2), paint(soft), 1);
    text(label, s, r.left + size * 0.05f, cy - m.height / 2, w, c, CENTER);
    return w;
}

// ---- The start page -----------------------------------------------------------------------------
void drawPlatform() {
    background(false);
    header(-1, false);
    text(L"WHERE DO YOU WANT TO PLAY?", Style{ANTON, 46}, 40, 92, 1020, WHITE);
    text(L"Pick your device. Setup builds FFNY Online from your own copy of the game.",
         Style{BODY, 18}, 40, 160, 1020, cream(0.75f));
    const float gap = 18, cw = (W - 80 - (P_COUNT - 1) * gap) / P_COUNT, top = 208, ch = 356;
    bool allReady = true;
    for (int p = 0; p < P_COUNT; ++p) allReady = allReady && platformReady(p);
    for (int p = 0; p < P_COUNT; ++p) {
        bool ready = platformReady(p), chosen = st.platform == p, hover = hoverId == A_PLATFORM && hoverArg == p;
        auto card = R(40 + p * (cw + gap), top, cw, ch);
        float cx = (card.left + card.right) / 2;
        if (chosen) softShadow(card, 18, 30, 0, rgba(200, 16, 46, 0.55f));
        else softShadow(card, 18, 40, 14, rgba(0, 0, 0, 0.5f));
        fillRound(card, 18, rgba(18, 12, 14, 0.72f));
        if (chosen) fillRound(card, 18, rgba(200, 16, 46, 0.17f));
        else if (hover) fillRound(card, 18, rgba(255, 255, 255, 0.05f));
        cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(grow(card, -1), 17, 17),
                                    paint(chosen ? rgba(226, 34, 66) : rgba(255, 255, 255, hover ? 0.22f : 0.1f)), chosen ? 2.f : 1.f);
        // Chosen or not, top right.
        D2D1_POINT_2F mark{card.right - 28, card.top + 28};
        if (chosen) {
            cv.rt->FillEllipse(D2D1::Ellipse(mark, 13, 13), paint(RED));
            checkIcon(mark.x - 9, mark.y - 9, 18, WHITE, 3.4f);
        } else cv.rt->DrawEllipse(D2D1::Ellipse(mark, 12, 12), paint(cream(0.35f)), 1.5f);
        float shift = allReady ? 20.f : 0.f;                       // no pills: the content sits lower
        platformIcon(p, Icon(cx, card.top + 102 + shift, 132, chosen ? WHITE : cream(0.8f), rgba(232, 40, 70), 2.8f));
        text(PLATFORMS[p].title, Style{ANTON, 26, DWRITE_FONT_WEIGHT_NORMAL, 0.01f}, card.left, card.top + 178 + shift, cw, WHITE, CENTER);
        text(PLATFORMS[p].needs, Style{BODY, 15.5f, DWRITE_FONT_WEIGHT_NORMAL, 0, 1.4f}, card.left + 10, card.top + 226 + shift, cw - 20,
             cream(chosen ? 0.88f : 0.72f), CENTER);
        if (!allReady) tag(ready ? L"READY TO PLAY" : PLATFORMS[p].state, cx, card.bottom - 36, ready ? GREEN : ORANGE, true, 13);
        hits.push_back({card, A_PLATFORM, p});
        if (focused(A_PLATFORM, p)) cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(grow(card, 4), 22, 22), paint(GOLD), 1.5f);
    }
    bottomLink(L"Need help? Ask in our Discord");
    bool go = platformOpens(st.platform);
    nextButton(A_NEXT_PLATFORM, L"NEXT", go);
    if (!go) text(PLATFORMS[st.platform].notReady, Style{BODY, 15}, 420, 615, W - 40 - 420 - buttonWidth(L"NEXT") - 22, ORANGE, RIGHT);
}

// ---- Parts the Xbox and Linux pages share -------------------------------------------------------
void numberDot(float cx, float cy, int n, bool done = false) {
    cv.rt->FillEllipse(D2D1::Ellipse({cx, cy}, 15, 15), paint(done ? rgba(110, 210, 110, 0.2f) : RED));
    if (done) { checkIcon(cx - 10, cy - 10, 20, GREEN, 3); return; }
    Style s{BODY, 15, DWRITE_FONT_WEIGHT_BOLD};
    auto m = measure(std::to_wstring(n), s);
    text(std::to_wstring(n), s, cx - 15, cy - m.height / 2, 30, WHITE, CENTER);
}

void backButton(int id) { button(id, R(40, 600, buttonWidth(L"BACK"), 48), L"BACK", GHOST); }

float field(const wchar_t* label, const std::wstring& value, const wchar_t* hint, float x, float y, float w, bool active) {
    text(label, LABEL, x, y, w, cream(0.6f));
    auto r = R(x, y + 26, w, 56);
    fillRound(r, 12, rgba(0, 0, 0, 0.35f));
    cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(grow(r, -0.5f), 11.5f, 11.5f), paint(active ? rgba(255, 205, 60, 0.7f) : rgba(255, 255, 255, 0.16f)), active ? 1.5f : 1.f);
    Style s{BODY, 21, DWRITE_FONT_WEIGHT_SEMI_BOLD, 0.03f};
    auto m = measure(L"0", s);
    text(value.empty() ? hint : value, s, x + 20, y + 26 + 28 - m.height / 2, w - 40, value.empty() ? cream(0.35f) : WHITE, LEFT, true);
    return y + 26 + 56;
}

// ---- Xbox: connect the console (once) -----------------------------------------------------------
// The console's remote access (Device Portal): found on the home network or by its address, with the user name and
// password the player sets in Dev Home.
bool xboxFilled() { return !st.xboxAddress.empty() && !st.xboxUser.empty() && !st.xboxPassword.empty(); }

void drawXboxConnect() {
    background(false);
    header(0);
    glass(R(40, 104, 620, 476));
    float x = 76, w = 548, y = 132;
    y += text(L"CONNECT YOUR XBOX", H1, x, y, w, WHITE) + 5;
    y += text(L"You do this once. Setup remembers your console.", P16, x, y, w, cream(0.75f)) + 24;
    bool found = !st.xboxFound.empty() && !st.xboxTypeAddress;
    if (found) {
        text(L"FOUND ON YOUR NETWORK", LABEL, x, y, w, cream(0.6f));
        auto r = R(x, y + 26, w, 56);
        fillRound(r, 12, rgba(255, 205, 60, 0.07f));
        cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(grow(r, -0.75f), 11.25f, 11.25f), paint(rgba(255, 205, 60, 0.7f)), 1.5f);
        consoleIcon(Icon(x + 40, y + 53, 38, cream(0.9f), rgba(232, 40, 70), 5.f));
        Style name{BODY, 18, DWRITE_FONT_WEIGHT_SEMI_BOLD}, address{BODY, 15};
        text(st.xboxFound, name, x + 76, y + 54 - measure(L"X", name).height / 2, w - 240, WHITE, LEFT, true);
        auto m = measure(st.xboxAddress, address);
        text(st.xboxAddress, address, x + w - 20 - m.width, y + 54 - m.height / 2, m.width + 2, cream(0.65f));
        y += 26 + 56;
    } else y = field(L"ADDRESS", st.xboxAddress, L"192.168.1.50", x, y, w, st.xboxAddress.empty());
    y += 8;
    if (found) rich({{L"Not your console? ", cream(0.65f)}, {L"Type its address", GOLD, L_XBOX_ADDRESS - 1000}}, Style{BODY, 14}, x, y, w);
    else text(L"Dev Home shows it under Remote Access.", Style{BODY, 14}, x, y, w, cream(0.65f));
    y += 40;
    float half = (w - 16) / 2;
    field(L"USER NAME", st.xboxUser, L"From Dev Home", x, y, half, !st.xboxAddress.empty() && st.xboxUser.empty());
    float px = x + half + 16, dots = (float)std::min<size_t>(st.xboxPassword.size(), 16);
    y = field(L"PASSWORD", L"", dots > 0 ? L"" : L"From Dev Home", px, y, half, !st.xboxUser.empty() && dots == 0);
    for (float i = 0; i < dots; ++i) cv.rt->FillEllipse(D2D1::Ellipse({px + 25 + i * 14, y - 28}, 4, 4), paint(WHITE));
    y += 22;
    if (st.xboxConnected) {
        auto row = R(x, y, w, 68);
        fillRound(row, 14, rgba(110, 210, 110, 0.08f));
        cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(grow(row, -0.5f), 13.5f, 13.5f), paint(rgba(110, 210, 110, 0.35f)), 1);
        checkIcon(x + 18, y + 20, 28, GREEN, 2.6f);
        text(L"Connected", Style{BODY, 17, DWRITE_FONT_WEIGHT_SEMI_BOLD}, x + 62, y + 12, w - 80, WHITE);
        text(L"Your Xbox is in Dev Mode and has enough free space.", Style{BODY, 14}, x + 62, y + 37, w - 80, GREEN, LEFT, true);
    } else text(L"Your Xbox and this PC must be on the same home network.", Style{BODY, 15}, x, y, w, cream(0.65f));
    glass(R(692, 104, 368, 476));
    float sx = 720, sw = 312;
    consoleIcon(Icon(876, 178, 118, cream(0.85f), rgba(232, 40, 70), 2.8f));
    float sy = 244;
    sy += text(L"ON YOUR XBOX", Style{ANTON, 22}, sx, sy, sw, WHITE) + 18;
    const wchar_t* steps[] = {L"Start it in Dev Mode. Dev Home opens.", L"Open Remote Access Settings and turn remote access on.",
                              L"Set a user name and a password there. Type the same ones here."};
    Style item{BODY, 15, DWRITE_FONT_WEIGHT_NORMAL, 0, 1.4f};
    for (int i = 0; i < 3; ++i) {
        float h = measure(steps[i], item, sw - 46).height;
        numberDot(sx + 15, sy + 15, i + 1);
        text(steps[i], item, sx + 46, sy + (h < 30 ? 15 - h / 2 : -3), sw - 46, cream(0.88f));
        sy += std::max(30.f, h) + 18;
    }
    rich({{L"New to Dev Mode? ", cream(0.65f)}, {L"How to turn it on", GOLD, L_DEV_MODE - 1000}}, Style{BODY, 14}, sx, 536, sw);
    backButton(A_BACK_PLATFORM);
    nextButton(st.xboxConnected ? A_XBOX_NEXT : A_XBOX_CONNECT, st.xboxConnected ? L"NEXT" : L"CONNECT", xboxFilled());
}

// ---- Xbox: build on this PC, then send ----------------------------------------------------------
void drawXboxInstall() {
    bool sending = st.stageKey == "send";
    background(false);
    header(2);
    glass(R(40, 104, 1020, 476));
    float x = 80, w = 940, y = 136;
    wchar_t percent[16]; swprintf(percent, 16, L"%d%%", st.permille / 10);
    Style big{ANTON, 56};
    auto pm = measure(percent, big);
    text(sending ? L"SENDING IT TO YOUR XBOX" : L"BUILDING FOR YOUR XBOX", H1, x, y, w - pm.width - 20, WHITE);
    text(sending ? L"Almost there. Leave the console on until this is done."
                 : L"This takes a while the first time. You can leave it running.",
         P16, x, y + measure(L"X", H1).height + 6, w - pm.width - 20, cream(0.75f));
    text(percent, big, x + w - pm.width, y - 2, pm.width + 4, GOLD);
    // Three stations: the game file, this PC, the console.
    int active = sending ? 2 : 1;
    const wchar_t* names[] = {L"YOUR GAME", L"THIS PC", L"YOUR XBOX"};
    const wchar_t* now[] = {L"Checked", sending ? L"Build finished" : L"Building the game", sending ? L"Receiving the game" : L"Up next"};
    const float cx[] = {210, 550, 890}, cy = 314, radius = 55;
    for (int i = 0; i < 2; ++i) {
        float a = cx[i] + radius + 20, b = cx[i + 1] - radius - 20;
        bool done = i + 1 < active, live = sending ? i == 1 : i == 0;
        cv.rt->DrawLine({a, cy}, {b, cy}, paint(done ? rgba(110, 210, 110, 0.6f) : cream(0.16f)), 3, roundStroke());
        if (live) for (int d = 0; d < 6; ++d) {
            float f = fmodf(d / 6.f + 0.08f + cv.t * 0.22f, 1.f);
            auto c = GOLD; c.a = 0.25f + 0.75f * sinf(f * 3.14159f);
            cv.rt->FillEllipse(D2D1::Ellipse({a + (b - a) * f, cy}, 4.5f, 4.5f), paint(c));
        }
    }
    for (int i = 0; i < 3; ++i) {
        bool done = i < active, on = i == active;
        auto r = R(cx[i] - radius, cy - radius, radius * 2, radius * 2);
        if (on) softShadow(r, radius, 26, 0, rgba(255, 205, 60, 0.4f));
        fillRound(r, radius, on ? rgba(255, 205, 60, 0.1f) : done ? rgba(110, 210, 110, 0.09f) : rgba(255, 255, 255, 0.04f));
        cv.rt->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), paint(on ? GOLD : done ? rgba(110, 210, 110, 0.5f) : cream(0.18f)), on ? 2.f : 1.3f);
        Icon icon(cx[i], cy, 74, on ? WHITE : cream(done ? 0.85f : 0.45f), on || done ? rgba(232, 40, 70) : cream(0.45f), 3.4f);
        i == 0 ? discBoxIcon(icon) : i == 1 ? pcIcon(icon) : consoleIcon(icon);
        text(names[i], Style{ANTON, 21}, cx[i] - 150, cy + radius + 14, 300, on || done ? WHITE : cream(0.55f), CENTER);
        text(now[i], Style{BODY, 15}, cx[i] - 150, cy + radius + 46, 300, on ? GOLD : done ? GREEN : cream(0.5f), CENTER);
    }
    auto bar = R(x, 464, w, 14);
    fillRound(bar, 7, rgba(255, 255, 255, 0.08f));
    auto fill = R(x, 464, std::max(14.f, w * std::clamp(st.permille, 0, 1000) / 1000.f), 14);
    softShadow(fill, 7, 18, 0, rgba(200, 16, 46, 0.7f));
    fillRound(fill, 7, RED);
    text(st.statusText, Style{BODY, 15}, x, 494, w, cream(0.7f), LEFT, true);
    text(L"We'll show a notification when it's done.", Style{BODY, 15}, x, 526, w, cream(0.55f), LEFT, true);
    bottomLink(L"Join our Discord while you wait");
    float cw = buttonWidth(L"CANCEL");
    button(A_CANCEL, R(W - 40 - cw, 600, cw, 48), L"CANCEL", GHOST);
}

void drawXboxDone() {
    background(true);
    header(3, false);
    consoleIcon(Icon(W / 2, 148, 112, WHITE, rgba(232, 40, 70), 2.8f));
    float y = 208;
    y += text(L"\u2713 IT'S ON YOUR XBOX", Style{BODY, 15, DWRITE_FONT_WEIGHT_BOLD, 0.22f}, 0, y, W, GREEN, CENTER) + 12;
    y += text(L"READY TO FIGHT", Style{ANTON, 80, DWRITE_FONT_WEIGHT_NORMAL, 0, 1.15f}, 0, y, W, WHITE, CENTER) + 12;
    y += text(L"Start FFNY Online in Dev Home, or press the button.", Style{BODY, 17}, 0, y, W, cream(0.8f), CENTER) + 28;
    float pw = buttonWidth(L"START ON MY XBOX", 22, 50, 0.08f);
    button(A_XBOX_START, R(W / 2 - pw / 2, y, pw, 66), L"START ON MY XBOX", RED_BUTTON, 22, 0.08f);
    auto box = R(230, 544, 640, 96);
    glass(box);
    text(L"New version out?", Style{BODY, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD}, box.left + 28, box.top + 25, 400, cream(0.9f));
    text(L"Open this setup again. It sends the update with one click.", Style{BODY, 14}, box.left + 28, box.top + 51, 440, cream(0.65f));
    float cw = buttonWidth(L"CLOSE", 14);
    button(A_CLOSE, R(box.right - 28 - cw, box.top + 26, cw, 44), L"CLOSE", GHOST, 14);
}

// ---- Linux / Steam Deck, seen from a Windows PC -------------------------------------------------
void drawLinuxCopy() {
    background(false);
    header(1);
    text(L"TAKE IT TO YOUR STEAM DECK", H1, 40, 96, 1020, WHITE);
    text(L"One USB stick does it: setup puts your game file and the Linux setup on it. A Linux PC works the same way.", Style{BODY, 17},
         40, 156, 1020, cream(0.75f), LEFT, true);
    struct Card { const wchar_t* title; const wchar_t* body; };
    const Card cards[] = {
        {L"COPY", L"Plug a USB stick into this PC and copy everything onto it."},
        {L"PLUG IN", L"Put the stick in your Steam Deck. Hold the power button and pick Switch to Desktop."},
        {L"DOUBLE-CLICK", L"Open the stick and start FFNY Online Setup. The game then shows up in Steam."},
    };
    const float gap = 24, cw = (W - 80 - 2 * gap) / 3, top = 204, ch = 364;
    for (int i = 0; i < 3; ++i) {
        auto card = R(40 + i * (cw + gap), top, cw, ch);
        float x = card.left + 28, w = cw - 56, cx = (card.left + card.right) / 2;
        glass(card);
        bool done = i == 0 && st.stickCopied;
        numberDot(card.left + 36, card.top + 36, i + 1, done);
        Icon icon(cx, card.top + 88, 116, cream(0.88f), rgba(232, 40, 70), 2.8f);
        i == 0 ? stickIcon(icon) : i == 1 ? handheldIcon(icon) : windowIcon(icon);
        text(cards[i].title, Style{ANTON, 26, DWRITE_FONT_WEIGHT_NORMAL, 0.01f}, x, card.top + 150, w, WHITE);
        text(cards[i].body, Style{BODY, 16, DWRITE_FONT_WEIGHT_NORMAL, 0, 1.42f}, x, card.top + 194, w, cream(0.8f));
        if (i == 0) {
            auto row = R(x, card.bottom - 28 - 58, w, 58);
            fillRound(row, 12, done ? rgba(110, 210, 110, 0.1f) : rgba(255, 255, 255, 0.07f));
            if (done) checkIcon(x + 14, row.top + 18, 22, GREEN, 3);
            float tx = done ? x + 46 : x + 16, bw = buttonWidth(L"CHANGE", 13, 14);
            text(done ? L"Everything is on it" : L"USB stick (E:)", Style{BODY, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD}, tx, row.top + 10, w - 32 - bw, WHITE, LEFT, true);
            text(done ? L"You can take it out now" : L"58 GB free", Style{BODY, 13}, tx, row.top + 32, w - 32, done ? GREEN : cream(0.65f), LEFT, true);
            if (!done) button(A_STICK_CHANGE, R(row.right - 10 - bw, row.top + 11, bw, 36), L"CHANGE", GHOST, 13);
        }
    }
    backButton(A_BACK_PLATFORM);
    nextButton(st.stickCopied ? A_CLOSE : A_STICK_COPY, st.stickCopied ? L"DONE" : L"COPY TO USB STICK", true);
}

// ---- Mac, seen from a Windows PC ----------------------------------------------------------------
// The Mac version is built on the Mac, by the Mac setup (setup/macos): this page says what to take there and where to
// get it. While there is none to download it says that, and links to nothing but our Discord.
const Verdict* copyForMac() {
    for (const auto& f : st.found) if (f.ok) return &f;
    return nullptr;
}

// White, with the quiet zone a phone's camera needs.
void qrCode(const std::string& address, float cx, float cy, float side) {
    static const QrCode code(address);
    if (!code.size) return;
    // Whole screen pixels per module, so that every module is equally wide at 125 and 150 % too.
    float dx, dy; cv.rt->GetDpi(&dx, &dy);
    float pixel = 96 / dx, module = std::max(1.f, floorf(side / (code.size + 8) / pixel)) * pixel;
    float full = module * (code.size + 8), x = roundf((cx - full / 2) / pixel) * pixel, y = roundf((cy - full / 2) / pixel) * pixel;
    fillRound(R(x, y, full, full), 6, rgba(255, 255, 255));
    auto mode = cv.rt->GetAntialiasMode();
    cv.rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    for (int v = 0; v < code.size; ++v) for (int u = 0; u < code.size; ++u)
        if (code.at(u, v)) cv.rt->FillRectangle(R(x + (u + 4) * module, y + (v + 4) * module, module, module), paint(rgba(0, 0, 0)));
    cv.rt->SetAntialiasMode(mode);
}

// "https://defjam.online/" as a person types it.
std::wstring macAddress() {
    auto a = utf8(MAC_SETUP_PAGE);
    if (auto scheme = a.find(L"://"); scheme != std::wstring::npos) a.erase(0, scheme + 3);
    while (!a.empty() && a.back() == L'/') a.pop_back();
    return a;
}

void drawMac() {
    bool out = platformReady(P_MAC);
    auto copy = copyForMac();
    background(false);
    header(0, false);
    text(L"PLAY ON YOUR MAC", H1, 40, 96, 1020, WHITE);
    text(L"The Mac has its own setup, and the game is built on the Mac. You can play offline. Online play on Mac is coming later.",
         Style{BODY, 17}, 40, 156, 1020, cream(0.75f), LEFT, true);
    struct Card { const wchar_t* title; const wchar_t* body; };
    const Card cards[] = {
        {L"TAKE YOUR GAME ALONG", L"Copy your own game file onto a USB stick or drive. It is about 7 GB, so the stick must be formatted as exFAT."},
        {L"GET THE MAC SETUP", out ? L"Open this address on your Mac and download the Mac setup, or scan the code."
                                   : L"You need a Mac with an Apple chip, M1 or newer. Macs with an Intel chip can't run it."},
        {L"OPEN IT ON THE MAC", L"macOS stops it the first time. Open System Settings, then Privacy & Security, and choose Open Anyway."},
    };
    const float gap = 24, cw = (W - 80 - 2 * gap) / 3, top = 204, ch = 364;
    Style strong{BODY, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD}, fine{BODY, 13};
    for (int i = 0; i < 3; ++i) {
        auto card = R(40 + i * (cw + gap), top, cw, ch);
        float x = card.left + 28, w = cw - 56, cx = (card.left + card.right) / 2;
        glass(card);
        numberDot(card.left + 36, card.top + 36, i + 1);
        Icon icon(cx, card.top + 88, 116, cream(0.88f), rgba(232, 40, 70), 2.8f);
        if (i == 1 && out) qrCode(MAC_SETUP_PAGE, cx, card.top + 82, 134);
        else i == 0 ? stickIcon(icon) : i == 1 ? laptopIcon(icon) : windowIcon(icon);
        text(cards[i].title, Style{ANTON, 26, DWRITE_FONT_WEIGHT_NORMAL, 0.01f}, x, card.top + 158, w, WHITE);
        text(cards[i].body, Style{BODY, 15.5f, DWRITE_FONT_WEIGHT_NORMAL, 0, 1.4f}, x, card.top + 200, w, cream(0.8f));
        auto row = R(x, card.bottom - 24 - 58, w, 58);
        fillRound(row, 12, i == 1 && !out ? rgba(255, 168, 26, 0.1f) : rgba(255, 255, 255, 0.07f));
        const wchar_t *first, *second;
        std::wstring address = macAddress();
        if (i == 0) {
            first = copy ? L"Your copy is on this PC" : L"Use your own copy";
            second = copy ? L"USA Xbox version, checked" : L"The USA Xbox version";
        } else if (i == 1) {
            first = out ? address.c_str() : L"Not out yet";
            second = out ? L"M1 or newer, macOS 11 or later" : L"We are testing the Mac setup";
        } else {
            first = L"Setup does the rest";
            second = L"It installs what is missing for you";
        }
        float bw = i == 0 && copy ? buttonWidth(L"SHOW", 13, 14) + 10 : 0;
        text(first, strong, x + 16, row.top + 9, w - 24 - bw, i == 1 ? out ? GOLD : ORANGE : WHITE, LEFT, true);
        text(second, fine, x + 16, row.top + 32, w - 24 - bw, cream(0.7f), LEFT, true);
        if (bw > 0) button(A_MAC_SHOW, R(row.right - bw, row.top + 11, bw - 10, 36), L"SHOW", GHOST, 13);
    }
    backButton(A_BACK_PLATFORM);
    float right = out ? buttonWidth(L"OPEN THE DOWNLOAD PAGE") : buttonWidth(L"FOLLOW IT ON DISCORD");
    if (!out) text(L"The Mac setup is still in testing. We announce it on Discord.", Style{BODY, 15}, 260, 615,
                   W - 40 - right - 22 - 260, ORANGE, RIGHT, true);
    nextButton(out ? A_MAC_PAGE : L_DISCORD, out ? L"OPEN THE DOWNLOAD PAGE" : L"FOLLOW IT ON DISCORD", true);
}
