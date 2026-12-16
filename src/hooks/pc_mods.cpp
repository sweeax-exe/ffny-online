#define _CRT_SECURE_NO_WARNINGS
#include "pc_mods.h"
#include "pc_ui_model.h"
#include "pc_ui_actions.h"
#include <cstdlib>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sstream>
#if defined(_WIN32)
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
extern char **environ;
#endif
#ifndef DEFJAM_VERSION
#define DEFJAM_VERSION "0.0.0"
#endif
#ifndef DEFJAM_MOD_SOURCE_DIR
#define DEFJAM_MOD_SOURCE_DIR "."
#endif

namespace pcui {
static ModView view;
static std::string status;
static bool running = false;
static bool testing_versions = false;
static fs::path job_root;
#if defined(_WIN32)
static HANDLE process = nullptr;
static std::wstring wide(const std::string &s) {
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    std::wstring result(count, 0);
    if (count) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), result.data(), count);
    return result;
}
static std::wstring quote(const std::wstring &s) {
    std::wstring out = L"\""; size_t slashes = 0;
    for (wchar_t c : s) {
        if (c == L'\\') { slashes++; continue; }
        out.append(slashes * (c == L'"' ? 2 : 1), L'\\'); slashes = 0;
        if (c == L'"') out += L'\\';
        out += c;
    }
    out.append(slashes * 2, L'\\'); return out + L'"';
}
#else
static pid_t process = -1;
#endif
static fs::path root() { return fs::u8path(folder_path(Folder::Data)) / "mod-manager"; }
static std::map<std::string, std::map<std::string, std::string>> projection(const fs::path &path) {
    std::map<std::string, std::map<std::string, std::string>> result;
    std::error_code error;
    if (fs::is_symlink(path, error) || !fs::is_regular_file(path, error) || fs::file_size(path, error) > 8 * 1024 * 1024) return result;
    std::ifstream input(path);
    std::string section, line;
    for (unsigned count = 0; count < 100000 && std::getline(input, line); count++) {
        if (line.size() > 8192) return {};
        if (!line.empty() && line.front() == '[' && line.back() == ']') section = line.substr(1, line.size()-2);
        else { auto split = line.find('='); if (split != std::string::npos) result[section][line.substr(0,split)] = line.substr(split+1); }
    }
    return result;
}
static void read_view() {
    ModView next;
    auto saved = projection(root() / "view.ini");
    next.message = saved["manager"]["message"];
    next.catalogue = saved["manager"]["catalogue"];
    for (auto &entry : saved) {
        auto &row = entry.second;
        if (entry.first.rfind("catalogue.",0) == 0) {
            ModRow mod;
            mod.id = row["id"]; mod.name = row["name"]; mod.authors = row["authors"]; mod.description = row["description"];
            mod.installed = row["installed"]; mod.latest = row["latest"]; mod.load_after = row["load_after"]; mod.channel = row["channel"];
            mod.bytes = strtoull(row["bytes"].c_str(), nullptr, 10);
            mod.compatible = row["compatible"] == "1"; mod.revoked = row["revoked"] == "1"; mod.update = row["update"] == "1";
            if (pack_name(mod.id)) next.catalogue_mods.push_back(mod);
        } else if (entry.first.rfind("installed.",0) == 0 && pack_name(row["folder"])) {
            next.installed[row["folder"]] = {row["folder"], row["name"], row["version"], row["rollback"] == "1"};
        }
    }
    view = std::move(next);
}
std::vector<OfflineMod> offline_list(std::string &problem) {
    std::vector<OfflineMod> out;
    auto saved = projection(root() / "offline-list.ini");
    problem = saved["offline"]["problem"];
    for (auto &entry : saved) {
        if (entry.first.rfind("pack.",0) != 0 || !pack_name(entry.first.substr(5))) continue;
        auto &row = entry.second;
        out.push_back({entry.first.substr(5), row["name"], row["authors"], row["credits"], row["version"],
                       strtoull(row["bytes"].c_str(), nullptr, 10), row["skin"] == "1"});
    }
    return out;
}
bool mod_busy() { return running; }
bool mod_prerelease() { return testing_versions; }
void mod_set_prerelease(bool enabled) { if (!running) testing_versions = enabled; }
const ModView &mod_view() { static bool loaded = false; if (!loaded) { read_view(); loaded = true; } return view; }
const std::string &mod_status() { return status; }
bool mod_recovery_needed() { std::error_code error; return fs::exists(root() / "journal.json", error); }
void mod_cancel() {
    if (!running) return;
    std::ofstream cancel(job_root / "cancel"); cancel << "cancel\n";
    status = "Cancelling; the previous installation will be kept.";
}
// The helper's command line for `command` (mods.py and its interpreter, the data folder, the runtime and its
// capabilities, the dump), or false with `why` set.
static bool helper_args(const std::string &command, const std::string &id, std::vector<std::string> &args, std::string &why) {
    std::error_code error;
    auto source = fs::current_path();
    if (!fs::is_regular_file(source / "setup/mods.py", error)) source = fs::u8path(DEFJAM_MOD_SOURCE_DIR);
    auto script = source / "setup/mods.py";
    auto python = source.parent_path() /
#if defined(_WIN32)
        "python/python.exe";
#else
        "python/bin/python3";
#endif
    if (!fs::is_regular_file(script, error)) { why = "This installation has no mod helper; local mods still work."; return false; }
    std::string interpreter;
    if (fs::is_regular_file(python,error)) interpreter = path_utf8(python);
    else {
        const char *dev = getenv("DEFJAM_MOD_PYTHON");
        if (dev && *dev) interpreter = dev;
        else if (getenv("DEFJAM_INSTALL_DIR")) { why = "Bundled Python is missing; repair this installation to use catalogue downloads."; return false; }
        else interpreter =
#if defined(_WIN32)
            "python.exe";
#else
            "python3";
#endif
    }
    auto state = root();
    if (fs::is_symlink(state,error)) { why = "Refusing a symlinked manager directory."; return false; }
    fs::create_directories(state,error);
    if (error) { why = "Could not create mod-manager state directory."; return false; }
    args = {interpreter, path_utf8(script), command, "--data-dir", folder_path(Folder::Data), "--runtime", DEFJAM_VERSION,
            "--cancel-file", path_utf8(state / "cancel")};
#if defined(DEFJAM_MOD_WIDE)
    args.insert(args.end(), {"--capability", "wide-v1"});
#endif
    // Language mods (src/hooks/pc_language.c): every build with this launcher loads them.
    args.insert(args.end(), {"--capability", "language-v1"});
    // Fighter bodies, clothing, venues: mods.py composes them from the player's dump (pc_content.c serves them).
    args.insert(args.end(), {"--capability", "content-v1"});
    // A new venue's breakable objects (the new-venue op's "models", setup/ffnycontent/newvenue.py), build 83.
    args.insert(args.end(), {"--capability", "venue-models-v1"});
    // Build 110: clothing packs (new rows and colours, items with a part of their own such as the Eyepatch) keep
    // the profile's item-state layout here (src/hooks/item_ext.h); older builds moved every profile's states.
    args.insert(args.end(), {"--capability", "items-v1"});
    // New fighters' own voice lines (build 80, setup/fightervoice.py: .sch/.asf banks composed into speech2.viv).
    // The account service marks such packs voice-v1; without it every launcher skipped them.
    args.insert(args.end(), {"--capability", "voice-v1"});
    // More than five new fighters (build 84): the game's unlocked-fighter set holds 80 ids and the stock game
    // has 75, so with [debug] unlock_all a sixth new fighter wrote past it (build 83 crash, recomp_manual.c
    // sub_00016810). The account service marks new-fighter packs fighter-sets-v1 from build 84 on, so a build-83
    // launcher never composes more than the ones it already had.
    args.insert(args.end(), {"--capability", "fighter-sets-v1"});
    // Build 85: new fighters at the 20 low places (new_fighter_places.h); the account service marks such packs
    // fighter-places-v2, and only index-v4.json lists them.
    args.insert(args.end(), {"--capability", "fighter-places-v2"});
    // Build 86: the FFNY team's official maps (index-v5.json only, kind official-map; mods.py writes them into
    // content.ini as always-on content with official=1, rts_map, venue_fe_id, venue_code).
    args.insert(args.end(), {"--capability", "official-map-v1"});
    {
        auto game = fs::current_path(error) / "game";
        if (!error && fs::is_directory(game, error)) {
            auto real = fs::canonical(game, error);      // the junction to the dump, resolved
            args.insert(args.end(), {"--game-dir", path_utf8(error ? game : real)});
        }
        error.clear();
    }
    if (testing_versions) args.push_back("--prerelease");
    if (!id.empty()) args.insert(args.end(), {"--id",id});
    return true;
}

