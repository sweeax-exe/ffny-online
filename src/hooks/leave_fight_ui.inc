// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// Leaving an online fight for the room, included by online_screen.cpp: the bar of the SELECT + START hold with what it
// does, and the notice with the time left once a player asked (netplay_leave_hud). Drawing only.

NetLeaveHud g_leave_hud;
bool g_leave_hud_up = false;

bool leave_hud_wanted()
{
    g_leave_hud_up = !gallery_on() && netplay_leave_hud(&g_leave_hud) != 0;
    return g_leave_hud_up;
}

void draw_leave_hud(ImDrawList *dl, ImVec2 display)
{
    if (!g_leave_hud_up) return;
    const NetLeaveHud &h = g_leave_hud;
    Frame f = menu_frame(display);
    char keys[64], head[96], note[128];
    snprintf(keys, sizeof(keys), "%s + %s (ESC + ENTER)", back_button_name(), start_button_name());
    int s = (h.left_ms + 999) / 1000;
    const char *set = h.ranked ? "the whole SET" : "this game";
    if (h.asked == 0) {
        if (h.ranked) {
            snprintf(head, sizeof(head), "LEAVE: YOU LOSE THE WHOLE SET");
            snprintf(note, sizeof(note), "Keep holding to give up the ranked set. Let go: nothing happens.");
        } else {
            snprintf(head, sizeof(head), "STOP THIS GAME?");
            snprintf(note, sizeof(note), "You lose it, unless %s holds too: then it does not count.", h.other);
        }
    } else if (h.asked == 1) {
        snprintf(head, sizeof(head), "YOU LOSE %s IN %d", h.ranked ? "THE SET" : "THIS GAME", s);
        if (h.hold_ms > 0) snprintf(note, sizeof(note), "Keep holding to play on.");
        else if (h.final) snprintf(note, sizeof(note), h.no_void ? "Back to the room." : "If %s holds too, it does not count.", h.other);
        else snprintf(note, sizeof(note), "Hold %s again to play on.", keys);
    } else {
        snprintf(head, sizeof(head), "%s WANTS TO STOP THIS GAME (%d)", h.other, s);
        if (h.no_void) snprintf(note, sizeof(note), "%s loses %s when the time is up.", h.other, set);
        else if (h.hold_ms > 0) snprintf(note, sizeof(note), "Keep holding: the game does not count.");
        else snprintf(note, sizeof(note), "Hold %s too: it does not count. If not, you win it.", keys);
    }
    const float w = 392, ph = h.hold_ms > 0 ? 52.0f : 43.0f, x = 320 - w / 2, y = 86;    // under the health bars
    glass(dl, f, x, y, w, ph, 8, IM_COL32(8, 8, 11, 255), 0.86f);
    rect(dl, f, x + 8, y + 8, 4, ph - 16, h.asked == 2 ? GOLD : RED, 2);
    text(dl, f, g_title, 16, 324, y + 5, h.asked == 2 ? GOLD : WHITE, head, CENTER, 1.0f, w - 36);
    text(dl, f, g_title, 11, 324, y + 25, CREAM, note, CENTER, 0.95f, w - 36);
    if (h.hold_ms > 0 && h.hold_total_ms > 0) {
        float k = std::min(1.0f, (float)h.hold_ms / (float)h.hold_total_ms);
        rect(dl, f, x + 20, y + ph - 11, w - 32, 5, IM_COL32(255, 255, 255, 45), 2);
        rect(dl, f, x + 20, y + ph - 11, (w - 32) * k, 5, h.asked == 0 ? RED : GOLD, 2);
    }
}
