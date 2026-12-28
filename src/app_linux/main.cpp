// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
//
// FFNY Online for Linux and the Steam Deck: one AppImage. Opened for the first time it asks for the
// player's copy of the game (and offers the ones it finds), builds the game and adds it to Steam;
// opened again it plays, repairs or removes it; the game's updater runs it with --background-update,
// without this window. The launcher with the account and the settings is the game's own, as on Windows.
//
// Arguments: --manage (the menu entry's "Repair or remove"), --background-update --status-file <file>,
// --payload <folder> (development).
// Tests: FFNY_SETUP_SCRIPT, steps separated by ';', one after the other: "wait:<control>" until it can
// be chosen, "click:<control>", "shot:<file.bmp>", "sleep:<ms>", "key:<up|down|left|right|enter|back>",
// "drop:<file>", "quit". FFNY_SETUP_SIZE=1280x800 is the window's size.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>

#include "imgui.h"
#include "imgui_impl_sdlrenderer3.h"

#include "setup.h"
#include "ui.h"

namespace fs = std::filesystem;
using namespace ui;

namespace
{

const char *k_discord = "https://discord.gg/zCZKVDnKaP";

enum Page { YOUR_GAME, WORKING, DONE, PROBLEM, HOME, REMOVE, REMOVED, BROWSE, BROKEN };

struct State
{
    Page page = YOUR_GAME, back = YOUR_GAME;
    std::string broken;                         // BROKEN: why the setup cannot run at all
    // Your game
    bool searching = true, identifying = false, options = false, planning = true, want_steam = true, want_hd = false,
         want_desktop = true;
    std::vector<Json> found;                    // the copies the search found, the right ones first
    Json game;                                  // the chosen one, as the engine judged it
    Json place;                                 // where it goes (engine plan_folder)
    int place_asked = 0;
    // Working, done, problem
    bool update = false, details = false, sure_stop = false, notified = false;
    std::string steam_note;
    bool steam_failed = false;
    // Home, remove
    setup::Install install;
    bool remove_data = false;
    std::string notice;
    // The setup's own file browser, for a desktop without one
    fs::path folder;
    bool want_folder = false, for_place = false;
    std::vector<std::pair<std::string, bool>> entries;     // name, folder
    float offset = 0;
    bool quit = false;
} st;

SDL_Window *g_window;

std::string gigabytes(double bytes)
{
    char out[32];
    double gb = bytes / (1024.0 * 1024 * 1024);
    snprintf(out, sizeof out, gb >= 10 ? "%.0f GB" : "%.1f GB", gb);
    return out;
}

// ---- what the pages do --------------------------------------------------------------------------

void plan_place(const std::string &folder)
{
    st.planning = true;
    int mine = ++st.place_asked;
    std::string dump = st.game["ok"].yes ? st.game["path"].text : "";
    setup::plan(folder, dump, st.want_hd, [mine](const Json &answer) {
        if (mine != st.place_asked) return;
        st.planning = false;
        st.place = answer;
    });
}

void judge(const std::string &path)
{
    if (path.empty()) return;
    st.page = YOUR_GAME;
    st.identifying = true;
    st.game = Json();
    setup::identify(path, [](const Json &answer) {
        st.identifying = false;
        st.game = answer;
        plan_place(st.place["folder"].text);
    });
}

void search()
{
    st.searching = true;
    setup::find_games([](const Json &answer) {
        st.searching = false;
        st.found.clear();
        for (const Json &g : answer["games"].items) if (g["ok"].yes) st.found.push_back(g);
        if (!st.game.ok() && !st.identifying && !st.found.empty()) {
            st.game = st.found[0];
            plan_place(st.place["folder"].text);
        }
    });
}

void work(const setup::Request &request)
{
    st.update = request.operation != "install";
    st.sure_stop = st.details = st.notified = st.steam_failed = false;
    st.steam_note.clear();
    st.page = setup::begin(request) ? WORKING : PROBLEM;
}

void install()
{
    setup::Request r;
    r.dump = st.game["path"].text;
    r.app = st.place["install_dir"].text;
    r.data = st.place["data_dir"].text;
    r.hd = st.want_hd;
    r.desktop = st.want_desktop;
    work(r);
}

void again(const std::string &operation)            // repair or update what is installed
{
    setup::Request r;
    r.operation = operation;
    r.app = st.install.app;
    r.data = st.install.data;
    work(r);
}

void steam_said()
{
    if (setup::steam.added) st.steam_note = "It's in your Steam library, with its artwork.";
    else { st.steam_note = setup::steam.message; st.steam_failed = true; }
}

// Added by itself after an installation, unless that would end something: a game running in Steam, or
// Steam's Gaming Mode, which this program may be running in.
void add_to_steam(bool asked_for)
{
    if (setup::steam.added) { steam_said(); return; }
    if (!setup::steam.installed) return;
    if (setup::steam.playing || (setup::steam.from_steam && !asked_for)) {
        st.steam_failed = true;
        st.steam_note = "Steam is busy with a game. Close it, then add FFNY Online to Steam.";
        return;
    }
    st.steam_failed = false;
    st.steam_note = setup::steam.running ? "Adding it to Steam. Steam closes and opens again..." : "Adding it to Steam...";
    setup::steam_ask("add", st.install, true, steam_said);
}

void play()
{
    std::string error = setup::play(st.install);
    st.notice = error;
    if (st.page == DONE) st.page = HOME;
}

void finished()
{
    SDL_FlashWindow(g_window, SDL_FLASH_UNTIL_FOCUSED);
    st.install = setup::installed();
    if (setup::run.exit_code != 0) { st.page = PROBLEM; return; }
    st.page = DONE;
    setup::steam_ask("status", st.install, false, [] {
        if (st.want_steam || st.update) add_to_steam(false);
    });
}

// ---- choosing a file or a folder ------------------------------------------------------------------

std::mutex g_pick_lock;
std::string g_picked;
bool g_pick_failed = false;

void SDLCALL picked(void *, const char *const *files, int)
{
    std::lock_guard<std::mutex> hold(g_pick_lock);
    if (!files) g_pick_failed = true;               // this desktop has no file dialog to offer
    else if (files[0]) g_picked = files[0];
}

void list_folder(const fs::path &folder)
{
    st.folder = folder;
    st.entries.clear();
    st.offset = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().string();
        std::error_code one;
        if (name.empty() || name[0] == '.') continue;
        bool is_folder = it->is_directory(one);
        std::string end4 = name.size() > 4 ? name.substr(name.size() - 4) : "";
        for (char &c : end4) c = (char)tolower((unsigned char)c);
        if (is_folder || (!st.want_folder && end4 == ".iso") || (!st.want_folder && end4 == "xiso")) st.entries.push_back({name, is_folder});
    }
    std::sort(st.entries.begin(), st.entries.end(), [](const auto &a, const auto &b) {
        return a.second != b.second ? a.second : SDL_strcasecmp(a.first.c_str(), b.first.c_str()) < 0;
    });
}