#if defined(_WIN32)
static HANDLE spawn(std::vector<std::string> &args, DWORD flags, std::string &why) {
    std::wstring cmd;
    for (auto &arg : args) { if (!cmd.empty()) cmd += L' '; cmd += quote(wide(arg)); }
    STARTUPINFOW startup = {}; startup.cb = sizeof startup;
    PROCESS_INFORMATION child = {};
    if (!CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW | flags,nullptr,nullptr,&startup,&child)) {
        why = "Could not start mod helper."; return nullptr;
    }
    CloseHandle(child.hThread);
    return child.hProcess;
}
#else
static pid_t spawn(std::vector<std::string> &args, int, std::string &why) {
    std::vector<char *> argv;
    for (auto &arg : args) argv.push_back(arg.data()); argv.push_back(nullptr);
    posix_spawnattr_t attr; posix_spawnattr_init(&attr);
    posix_spawn_file_actions_t files; posix_spawn_file_actions_init(&files);
#if defined(__APPLE__)
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
#elif defined(__GLIBC__) && __GLIBC_PREREQ(2,34)
    posix_spawn_file_actions_addclosefrom_np(&files,3);
#else
    long limit = sysconf(_SC_OPEN_MAX); if (limit < 0) limit = 1024;
    for (int fd=3;fd<limit;fd++) if (fcntl(fd,F_GETFD)>=0) posix_spawn_file_actions_addclose(&files,fd);
#endif
    pid_t pid = -1;
    int result = posix_spawnp(&pid,args[0].c_str(),&files,&attr,argv.data(),environ);
    posix_spawn_file_actions_destroy(&files); posix_spawnattr_destroy(&attr);
    if (result) { why = "Could not start mod helper: " + std::to_string(result); return -1; }
    return pid;
}
#endif

