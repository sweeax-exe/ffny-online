// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
#include "setup.h"

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <list>
#include <sstream>

#include <SDL3/SDL.h>

namespace setup
{

std::string mode;
Run run;
Steam steam;

namespace
{

namespace os = app::os;

const char *k_launcher = "FFNY-Online";                 // setup/engine.py LINUX_LAUNCHER
const char *k_setup = "FFNY-Online-Setup.AppImage";     // setup/engine.py LINUX_SETUP_APP

fs::path g_payload, g_appimage, g_scratch;
std::vector<std::string> g_environment;
std::string g_deck_hint;
fs::path g_status_file;                         // --background-update: where the game reads the progress
std::vector<std::string> g_roots;               // tests: --search-root, passed on to --find-games

struct Question
{
    os::Process process;
    fs::path out;
    std::function<void(const Json &)> done;
};
std::list<Question> g_questions;
int g_number;

os::Process g_engine;
fs::path g_status, g_cancel;

// How long each of the engine's stages takes, in seconds on the reference computer (8 threads, 2026-12-28). The
// engine's own numbers (<status>.progress) count steps in two stages only; in the others the bar goes by time, at the
// pace of the stages done so far, so it never stands still.
struct Stage { const char *key; double seconds; int from, to; };         // from, to: its counted steps (engine.py)
const Stage k_stages[] = {{"source", 10, 0, 0}, {"extract", 10, 0, 0}, {"toolchain", 14, 0, 0}, {"analysis", 97, 0, 0},
                          {"lift", 61, 0, 0}, {"build", 47, 260, 950}, {"hd", 250, 800, 960}, {"activate", 3, 0, 0}};
struct Pace
{
    std::string stage;
    double entered = 0, spent = 0, planned = 0, left = -1;               // spent on, planned for the stages behind us; seconds left, -1 unknown
} g_pace;

void advance(int counted)
{
    if (run.stage != g_pace.stage) {
        for (const Stage &s : k_stages)
            if (g_pace.stage == s.key) { g_pace.spent += run.now - g_pace.entered; g_pace.planned += s.seconds; }
        fprintf(stderr, "[SETUP] %.0f s: %s\n", run.now - run.started, run.stage.c_str());
        g_pace.stage = run.stage;
        g_pace.entered = run.now;
    }
    double all = 0, behind = 0, ahead = 0, here = 0, part = 0, t = run.now - g_pace.entered, left = 0;
    double pace = g_pace.planned > 10 ? std::clamp(g_pace.spent / g_pace.planned, 0.3, 30.0) : 1;
    bool passed = false;
    for (const Stage &s : k_stages) {
        if (!run.request.hd && !strcmp(s.key, "hd")) continue;
        all += s.seconds;
        if (run.stage != s.key) { (passed ? ahead : behind) += s.seconds; continue; }
        passed = true;
        here = s.seconds;
        int to = run.request.hd && s.from == 260 ? 800 : s.to;
        if (s.to) part = std::clamp((counted - s.from) / (double)(to - s.from), 0.0, 1.0);
        double planned = here * pace;
        if (s.to && part > 0.04) left = t * (1 - part) / part;
        else {
            if (!s.to) part = t < planned ? 0.9 * t / planned : 1 - 0.1 * exp((planned - t) / planned);
            left = std::max(planned - t, planned * 0.1);
        }
    }
    if (!passed) return;
    run.permille = std::clamp((int)(1000 * (behind + part * here) / all), run.permille, 995);
    g_pace.left = g_pace.planned > 100 ? left + ahead * pace : -1;
}

fs::path environment_folder(const char *name, const char *fallback)
{
    const char *value = getenv(name);
    if (value && value[0] == '/') return fs::path(value) / "FFNY-Online";
    return os::user_base() / fallback / "FFNY-Online";
}
fs::path location_file() { return environment_folder("XDG_DATA_HOME", ".local/share") / "location.json"; }

std::string file_text(const fs::path &path, size_t max = 1 << 20) { return os::read_shared(path, 0, max); }

int build_in(const fs::path &source) { return atoi(file_text(source / "config/remaster-version.txt", 64).c_str()); }

std::string quoted(const std::string &s)
{
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

bool write_file(const fs::path &path, const std::string &text)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fs::path pending = path.string() + ".pending";
    {
        std::ofstream out(pending, std::ios::binary);
        out << text;
        if (!out.flush()) return false;
    }
    fs::rename(pending, path, ec);
    return !ec;
}

std::vector<std::string> engine(const std::vector<std::string> &arguments)
{
    std::vector<std::string> argv = {(g_payload / "python/bin/python3").string(), "-I", "-B",
                                     (g_payload / "engine/engine.py").string(), "--payload", g_payload.string()};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    return argv;
}

bool place(const fs::path &from, const fs::path &to)        // copied beside `to`, then renamed over it
{
    std::error_code ec;
    fs::path pending = to.string() + ".new";
    fs::remove(pending, ec);
    if (!fs::copy_file(from, pending, fs::copy_options::overwrite_existing, ec) || ec) return false;
    fs::permissions(pending, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec, ec);
    fs::rename(pending, to, ec);
    return !ec;
}

bool same_file(const fs::path &a, const fs::path &b)
{
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}

// Before an update: what launcher.sh needs to go back to the version installed now.
void keep_previous(const fs::path &app)
{
    std::error_code ec;
    fs::remove_all(app / "rollback", ec);
    fs::remove(app / "update-trial", ec);
    fs::create_directories(app / "rollback", ec);
    for (const char *name : {"installed.json", k_launcher}) fs::copy_file(app / name, app / "rollback" / name, ec);
}

// The game is built: this AppImage takes its place in the installation, and an update starts its trial.
void finish_run()
{
    std::error_code ec;
    const fs::path &app = run.request.app;
    if (!g_appimage.empty() && !same_file(g_appimage, app / k_setup)) {
        if (run.request.operation == "update" && fs::exists(app / k_setup, ec))
            fs::rename(app / k_setup, app / "rollback" / k_setup, ec);
        if (!place(g_appimage, app / k_setup)) fprintf(stderr, "[SETUP] could not keep a copy of the setup\n");
    }
    fs::remove_all(app / "update", ec);                 // where the game had downloaded it
    write_file(location_file(), "{\"base\": " + quoted(app.parent_path().string()) + ", \"app\": " + quoted(app.string()) +
                                ", \"data\": " + quoted(run.request.data.string()) + "}\n");
    if (run.request.operation == "update") write_file(app / "update-trial", std::to_string(build()) + "\n");
}

} // namespace

std::string start(int argc, char **argv)
{
    std::error_code ec;
    fs::path here = os::program().parent_path();
    g_payload = here / "payload";
    const char *file = getenv("APPIMAGE"), *dir = getenv("APPDIR");
    if (file && dir && same_file(dir, here) && fs::is_regular_file(file, ec)) g_appimage = fs::canonical(file, ec);
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--payload" && i + 1 < argc) g_payload = fs::absolute(argv[++i], ec);
        else if (a == "--search-root" && i + 1 < argc) { g_roots.push_back("--search-root"); g_roots.push_back(argv[++i]); }
        else if (a == "--status-file" && i + 1 < argc) g_status_file = argv[++i];
        else if (a == "--background-update" || a == "--manage") mode = a;
    }
    // The AppImage runtime's variables are about this program, not about what it starts.
    for (const char *name : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) unsetenv(name);
    for (char **e = environ; *e; e++) g_environment.push_back(*e);
    if (!fs::is_regular_file(g_payload / "engine/engine.py", ec)) return "The setup's own files are missing. Download it again.";
    g_scratch = fs::temp_directory_path(ec) / ("ffny-setup-" + std::to_string(getuid()) + "-" + std::to_string(os::process_id()));
    fs::create_directories(g_scratch, ec);
    fs::permissions(g_scratch, fs::perms::owner_all, ec);
    if (ec) return "The setup cannot write to " + fs::temp_directory_path(ec).string() + ".";
    steam.from_steam = getenv("SteamGameId") || getenv("SteamAppId") || getenv("SteamOverlayGameId");
    return "";
}