void pick(bool folder, bool for_place)
{
    st.want_folder = folder;
    st.for_place = for_place;
    std::string start = for_place ? "" : (app::os::user_base() / "Downloads").string();
    static const SDL_DialogFileFilter images[] = {{"Disc image", "iso;xiso;ISO"}, {"All files", "*"}};
    if (getenv("FFNY_SETUP_OWN_BROWSER")) { std::lock_guard<std::mutex> hold(g_pick_lock); g_pick_failed = true; return; }
    if (folder) SDL_ShowOpenFolderDialog(picked, nullptr, g_window, start.empty() ? nullptr : start.c_str(), false);
    else SDL_ShowOpenFileDialog(picked, nullptr, g_window, images, 2, start.empty() ? nullptr : start.c_str(), false);
}

void take(const std::string &path)
{
    if (st.for_place) { st.page = YOUR_GAME; plan_place(path); }
    else judge(path);
}

void poll_pick()
{
    std::string path;
    bool failed;
    {
        std::lock_guard<std::mutex> hold(g_pick_lock);
        path.swap(g_picked);
        failed = g_pick_failed;
        g_pick_failed = false;
    }
    if (!path.empty()) take(path);
    if (failed) {
        fprintf(stderr, "[SETUP] no file dialog here (%s); using the setup's own\n", SDL_GetError());
        st.page = BROWSE;
        std::error_code ec;
        fs::path home = app::os::user_base(), downloads = home / "Downloads";
        list_folder(!st.for_place && fs::is_directory(downloads, ec) ? downloads : home);
    }
}

// ---- pages ----------------------------------------------------------------------------------------

// 4 min 20 s on 4 cores of a fast PC; a Steam Deck's cores are about 2.5 times slower
// (docs/research/linux-online-port.md section 16). "About" until one has been timed.
const char *BUILD_TIME = "Once, about 15 minutes on a Steam Deck, less on a fast PC.";

const Style TITLE{ANTON, 26}, FINE{BODY, 14.5f, 0, 1.35f}, STRONG{BOLD, 17};

void bottom_link(const char *label) { link("discord", label, 40, 616); }

void card(Box r, Colour c, float fill_alpha, float line_alpha)
{
    fill(r, 16, c.alpha(fill_alpha));
    outline(r, 16, c.alpha(line_alpha), 1);
}

// The chosen copy, the search, or what to do: the left half of the first page.
void your_game()
{
    glass({40, 104, 620, 476});
    float x = 76, w = 548, y = 130;
    y += text("YOUR GAME", H1, x, y, w, WHITE) + 2;
    y += text("FFNY Online is built from your own copy of Def Jam: Fight for NY for the Xbox (USA).", P16, x, y, w, cream(0.75f)) + 20;
    bool waiting = st.identifying || (st.searching && !st.game.ok());
    if (waiting) {
        Box r{x, y, w, 132};
        card(r, GOLD, 0.05f, 0.3f);
        disc(x + 60, y + 66, 32, GOLD.alpha(0.12f));
        spinner(x + 60, y + 66, 15, GOLD);
        text(st.identifying ? "CHECKING YOUR GAME" : "LOOKING FOR YOUR GAME", TITLE, x + 116, y + 34, w - 140, WHITE);
        text(st.identifying ? "This takes a few seconds." : "In your Downloads, on SD cards and USB sticks.", P16, x + 116, y + 70, w - 140, GOLD);
        y += 132 + 20;
    } else if (st.game["ok"].yes) {
        Box r{x, y, w, 132};
        card(r, GREEN, 0.08f, 0.35f);
        disc(x + 60, y + 66, 32, GREEN.alpha(0.16f));
        ui::check(x + 43, y + 49, 34, GREEN, 2.6f);
        fs::path chosen = st.game["chosen"].text;
        text("DEF JAM: FIGHT FOR NY", TITLE, x + 116, y + 18, w - 140, WHITE, LEFT, true);
        text(st.game["message"].text, {BOLD, 16}, x + 116, y + 55, w - 140, GREEN, LEFT, true);
        text(chosen.filename().string(), {BODY, 15}, x + 116, y + 79, w - 140, cream(0.85f), LEFT, true);
        text("in " + setup::friendly(chosen.parent_path()), {BODY, 14}, x + 116, y + 99, w - 140, cream(0.55f), LEFT, true);
        y += 132 + 18;
        y += text("The file is only read, never changed. Setup needs it once.", FINE, x, y, w, cream(0.6f)) + 14;
    } else if (st.game.ok()) {
        const std::string head = st.game["headline"].text, message = st.game["message"].text + " " + st.game["advice"].text;
        float h = std::max(116.f, 26 + measure(head, TITLE, w - 140).h + 6 + measure(message, FINE, w - 140).h + 22);
        card({x, y, w, h}, ORANGE, 0.08f, 0.4f);
        disc(x + 60, y + 58, 32, ORANGE.alpha(0.16f));
        warning(x + 43, y + 41, 34, ORANGE);
        float ty = y + 22;
        ty += text(head, TITLE, x + 116, ty, w - 140, WHITE) + 6;
        text(message, FINE, x + 116, ty, w - 140, cream(0.85f));
        y += h + 20;
    } else {
        Box r{x, y, w, 132};
        card(r, rgba(255, 255, 255), 0.045f, 0.12f);
        disc_icon(x + 38, y + 44, 44, cream(0.8f));
        text("WHERE IS YOUR GAME?", TITLE, x + 116, y + 24, w - 140, WHITE);
        text("Choose the disc image (.iso). You can also drop the file onto this window.", FINE, x + 116, y + 62, w - 140, cream(0.8f));
        y += 132 + 20;
    }
    bool have = st.game["ok"].yes;
    const char *label = have || st.game.ok() ? "CHOOSE ANOTHER FILE" : "CHOOSE THE FILE";
    float bw = button_width(label, 14, 22);
    button("file", {x, 516, bw, 44}, label, st.identifying ? OFF : have || waiting ? GHOST : RED_BUTTON, 14);
    link("folder", "It's a folder, not a file", x + bw + 22, 529);
}

