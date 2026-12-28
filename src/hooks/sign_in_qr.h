// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
//
// The waiting sign-in as a QR code, for a phone: a Steam Deck in Gaming Mode has no browser to finish
// it in. Drawn by the launcher and the F1 menu (pc_ui.cpp) and by the online screens
// (online_screen.cpp). The address is the one the browser gets (account.c sign_in_thread).
#pragma once

#include "imgui.h"

#include "account.h"
#include "qr_code.h"

// The code in a white square of `side` pixels at `a`; false (nothing drawn) while no sign-in waits.
inline bool sign_in_qr(ImDrawList *dl, ImVec2 a, float side)
{
#if defined(_WIN32)
    (void)dl; (void)a; (void)side;
    return false;
#else
    static std::string shown;
    static QrCode code("");
    char url[200];
    if (!account_sign_in_url(url, sizeof(url))) return false;
    if (shown != url) { shown = url; code = QrCode(url); }
    if (!code.size) return false;
    float unit = (float)(int)(side / (code.size + 8)), pad = (float)(int)((side - unit * code.size) / 2);
    a = ImVec2((float)(int)a.x, (float)(int)a.y);
    dl->AddRectFilled(a, ImVec2(a.x + side, a.y + side), IM_COL32_WHITE, side * 0.04f);
    ImDrawListFlags flags = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (int y = 0; y < code.size; y++)
        for (int x = 0; x < code.size; x++) {
            int from = x;
            while (x < code.size && code.at(x, y)) x++;
            if (x > from) dl->AddRectFilled(ImVec2(a.x + pad + from * unit, a.y + pad + y * unit),
                                            ImVec2(a.x + pad + x * unit, a.y + pad + (y + 1) * unit), IM_COL32_BLACK);
        }
    dl->Flags = flags;
    return true;
#endif
}