int build() { return build_in(g_payload / "source"); }

bool newer_than(const Install &where) { return build() > where.build || (build() == where.build && where.offline); }

std::string build_name()
{
    std::string name = std::to_string(build()), head = file_text(g_payload / "manifest.json", 1024);     // its files come last
    const std::string key = "\"source_commit\": \"";
    size_t at = head.find(key);
    if (at == std::string::npos || head.find("\"test_build\": true") == std::string::npos) return name;
    return name + " (test " + head.substr(at + key.size(), 7) + ")";
}

bool steam_deck()
{
    static int known = -1;
    if (known < 0) {
        std::string os = getenv("FFNY_TEST_STEAMOS") ? "ID=steamos\n" : file_text("/etc/os-release");
        known = (os.find("\nID=steamos") != std::string::npos || !os.compare(0, 10, "ID=steamos")) ? 1 : 0;
    }
    return known == 1;
}

fs::path logs() { return environment_folder("XDG_STATE_HOME", ".local/state") / "logs"; }

std::string friendly(const fs::path &path)
{
    std::string home = os::user_base().string(), p = path.string();
    if (!home.empty() && !p.compare(0, home.size() + 1, home + "/")) return "~" + p.substr(home.size());
    return p;
}

Install installed()
{
    Install out;
    Json where = Json::parse(file_text(location_file()));
    std::vector<fs::path> places;
    if (where["app"].ok()) places.push_back(where["app"].text);
    places.push_back(os::user_base() / "Games/FFNY-Online/app");
    // Started from the installation itself, wherever it was moved to.
    if (!g_appimage.empty()) places.push_back(g_appimage.parent_path());
    for (const fs::path &app : places) {
        Json receipt = Json::parse(file_text(app / "installed.json"));
        std::error_code ec;
        if (!receipt["source"].ok() || !fs::is_regular_file(receipt["executable"].text, ec)) continue;
        out.found = true;
        out.app = app;
        out.base = app.parent_path();
        out.data = receipt["data"].text;
        out.build = build_in(receipt["source"].text);
        // The first public Linux version was built without online play; its engine says so in this one line.
        out.offline = file_text(fs::path(receipt["source"].text) / "setup/engine.py").find("overrides.append('-DDEFJAM_ONLINE_POSIX=OFF')") !=
                      std::string::npos;
        break;
    }
    return out;
}