// Where it goes and what setup does by itself: the right half. "Change" opens the choices.
void the_rest()
{
    glass({692, 104, 368, 476});
    float x = 720, w = 312, y = 132;
    if (!st.options) {
        y += text("SETUP DOES THE REST", {ANTON, 22}, x, y, w, WHITE) + 16;
        struct Line { std::string head, body; bool ok; };
        std::vector<Line> lines;
        const Json &p = st.place;
        bool good = p["ok"].yes || !p.ok();
        std::string where = p.ok() ? p["shown"].text : "...";
        lines.push_back({"Builds the game", BUILD_TIME, true});
        lines.push_back({"Puts it in " + where, p.ok() && p["needed"].number > 0 ? gigabytes(p["needed"].number) + " to build, " + gigabytes(p["kept"].number) + " after. " + gigabytes(p["free"].number) + " free." : " ", good});
        if (st.want_steam && setup::steam.installed)
            lines.push_back({"Adds it to Steam", setup::steam.running ? "With artwork. Steam closes and opens again once." : "With artwork.", true});
        if (st.want_hd) lines.push_back({"Makes HD textures", "Adds some time and about 6 GB.", true});
        for (const Line &l : lines) {
            if (l.ok) ui::check(x - 3, y - 1, 22, GREEN);
            else warning(x - 1, y, 20, ORANGE);
            y += text(l.head, STRONG, x + 28, y, w - 28, WHITE) + 2;
            y += text(l.body, FINE, x + 28, y, w - 28, l.ok ? cream(0.6f) : ORANGE) + 14;
        }
        if (p.ok() && !good)
            for (const Json &c : p["checks"].items)
                if (!c["ok"].yes) {
                    y += text(c["text"].text + ".", FINE, x, y, w, cream(0.9f)) + 4;
                    y += text(c["fix"].text, FINE, x, y, w, cream(0.65f)) + 10;
                    break;
                }
        button("change", {x, 516, button_width("CHANGE", 14, 22), 44}, "CHANGE", GHOST, 14);
        return;
    }
    y += text("CHANGE", {ANTON, 22}, x, y, w, WHITE) + 16;
    y += text("FOLDER", LABEL, x, y, w, cream(0.6f)) + 8;
    Box row{x, y, w, 46};
    fill(row, 12, rgba(255, 255, 255, 0.06f));
    area("place", row, 12);
    folder_icon(x + 14, y + 11, 24, GOLD);
    text(st.place.ok() ? st.place["shown"].text : "...", {BOLD, 15}, x + 50, y + 14, w - 64, WHITE, LEFT, true);
    y += 46 + 8;
    // An SD card or another drive with the room and the right file system: one press instead of a search.
    if (!st.place["drives"].items.empty()) {
        const Json &d = st.place["drives"].items[0];
        Box other{x, y, w, 40};
        fill(other, 12, rgba(255, 255, 255, 0.04f));
        area("drive", other, 12);
        text("Use the " + d["name"].text, {BODY, 15}, x + 16, y + 11, w - 120, GOLD, LEFT, true);
        text(gigabytes(d["free"].number) + " free", {BODY, 14}, x, y + 12, w - 16, cream(0.6f), RIGHT);
        y += 40 + 8;
    }
    y += 12;
    struct Option { const char *id, *head, *body; bool on, show; } options[] = {
        {"steam", "Add it to Steam", "In your library and in Gaming Mode.", st.want_steam, setup::steam.installed},
        {"desktop", "Desktop icon", "It is in the application menu either way.", st.want_desktop, true},
        {"hd", "HD textures", "Sharper fighters and venues. Takes longer and needs 15 GB more for a while.", st.want_hd, true},
    };
    for (const Option &o : options) {
        if (!o.show) continue;
        float tw = w - 62, h = text(o.head, STRONG, x, y, tw, WHITE);
        h += 2 + text(o.body, FINE, x, y + h + 2, tw, cream(0.6f));
        toggle(o.id, x + w - 46, y + h / 2 - 13, o.on);
        y += h + 18;
    }
    button("options-done", {x, 516, button_width("DONE", 14, 22), 44}, "DONE", GHOST, 14);
}

