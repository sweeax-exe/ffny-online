// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// The Content page's "Offline characters" tab (included by pc_launcher_content.inc), build 118: community fighters and
// skins for offline play only. Those of the signed offline list (setup/mods.py, mod-manager/offline-list.ini) can be
// downloaded one by one, never by themselves; those on this PC (content.ini origin=community: downloaded here, or kept
// when the online game stopped listing them) have a switch and Remove. Online they stay off by themselves
// (pc_content_online_set). Rows are compact: the list has well over a hundred.

static std::vector<std::string> g_offline_queue;    // picked for download, one after the other
static std::string g_offline_job;                   // the one downloading now
static std::string g_offline_said;                  // what the last download or removal said

static void offline_queue_clear() { g_offline_queue.clear(); }

// The next download when nothing runs; after the last one the files are composed once (g_content_compose_due).
static void offline_queue_tick()
{
    if (pcui::mod_busy()) return;
    if (!g_offline_job.empty()) {
        g_offline_said = pcui::mod_status();
        g_offline_job.clear();
        g_content_compose_due = ui_ticks() + 1000;
    }
    if (g_offline_queue.empty()) return;
    std::string id = g_offline_queue.front();
    g_offline_queue.erase(g_offline_queue.begin());
    const bool started = pcui::mod_start("offline-install", id);
    if (started) g_offline_job = id;
    else g_offline_said = pcui::mod_status();
    fprintf(stderr, "[CONTENT] download the offline character %s: %s\n", id.c_str(), started ? "started" : "NOT started");
}

struct OfflineRow {
    std::string id, name, find, line;
    int pack = -1;                  // its place in packs[], -1: not on this PC
};
static std::vector<OfflineRow> g_offline_rows;
static std::string g_offline_problem;

// The list and the packs on this PC as one, by name (a pack the list does not have is still shown).
static void offline_rows_read(const PcContentPack *packs, int count)
{
    g_offline_rows.clear();
    auto add = [](const std::string &id, const std::string &name, const std::string &authors, const std::string &credits,
                  const std::string &version, unsigned long long bytes, bool skin, int pack) {
        OfflineRow r;
        r.id = id;
        r.name = name.empty() ? id : name;
        r.pack = pack;
        r.line = std::string(skin ? "Skin" : "Fighter") + (authors.empty() ? "" : "  \xC2\xB7  by " + authors) +
                 "  \xC2\xB7  v" + version;
        if (bytes) {
            char size[40];
            snprintf(size, sizeof size, "  \xC2\xB7  %.1f MB", (double)bytes / 1048576.0);
            r.line += size;
        }
        if (!credits.empty()) r.line += "  \xC2\xB7  " + credits;
        r.find = r.name + " " + authors;
        for (char &c : r.find) c = (char)tolower((unsigned char)c);
        g_offline_rows.push_back(std::move(r));
    };
    for (int i = 0; i < count; i++)
        if (packs[i].local && packs[i].origin[0])
            add(packs[i].id, packs[i].name, packs[i].authors, packs[i].credits, packs[i].version, 0, packs[i].skin != 0, i);
    for (const auto &m : pcui::offline_list(g_offline_problem)) {
        bool here = false;
        for (const auto &r : g_offline_rows) here = here || r.id == m.id;
        if (!here) add(m.id, m.name, m.authors, m.credits, m.version, m.bytes, m.skin, -1);
    }
    std::stable_sort(g_offline_rows.begin(), g_offline_rows.end(), [](const OfflineRow &a, const OfflineRow &b) { return a.find < b.find; });
}