void ask(const std::vector<std::string> &arguments, std::function<void(const Json &)> done)
{
    Question q;
    q.out = g_scratch / ("answer-" + std::to_string(++g_number) + ".json");
    q.done = std::move(done);
    std::vector<std::string> argv = engine(arguments);
    argv.push_back(arguments[0] == "--steam" ? "--steam-result" : "--out");
    argv.push_back(q.out.string());
    std::string error;
    if (!os::start(argv, &g_environment, &q.process, &error)) fprintf(stderr, "[SETUP] engine: %s\n", error.c_str());
    g_questions.push_back(std::move(q));
}

bool asking() { return !g_questions.empty(); }

void find_games(std::function<void(const Json &)> done)
{
    std::vector<std::string> a = {"--find-games"};
    a.insert(a.end(), g_roots.begin(), g_roots.end());
    ask(a, std::move(done));
}

void identify(const std::string &path, std::function<void(const Json &)> done) { ask({"--identify", path}, std::move(done)); }

void plan(const std::string &folder, const std::string &dump, bool hd, std::function<void(const Json &)> done)
{
    std::vector<std::string> a = {"--plan-folder"};
    if (!folder.empty()) a.insert(a.end(), {"--folder", folder});
    if (!dump.empty()) a.insert(a.end(), {"--dump", dump});
    if (hd) a.push_back("--hd-textures");
    ask(a, std::move(done));
}

