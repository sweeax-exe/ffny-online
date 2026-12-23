// FFNY 8-Way: bars for fighters 5..8, drawn over the game (the game's own HUD has 4 panels: two at the top, two
// at the bottom). Included by fight_hud_ui.inc (eightway-merge.py) inside online_screen's namespace, so its
// helpers (font_or_default, g_title, CREAM, GOLD, ORANGE) are at hand. Drawing only: nothing goes to the game.
//
// One plate a fighter, in a row under the clock: "P5" and the fighter it copies, the health bar (green:
// the game panels' own value: rec +0x828 times the HUD scale 0x2C0D54, the health they show).

namespace {

struct EwHudUi {
    EwHudFighter f[4];
    int n = 0;
    bool logged = false;
} EWH;

ImU32 ew_mix(ImU32 c, float a)
{
    return (c & 0x00FFFFFFu) | ((ImU32)(std::max(0.0f, std::min(1.0f, a)) * 255.0f) << 24);
}

void ew_bar(ImDrawList *dl, float x, float y, float w, float h, float v, float under, ImU32 fill, ImU32 under_c)
{
    v = std::max(0.0f, std::min(1.0f, v));
    under = std::max(0.0f, std::min(1.0f, under));
    dl->AddRectFilled(ImVec2(x - 2, y - 2), ImVec2(x + w + 2, y + h + 2), IM_COL32(0, 0, 0, 200), 2.0f);
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(40, 36, 30, 220));
    if (under > v) dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w * under, y + h), under_c);
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w * v, y + h), fill);
    dl->AddRect(ImVec2(x - 1, y - 1), ImVec2(x + w + 1, y + h + 1), IM_COL32(210, 196, 160, 200));
}

}   // namespace

// once a frame, from fight_hud_wanted(): true while a fight with more than 4 fighters runs and its HUD is up
bool ew_hud_wanted(bool hud_up)
{
    EWH.n = hud_up ? eightway_hud_extra(EWH.f, 4) : 0;
    if (EWH.n && !EWH.logged) {
        EWH.logged = true;
        fprintf(stderr, "[8WAY] overlay bars up for %d more fighter(s)\n", EWH.n);
    }
    if (!EWH.n) EWH.logged = false;
    return EWH.n > 0;
}

void ew_hud_draw(ImDrawList *dl, ImVec2 display)
{
    if (EWH.n <= 0) return;
    float u = display.y / 480.0f;                     // the game's picture is 640 x 480
    float pw = 118 * u, gap = 10 * u, ph = 30 * u;
    float total = EWH.n * pw + (EWH.n - 1) * gap;
    float x = display.x * 0.5f - total * 0.5f, y = 70 * u;
    ImFont *font = font_or_default(g_title);
    for (int i = 0; i < EWH.n; i++, x += pw + gap) {
        const EwHudFighter &f = EWH.f[i];
        dl->AddRectFilled(ImVec2(x - 4 * u, y - 3 * u), ImVec2(x + pw + 4 * u, y + ph), IM_COL32(10, 8, 6, 150), 4 * u);
        char name[32], from[32];
        snprintf(name, sizeof name, "P%d", f.slot + 1);
        snprintf(from, sizeof from, "CPU  (P%d)", f.source + 1);
        float px = 13 * u;
        dl->AddText(font, px, ImVec2(x + 1, y + 1), IM_COL32(0, 0, 0, 230), name);
        dl->AddText(font, px, ImVec2(x, y), CREAM, name);
        float nx = font->CalcTextSizeA(px, FLT_MAX, 0, name).x + 6 * u;
        dl->AddText(font, px * 0.75f, ImVec2(x + nx, y + px * 0.25f), ew_mix(CREAM, 0.7f), from);
        // the green bar as the game's panels show it (their first value: rec +0x828 x the HUD scale, which follows
        // health with the game's delay); the orange meter is not known yet (2026-12-11), so not drawn
        ew_bar(dl, x, y + 16 * u, pw, 9 * u, f.v0, 0, IM_COL32(86, 196, 70, 255), 0);
    }
}