bool mod_start(const std::string &command, const std::string &id) {
    if (running) return false;
    if (command != "status" && command != "refresh" && command != "install" && command != "remove" && command != "rollback" && command != "recover" && command != "sync" && command != "compose" && command != "offline-install") return false;
    if (!id.empty() && !pack_name(id)) return false;
    const char *override_root = getenv("RECOMP_TEXTURE_ROOT");
    if (override_root && *override_root && command != "status" && command != "refresh") {
        if (command == "sync" || command == "compose") return false;     // a test root of its own: nothing to sync into
        status = "Managed installs use the data folder's mods directory; unset RECOMP_TEXTURE_ROOT first."; return false;
    }
    std::error_code error;
    std::vector<std::string> args;
    if (!helper_args(command, id, args, status)) return false;
    job_root = root();
    fs::remove(job_root / "cancel",error);
    fs::remove(job_root / "progress.ini",error);
#if defined(_WIN32)
    process = spawn(args, 0, status);
    if (!process) return false;
#else
    process = spawn(args, 0, status);
    if (process < 0) return false;
#endif
    running = true; status = "Working on mods..."; return true;
}
bool mod_poll() {
    if (!running) return false;
    auto progress = projection(job_root / "progress.ini");
    if (!progress["progress"]["message"].empty()) {
        status = progress["progress"]["message"];
        auto done = progress["progress"]["done"], total = progress["progress"]["total"];
        if (total != "0" && !total.empty()) status += " (" + done + " / " + total + " bytes)";
    }
    bool complete = false, ok = false;
#if defined(_WIN32)
    DWORD code;
    if (GetExitCodeProcess(process,&code) && code != STILL_ACTIVE) { complete = true; ok = code == 0; CloseHandle(process); process = nullptr; }
#else
    int code = 0; pid_t result = waitpid(process,&code,WNOHANG);
    if (result == process || (result < 0 && errno != EINTR)) { complete = true; ok = result == process && WIFEXITED(code) && WEXITSTATUS(code) == 0; process = -1; }
#endif
    if (!complete) return false;
    running = false; read_view();
    if (ok) status = view.message.empty() ? "Mod inventory refreshed." : view.message;
    else if (progress["progress"]["message"].empty()) status = "Mod helper failed. Local packs are unchanged; see the launcher log.";
    return true;
}
} // namespace pcui

