// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// MY STATS, the right panel (build 123, owner 2026-12-20): the player's standing in RANKED (one row per mode, from the
// stats text's ranked_<mode>= lines) and the best climb of each tower on this PC, where the casual leaderboard was.

void draw_stats_boards(ImDrawList *dl, const Frame &f)
{
    const float x0 = 344, x1 = 592;
    char num[64];
    glass(dl, f, 330, 78, 276, 328);
    float y = 92;
    if (ranked_shown()) {
        NetModeRank ranks[NETRANK_MODES];
        read_ranks(ranks);
        text(dl, f, g_title, 20, x0, y, ORANGE, "RANKED", LEFT, 1.4f);
        y += 32;
        for (int m : netranked_shown) {
            const NetModeRank &r = ranks[m];
            bool placed = r.valid && r.placements_left <= 0;
            if (placed) emblem_small(dl, f, x0 + 13, y + 14, 30, netranked_tier_of(r.division));
            else {
                emblem_fallback(dl, f, x0 + 13, y + 14, 12, 0, 0.25f);
                text(dl, f, g_stencil, 14, x0 + 13, y + 6, with_alpha(CREAM, 0.9f), "?", CENTER, 0.8f);
            }
            text(dl, f, g_title, 15, x0 + 36, y, WHITE, netranked_mode_title(m), LEFT, 1.1f);
            if (placed) snprintf(num, sizeof(num), "%s", upper(r.label).c_str());
            else if (r.valid) snprintf(num, sizeof(num), "%d PLACEMENT SETS LEFT", r.placements_left);
            else snprintf(num, sizeof(num), "NOT PLAYED THIS SEASON");
            text(dl, f, g_title, 11, x0 + 36, y + 18, placed ? CREAM : GREY, num, LEFT, 0.8f, 140);
            y += 42;
            if (!r.valid) continue;
            if (placed && r.place > 0) {
                snprintf(num, sizeof(num), "#%d", r.place);
                text(dl, f, g_title, 16, x1, y - 1, r.place <= 3 ? IM_COL32(255, 205, 60, 255) : CREAM, num, RIGHT, 1.2f);
            }
            snprintf(num, sizeof(num), "%d W  %d L", r.set_wins, r.set_losses);
            text(dl, f, g_title, 11, x1, y + 18, GREY, num, RIGHT, 0.8f);
        }
        y += 6;
        dl->AddLine(f.p(x0, y - 6), f.p(x1, y - 6), IM_COL32(255, 255, 255, 30), 1.0f);
    }
    text(dl, f, g_title, 20, x0, y, ORANGE, "TOWERS", LEFT, 1.4f);
    y += 32;
    // The Weekly is another tower each week: its board is on the TOWERS page
    static const int order[] = { TOWER_UPTOWN, TOWER_TEAM, TOWER_FIVE_BOROUGHS, TOWER_TEAM_COMMUNITY };
    for (int t : order) {
        if (TOWER_IS_COMMUNITY(t) && tw_locked(t)) continue;
        if (y > 384) break;
        int floors = std::max(1, tw_floors(t)), best = std::min(floors, std::max(0, gallery_on() && t > 3 ? 0 : tw_best(t)));
        text(dl, f, g_title, 13, x0, y, WHITE, towers_name(t), LEFT, 1.0f, 170);
        if (best >= floors) snprintf(num, sizeof(num), "CLEARED");
        else if (best) snprintf(num, sizeof(num), "BEST %d OF %d", best, floors);
        else snprintf(num, sizeof(num), "NOT CLIMBED YET");
        text(dl, f, g_title, 12, x1, y + 1, best >= floors ? IM_COL32(255, 205, 60, 255) : best ? CREAM : GREY, num, RIGHT, 0.9f);
        rect(dl, f, x0, y + 19, x1 - x0, 4, IM_COL32(255, 255, 255, 28), 2);
        if (best) rect(dl, f, x0, y + 19, (x1 - x0) * best / floors, 4, ORANGE, 2);
        y += 28;
    }
}