void draw_start()
{
    background(false);
    header({"YOUR GAME", "INSTALL"}, 0);
    your_game();
    the_rest();
    bottom_link("Need help? Ask in our Discord");
    bool ready = st.game["ok"].yes && st.place["ok"].yes && !st.planning && !st.identifying;
    float w = button_width("INSTALL", 18, 40);
    button("install", {W - 40 - w, 600, w, 54}, "INSTALL", ready ? RED_BUTTON : OFF, 18);
    default_focus(ready ? "install" : "file");
}

void draw_working()
{
    background(false);
    if (st.update) header({}, 0);
    else header({"YOUR GAME", "INSTALL"}, 1);
    glass({40, 104, 1020, 476});
    const float x = 80, w = 940;
    char percent[16];
    snprintf(percent, sizeof percent, "%d%%", setup::run.permille / 10);
    const Style big{ANTON, 56};
    float pw = measure(percent, big).w;
    bool repair = setup::run.request.operation == "repair";
    text(repair ? "REPAIRING YOUR GAME" : st.update ? "UPDATING YOUR GAME" : "BUILDING YOUR GAME", H1, x, 130, w - pw - 20, WHITE);
    text(repair ? "Your saves and settings stay as they are."
         : st.update ? "Only what changed is built again. Your saves and settings stay as they are."
                     : "This takes a while the first time. You can leave it running and do something else.",
         P16, x, 182, w - pw - 20, cream(0.75f));
    text(percent, big, x + w - pw, 128, pw + 6, GOLD);
    Box bar{x, 226, w, 14};
    fill(bar, 7, rgba(255, 255, 255, 0.08f));
    float fw = w * std::clamp(setup::run.permille, 0, 1000) / 1000.f;
    if (fw > 1) {
        Box done{x, 226, std::max(14.f, fw), 14};
        glow(done, 7, 18, RED.alpha(0.7f));
        fill(done, 7, RED);
    }
    float y = 268;
    if (st.details) {
        fill({x, y - 8, w, 236}, 12, rgba(0, 0, 0, 0.35f));
        const Style small{BODY, 13, 0, 1.3f};
        std::string log = setup::log_tail(12);          // the latest lines that fit: long ones take two
        while (measure(log, small, w - 32).h > 218 && log.find('\n') != std::string::npos) log.erase(0, log.find('\n') + 1);
        text(log, small, x + 16, y + 2, w - 32, cream(0.7f));
    } else {
        struct Step { const char *name, *keys; };
        std::vector<Step> steps = {{"Getting the files ready", "source"},
                                   {st.update ? "Checking your game files" : "Reading your game", "extract toolchain"},
                                   {"Translating the game's code (the longest part)", "analysis lift"},
                                   {"Building the game", "build"}};
        if (setup::run.request.hd) steps.push_back({"Making the HD textures", "hd"});
        steps.push_back({"Finishing up", "activate"});
        int current = -1;
        for (size_t i = 0; i < steps.size(); i++)
            if (!setup::run.stage.empty() && (" " + std::string(steps[i].keys) + " ").find(" " + setup::run.stage + " ") != std::string::npos) current = (int)i;
        for (int i = 0; i < (int)steps.size(); i++) {
            if (i < current) ui::check(x - 2, y + 1, 22, GREEN);
            else if (i == current) spinner(x + 9, y + 12, 7, GOLD, 2.5f);
            else ring(x + 9, y + 12, 5, cream(0.4f), 1.4f);
            text(steps[i].name, i == current ? Style{BOLD, 18} : Style{BODY, 18}, x + 34, y, w - 40, i == current ? WHITE : cream(i < current ? 0.85f : 0.45f));
            y += 38;
        }
    }
    std::string left = setup::run.stopping ? "Stopping..." : setup::time_left();
    text(left, STRONG, x, 536, 400, GOLD);
    link("details", st.details ? "Hide details" : "Show details", x + w - 300, 536, 15, RIGHT, 300);
    if (st.sure_stop) {
        text("Stop now? What is done so far is kept.", P16, 40, 611, 560, cream(0.9f));
        float a = button_width("KEEP GOING"), b = button_width("STOP");
        button("stop", {W - 40 - b, 600, b, 48}, "STOP", GHOST);
        button("keep", {W - 40 - b - 14 - a, 600, a, 48}, "KEEP GOING", RED_BUTTON);
        default_focus("keep");
    } else {
        bottom_link("Join our Discord while you wait");
        float cw = button_width("CANCEL");
        button("cancel", {W - 40 - cw, 600, cw, 48}, "CANCEL", setup::run.stopping ? OFF : GHOST);
        default_focus("cancel");
    }
}

// Steam's row under PLAY.
void steam_row(float y)
{
    if (!setup::steam.known || (!setup::steam.installed && st.steam_note.empty())) return;
    const Style s{BODY, 16};
    std::string note = st.steam_note.empty() ? setup::steam.added ? "It's in your Steam library." : "Play it from Steam, too." : st.steam_note;
    bool offer = !setup::steam.added && !setup::steam.busy;
    float bw = offer ? button_width("ADD TO STEAM", 14, 20) : 0, tw = std::min(620.f, measure(note, s).w + 4), all = 34 + tw + (offer ? 24 + bw : 0);
    float x = (W - all) / 2;
    if (setup::steam.busy) spinner(x + 11, y + 22, 9, GOLD, 2.5f);
    else if (setup::steam.added) ui::check(x, y + 10, 24, GREEN);
    else handheld(x + 11, y + 22, 30, cream(0.8f), rgba(232, 40, 70), 6);
    text(note, s, x + 34, y + 22 - measure(note, s, tw).h / 2, tw, st.steam_failed ? ORANGE : cream(0.85f));
    if (offer) button("add-steam", {x + 34 + tw + 24, y, bw, 44}, "ADD TO STEAM", GHOST, 14);
}