// Build 82: the running game asks whether new community content is out (mods.py check: the signed
// catalogue against the installed packs; it writes <data>/mod-manager/news.ini, pc_content_news reads it).
// One check at a time, at a lower priority; nothing else of the launcher's state is touched.
#if defined(_WIN32)
static HANDLE g_check = nullptr;
#else
static pid_t g_check = -1;
#endif
extern "C" int pc_mods_check_busy(void) {
#if defined(_WIN32)
    if (!g_check) return 0;
    DWORD code;
    if (GetExitCodeProcess(g_check,&code) && code == STILL_ACTIVE) return 1;
    CloseHandle(g_check); g_check = nullptr;
#else
    if (g_check < 0) return 0;
    int code = 0;
    if (waitpid(g_check,&code,WNOHANG) == 0) return 1;
    g_check = -1;
#endif
    return 0;
}
extern "C" int pc_mods_check_start(void) {
    if (pc_mods_check_busy()) return 0;
    const char *off = getenv("RECOMP_CONTENT");
    const char *root = getenv("RECOMP_TEXTURE_ROOT");
    if ((off && !strcmp(off, "0")) || (root && *root)) return 0;      // tests with packs of their own
    std::vector<std::string> args;
    std::string why;
    if (!pcui::helper_args("check", "", args, why)) { fprintf(stderr, "[CONTENT] news check not started: %s\n", why.c_str()); return 0; }
#if defined(_WIN32)
    g_check = pcui::spawn(args, BELOW_NORMAL_PRIORITY_CLASS, why);
    if (!g_check) { fprintf(stderr, "[CONTENT] news check not started: %s\n", why.c_str()); return 0; }
#else
    g_check = pcui::spawn(args, 0, why);
    if (g_check < 0) { fprintf(stderr, "[CONTENT] news check not started: %s\n", why.c_str()); return 0; }
#endif
    fprintf(stderr, "[CONTENT] checking the catalogue for new community content\n");
    return 1;
}

extern "C" int pc_mods_needs_recovery(void) { return pcui::mod_recovery_needed() ? 1 : 0; }

extern "C" int pc_mods_game_lock(void) {
    // No manager state means no managed packs/transactions yet. Create the shared
    // lock anyway so a later CLI installer cannot race a game launched manually.
    auto root = std::filesystem::u8path(pcui::folder_path(pcui::Folder::Data)) / "mod-manager";
    std::error_code error;
    if (std::filesystem::is_symlink(root,error)) return 0;
    std::filesystem::create_directories(root,error);
    if (error || std::filesystem::exists(root / "journal.json",error)) {
        fprintf(stderr,"[MODS] Incomplete mod transaction; open Mods to recover before playing.\n"); return 0;
    }
    auto path = root / "runtime.lock";
    if (std::filesystem::is_symlink(path,error)) return 0;
#if defined(_WIN32)
    static HANDLE lock = INVALID_HANDLE_VALUE;
    lock = CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (lock == INVALID_HANDLE_VALUE) return 0;
    OVERLAPPED overlapped = {};
    if (!LockFileEx(lock,LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&overlapped)) { CloseHandle(lock); lock = INVALID_HANDLE_VALUE; return 0; }
#else
    static int lock = -1;
    lock = open(path.c_str(),O_RDWR|O_CREAT|O_CLOEXEC,0600);
    if (lock < 0 || flock(lock,LOCK_SH|LOCK_NB)) { if (lock >= 0) close(lock); lock = -1; return 0; }
#endif
    // Recheck after acquiring the lock: an installer may have crashed between
    // the first journal check and this acquisition.
    if (std::filesystem::exists(root / "journal.json",error)) {
#if defined(_WIN32)
        CloseHandle(lock); lock = INVALID_HANDLE_VALUE;
#else
        close(lock); lock = -1;
#endif
        return 0;
    }
    return 1;
}