bool begin(const Request &request)
{
    run = Run();
    run.request = request;
    std::error_code ec;
    fs::create_directories(logs(), ec);
    char stamp[64];
    time_t now = time(nullptr);
    strftime(stamp, sizeof stamp, "setup-%Y%m%d-%H%M%S.log", localtime(&now));
    run.log = logs() / stamp;
    bool background = mode == "--background-update" && !g_status_file.empty();
    g_status = background ? g_status_file : g_scratch / "status.txt";
    g_cancel = g_scratch / "cancel";
    for (const char *name : {"status.txt", "status.txt.progress", "status.txt.stage", "cancel"}) fs::remove(g_scratch / name, ec);
    std::vector<std::string> a = {"--silent", "--install-dir", request.app.string(), "--data-dir", request.data.string(),
                                  "--status-file", g_status.string(), "--cancel-file", g_cancel.string(), "--log", run.log.string()};
    if (request.dump.empty()) a.insert(a.end(), {"--operation", request.operation, "--reuse-extracted"});
    else a.insert(a.end(), {"--dump", request.dump});
    if (request.hd) a.push_back("--hd-textures");
    if (!request.menu) a.push_back("--no-shortcuts");
    if (!request.desktop) a.push_back("--no-desktop-shortcut");
    if (background) a.push_back("--allow-running");         // the game shows the progress meanwhile
    if (request.operation == "update") keep_previous(request.app);
    if (!os::start(engine(a), &g_environment, &g_engine, &run.error)) return false;
    run.active = true;
    run.started = 0;
    g_pace = Pace();
    return true;
}

void stop()
{
    if (!run.active || run.stopping) return;
    run.stopping = true;
    write_file(g_cancel, "stop\n");
}

void poll(double seconds)
{
    for (auto it = g_questions.begin(); it != g_questions.end();) {
        if (it->process.id && os::finished(it->process) < 0) { ++it; continue; }
        Question q = std::move(*it);
        it = g_questions.erase(it);
        Json answer = Json::parse(file_text(q.out));
        std::error_code ec;
        fs::remove(q.out, ec);
        if (q.done) q.done(answer);
        it = g_questions.begin();                       // the callback may have asked another one
    }
    run.now = seconds;
    if (!run.active) return;
    if (!run.started) run.started = g_pace.entered = seconds;
    int code = os::finished(g_engine);
    std::string status = file_text(g_status, 4096), stage = file_text(g_status.string() + ".stage", 256);
    while (!status.empty() && status.back() == '\n') status.pop_back();
    if (!status.empty()) run.status = status;
    int counted = atoi(file_text(g_status.string() + ".progress", 32).c_str());
    std::istringstream in(stage);
    int i, n;
    std::string key;
    if (in >> i >> n >> key) run.stage = key;
    advance(counted);
    if (code < 0) return;
    run.active = false;
    run.exit_code = code;
    if (code == 0) { run.permille = 1000; finish_run(); }
    else {
        run.error = run.status.compare(0, 15, "Setup stopped: ") ? "The setup stopped unexpectedly." : run.status.substr(15);
        std::error_code ec;
        if (run.request.operation == "update") fs::remove_all(run.request.app / "rollback", ec);
    }
    fprintf(stderr, "[SETUP] %s ended: exit %d, %.0f s; %s\n", run.request.operation.c_str(), code, seconds - run.started,
            code ? run.error.c_str() : "done");
}