// The tab from `top` down, `height` high. toggle(pack, on) flips a pack's switch (content_dialog); "-" only composes.
template <typename Toggle>
static void offline_view(PcContentPack *packs, int count, float lx, float top, float inner, float height, float s, bool busy,
                         Toggle &toggle)
{
    static char search[64];
    static bool only_here;
    static std::string removing;        // Remove pressed once: this one asks again
    static double removing_at;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    int total = 0, off = 0;
    for (int i = 0; i < count; i++)
        if (packs[i].local && packs[i].origin[0]) total++, off += packs[i].off != 0;

    dl->AddText(ImGui::GetFont(), 13.5f * s, ImVec2(lx + 4 * s, top), col(k_gold),
                "These characters work offline only. Online they stay off by themselves.");
    // the search, "On this PC", and one press for all that are here
    float y = top + 26 * s;
    push_glass_style();
    ImGui::SetCursorScreenPos(ImVec2(lx, y));
    ImGui::SetNextItemWidth(250 * s);
    ImGui::InputTextWithHint("##offline_search", "Search name or maker", search, sizeof search);
    pop_glass_style();
    char label[64];
    snprintf(label, sizeof label, "On this PC (%d)", total);
    if (glass_button("##offline_here", label, ImVec2(lx + 262 * s, y), ImVec2(140 * s, 30 * s), s, only_here ? GLASS_RED : GLASS_PLAIN,
                     bold_font(), 13 * s))
        only_here = !only_here;
    PcContentPack none{};
    snprintf(none.id, sizeof none.id, "%s", "-");
    if (glass_button("##offline_all_on", "Turn all on", ImVec2(lx + inner - 240 * s, y), ImVec2(112 * s, 30 * s), s, GLASS_PLAIN,
                     bold_font(), 13 * s, !busy && off) || content_test_step("charson", busy)) {
        own_packs_switch(packs, count, false, true);
        toggle(none, false);
    }
    if (glass_button("##offline_all_off", "Turn all off", ImVec2(lx + inner - 120 * s, y), ImVec2(112 * s, 30 * s), s, GLASS_PLAIN,
                     bold_font(), 13 * s, !busy && off < total) || content_test_step("charsoff", busy)) {
        own_packs_switch(packs, count, true, true);
        toggle(none, false);
    }
    y += 40 * s;

    if (!removing.empty() && ImGui::GetTime() - removing_at > 5) removing.clear();
    std::string want = search;
    for (char &c : want) c = (char)tolower((unsigned char)c);
    ImGui::SetCursorScreenPos(ImVec2(lx, y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##offline_list", ImVec2(inner, top + height - y), ImGuiChildFlags_None);
    ImDrawList *ld = ImGui::GetWindowDrawList();
    float ry = ImGui::GetCursorScreenPos().y;
    const float vt = ImGui::GetWindowPos().y, vb = vt + ImGui::GetWindowHeight(), row = 46 * s;
    int shown = 0;
    for (const OfflineRow &r : g_offline_rows) {
        if ((only_here && r.pack < 0) || (!want.empty() && r.find.find(want) == std::string::npos)) continue;
        shown++;
        if (ry + row >= vt && ry <= vb) {
            PcContentPack *p = r.pack >= 0 && r.pack < count && r.id == packs[r.pack].id ? &packs[r.pack] : nullptr;
            const bool on = p && !p->off, out = on && p->composed && !p->applied && p->not_in_game[0];
            ImVec2 a(lx, ry), b(lx + inner - 14 * s, ry + row - 4 * s);
            ld->AddRectFilled(a, b, col(k_white, on ? 0.06f : 0.025f), 10 * s);
            ld->PushClipRect(a, ImVec2(b.x - 200 * s, b.y), true);
            ld->AddText(bold_font(), 15 * s, ImVec2(a.x + 18 * s, a.y + 4 * s), col(on ? k_white : ImVec4(1, 1, 1, 0.7f)), r.name.c_str());
            std::string line = out ? std::string("Not in game: ") + p->not_in_game : r.line;
            ld->AddText(ImGui::GetFont(), 12.5f * s, ImVec2(a.x + 18 * s, a.y + 23 * s),
                        col(out ? k_gold : ImVec4(0.80f, 0.80f, 0.82f, on ? 1 : 0.7f)), line.c_str());
            ld->PopClipRect();
            char id[140];
            if (p) {
                snprintf(id, sizeof id, "##offline_sw_%s", p->id);
                if (glass_button(id, on ? "On" : "Off", ImVec2(b.x - 84 * s, a.y + 6 * s), ImVec2(74 * s, 30 * s), s,
                                 on ? GLASS_RED : GLASS_PLAIN, bold_font(), 13.5f * s, !busy))
                    toggle(*p, on);
                const bool sure = removing == r.id;
                snprintf(id, sizeof id, "##offline_rm_%s", p->id);
                if (glass_button(id, sure ? "Delete it?" : "Remove", ImVec2(b.x - 186 * s, a.y + 6 * s), ImVec2(94 * s, 30 * s), s,
                                 sure ? GLASS_RED : GLASS_PLAIN, bold_font(), 13 * s, !pcui::mod_busy())) {
                    removing = sure ? "" : r.id;
                    removing_at = ImGui::GetTime();
                    if (sure && pcui::mod_start("remove", r.id)) {
                        g_offline_job = r.id;
                        fprintf(stderr, "[CONTENT] remove the offline character %s\n", p->id);
                    }
                }
            } else {
                const bool now = g_offline_job == r.id;
                const bool waits = std::find(g_offline_queue.begin(), g_offline_queue.end(), r.id) != g_offline_queue.end();
                snprintf(id, sizeof id, "##offline_get_%s", r.id.c_str());
                if (glass_button(id, now ? "Downloading" : waits ? "Waiting" : "Download", ImVec2(b.x - 130 * s, a.y + 6 * s),
                                 ImVec2(120 * s, 30 * s), s, now || waits ? GLASS_PLAIN : GLASS_RED, bold_font(), 13.5f * s, !now)) {
                    if (waits) g_offline_queue.erase(std::find(g_offline_queue.begin(), g_offline_queue.end(), r.id));
                    else g_offline_queue.push_back(r.id);
                }
            }
        }
        ry += row;
    }
    if (!shown) {
        std::string say = !want.empty() ? "No character with that name." : only_here ? "None on this PC yet."
                        : !g_offline_problem.empty() ? "The list could not be loaded: " + g_offline_problem
                                                     : "There are no offline characters to download yet.";
        ld->AddText(ImGui::GetFont(), 14 * s, ImVec2(lx + 4 * s, ry + 8 * s), col(k_white, 0.7f), say.c_str(), nullptr, inner - 20 * s);
        ry += 60 * s;
    }
    ImGui::SetCursorScreenPos(ImVec2(lx, ry));
    ImGui::Dummy(ImVec2(1, 1));
    ImGui::EndChild();
    ImGui::PopStyleColor();

    // tests: RECOMP_TEST_OFFLINE_GET=<id>,<id>: the step "get" presses their Download
    if (content_test_step("get", busy) && getenv("RECOMP_TEST_OFFLINE_GET")) {
        std::string ids = getenv("RECOMP_TEST_OFFLINE_GET"), one;
        std::istringstream in(ids);
        while (std::getline(in, one, ',')) g_offline_queue.push_back(one);
    }
}