void draw_done()
{
    background(true);
    header({}, 0);
    bool repair = setup::run.request.operation == "repair";
    const char *word = repair ? "REPAIRED" : st.update ? "UPDATED" : "INSTALLED";
    const Style label{BOLD, 15, 0.22f};
    float lw = measure(word, label).w, y = 126;
    ui::check(W / 2 - lw / 2 - 26, y - 2, 22, GREEN);
    text(word, label, W / 2 - lw / 2, y, lw + 6, GREEN);
    text("READY TO FIGHT", {ANTON, 84}, 0, 142, W, WHITE, CENTER);
    text("Sign in with Discord in the launcher to play online.", {BODY, 18}, 0, 278, W, cream(0.8f), CENTER);
    float pw = button_width("PLAY", 26, 70, 0.12f);
    bool deck = setup::steam_deck();
    float gw = deck ? button_width("BACK TO GAMING MODE", 16, 26) : 0, all = pw + (deck ? 20 + gw : 0), x = (W - all) / 2;
    button("play", {x, 330, pw, 72}, "PLAY", RED_BUTTON, 26, 0.12f);
    if (deck) button("gaming", {x + pw + 20, 330, gw, 72}, "BACK TO GAMING MODE", setup::steam.busy ? OFF : GHOST);
    steam_row(436);
    glass({250, 544, 600, 96});
    text(deck ? "In Gaming Mode: Library, then Non-Steam" : "You find it in your application menu, too", {BOLD, 15}, 278, 570, 370, cream(0.9f), LEFT, true);
    text("New versions come from the launcher.", {BODY, 14}, 278, 594, 370, cream(0.55f), LEFT, true);
    float jw = button_width("JOIN THE DISCORD", 14, 20);
    button("discord", {850 - 28 - jw, 570, jw, 44}, "JOIN THE DISCORD", GHOST, 14);
    default_focus("play");
}

void draw_problem()
{
    background(false);
    header({}, 0);
    glass({40, 104, 1020, 476});
    const float x = 80, w = 940;
    const setup::Run &r = setup::run;
    bool stopped = r.exit_code == 6;
    text(stopped ? "SETUP STOPPED" : "THAT DIDN'T WORK", H1, x, 130, w, WHITE);
    std::string head = stopped ? "YOU STOPPED IT" : r.exit_code == 5 ? "THE GAME IS STILL OPEN" : st.update ? "THE NEW VERSION COULD NOT BE BUILT" : "THE GAME COULD NOT BE BUILT";
    std::string message = stopped ? "What is done so far is kept. Try again to carry on from there." : r.error;
    if (st.update && !stopped) message += "\nThe version you have still works.";
    float h = std::max(116.f, 26 + measure(head, TITLE, w - 150).h + 8 + std::min(130.f, measure(message, P16, w - 150).h) + 24);
    card({x, 196, w, h}, ORANGE, 0.08f, 0.4f);
    disc(x + 60, 254, 32, ORANGE.alpha(0.16f));
    warning(x + 43, 237, 34, ORANGE);
    float y = 218;
    y += text(head, TITLE, x + 116, y, w - 150, WHITE) + 8;
    text(message, P16, x + 116, y, w - 150, cream(0.85f));
    y = 196 + h + 24;
    if (!stopped) {
        y += text("WHAT YOU CAN DO", LABEL, x, y, w, cream(0.6f)) + 8;
        y += text(r.exit_code == 5 ? "Close the game, then try again." : "Try again: it carries on where it stopped. Still stuck? Ask in our Discord and send the log file.", P16, x, y, w, cream(0.85f));
    }
    float bx = x, bw = button_width("TRY AGAIN", 15, 24);
    button("retry", {bx, 512, bw, 46}, "TRY AGAIN", RED_BUTTON, 15);
    bx += bw + 14;
    if (st.install.found) {
        bw = button_width("PLAY", 15, 24);
        button("play", {bx, 512, bw, 46}, "PLAY", GHOST, 15);
        bx += bw + 14;
    }
    if (!r.log.empty() && !stopped) button("log", {bx, 512, button_width("OPEN THE LOG", 15, 24), 46}, "OPEN THE LOG", GHOST, 15);
    bottom_link("Need help? Ask in our Discord");
    float cw = button_width("CLOSE");
    button("close", {W - 40 - cw, 600, cw, 48}, "CLOSE", GHOST);
    default_focus("retry");
}

void draw_home()
{
    background(true);
    header({}, 0);
    int mine = setup::build();
    bool newer = setup::newer_than(st.install);
    text(newer ? "A NEW VERSION IS HERE" : "READY TO FIGHT", {ANTON, 74}, 0, 120, W, WHITE, CENTER);
    std::string line = newer ? "Build " + setup::build_name() + ". You have build " + std::to_string(st.install.build) + "."
                             : "Build " + std::to_string(st.install.build) + " is installed in " + setup::friendly(st.install.base) + ".";
    if (newer && st.install.offline) line = "Build " + setup::build_name() + " brings online play. Your saves and settings stay as they are.";
    else if (setup::build_name() != std::to_string(mine)) line += newer ? "" : " This setup: " + setup::build_name() + ".";
    text(st.notice.empty() ? line : st.notice, {BODY, 18}, 100, 244, W - 200, st.notice.empty() ? cream(0.8f) : ORANGE, CENTER);
    const char *main_label = newer ? "UPDATE" : "PLAY", *second = newer ? "PLAY" : setup::steam_deck() ? "BACK TO GAMING MODE" : nullptr;
    float pw = button_width(main_label, 26, 70, 0.12f), gw = second ? button_width(second, 16, 30) : 0, x = (W - pw - (second ? 20 + gw : 0)) / 2;
    button(newer ? "update" : "play", {x, 300, pw, 72}, main_label, RED_BUTTON, 26, 0.12f);
    if (second) button(newer ? "play" : "gaming", {x + pw + 20, 300, gw, 72}, second, GHOST);
    steam_row(412);
    glass({250, 544, 600, 96});
    text("Something not right?", {BOLD, 15}, 278, 570, 260, cream(0.9f));
    text("Your saves stay either way.", {BODY, 14}, 278, 594, 260, cream(0.55f));
    float a = button_width("REPAIR", 14, 20), b = button_width("REMOVE", 14, 20);
    button("repair", {850 - 28 - b - 12 - a, 570, a, 44}, "REPAIR", GHOST, 14);
    button("remove", {850 - 28 - b, 570, b, 44}, "REMOVE", GHOST, 14);
    default_focus(newer ? "update" : "play");
}