int background_update()
{
    Install where = installed();
    // Never an older version, and never the same one again, whoever asks.
    if (!where.found || !newer_than(where)) {
        write_file(g_status_file, "Setup stopped: There is nothing newer to install\n");
        return 2;
    }
    Request r;
    r.operation = "update";
    r.app = where.app;
    r.data = where.data;
    if (nice(10) == -1) {}                              // the game goes on beside it
    if (begin(r))
        while (run.active) {
            poll(SDL_GetTicks() / 1000.0);
            SDL_Delay(200);
        }
    else write_file(g_status_file, "Setup stopped: " + run.error + "\n");
    std::error_code ec;
    fs::remove_all(g_scratch, ec);
    return run.exit_code < 0 ? 1 : run.exit_code;
}

std::string time_left()
{
    // A repair or an update skips most of the work, so a guess would be far off.
    if (run.request.operation != "install" || run.now - run.started < 20 || g_pace.left < 0) return "";
    int minutes = (int)(g_pace.left / 60 + 0.7);
    if (minutes > 180) return "";
    return minutes < 1 ? "Less than a minute left" : minutes == 1 ? "About 1 minute left" : "About " + std::to_string(minutes) + " minutes left";
}

std::string log_tail(size_t count)
{
    std::error_code ec;
    uint64_t size = fs::file_size(run.log, ec);
    if (ec) return "";
    std::string text = os::read_shared(run.log, size > 6000 ? size - 6000 : 0, 6000);
    size_t at = text.size();
    for (size_t i = 0; i <= count && at != std::string::npos && at > 0; i++) at = text.rfind('\n', at - 1);
    return at == std::string::npos || at == 0 ? text : text.substr(at + 1);
}

void steam_ask(const std::string &action, const Install &where, bool close, std::function<void()> done)
{
    steam.busy = true;
    std::vector<std::string> a = {"--steam", action, "--app-program", (where.app / k_launcher).string(),
                                  "--steam-record", (where.app / "steam.json").string()};
    if (close) a.push_back("--close-steam");
    ask(a, [done, action](const Json &answer) {
        steam.busy = false;
        steam.asked = steam.known = true;
        steam.installed = !answer["steam"].text.empty();
        steam.running = answer["running"].yes;
        steam.playing = answer["playing"].yes;
        steam.added = answer["added"].yes;
        steam.message = answer["message"].text;
        fprintf(stderr, "[SETUP] steam %s: %s; %s\n", action.c_str(), steam.added ? "in the library" : "not in the library",
                steam.message.c_str());
        if (done) done();
    });
}

std::string remove(const Install &where, bool with_data)
{
    os::Process process;
    std::string error;
    std::error_code ec;
    fs::create_directories(logs(), ec);
    std::vector<std::string> a = {"--uninstall", "--install-dir", where.app.string(), "--log", (logs() / "remove.log").string()};
    if (with_data) a.push_back("--remove-data");
    if (!os::start(engine(a), &g_environment, &process, &error)) return error;
    int code = os::wait(process);
    if (code) return code == 5 ? "Close the game first, then try again." : "Some files could not be removed.";
    fs::remove(location_file(), ec);
    fs::remove(where.base, ec);                         // only when nothing is left in it
    return "";
}

std::string play(const Install &where)
{
    std::error_code ec;
    fs::remove_all(g_scratch, ec);
    std::vector<std::string> argv = {(where.app / k_launcher).string()};
    std::string error = os::replace_with(argv);
    fs::create_directories(g_scratch, ec);
    return "The game could not be started: " + error;
}

bool gaming_mode()
{
    os::Process process;
    std::string error;
    // What SteamOS's own "Return to Gaming Mode" does, newest first.
    const std::vector<std::vector<std::string>> ways = {{"/usr/bin/steamosctl", "switch-to-game-mode"},
                                                        {"/usr/bin/steamos-session-select", "gamescope"}};
    for (const auto &argv : ways)
        if (access(argv[0].c_str(), X_OK) == 0 && os::start(argv, &g_environment, &process, &error) && os::wait(process) == 0) return true;
    return false;
}

void open_file(const fs::path &file) { SDL_OpenURL(("file://" + file.string()).c_str()); }

} // namespace setup
