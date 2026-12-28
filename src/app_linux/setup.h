// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
//
// What the setup does, apart from its window: the engine's questions and runs (setup/engine.py from
// the payload beside this program), where the game is installed, Steam, updates and removal.
//
// One folder holds everything, ~/Games/FFNY-Online unless the player chose another:
//   app/                          the installation the engine makes and owns
//     FFNY-Online                 starts the game (setup/linux/launcher.sh); Steam and the menu entry use it
//     FFNY-Online-Setup.AppImage  this program, kept for repair, removal and the updates the game starts
//     rollback/                   the version before an update, until the new one has run (launcher.sh)
//     update/                     what the game's updater downloads, until it is installed
//   data/                         game files, saves, settings
// ~/.local/share/FFNY-Online/location.json says where that folder is.
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "app_os.h"
#include "json.h"

namespace setup
{
namespace fs = std::filesystem;

struct Install
{
    bool found = false;
    fs::path base, app, data;
    int build = 0;                  // what is installed: the first line of its config/remaster-version.txt
    bool offline = false;           // the first public Linux version, which has no online play
};

// Command line, environment and payload. "" or why this program cannot work.
std::string start(int argc, char **argv);
extern std::string mode;            // "", "--background-update" or "--manage"
int build();                        // the build this program carries
bool newer_than(const Install &where);      // UPDATE is offered: a higher build, or the same one with online play
std::string build_name();           // for the screen: "130", or "130 (test 1a2b3c4)" from a branch that is no release
bool steam_deck();                  // SteamOS: it has a Gaming Mode to go back to
fs::path logs();
std::string friendly(const fs::path &path);         // ~/Games/... for the screen

Install installed();

// The engine's questions, each a short run of its own; `done` gets the answer on the window's thread.
void ask(const std::vector<std::string> &arguments, std::function<void(const Json &)> done);
bool asking();
void find_games(std::function<void(const Json &)> done);
void identify(const std::string &path, std::function<void(const Json &)> done);
void plan(const std::string &folder, const std::string &dump, bool hd, std::function<void(const Json &)> done);

// The long run: install, repair or update.
struct Request
{
    std::string operation = "install";      // install, repair, update
    std::string dump;                       // "" reuses the installed game files
    fs::path app, data;
    bool hd = false, menu = true, desktop = true;
};
struct Run
{
    bool active = false, stopping = false;
    int exit_code = -1, permille = 0;
    std::string stage, status, error;
    double started = 0, now = 0;            // seconds
    fs::path log;
    Request request;
};
extern Run run;
bool begin(const Request &request);         // false: run.error says why
void stop();
void poll(double seconds);                  // every frame; runs `done` callbacks
int background_update();                    // the whole update without a window, for the game's updater; an exit code
std::string time_left();                    // "About 12 minutes left", or ""
std::string log_tail(size_t lines);

// Steam: "status", "add" or "remove"; the answer is steam_shortcuts.py's.
struct Steam
{
    bool asked = false, known = false, busy = false, installed = false, running = false, added = false, playing = false,
         from_steam = false;
    std::string message;
};
extern Steam steam;
void steam_ask(const std::string &action, const Install &where, bool close, std::function<void()> done = {});

std::string remove(const Install &where, bool with_data);   // "" when done
std::string play(const Install &where);     // becomes the game; returns only on failure
bool gaming_mode();                         // ask SteamOS to go back to Gaming Mode
void open_file(const fs::path &file);       // the log, in the player's own viewer

} // namespace setup
