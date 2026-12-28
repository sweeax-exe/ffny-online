/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* See fight_check.h. */
#include "fight_check.h"
#include "pc_ui_actions.h"
#include "pc_ui_model.h"
#include "../detmath/arith_print.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
extern char **environ;
#endif

extern "C" int updater_local_build(void);
extern "C" void pc_input_stop(void);
extern "C" void netplay_stop(void);

namespace fs = std::filesystem;

namespace {
const char FLAG[] = "--fight-check";
const long long STEPS = 3600;               // one minute of fight
const long long AFTER_DECIDED = 60;
const int FORMAT = 1;                       // another fight: another number, and files of two numbers do not compare

long long g_invalid_steps, g_invalid_first, g_decided;
fs::path g_part, g_final;

const char *system_name()
{
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "Mac";
#else
    return "Linux";
#endif
}
const char *processor()
{
#if defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#else
    return "x86-64";
#endif
}

void put_env(const char *name, const std::string &value)
{
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// A switch left over from anything else would make it another fight.
void clear_switches()
{
    std::vector<std::string> names;
#if defined(_WIN32)
    char **e = _environ;
#else
    char **e = environ;
#endif
    for (; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (eq && !strncmp(*e, "RECOMP_", 7)) names.emplace_back(*e, (size_t)(eq - *e));
    }
    for (const std::string &n : names) {
#if defined(_WIN32)
        _putenv_s(n.c_str(), "");
#else
        unsetenv(n.c_str());
#endif
    }
}

// The scripted fighter of scripts/scenario_suite.py step_input(): right for 72 steps in every 240, each face button for 9
// steps in every 48, one after the other, from step 600 (ten seconds in, after the walk-in).
bool write_input(const fs::path &file)
{
    std::ofstream f(file, std::ios::binary);
    for (long long s = 600; s < STEPS + 600; s += 240) f << "0 " << s << ' ' << s + 71 << " 8\n";
    static const char *const buttons[] = { "10", "20", "40", "80" };
    for (int b = 0; b < 4; b++)
        for (long long s = 600 + 12 * b; s < STEPS + 600; s += 48) f << "0 " << s << ' ' << s + 8 << ' ' << buttons[b] << '\n';
    return f.good();
}

void head_line(void *user, const char *text) { fprintf((FILE *)user, "# arithmetic: %s\n", text); }

bool prepare()
{
    std::error_code ec;
    const fs::path logs = fs::u8path(pcui::folder_path(pcui::Folder::Logs));
    const char *data = getenv("DEFJAM_DATA");
    const fs::path root = data && *data ? fs::absolute(fs::u8path(data), ec) : fs::absolute(logs, ec);
    const fs::path scratch = root / "test-fight";
    // Only what an earlier test fight left: this folder holds nothing else.
    if (fs::is_symlink(scratch, ec)) return false;
    fs::remove_all(scratch, ec);
    if (!fs::create_directories(scratch / "save", ec) && ec) return false;
    fs::create_directories(logs, ec);
    char name[96];
    snprintf(name, sizeof(name), "FFNY test fight - %s - build %d.txt", system_name(), updater_local_build());
    g_final = fs::absolute(logs / name, ec);
    g_part = scratch / "steps.txt";
    FILE *f = fopen(pcui::path_utf8(g_part).c_str(), "wb");
    if (!f) return false;
    fprintf(f, "# FFNY test fight, version %d\n# system: %s on %s, build %d\n", FORMAT, system_name(), processor(), updater_local_build());
    arith_print(head_line, f);
    fclose(f);
    if (!write_input(scratch / "input.txt")) return false;

    clear_switches();
    put_env("DEFJAM_DATA", pcui::path_utf8(scratch));         // the save area; the game's files stay where they are
    put_env("RECOMP_SETTINGS", "none");
    put_env("RECOMP_PAD_HOST", "0");
    put_env("RECOMP_NO_UPDATE_CHECK", "1");
    put_env("RECOMP_PRESENT_PACING", "1");
    put_env("RECOMP_ASPECT", "4:3");
    put_env("RECOMP_UNLOCK_ALL", "0");
    put_env("RECOMP_START_COUNTDOWN", "0");
    put_env("RECOMP_SKIP_INTRO", "1");
    put_env("RECOMP_SKIP_FILES", "movies\\eagames.mad;movies\\thx.mad;movies\\intro.mad");
    // past the title and the memory-card notice, then nothing more: the match starts by itself from the main menu
    std::string presses = "start:14:14.3,start:17:17.3";
    for (int t = 20; t < 90; t += 3) presses += ",a:" + std::to_string(t) + ":" + std::to_string(t) + ".3";
    put_env("RECOMP_SCRIPT_ANCHOR", "getscreeninfo(intmain/prestart");
    put_env("RECOMP_PAD_SCRIPT", presses + ",@getscreeninfo(intmain/mainmenu,back:9999:9999.3");
    put_env("RECOMP_AUTOMATCH", "type=0,venue=1,f0=55,p0=0,f1=22,p1=-1");
    put_env("RECOMP_TEST_OBSERVATIONS", "1");
    put_env("RECOMP_TEST_RNG_SEED", "20261006");
    put_env("RECOMP_TEST_ISOLATE_CROWD", "1");
    put_env("RECOMP_TEST_INPUT", pcui::path_utf8(scratch / "input.txt"));
    put_env("RECOMP_TEST_STEP_HASH", pcui::path_utf8(g_part));
    return true;
}

void finish(long long steps, const char *why)
{
    std::error_code ec;
    if (FILE *f = fopen(pcui::path_utf8(g_part).c_str(), "ab")) {
        // where arm64 and x86 could still part: the bits of the NaN such an operation gives
        fprintf(f, "# invalid operations: in %lld steps, first in step %lld\n# end: %lld steps, %s\n", g_invalid_steps,
                g_invalid_first, steps, why);
        fclose(f);
    }
    fs::remove(g_final, ec);
    fs::rename(g_part, g_final, ec);
    if (ec) { ec.clear(); fs::copy_file(g_part, g_final, fs::copy_options::overwrite_existing, ec); }
    fprintf(stderr, "[TEST-FIGHT] %lld steps (%s): %s%s\n", steps, why, pcui::path_utf8(g_final).c_str(), ec ? " could not be written" : "");
    if (!ec && !getenv("FFNY_TEST_FIGHT_QUIET")) pcui::open_path(pcui::path_utf8(g_final), true);
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32)
    ExitProcess(ec ? 1 : 0);
#else
    _exit(ec ? 1 : 0);
#endif
}
void watch(long long step, unsigned phase, int hashed)
{
    if (!hashed) {
        fight_check_pin_generator((uint32_t)step);
        return;
    }
    if (arith_invalid_since()) {
        g_invalid_steps++;
        if (!g_invalid_first) g_invalid_first = step;
    }
    if (phase >= 2 && !g_decided) g_decided = step;
    if (step >= STEPS) finish(step, "a minute");
    if (g_decided && step >= g_decided + AFTER_DECIDED) finish(step, "the fight was decided");
}
} // namespace

void fight_check_begin(int asked)
{
    if (!asked) return;
    if (prepare()) {
        fight_check_watch = watch;
        return;
    }
    fprintf(stderr, "[TEST-FIGHT] its folder could not be written\n");
    fflush(stderr);
    exit(1);
}

int fight_check_start(void)
{
#if defined(_WIN32)
    static wchar_t exe[32768];
    std::wstring line;
    STARTUPINFOW si = {};
    PROCESS_INFORMATION pi = {};
    if (!GetModuleFileNameW(nullptr, exe, 32768)) return 0;
    line = L"\"" + std::wstring(exe) + L"\" --no-launcher --fight-check";
    si.cb = sizeof(si);
    if (!CreateProcessW(exe, &line[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
#else
    char exe[4096];
#if defined(__APPLE__)
    uint32_t n = sizeof(exe);
    if (_NSGetExecutablePath(exe, &n)) return 0;
#else
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return 0;
    exe[n] = 0;
#endif
    pc_input_stop();            // the controllers and the online session end with this program image
    netplay_stop();
    fflush(stdout);
    fflush(stderr);
    char *const args[] = { exe, (char *)"--no-launcher", (char *)FLAG, nullptr };
    execv(exe, args);
    return 0;
#endif
}