void draw_remove()
{
    background(false);
    header({}, 0);
    glass({40, 104, 1020, 476});
    const float x = 80, w = 940;
    float y = 130;
    y += text("REMOVE FFNY ONLINE?", H1, x, y, w, WHITE) + 2;
    y += text("This removes the game from this computer, from Steam and from your menu. Your own disc image is never touched.", P16, x, y, w, cream(0.75f)) + 26;
    Box row{x, y, w, 84};
    fill(row, 14, rgba(255, 255, 255, 0.05f));
    text("Delete my saves and settings, too", {BOLD, 18}, x + 24, y + 17, w - 130, WHITE);
    text(st.remove_data ? "They are gone for good. Your online account stays." : "They stay in " + setup::friendly(st.install.data) + " for the next time.", FINE, x + 24, y + 45, w - 130,
         st.remove_data ? ORANGE : cream(0.6f), LEFT, true);
    toggle("remove-data", x + w - 70, y + 29, st.remove_data);
    y += 84 + 24;
    if (setup::steam.running && setup::steam.added) text("Steam closes and opens again once.", P16, x, y, w, cream(0.75f));
    if (!st.notice.empty()) text(st.notice, P16, x, y + 30, w, ORANGE);
    float kw = button_width("KEEP IT"), rw = button_width("REMOVE");
    button("home", {40, 600, kw, 48}, "KEEP IT", GHOST);
    button("remove-now", {W - 40 - rw, 600, rw, 48}, setup::steam.busy ? "REMOVING" : "REMOVE", setup::steam.busy ? OFF : RED_BUTTON);
    default_focus("home");
}

void draw_removed()
{
    background(true);
    header({}, 0);
    text("REMOVED", {ANTON, 74}, 0, 200, W, WHITE, CENTER);
    text("Thanks for playing. Open this file again if you want it back.", {BODY, 18}, 0, 324, W, cream(0.8f), CENTER);
    float w = button_width("CLOSE");
    button("close", {(W - w) / 2, 390, w, 52}, "CLOSE", RED_BUTTON);
    default_focus("close");
}

void draw_browse()
{
    background(false);
    header({}, 0);
    glass({40, 104, 1020, 476});
    const float x = 80, w = 940;
    text(st.for_place ? "WHERE SHOULD IT GO?" : st.want_folder ? "CHOOSE THE GAME'S FOLDER" : "CHOOSE YOUR DISC IMAGE", {ANTON, 30}, x, 124, w, WHITE);
    text(setup::friendly(st.folder), {BODY, 15}, x, 172, w, cream(0.6f), LEFT, true);
    float bx = x;
    struct Spot { const char *id, *name; } spots[] = {{"go-home", "HOME"}, {"go-downloads", "DOWNLOADS"}, {"go-media", "SD CARD / USB"}, {"go-up", "ONE UP"}};
    for (const Spot &s : spots) {
        float bw = button_width(s.name, 13, 18);
        button(s.id, {bx, 200, bw, 38}, s.name, GHOST, 13);
        bx += bw + 10;
    }
    Box list{x, 252, w, 308};
    const float row = 40;
    fill(list, 12, rgba(0, 0, 0, 0.3f));
    scroll(list, st.entries.size() * row + 8, &st.offset);
    if (st.entries.empty()) text(st.want_folder ? "No folders in here." : "No disc images or folders in here.", P16, x + 20, 270, w, cream(0.6f));
    for (size_t i = 0; i < st.entries.size(); i++) {
        float y = list.y + 4 + i * row - st.offset;
        if (y < list.y || y + row > list.bottom()) continue;
        Box r{x + 4, y, w - 16, row - 2};
        area("entry" + std::to_string(i), r, 8);
        if (st.entries[i].second) folder_icon(x + 16, y + 8, 22, GOLD);
        else disc_icon(x + 16, y + 8, 22, cream(0.85f));
        text(st.entries[i].first, {BODY, 17}, x + 52, y + 9, w - 80, WHITE, LEFT, true);
    }
    float cw = button_width("BACK");
    button("browse-back", {40, 600, cw, 48}, "BACK", GHOST);
    if (st.want_folder) {
        float tw = button_width("USE THIS FOLDER");
        button("browse-use", {W - 40 - tw, 600, tw, 48}, "USE THIS FOLDER", RED_BUTTON);
    }
}

void draw_broken()
{
    background(false);
    header({}, 0);
    glass({40, 104, 1020, 476});
    text("SETUP CAN'T START", H1, 80, 130, 940, WHITE);
    text(st.broken, P16, 80, 200, 940, cream(0.85f));
    bottom_link("Need help? Ask in our Discord");
    float w = button_width("CLOSE");
    button("close", {W - 40 - w, 600, w, 48}, "CLOSE", GHOST);
}

void draw()
{
    switch (st.page) {
    case YOUR_GAME: draw_start(); break;
    case WORKING: draw_working(); break;
    case DONE: draw_done(); break;
    case PROBLEM: draw_problem(); break;
    case HOME: draw_home(); break;
    case REMOVE: draw_remove(); break;
    case REMOVED: draw_removed(); break;
    case BROWSE: draw_browse(); break;
    case BROKEN: draw_broken(); break;
    }
}

void go_home()
{
    st.install = setup::installed();
    st.page = HOME;
    st.notice.clear();
    if (!setup::steam.asked) setup::steam_ask("status", st.install, false);
}

void remove_now()
{
    auto rest = [] {
        std::string error = setup::remove(st.install, st.remove_data);
        if (error.empty()) st.page = REMOVED;
        else st.notice = error;
    };
    st.notice.clear();
    if (setup::steam.playing && setup::steam.added) st.notice = "Steam is busy with a game. Close it, then try again.";
    else if (setup::steam.added) setup::steam_ask("remove", st.install, true, [rest] {
        if (setup::steam.added) st.notice = setup::steam.message;
        else rest();
    });
    else rest();
}

void act(const std::string &id)
{
    if (id == "discord") SDL_OpenURL(k_discord);
    else if (id == "file") pick(false, false);
    else if (id == "folder") pick(true, false);
    else if (id == "place") pick(true, true);
    else if (id == "drive") plan_place(st.place["drives"].items.empty() ? "" : st.place["drives"].items[0]["folder"].text);
    else if (id == "change") st.options = true;
    else if (id == "options-done") st.options = false;
    else if (id == "steam") st.want_steam = !st.want_steam;
    else if (id == "desktop") st.want_desktop = !st.want_desktop;
    else if (id == "hd") { st.want_hd = !st.want_hd; plan_place(st.place["folder"].text); }
    else if (id == "install") install();
    else if (id == "details") st.details = !st.details;
    else if (id == "cancel") st.sure_stop = true;
    else if (id == "keep") st.sure_stop = false;
    else if (id == "stop") { st.sure_stop = false; setup::stop(); }
    else if (id == "retry") { setup::Request same = setup::run.request; work(same); }
    else if (id == "log") setup::open_file(setup::run.log);
    else if (id == "play") play();
    else if (id == "gaming") { if (setup::gaming_mode()) st.quit = true; else st.steam_note = "Use the Return to Gaming Mode icon on the desktop."; }
    else if (id == "add-steam") add_to_steam(true);
    else if (id == "update" || id == "repair") again(id);
    else if (id == "remove") { st.page = REMOVE; st.notice.clear(); st.remove_data = false; }
    else if (id == "remove-data") st.remove_data = !st.remove_data;
    else if (id == "remove-now") remove_now();
    else if (id == "home") go_home();
    else if (id == "close") st.quit = true;
    else if (id == "browse-back") st.page = YOUR_GAME;
    else if (id == "browse-use") take(st.folder.string());
    else if (id == "go-home") list_folder(app::os::user_base());
    else if (id == "go-downloads") list_folder(app::os::user_base() / "Downloads");
    else if (id == "go-up") list_folder(st.folder.has_parent_path() ? st.folder.parent_path() : st.folder);
    else if (id == "go-media") {
        const char *user = getenv("USER");
        std::error_code ec;
        for (fs::path p : {fs::path("/run/media") / (user ? user : ""), fs::path("/run/media"), fs::path("/media") / (user ? user : ""), fs::path("/media"), fs::path("/mnt")})
            if (fs::is_directory(p, ec)) { list_folder(p); break; }
    }
    else if (!id.compare(0, 5, "entry")) {
        auto entry = st.entries[atoi(id.c_str() + 5)];
        if (entry.second) list_folder(st.folder / entry.first);
        else take((st.folder / entry.first).string());
    }
}

void escape()
{
    if (st.page == BROWSE) act("browse-back");
    else if (st.page == REMOVE) act("home");
    else if (st.page == YOUR_GAME && st.options) act("options-done");
    else if (st.page == WORKING) st.sure_stop = !st.sure_stop;
}

// ---- tests ----------------------------------------------------------------------------------------

std::vector<std::pair<std::string, std::string>> g_script;
double g_script_wait;
std::string g_shot;

void read_script()
{
    const char *text = getenv("FFNY_SETUP_SCRIPT");
    std::string all = text ? text : "", item;
    for (size_t at = 0; at < all.size();) {
        size_t end = std::min(all.find(';', at), all.size());
        item = all.substr(at, end - at);
        at = end + 1;
        size_t colon = item.find(':');
        if (!item.empty()) g_script.push_back({item.substr(0, colon), colon == std::string::npos ? "" : item.substr(colon + 1)});
    }
}

void run_script(double now)
{
    if (g_script.empty() || now < g_script_wait || !g_shot.empty()) return;
    auto [what, value] = g_script.front();
    if (what == "wait" && !exists(value)) return;
    if (what == "click") {
        if (!exists(value)) { fprintf(stderr, "[SETUP] script: no control %s\n", value.c_str()); exit(3); }
        choose(value);
    }
    if (what == "shot") g_shot = value;
    if (what == "sleep") g_script_wait = now + atof(value.c_str()) / 1000;
    if (what == "drop") judge(value);
    if (what == "quit") st.quit = true;
    if (what == "key") {
        if (value == "enter") activate();
        else if (value == "back") escape();
        else focus_move(value == "right" ? 1 : value == "left" ? -1 : 0, value == "down" ? 1 : value == "up" ? -1 : 0);
    }
    if (what != "wait") fprintf(stderr, "[SETUP] script: %s %s\n", what.c_str(), value.c_str());
    g_script.erase(g_script.begin());
    if (what == "click" || what == "wait" || what == "key") g_script_wait = std::max(g_script_wait, now + 0.12);
}

void save_shot(SDL_Renderer *renderer)
{
    if (SDL_Surface *pixels = SDL_RenderReadPixels(renderer, nullptr)) {
        SDL_SaveBMP(pixels, g_shot.c_str());
        SDL_DestroySurface(pixels);
    }
    g_shot.clear();
}

// ---- the window -----------------------------------------------------------------------------------

void event(const SDL_Event &e)
{
    switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        // Closing the window while it builds: ask, as the Cancel button does.
        if (st.page == WORKING && setup::run.active) st.sure_stop = true;
        else st.quit = true;
        break;
    case SDL_EVENT_MOUSE_MOTION: mouse(e.motion.x, e.motion.y); break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        mouse(e.button.x, e.button.y);
        if (e.button.button == SDL_BUTTON_LEFT) press();
        break;
    case SDL_EVENT_MOUSE_WHEEL: wheel(e.wheel.y); break;
    case SDL_EVENT_DROP_FILE: if (st.page == YOUR_GAME && e.drop.data) judge(e.drop.data); break;
    case SDL_EVENT_KEY_DOWN:
        switch (e.key.key) {
        case SDLK_TAB: focus_next(e.key.mod & SDL_KMOD_SHIFT ? -1 : 1); break;
        case SDLK_UP: focus_move(0, -1); break;
        case SDLK_DOWN: focus_move(0, 1); break;
        case SDLK_LEFT: focus_move(-1, 0); break;
        case SDLK_RIGHT: focus_move(1, 0); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!e.key.repeat) activate(); break;
        case SDLK_ESCAPE: escape(); break;
        case SDLK_F11: SDL_SetWindowFullscreen(g_window, !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN)); break;
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: focus_move(0, -1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: focus_move(0, 1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: focus_move(-1, 0); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: focus_move(1, 0); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: activate(); break;
        case SDL_GAMEPAD_BUTTON_EAST: escape(); break;
        }
        break;
    }
}

int window_loop()
{
    int w = 1100, h = 680;
    if (const char *size = getenv("FFNY_SETUP_SIZE")) sscanf(size, "%dx%d", &w, &h);
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");         // a Deck must not go to sleep while it builds
    SDL_SetAppMetadata("FFNY Online", nullptr, "ffny-online");
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "FFNY Online needs a desktop to show its window: %s\n", SDL_GetError()); return 1; }
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    g_window = SDL_CreateWindow("FFNY Online Setup", w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Renderer *renderer = g_window ? SDL_CreateRenderer(g_window, nullptr) : nullptr;
    if (!renderer && g_window) renderer = SDL_CreateRenderer(g_window, "software");
    if (!renderer) { fprintf(stderr, "FFNY Online could not open a window: %s\n", SDL_GetError()); return 1; }
    SDL_SetRenderVSync(renderer, 1);
    SDL_SetWindowMinimumSize(g_window, 660, 408);
    fs::path here = app::os::program().parent_path(), payload = here / "payload";
    std::error_code ec;
    if (SDL_Surface *icon = SDL_LoadPNG((here / "FFNY-Online.png").c_str())) { SDL_SetWindowIcon(g_window, icon); SDL_DestroySurface(icon); }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplSDLRenderer3_Init(renderer);
    const char *art = getenv("FFNY_SETUP_FONTS");               // development: not beside the program
    fs::path fonts = art ? fs::path(art) : here / "fonts";
    if (!load_fonts((fonts / "Anton-Regular.ttf").string(), (fonts / "D-DIN.ttf").string(), (fonts / "D-DIN-Bold.ttf").string())) {
        fprintf(stderr, "FFNY Online's setup files are incomplete. Download it again.\n");
        return 1;
    }
    SDL_Cursor *arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT), *hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    bool pointing = false;
    while (!st.quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) event(e);
        double now = SDL_GetTicks() / 1000.0;
        bool active = setup::run.active;
        setup::poll(now);
        if (active && !setup::run.active) finished();
        poll_pick();
        run_script(now);
        std::string id = chosen();
        if (!id.empty()) act(id);
        int ww, wh;
        SDL_GetWindowSize(g_window, &ww, &wh);
        float density = SDL_GetWindowPixelDensity(g_window);
        ImGuiIO &io = ImGui::GetIO();
        io.DisplaySize = ImVec2((float)ww, (float)wh);
        io.DisplayFramebufferScale = ImVec2(density, density);
        io.DeltaTime = 1 / 60.f;
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui::NewFrame();
        begin(ImGui::GetBackgroundDrawList(), (float)ww, (float)wh, (float)now);
        draw();
        end();
        ImGui::Render();
        SDL_SetRenderScale(renderer, density, density);
        SDL_SetRenderDrawColor(renderer, 11, 7, 8, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        if (!g_shot.empty()) save_shot(renderer);
        SDL_RenderPresent(renderer);
        if (pointer() != pointing) { pointing = pointer(); SDL_SetCursor(pointing ? hand : arrow); }
        // The build gets the processor: a calm page is drawn a few times a second.
        SDL_Delay(st.page == WORKING ? 60 : SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS ? 8 : 40);
    }
    if (setup::run.active) { setup::stop(); while (setup::run.active) { setup::poll(SDL_GetTicks() / 1000.0); SDL_Delay(50); } }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(g_window);
    SDL_Quit();
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    std::error_code ec;
    fs::create_directories(setup::logs(), ec);
    app::os::redirect_output(setup::logs() / "setup-window");
    setvbuf(stderr, nullptr, _IOLBF, 0);
    st.broken = setup::start(argc, argv);
    if (!st.broken.empty()) st.page = BROKEN;
    else {
        st.install = setup::installed();
        fprintf(stderr, "[SETUP] build %s%s%s; installed: %d\n", setup::build_name().c_str(), setup::mode.empty() ? "" : " ", setup::mode.c_str(), st.install.build);
        if (setup::mode == "--background-update") return setup::background_update();
        if (st.install.found) go_home();
        else {
            setup::steam_ask("status", st.install, false);
            plan_place("");
            search();
        }
    }
    read_script();
    return window_loop();
}
