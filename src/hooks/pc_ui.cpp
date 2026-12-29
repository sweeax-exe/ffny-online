// The settings screen, shared by the launcher and the in-game overlay, and the overlay itself.
//
// One screen edits settings.ini through the settings library, so a change made here is the value
// everywhere (the file, the hotkeys, the other front end), and is saved as it is made. The overlay
// draws over the picture in the presentation step (toolkit d3d8_present_set_overlay) and takes the
// keyboard and mouse from the window; while it is open the game is polled at rest. The launcher
// (pc_launcher.cpp) is the same screen in a window of its own before the game starts.
//
// Threads: the window's thread delivers input events, the thread that presents draws. One lock keeps
// them out of ImGui at the same time. Nothing here touches ImGui while the overlay is closed except
// to look for its hotkeys.

#define _CRT_SECURE_NO_WARNINGS
#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#else
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <chrono>
#include <mutex>
#include <SDL3/SDL.h>
#endif
#if defined(_WIN32) && defined(XBOXRECOMP_HAVE_SDL3)
#include <SDL3/SDL.h>       // the pads' types, for the button icons (pc_ui_button_icons)
#endif
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <sstream>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <vector>
#include <map>
#include "pc_ui_model.h"
#include "text_fold.h"
#include "pc_mods.h"
#include "pc_ui_theme.h"
#include "pc_ui_actions.h"
#include "pc_launcher_home.h"
#include "pc_content.h"
#include "mods_master_logic.h"
#include "content_update.h"
#include "content_release.h"

#include "imgui.h"
#include "imgui_internal.h"     // SetKeyOwner: F9's box keeps the keys from the screens under it
#if defined(_WIN32)
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#else
#include "imgui_impl_vulkan.h"
#endif

extern "C" {
#include "recomp_settings.h"
#include "recorder.h"
#include "recording_mode.h"
#include "scene_launcher.h"
#include "dev_module.h"
#include "input_host.h"
#include "input_map.h"
}
#include "pc_input.h"
#include "pc_settings.h"
#include "pc_ui.h"
#include "pc_ui_internal.h"
#include "netplay.h"
#include "netplay_servers.h"
#include "rollback.h"
#include "fight_check.h"
#include "account.h"
#include "sign_in_qr.h"
#include "account_pw.h"
#include "social.h"
#include "bug_report.h"
#include "report_chord.h"
#include "voice.h"
#include "online_screen.h"
#include "rts_social_rules.h"
#include "rts.h"
#include "hd_build.h"
#include "updater.h"
#include "online_platform.h"
#include "beta_files.h"
#include "run_end.h"
#include "next_song.h"
#include "button_glyphs.h"
#if FFNY_PLATFORMS
#include "platform_label.h"
#endif
extern "C" int texture_pack_active(void);      // xboxrecomp/src/nv2a/texture_pack.c
#if defined(_WIN32)
extern "C" void d3d11_translator_f9(void);      // d3d11_translator.c: a picture report
#endif

// Whether this build can play online: Windows, and elsewhere once DEFJAM_ONLINE_POSIX builds it in. Without it (the
// Mac, so far) the launcher shows no account, cloud, voice, crash report or community content, and says why.
#ifndef FFNY_ONLINE_BUILT
#if defined(_WIN32) || (defined(DEFJAM_ONLINE_POSIX) && DEFJAM_ONLINE_POSIX)
#define FFNY_ONLINE_BUILT 1
#else
#define FFNY_ONLINE_BUILT 0
#endif
#endif
static constexpr bool k_online_built = FFNY_ONLINE_BUILT;
#if defined(__APPLE__)
#define OFFLINE_LINE "This copy was built without online play."
#elif defined(__linux__)
#define OFFLINE_LINE "Online play on Linux is coming later."
#else
#define OFFLINE_LINE "This version has no online play yet."
#endif

#ifndef DEFJAM_VERSION
#define DEFJAM_VERSION "dev"
#endif

// ---- the lock -------------------------------------------------------------------------------

#if defined(_WIN32)
typedef ULONGLONG UiTick;
static UiTick ui_ticks() { return GetTickCount64(); }

static CRITICAL_SECTION g_cs;
static INIT_ONCE g_cs_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_cs(PINIT_ONCE, PVOID, PVOID *)
{
    InitializeCriticalSection(&g_cs);
    return TRUE;
}

void ui_lock()
{
    InitOnceExecuteOnce(&g_cs_once, init_cs, nullptr, nullptr);
    EnterCriticalSection(&g_cs);
}

void ui_unlock() { LeaveCriticalSection(&g_cs); }
#else
typedef unsigned long long UiTick;
static UiTick ui_ticks()
{
    using namespace std::chrono;
    return (UiTick)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// Recursive, like a critical section: a setting changed inside the screen calls back into it.
static std::recursive_mutex g_mutex;
void ui_lock() { g_mutex.lock(); }
void ui_unlock() { g_mutex.unlock(); }
#endif

// ---- small helpers --------------------------------------------------------------------------

static RecompSetting *find(const char *section, const char *key)
{
    return recomp_settings_find(section, key);
}

static std::string get_text(const char *section, const char *key)
{
    char buf[RECOMP_SETTING_TEXT_MAX];
    recomp_settings_get_text(section, key, buf, sizeof(buf), "");
    return buf;
}

static void commit()
{
    pcui::clear_action_status();
    pc_settings_save();
}
static UiMode g_mode = UI_LAUNCHER;
struct UiTestTarget
{
    ImVec2 center;
    bool visible;
};
static std::map<std::string, UiTestTarget> g_targets;
static std::string g_reveal_target;
static std::string g_help;
void ui_target(const char *name)
{
    if (!getenv("RECOMP_LAUNCHER_SCRIPT"))
        return;
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImVec2 center((a.x + b.x) * .5f, (a.y + b.y) * .5f);
    auto *draw = ImGui::GetWindowDrawList();
    ImVec2 lo = draw->GetClipRectMin(), hi = draw->GetClipRectMax();
    bool visible =
        ImGui::IsItemVisible() && center.x >= lo.x && center.y >= lo.y && center.x < hi.x && center.y < hi.y;
    g_targets[name] = {center, visible};
    if (g_reveal_target == name && !visible)
        ImGui::SetScrollHereY(.5f);
}
bool ui_test_target(const char *name, float *x, float *y)
{
    auto it = g_targets.find(name);
    if (it == g_targets.end() || !it->second.visible)
    {
        g_reveal_target = name;
        return false;
    }
    g_reveal_target.clear();
    *x = it->second.center.x;
    *y = it->second.center.y;
    return true;
}

static const char *k_control_labels[INPUT_CONTROL_COUNT] = {
    "D-pad up",
    "D-pad down",
    "D-pad left",
    "D-pad right",
    "Start",
    "Back",
    "Left stick click",
    "Right stick click",
    "A",
    "B",
    "X",
    "Y",
    "Black",
    "White",
    "Left trigger",
    "Right trigger",
    "Left stick up",
    "Left stick down",
    "Left stick left",
    "Left stick right",
    "Right stick up",
    "Right stick down",
    "Right stick left",
    "Right stick right",
};

static const char *friendly(const char *section, const char *key)
{
    struct Label { const char *section, *key, *text; };
    static const Label labels[] = {
        {"language", "pack", "Language mod"},
        {"language", "story_subtitles", "Story cutscene subtitles"},
        {"language", "game", "Game language"},
        {"display", "fullscreen", "Full screen"},
        {"display", "window_width", "Window width"},
        {"display", "window_height", "Window height"},
        {"display", "aspect", "Picture shape"},
        {"display", "render_scale", "Render scale"},
        {"display", "filter", "Scaling filter"},
        {"display", "vsync", "Vsync"},
        {"display", "gamma", "Game brightness curve"},
        {"display", "brightness", "Brightness"},
        {"display", "vignette", "Vignette"},
        {"display", "vignette_strength", "Vignette strength (%)"},
        {"display", "crowd_near", "Crowd near the camera"},
        {"display", "widescreen_hud", "Fight HUD position"},
        {"display", "widescreen_cutscenes", "Story cutscenes"},
        {"display", "widescreen_side_fill", "Beside 4:3 pictures"},
        {"display", "widescreen_fov_cap", "Widest field of view (degrees)"},
        {"display", "anti_aliasing", "Anti-aliasing"},
        {"display", "sharpen", "Sharpening"},
        {"display", "anisotropy", "Anisotropic filtering"},
        {"textures", "enabled", "Use HD texture packs"},
        {"textures", "packs", "Pack folders"},
        {"textures", "cache_mb", "Texture memory budget (MiB)"},
        {"textures", "dump", "Capture source textures"},
        {"textures", "dump_limit", "Maximum new captures"},
        {"input", "keyboard_player", "Keyboard and mouse play as"},
        {"input", "ports", "Controller ports"},
        {"input", "backend", "Pad backend"},
        {"input", "rumble", "Rumble strength"},
        {"input", "rumble_floor", "Weakest rumble pulse"},
        {"input", "rumble_min_ms", "Shortest rumble pulse (ms)"},
        {"input", "rumble_on_connect", "Buzz a pad when it connects"},
        {"input", "hide_cursor", "Hide the pointer when idle"},
        {"input", "confine_cursor", "Keep the pointer in the window (full screen)"},
        {"gamepad", "left_deadzone", "Left stick dead zone"},
        {"gamepad", "right_deadzone", "Right stick dead zone"},
        {"gamepad", "trigger_threshold", "Trigger threshold"},
        {"gamepad", "button_threshold", "Button threshold"},
        {"gamepad", "left_stick", "Left stick comes from"},
        {"gamepad", "right_stick", "Right stick comes from"},
        {"launcher", "skip", "Skip the launcher at start"},
        {"content", "community_offline", "Community content in offline play"},
        {"ui", "scale", "Text and control size"},
        {"debug", "unlock_all", "Unlock everything (offline)"},
        {"debug", "skip_intro", "Skip startup movies and legal screen"},
        {"ui", "overlay_pad", "Overlay pad buttons"},
        {"ui", "overlay_key", "Overlay key"},
        {"ui", "button_icons", "Button icons"},
        {"online", "name", "Your name"},
        {"online", "input_delay", "Input delay (steps)"},
        {"online", "rollback", "Rollback netcode (beta)"},
        {"online", "rollback_choice", "Rollback"},
        {"online", "rollback_mac", "Rollback on this Mac (beta)"},
        {"online", "crossplay_android", "Play with Android players"},
        {"online", "p2p_direct", "Direct connection (P2P) in 1v1 fights"},
        {"online", "quick_max_ping", "Quick Match max ping"},
        {"online", "quick_far", "Allow far opponents"},
        {"gameplay", "offline_countdown", "Start countdown in offline fights"},
        {"gameplay", "slow_motion", "Slow motion in offline fights"},
        {"recording", "key", "Recording mode key"},
        {"recording", "pad", "Recording mode pad buttons"},
        {"online", "voice", "Voice chat"},
        {"online", "voice_key", "Push-to-talk key"},
        {"audio", "next_song_key", "Next song key"},
        {"audio", "next_song_pad", "Next song on the controller"},
        {"audio", "prev_song_key", "Previous song key"},
        {"audio", "prev_song_pad", "Previous song on the controller"},
        {"online", "voice_pad", "Push-to-talk on the controller"},
        {"online", "voice_volume", "Voices volume (%)"},
        {"online", "voice_mic_volume", "Microphone volume (%)"},
        {"online", "voice_auto_level", "Level my microphone"},
        {"online", "discord_status", "Discord status"},
        {"online", "hill_watch", "Watch fights while waiting"},
        {"online", "run_end_reports", "Help us find crashes"},
        {"online", "perfect_banner", "PERFECT banner"},
        {"online", "name_tags", "Player names in the fight"},
        {"online", "delay_display", "Show the input delay"},
        {"debug", "record", "Record play-tests"},
        {"debug", "mark_key", "Mark key"},
        {"debug", "mark_pad", "Mark pad buttons"},
        {"debug", "record_fps", "Pictures kept a second"},
        {"debug", "record_seconds", "Seconds kept before a mark"},
        {"debug", "record_audio", "Keep the sound"},
        {"debug", "record_game_state", "Log fighters and match events"},
        {"debug", "auto_bundle_hitch_ms", "Bundle a hitch longer than (ms)"},
        {"debug", "hang_seconds", "Bundle a hang after (s)"},
        {"debug", "keep_sessions", "Sessions kept whole"},
        {"debug", "record_guest_ram", "Crash bundles hold game memory"},
    };
    for (const Label &l : labels)
        if (!strcmp(l.section, section) && !strcmp(l.key, key)) return l.text;
    return key;
}

// ---- restart-needed tracking ----------------------------------------------------------------

struct StartValue { std::string section, key, text; };
static std::vector<StartValue> g_start_values;

static std::string value_text(const RecompSetting *s)
{
    char buf[RECOMP_SETTING_TEXT_MAX];
    return recomp_settings_format(s, s->stored, buf, sizeof(buf));
}

static void remember_start_values()
{
    if (!g_start_values.empty()) return;
    for (size_t i = 0; i < recomp_settings_count(); i++) {
        RecompSetting *s = recomp_settings_at(i);
        if ((s->flags & RECOMP_SETTING_RESTART) ||
            (!strcmp(s->section, "display") && !strcmp(s->key, "aspect")))
            g_start_values.push_back({ s->section, s->key, value_text(s) });
    }
}

static std::string restart_needed()
{
    std::string out;
    for (const StartValue &v : g_start_values) {
        RecompSetting *s = find(v.section.c_str(), v.key.c_str());
        if (s && value_text(s) != v.text) {
            if (v.key == "aspect")
            {
                int before = 0;
                for (int i = 0; s->choices[i]; i++)
                    if (v.text == s->choices[i])
                        before = i;
                if (!pcui::aspect_next_launch(before, s->stored))
                    continue;
            }
            if (!out.empty()) out += ", ";
            out += friendly(v.section.c_str(), v.key.c_str());
        }
    }
    return out;
}

// ---- learning a key or a pad button ------------------------------------------------------------

namespace {

struct Capture {
    enum Kind { NONE, KEY, PAD } kind = NONE;
    std::string section, key;       // the setting that gets the result
    bool append = false;            // keyboard bindings take up to four keys; others take one
    UiTick armed_at = 0;
};

Capture g_capture;
bool g_pad_prev[INPUT_SRC_COUNT];

void capture_start(Capture::Kind kind, const char *section, const char *key, bool append)
{
    g_capture.kind = kind;
    g_capture.section = section;
    g_capture.key = key;
    g_capture.append = append;
    g_capture.armed_at = ui_ticks() + 250;     // the click that started it is not the answer
    memset(g_pad_prev, 1, sizeof(g_pad_prev));       // a button already down does not count
}

void capture_cancel() { g_capture.kind = Capture::NONE; }

void capture_commit_key(int vk)
{
    const char *raw_name = xbox_InputMap_KeyName(vk);
    if (!raw_name) return;
    std::string name = raw_name;
    if (name.size() > 1) name[0] = (char)toupper((unsigned char)name[0]);     // "space" -> "Space"
    std::string text = name;
    if (g_capture.append) {
        std::string old = get_text(g_capture.section.c_str(), g_capture.key.c_str());
        InputBindings b;
        memset(&b, 0, sizeof(b));
        xbox_InputMap_BindingsParse(&b, 0, old.c_str());
        for (int i = 0; i < b.count[0]; i++)
            if (b.key[0][i] == vk) { capture_cancel(); return; }       // already there
        if (b.count[0] >= INPUT_BINDINGS_PER_CONTROL) { capture_cancel(); return; }
        if (!old.empty() && old != "none") text = old + ", " + name;
    }
    recomp_settings_set_text(g_capture.section.c_str(), g_capture.key.c_str(), text.c_str());
    commit();
    capture_cancel();
}

} // namespace

bool ui_capturing() { return g_capture.kind != Capture::NONE; }

#if defined(_WIN32)
bool ui_capture_message(HWND, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_capture.kind != Capture::KEY) return false;
    bool armed = ui_ticks() >= g_capture.armed_at;
    switch (msg) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        int vk = pc_input_vk_from_message(wp, lp);
        if (vk == VK_ESCAPE) { capture_cancel(); return true; }
        if (armed && vk != VK_F11 && vk != VK_MENU) capture_commit_key(vk);
        return true;
    }
    case WM_KEYUP: case WM_SYSKEYUP: case WM_CHAR: case WM_SYSCHAR:
        return true;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN:     // clicks are the menu's: the left and right buttons have buttons of their own
        return false;
    case WM_MBUTTONDOWN: if (armed) capture_commit_key(VK_MBUTTON); return true;
    case WM_XBUTTONDOWN:
        if (armed) capture_commit_key(HIWORD(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2);
        return true;
    case WM_MOUSEWHEEL:
        if (armed) capture_commit_key(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? XBOX_VK_WHEEL_UP : XBOX_VK_WHEEL_DOWN);
        return true;
    }
    return false;
}
#else
bool ui_capture_sdl_event(const SDL_Event *e)
{
    if (g_capture.kind != Capture::KEY) return false;
    bool armed = ui_ticks() >= g_capture.armed_at;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        int vk = host_posix_vk_from_scancode(e->key.scancode);
        if (vk == VK_ESCAPE) { capture_cancel(); return true; }
        if (armed && vk && !e->key.repeat && vk != VK_F11 && vk != VK_MENU && vk != 0xA4 && vk != 0xA5)
            capture_commit_key(vk);
        return true;
    }
    case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT:
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        // Clicks are the menu's: the left and right buttons have buttons of their own.
        if (e->button.button == SDL_BUTTON_MIDDLE) { if (armed) capture_commit_key(VK_MBUTTON); return true; }
        if (e->button.button == SDL_BUTTON_X1) { if (armed) capture_commit_key(VK_XBUTTON1); return true; }
        if (e->button.button == SDL_BUTTON_X2) { if (armed) capture_commit_key(VK_XBUTTON2); return true; }
        return false;
    case SDL_EVENT_MOUSE_WHEEL:
        if (armed && e->wheel.y != 0)
            capture_commit_key(e->wheel.y > 0 ? XBOX_VK_WHEEL_UP : XBOX_VK_WHEEL_DOWN);
        return true;
    }
    return false;
}
#endif

// Pads: the first button pressed on any of them becomes the answer.
static void capture_poll_pad()
{
    if (g_capture.kind != Capture::PAD) return;
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (!xbox_HostInputRawPad(slot, &raw)) continue;
        for (int s = INPUT_SRC_SOUTH; s < INPUT_SRC_COUNT; s++) {
            bool down = raw.src[s] >= 16384;
            if (down && !g_pad_prev[s] && ui_ticks() >= g_capture.armed_at) {
                recomp_settings_set_text(g_capture.section.c_str(), g_capture.key.c_str(), xbox_InputMap_SourceName(s));
                commit();
                capture_cancel();
                return;
            }
            g_pad_prev[s] = down;
        }
    }
}

// ---- pads drive the menu --------------------------------------------------------------------------

void ui_feed_gamepad(bool focused)
{
    ImGuiIO &io = ImGui::GetIO();
    InputRaw all;
    memset(&all, 0, sizeof(all));
    // Pads are read whatever window is in front (XInput): a launcher behind FFNY Studio or a test fight must
    // not take their presses, or every A pressed there activates the launcher's focused button (the Studio
    // card's Open started Studio again on each press). Unfocused, the pads count as released.
    for (int slot = 0; focused && slot < 4; slot++) {
        InputRaw raw;
        if (!xbox_HostInputRawPad(slot, &raw)) continue;
        for (int s = 0; s < INPUT_SRC_COUNT; s++)
            if (raw.src[s] > all.src[s]) all.src[s] = raw.src[s];
    }
    {   // tests: the quick-chat test's presses, as if on a pad (online_screen.h)
        int b = 0;
        float lx = 0, ly = 0;
        if (online_screen::test_pad(&b, &lx, &ly)) {
            auto put = [&](int src, float v) { if (v > 0 && (int)(v * 32767) > all.src[src]) all.src[src] = (int16_t)(v * 32767); };
            if (b & 1) put(online_screen::test_pad_r3() ? INPUT_SRC_RIGHT_STICK_CLICK : INPUT_SRC_LEFT_STICK_CLICK, 1.0f);
            if (b & 2) put(INPUT_SRC_SOUTH, 1.0f);
            put(INPUT_SRC_LSTICK_RIGHT, lx);
            put(INPUT_SRC_LSTICK_LEFT, -lx);
            put(INPUT_SRC_LSTICK_DOWN, ly);
            put(INPUT_SRC_LSTICK_UP, -ly);
        }
    }
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    auto key = [&](ImGuiKey k, int src) { io.AddKeyEvent(k, all.src[src] >= 16384); };
    auto analog = [&](ImGuiKey k, int src) {
        float v = all.src[src] / 32767.0f;
        io.AddKeyAnalogEvent(k, v > 0.25f, v > 0.25f ? v : 0.0f);
    };
    // Detecting a button for a binding must not also press the menu.
    bool detecting = g_capture.kind == Capture::PAD;
    if (detecting) {
        for (int k = ImGuiKey_GamepadStart; k <= ImGuiKey_GamepadRStickRight; k++) io.AddKeyEvent((ImGuiKey)k, false);
        return;
    }
    key(ImGuiKey_GamepadDpadUp, INPUT_SRC_DPAD_UP);      key(ImGuiKey_GamepadDpadDown, INPUT_SRC_DPAD_DOWN);
    key(ImGuiKey_GamepadDpadLeft, INPUT_SRC_DPAD_LEFT);  key(ImGuiKey_GamepadDpadRight, INPUT_SRC_DPAD_RIGHT);
    key(ImGuiKey_GamepadFaceDown, INPUT_SRC_SOUTH);      key(ImGuiKey_GamepadFaceRight, INPUT_SRC_EAST);
    key(ImGuiKey_GamepadFaceLeft, INPUT_SRC_WEST);       key(ImGuiKey_GamepadFaceUp, INPUT_SRC_NORTH);
    key(ImGuiKey_GamepadL1, INPUT_SRC_LEFT_SHOULDER);    key(ImGuiKey_GamepadR1, INPUT_SRC_RIGHT_SHOULDER);
    key(ImGuiKey_GamepadStart, INPUT_SRC_START);         key(ImGuiKey_GamepadBack, INPUT_SRC_BACK);
    analog(ImGuiKey_GamepadL2, INPUT_SRC_LEFT_TRIGGER);  analog(ImGuiKey_GamepadR2, INPUT_SRC_RIGHT_TRIGGER);
    analog(ImGuiKey_GamepadLStickUp, INPUT_SRC_LSTICK_UP);     analog(ImGuiKey_GamepadLStickDown, INPUT_SRC_LSTICK_DOWN);
    analog(ImGuiKey_GamepadLStickLeft, INPUT_SRC_LSTICK_LEFT); analog(ImGuiKey_GamepadLStickRight, INPUT_SRC_LSTICK_RIGHT);
    // the stick clicks and the right stick: the online screens' quick-chat wheel (L3, or R3 when L3 is
    // push-to-talk) and a spectator's fight chat (R3 when BACK is push-to-talk); ImGui's own navigation
    // does not use them
    key(ImGuiKey_GamepadL3, INPUT_SRC_LEFT_STICK_CLICK); key(ImGuiKey_GamepadR3, INPUT_SRC_RIGHT_STICK_CLICK);
    analog(ImGuiKey_GamepadRStickUp, INPUT_SRC_RSTICK_UP);     analog(ImGuiKey_GamepadRStickDown, INPUT_SRC_RSTICK_DOWN);
    analog(ImGuiKey_GamepadRStickLeft, INPUT_SRC_RSTICK_LEFT); analog(ImGuiKey_GamepadRStickRight, INPUT_SRC_RSTICK_RIGHT);
}

// ---- context, fonts, style -----------------------------------------------------------------------

// Beyond the display's own scaling, a window much bigger than the game's 1280x960 default (full screen
// on a large monitor) gets bigger text, so the screen is as easy to read as it is in a window.
static float g_extra_scale = 1.0f;

static float display_scale(UiWindow window)
{
    float dpi = g_extra_scale;
#if defined(_WIN32)
    if (window) {
        UINT d = GetDpiForWindow(window);
        if (d) dpi *= d / 96.0f;
    }
#else
    // The window's points are not its pixels on a Retina display, and the screen is drawn in points
    // (the launcher) or already sized by the picture's height (the overlay): nothing to add.
    (void)window;
#endif
    int percent = recomp_settings_get("ui", "scale", 100);
    return dpi * (percent / 100.0f);
}

static float g_scale_applied;

// The palette: near-black panels, Def Jam red for actions and selection, gold for highlights.
static const ImVec4 k_red(0.78f, 0.06f, 0.16f, 1.0f), k_red_hi(0.90f, 0.16f, 0.25f, 1.0f), k_red_lo(0.58f, 0.04f, 0.12f, 1.0f);
static const ImVec4 k_gold(0.96f, 0.72f, 0.20f, 1.0f);
static const ImVec4 k_bg(0.055f, 0.055f, 0.065f, 1.0f), k_panel(0.085f, 0.085f, 0.10f, 1.0f), k_sidebar(0.045f, 0.045f, 0.055f, 1.0f);
static ImFont *g_font_bold, *g_font_black;     // Segoe UI Bold / Black when present
static ImFont *g_font_display;                 // Anton (ffny-branding/fonts) for the launcher's headings and PLAY

void ui_apply_scale(UiWindow window)
{
    float s = display_scale(window);
    float &applied = g_scale_applied;
    ImGuiStyle &style = ImGui::GetStyle();
    if (s == applied) return;
    applied = s;
    style = ImGuiStyle();
    ImGui::StyleColorsDark();
    style.WindowRounding = 8.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 5.0f;
    style.PopupRounding = 6.0f;
    style.TabRounding = 5.0f;
    style.GrabRounding = 5.0f;
    style.ScrollbarRounding = 6.0f;
    style.FramePadding = ImVec2(10, 6);
    style.ItemSpacing = ImVec2(10, 8);
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 0.0f;
    style.SeparatorTextBorderSize = 2.0f;
    style.SeparatorTextPadding = ImVec2(0, 4);
    ImVec4 *c = style.Colors;
    c[ImGuiCol_Text] = ImVec4(0.93f, 0.93f, 0.94f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.55f, 0.60f, 1.0f);
    c[ImGuiCol_WindowBg] = k_bg;
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.10f, 0.12f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.07f);
    c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.14f, 0.17f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.19f, 0.23f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.23f, 0.23f, 0.28f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(k_red.x, k_red.y, k_red.z, 0.45f);
    c[ImGuiCol_HeaderHovered] = ImVec4(k_red.x, k_red.y, k_red.z, 0.70f);
    c[ImGuiCol_HeaderActive] = k_red;
    c[ImGuiCol_Tab] = ImVec4(0.14f, 0.14f, 0.17f, 1.0f);
    c[ImGuiCol_TabHovered] = k_red_hi;
    c[ImGuiCol_TabSelected] = k_red;
    c[ImGuiCol_TabSelectedOverline] = k_gold;
    c[ImGuiCol_Button] = ImVec4(0.17f, 0.17f, 0.21f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.25f, 0.25f, 0.30f, 1.0f);
    c[ImGuiCol_ButtonActive] = k_red;
    c[ImGuiCol_CheckMark] = k_gold;
    c[ImGuiCol_SliderGrab] = k_red_hi;
    c[ImGuiCol_SliderGrabActive] = k_gold;
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
    c[ImGuiCol_NavCursor] = k_gold;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    style.ScaleAllSizes(s);
    style.FontScaleMain = s;
}

// Anton (SIL Open Font License, ffny-branding/fonts/ in the source tree, beside branding/) for the
// launcher's headings and PLAY; without it they use the heaviest system cut.
static ImFont *load_display_font(ImGuiIO &io)
{
    static const char relative[] = "ffny-branding/fonts/Anton-Regular.ttf";
    char path[1100];
    snprintf(path, sizeof(path), "%s", relative);
#if defined(_WIN32)
    char dir[MAX_PATH];
    bool found = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
    DWORD n = found ? 0 : GetModuleFileNameA(nullptr, dir, MAX_PATH);
    for (int up = 0; !found && n && n < MAX_PATH && up <= 4; up++) {
        char *slash = strrchr(dir, '\\');
        if (!slash) break;
        *slash = 0;
        snprintf(path, sizeof(path), "%s\\%s", dir, relative);
        found = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
    }
#else
    struct stat st;
    bool found = stat(path, &st) == 0;
    const char *base = found ? nullptr : SDL_GetBasePath();
    for (int up = 0; !found && base && up <= 4; up++) {
        std::string dir = base;
        for (int i = 0; i < up; i++) dir += "../";
        snprintf(path, sizeof(path), "%s%s", dir.c_str(), relative);
        found = stat(path, &st) == 0;
    }
#endif
    return found ? io.Fonts->AddFontFromFileTTF(path, 17.0f) : nullptr;
}

void ui_context_begin(UiWindow window)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    pcui::clear_action_status();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigNavCaptureKeyboard = true;
    g_scale_applied = 0.0f;                 // a new context has not been styled yet
    // The system's UI font reads better than the built-in one at small sizes.
#if defined(_WIN32)
    char windows[MAX_PATH];
    g_font_bold = g_font_black = nullptr;
    if (GetWindowsDirectoryA(windows, sizeof(windows))) {
        // The first font added is the default; the heavier cuts are for headings and the Play button.
        static const char *const files[] = { "segoeui.ttf", "segoeuib.ttf", "seguibl.ttf" };
        ImFont **slots[] = { nullptr, &g_font_bold, &g_font_black };
        for (int i = 0; i < 3; i++) {
            char font[MAX_PATH + 32];
            snprintf(font, sizeof(font), "%s\\Fonts\\%s", windows, files[i]);
            if (GetFileAttributesA(font) == INVALID_FILE_ATTRIBUTES) continue;
            ImFont *f = io.Fonts->AddFontFromFileTTF(font, 17.0f);
            if (slots[i]) *slots[i] = f;
        }
    }
#else
    struct stat st;
    g_font_bold = g_font_black = nullptr;
    // Installed by the Linux setup beside the source tree, the working directory (scripts/linux_payload.py
    // stage_fonts); its bold cut is for the headings.
    if (stat("../deps/fonts/D-DIN.ttf", &st) == 0 && io.Fonts->AddFontFromFileTTF("../deps/fonts/D-DIN.ttf", 17.0f) &&
        stat("../deps/fonts/D-DIN-Bold.ttf", &st) == 0)
        g_font_bold = io.Fonts->AddFontFromFileTTF("../deps/fonts/D-DIN-Bold.ttf", 17.0f);
    static const char *const fonts[] = {
        "/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    };
    for (const char *font : fonts)
        if (io.Fonts->Fonts.Size == 0 && stat(font, &st) == 0 && io.Fonts->AddFontFromFileTTF(font, 17.0f)) break;
#if defined(__APPLE__)
    if (!g_font_bold && io.Fonts->Fonts.Size && stat("/System/Library/Fonts/Supplemental/Arial Bold.ttf", &st) == 0)
        g_font_bold = io.Fonts->AddFontFromFileTTF("/System/Library/Fonts/Supplemental/Arial Bold.ttf", 17.0f);
#endif
#endif
    if (io.Fonts->Fonts.Size == 0) io.Fonts->AddFontDefault();     // the first font stays the default
    g_font_display = load_display_font(io);
    pcui::load_display_font();
    ui_apply_scale(window);
    remember_start_values();
}

void ui_context_end()
{
    ImGui::DestroyContext();
    g_capture.kind = Capture::NONE;
    g_start_values.clear();         // what was changed in the launcher has been applied: the overlay starts afresh
}

// ---- generic setting widgets --------------------------------------------------------------------------

// A hover tooltip for the last item, wrapped: ImGui's own one-line tooltip does not wrap, and the longer
// help texts ran past the right edge of the window and were cut off.
static void item_tooltip(const char *text)
{
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        return;
    const auto &style = ImGui::GetStyle();
    ImVec2 area = ImGui::GetIO().DisplaySize;
    float margin = 8 * style.FontScaleMain;
    float font_size = ImGui::GetFontSize(), minimum_font = std::min(font_size, 17.0f);
    float wrap;
    ImVec2 text_size;
    for (;;)
    {
        ImGui::PushFont(nullptr, font_size / style.FontScaleMain);
        wrap = std::max(1.0f, std::min(ImGui::GetFontSize() * 35.0f,
                                     area.x - 2 * (margin + style.WindowPadding.x)));
        text_size = ImGui::CalcTextSize(text, nullptr, false, wrap);
        if (text_size.y + 2 * style.WindowPadding.y <= area.y - 2 * margin || font_size <= minimum_font)
            break;
        ImGui::PopFont();
        font_size = std::max(minimum_font, font_size * .9f);
    }
    ImVec2 size(text_size.x + 2 * style.WindowPadding.x, text_size.y + 2 * style.WindowPadding.y);
    ImVec2 mouse = ImGui::GetIO().MousePos;
    // ImGui may place a tall tooltip outside the viewport when no side of the pointer fits it.
    ImGui::SetNextWindowPos(ImVec2(
        std::clamp(mouse.x + 12 * style.FontScaleMain, margin, std::max(margin, area.x - margin - size.x)),
        std::clamp(mouse.y + 20 * style.FontScaleMain, margin, std::max(margin, area.y - margin - size.y))));
    if (!ImGui::BeginTooltip())
    {
        ImGui::PopFont();
        return;
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
    ImGui::PopFont();
}

// A bool, integer, choice or text setting as its natural control. Returns true when it changed.
static bool setting_widget(RecompSetting *s, const char *label = nullptr, bool stacked = false)
{
    if (!s)
        return false;
    if (!label)
        label = friendly(s->section, s->key);
    // An explicit pack list enables/disables texture replacements independently of the file switch.
    RecompSetting *packs = find("textures", "packs");
    bool pack_override = !strcmp(s->section, "textures") && !strcmp(s->key, "enabled") && packs &&
                         packs->source == RECOMP_SETTING_FROM_ENV;
    bool quick_field = stacked;
    stacked = stacked || ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 36;
    bool locked = s->source == RECOMP_SETTING_FROM_ENV || pack_override, changed = false;
    int value = pack_override ? packs->value_text[0] != 0 : locked ? s->value : s->stored;
    ImGui::PushID(s);
    const char *control = stacked ? "##value" : label;
    if (stacked)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", label);
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
    }
    if (locked)
        ImGui::BeginDisabled();
    switch (s->type)
    {
    case RECOMP_SETTING_BOOL:
        if (stacked)
        {
            const char *off = !strcmp(s->key, "fullscreen") ? "Windowed" : "Off";
            const char *on = !strcmp(s->key, "fullscreen") ? "Borderless fullscreen" : "On";
            if (ImGui::BeginCombo(control, value ? on : off))
            {
                for (int i = 0; i < 2; i++)
                {
                    if (ImGui::Selectable(i ? on : off, value == i))
                        changed = recomp_settings_set(s->section, s->key, i) > 0;
                    ui_target((std::string(s->section) + "." + s->key + (i ? ".on" : ".off")).c_str());
                }
                ImGui::EndCombo();
            }
        }
        else
        {
            bool v = value != 0;
            if (ImGui::Checkbox(control, &v))
                changed = recomp_settings_set(s->section, s->key, v) > 0;
        }
        break;
    case RECOMP_SETTING_INT: {
        if (!stacked)
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        int v = value;
        if (stacked && !strcmp(s->key, "render_scale"))
        {
            char current[24];
            snprintf(current, sizeof current, "%dx%s", v, v == 2 ? " (default)" : "");
            if (ImGui::BeginCombo(control, current))
            {
                for (int i = 1; i <= 4; i++)
                {
                    char item[24];
                    snprintf(item, sizeof item, "%dx%s", i, i == 2 ? " (default)" : "");
                    if (ImGui::Selectable(item, v == i))
                        changed = recomp_settings_set(s->section, s->key, i) > 0;
                }
                ImGui::EndCombo();
            }
        }
        else if (s->max - s->min > 2000)
        {
            if (ImGui::InputInt(control, &v, 10, 100))
                changed = recomp_settings_set(s->section, s->key, v) > 0;
        }
        else if (pcui::slider_int(control, &v, s->min, s->max))
            changed = recomp_settings_set(s->section, s->key, v) > 0;
        break;
    }
    case RECOMP_SETTING_ENUM:
        if (!stacked)
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    {
        // The stored names (push_to_talk) read with spaces; a few read as their own words.
        auto shown = [s](const char *choice) {
            if (!strcmp(s->key, "crowd_near"))
                return std::string(!strcmp(choice, "fade") ? "Fade (original)" : "Hide");
            if (!strcmp(s->key, "button_icons"))
                return std::string(!strcmp(choice, "auto") ? "Auto (from player 1's controller)" :
                                   !strcmp(choice, "xbox") ? "Xbox" : "PlayStation");
            if (!strcmp(s->key, "rollback_choice"))     // build 110
                return std::string(!strcmp(choice, "on") ? "On (default)" : "Off");
            if (!strcmp(s->key, "quick_max_ping"))      // build 97
                return std::string(!strcmp(choice, "off") ? "Off" : choice) + (strcmp(choice, "off") ? " ms" : "");
            if (!strcmp(s->key, "run_end_reports"))     // build 110
                return std::string(!strcmp(choice, "ask") ? "Ask me" : !strcmp(choice, "on") ? "On" : "Off");
            std::string text = choice;
            std::replace(text.begin(), text.end(), '_', ' ');
            return text;
        };
        if (ImGui::BeginCombo(control, shown(s->choices[value]).c_str()))
        {
            for (int i = 0; s->choices[i]; i++)
                if (ImGui::Selectable(shown(s->choices[i]).c_str(), i == value))
                    changed = recomp_settings_set(s->section, s->key, i) > 0;
            ImGui::EndCombo();
        }
        break;
    }
    case RECOMP_SETTING_STRING: {
        char buf[RECOMP_SETTING_TEXT_MAX];
        snprintf(buf, sizeof buf, "%s", locked ? s->value_text : s->stored_text);
        if (!stacked)
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
        if (ImGui::InputText(control, buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue))
            changed = recomp_settings_set_text(s->section, s->key, buf) > 0;
        break;
    }
    }
    std::string id = std::string(s->section) + "." + s->key;
    ui_target(id.c_str());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused())
        g_help = s->help ? s->help : label;
    if (locked)
        ImGui::EndDisabled();
    if (s->help)
        item_tooltip(s->help);
    if (locked)
    {
        ImGui::TextDisabled("Set for this run by %s", pack_override ? "RECOMP_TEXTURE_PACKS"
                                                      : s->env      ? s->env
                                                                    : "the environment");
    }
    else if (!quick_field && (s->flags & RECOMP_SETTING_RESTART))
    {
        if (!stacked)
            ImGui::SameLine();
        ImGui::TextDisabled(g_mode == UI_LAUNCHER ? "(on Play)" : "(next launch)");
    }
    ImGui::PopID();
    if (changed)
        commit();
    return changed;
}

static void settings_group(const char *section, std::initializer_list<const char *> keys)
{
    for (const char *key : keys) {
        RecompSetting *s = find(section, key);
        if (s) setting_widget(s);
    }
}

// Build 80: cross-play with the community Android port, the PC player's own opt-in (off by default;
// docs/research/crossplay-optin.md). The relay pairs an opted-in PC with Android players only in builds
// it has cleared for cross-play.
// Build 81: the start countdown is online only by default; offline fights have it only with this on (a
// speedrunner's request). Online matches always have it (src/hooks/start_countdown.h).
static void offline_countdown_setting()
{
    settings_group("gameplay", { "offline_countdown" });
    ImGui::TextDisabled("Online matches always have the countdown. Applies from the next fight.");
    // Build 99: the slow motion of big hits, Blazin moves and knockouts, offline only (recording_mode.h)
    settings_group("gameplay", { "slow_motion" });
    ImGui::TextDisabled("Online matches always have slow motion. Applies from the next fight.");
}

// Build 110: the player's Rollback: On / Off ([online] rollback_choice, netplay.c rollback_choice_off). Off on either
// side: that fight plays with input delay; both games decide it from the same START data (P_RTT).
static void rollback_choice_setting()
{
#if defined(__APPLE__)
    // the Mac's trial (rollback.c, system_rolls_back): read at start, so what this session does may differ from the box
    settings_group("online", { "rollback_mac" });
    ImGui::TextDisabled(rollback_in_build() ? "Beta: rollback is on in this session." : "Beta: off, this Mac's fights use input delay. A change applies the next time the game starts.");
#endif
    if (!rollback_in_build()) return;       // nothing to choose
    settings_group("online", { "rollback_choice" });
    ImGui::TextDisabled("Off: always use input delay: steadier, a bit slower to respond.");
}

static void crossplay_setting()
{
    settings_group("online", { "crossplay_android" });
    ImGui::TextDisabled("Off by default. When on, you can be matched with players of the Android port once a "
                        "build is cleared for cross-play. Ranked never mixes platforms.");
}

// Build 90: the direct connection (P2P, docs/research/p2p-optin.md), the player's own opt-in, off by default.
// Turning it on shows the IP notice first and needs "Turn on"; off is at once.
static void p2p_setting()
{
    RecompSetting *s = find("online", "p2p_direct");
    if (!s) return;
    static bool ask;
    bool locked = s->source == RECOMP_SETTING_FROM_ENV, v = (locked ? s->value : s->stored) != 0;
    if (locked) ImGui::BeginDisabled();
    if (ImGui::Checkbox(friendly("online", "p2p_direct"), &v)) {
        if (v) ask = true;
        else recomp_settings_set("online", "p2p_direct", 0);
    }
    if (locked) ImGui::EndDisabled();
    ImGui::TextDisabled("Off by default. Used only when the other player has it on too. The other player's game then "
                        "sees your IP address.");
    if (ask) ImGui::OpenPopup("Turn on the direct connection?");
    if (ImGui::BeginPopupModal("Turn on the direct connection?", &ask, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
        ImGui::TextUnformatted("A direct connection sends the fight's inputs straight between your PC and the other player's, which can be faster than through the server. The other player's game then gets your IP address (and you get theirs). Someone could use it to attack your internet connection (a DDoS), so only turn it on when you accept that. It is used only in 1v1 fights and only when the other player has it on too; if the direct path fails, the fight goes on through the server.");
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Turn on")) {
            recomp_settings_set("online", "p2p_direct", 1);
            ask = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { ask = false; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
}

// ---- window size ----------------------------------------------------------------------------------------

struct WindowSize { int w, h; bool full = false; };    // full: the display's own size, as full screen

// The window sizes worth offering: the display's own modes and the console picture's 4:3 multiples
// (640x480, 1280x960, ...), largest first, each once, and only those whose window -- frame and title
// bar included -- fits the desktop, since a larger one is cut down to the work area anyway (make_window
// in d3d11_translator.c). Off Windows they come from SDL in points, the unit the window size is in there.
static std::vector<WindowSize> window_sizes()
{
    std::vector<WindowSize> out;
    int fit_w = 0, fit_h = 0;      // the largest client area that fits; 0: unknown, nothing filtered
    int native_w = 0, native_h = 0; // the display's current mode
    auto add = [&out](int w, int h) {
        if (w < 640 || h < 480) return;
        for (const WindowSize &s : out)
            if (s.w == w && s.h == h) return;
        out.push_back({ w, h });
    };
#if defined(_WIN32)
    for (DWORD i = 0;; i++) {
        DEVMODEW mode = {};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(nullptr, i, &mode)) break;
        add((int)mode.dmPelsWidth, (int)mode.dmPelsHeight);
    }
    {
        DEVMODEW mode = {};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode)) {
            native_w = (int)mode.dmPelsWidth;
            native_h = (int)mode.dmPelsHeight;
        }
    }
    RECT work, frame = { 0, 0, 0, 0 };
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) && AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE)) {
        fit_w = (work.right - work.left) - (frame.right - frame.left);
        fit_h = (work.bottom - work.top) - (frame.bottom - frame.top);
    }
#else
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    int count = 0;
    if (SDL_DisplayMode **modes = display ? SDL_GetFullscreenDisplayModes(display, &count) : nullptr) {
        for (int i = 0; i < count; i++) add(modes[i]->w, modes[i]->h);
        SDL_free(modes);
    }
    if (const SDL_DisplayMode *mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr) {
        native_w = mode->w;
        native_h = mode->h;
    }
    SDL_Rect usable;
    if (display && SDL_GetDisplayUsableBounds(display, &usable)) {
        fit_w = usable.w;
        fit_h = usable.h - 32;      // SDL does not say how tall the title bar is; leave room for a typical one
    }
#endif
    for (int k = 1; k <= 8; k++) add(640 * k, 480 * k);
    if (fit_w > 0 && fit_h > 0)
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [=](const WindowSize &s) { return s.w > fit_w || s.h > fit_h; }), out.end());
    std::sort(out.begin(), out.end(),
              [](const WindowSize &a, const WindowSize &b) { return a.w != b.w ? a.w > b.w : a.h > b.h; });
    // The display's own size does not fit as a window (title bar, taskbar); it is offered first,
    // as full screen, which fills exactly that.
    if (native_w >= 640 && native_h >= 480) {
        WindowSize full = { native_w, native_h, true };
        out.insert(out.begin(), full);
    }
    return out;
}

static std::string size_label(int w, int h)
{
    char buf[64];
    int a = w, b = h;
    while (b) { int t = a % b; a = b; b = t; }                       // greatest common divisor
    int rw = a ? w / a : 0, rh = a ? h / a : 0;
    if (rw == 8 && rh == 5) { rw = 16; rh = 10; }                  // say 16:10, as monitors are sold
    if (rw > 0 && rh > 0 && rw <= 64 && rh <= 64)
        snprintf(buf, sizeof(buf), "%d x %d  (%d:%d)", w, h, rw, rh);
    else
        snprintf(buf, sizeof(buf), "%d x %d", w, h);
    return buf;
}

// display.window_width and window_height as one choice of the sizes above. A size set by hand or by
// dragging the window that is not in the list is shown as it is, marked as custom, and kept until
// another is chosen. With no list (no display information) the two numbers are edited as before.
static void window_size_widget()
{
    RecompSetting *ws = find("display", "window_width"), *hs = find("display", "window_height");
    RecompSetting *fs = find("display", "fullscreen");
    if (!ws || !hs) return;
    static std::vector<WindowSize> sizes;
    static UiTick listed;
    if (sizes.empty() || ui_ticks() - listed > 5000) {           // a display change is picked up soon enough
        sizes = window_sizes();
        listed = ui_ticks();
    }
    if (sizes.empty()) {
        setting_widget(ws);
        setting_widget(hs);
        return;
    }
    bool locked = ws->source == RECOMP_SETTING_FROM_ENV || hs->source == RECOMP_SETTING_FROM_ENV;
    bool fullscreen = fs && fs->stored != 0;
    int w = ws->stored, h = hs->stored;
    bool listed_now = false;
    const WindowSize *full_entry = nullptr;
    for (const WindowSize &s : sizes) {
        if (s.full) full_entry = &s;
        else if (s.w == w && s.h == h) listed_now = true;
    }
    std::string current = fullscreen && full_entry ? size_label(full_entry->w, full_entry->h) + "  full screen"
                                                   : size_label(w, h) + (listed_now ? "" : "  custom");
    ImGui::PushID("window_size");
    if (locked) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo("Window size", current.c_str())) {
        for (const WindowSize &s : sizes) {
            bool selected = s.full ? fullscreen : !fullscreen && s.w == w && s.h == h;
            std::string label = size_label(s.w, s.h) + (s.full ? "  full screen" : "");
            if (ImGui::Selectable(label.c_str(), selected) && !selected) {
                if (s.full) {
                    recomp_settings_set("display", "fullscreen", 1);
                } else {
                    recomp_settings_set("display", "fullscreen", 0);
                    recomp_settings_set("display", "window_width", s.w);
                    recomp_settings_set("display", "window_height", s.h);
                }
                commit();
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (locked) ImGui::EndDisabled();
    if (locked)
        ImGui::SetItemTooltip("Set by an environment variable for this run.");
    else
        ImGui::SetItemTooltip("The display's own size as full screen, then the sizes that fit on the desktop as a "
                              "window. Dragging the window's edge sets any other size.");
    ImGui::PopID();
}

// ---- the pages ----------------------------------------------------------------------------------------------

static bool packs_available();

// One click for a weak PC (a 30 fps lock cannot be: the fights and online lockstep run per 60 Hz frame).
// Low-end PC: 480p rendering, no anti-aliasing, sharpening or anisotropic filtering, no HD textures and no
// Enhanced graphics (ReShade / DLSS). Default: the table's defaults again, and the HD textures back on when
// packs are installed (setup turns them on). Settings an environment variable holds stay as they are.
static const char *const k_lowend_keys[][2] = {
    { "display", "render_scale" }, { "display", "anti_aliasing" }, { "display", "anisotropy" },
    { "display", "sharpen" },      { "textures", "enabled" },      { "graphics", "enabled" },
};
static bool quality_is_lowend()
{
    return recomp_settings_get("display", "render_scale", 2) == 1 && !recomp_settings_get("display", "anti_aliasing", 1) &&
           !recomp_settings_get("display", "anisotropy", 4) && !recomp_settings_get("display", "sharpen", 30) &&
           !recomp_settings_get("textures", "enabled", 0) && !recomp_settings_get("graphics", "enabled", 0);
}
static void quality_preset_apply(bool lowend)
{
    for (auto &k : k_lowend_keys) {
        RecompSetting *s = find(k[0], k[1]);
        if (!s || s->source == RECOMP_SETTING_FROM_ENV) continue;
        if (lowend) recomp_settings_set(k[0], k[1], !strcmp(k[1], "render_scale") ? 1 : 0);
        else recomp_settings_reset_to_default(k[0], k[1]);
    }
    if (!lowend && find("textures", "enabled") && find("textures", "enabled")->source != RECOMP_SETTING_FROM_ENV &&
        packs_available())
        recomp_settings_set("textures", "enabled", 1);
    commit();
    fprintf(stderr, "[SETTINGS] quality preset: %s\n", lowend ? "low-end PC" : "default");
}
static void quality_presets()
{
    static bool tested;     // RECOMP_TEST_QUALITY_PRESET=lowend|default: a test presses that button once
    if (!tested) {
        tested = true;
        const char *t = getenv("RECOMP_TEST_QUALITY_PRESET");
        if (t && (!strcmp(t, "lowend") || !strcmp(t, "default"))) quality_preset_apply(!strcmp(t, "lowend"));
    }
    const bool low = quality_is_lowend();
    if (low) ImGui::BeginDisabled();
    if (ImGui::Button("Low-end PC")) quality_preset_apply(true);
    if (low) ImGui::EndDisabled();
    ui_target("Low-end PC");
    ImGui::SetItemTooltip("For a weak PC: the Quality settings below at their lightest.");
    ImGui::SameLine();
    if (ImGui::Button("Default")) quality_preset_apply(false);
    ui_target("Default quality");
    ImGui::SetItemTooltip("Render scale, anti-aliasing, anisotropic filtering and sharpening back to their defaults, "
                          "HD textures on again when installed.");
    ImGui::SameLine();
    ImGui::TextDisabled(low ? "Low-end PC is on." : "");
    ImGui::TextWrapped("Low-end PC: renders at 480p with no anti-aliasing, sharpening, anisotropic filtering, HD textures "
                       "or Enhanced graphics. The game still runs at 60 fps; render scale and textures apply next start.");
}

static void page_display()
{
    ImGui::SeparatorText("Quick preset");
    quality_presets();
    ImGui::SeparatorText("Window and picture");
    settings_group("display", { "fullscreen", "window_width", "window_height", "aspect" });
    if (recomp_settings_get("display", "aspect", 0) >= 2) {
        /* A widescreen shape: its own options, under it. */
        ImGui::Indent();
        settings_group("display", { "widescreen_hud", "widescreen_cutscenes", "widescreen_side_fill",
                                    "widescreen_fov_cap" });
        ImGui::TextWrapped("Widescreen (beta): the 3D view gets wider; menus, the HUD and movies keep their shape. "
                           "widescreen (auto) matches your screen (16:9 or 16:10). It starts with the game: choose it "
                           "here before Play, or restart after changing it in the overlay.");
        ImGui::Unindent();
    }
    settings_group("display", { "filter", "vsync" });
    ImGui::SeparatorText("Quality");
    settings_group("display", { "render_scale", "anisotropy", "anti_aliasing", "sharpen" });
    ImGui::SeparatorText("Picture");
    settings_group("display", { "brightness", "gamma", "vignette" });
    if (recomp_settings_get("display", "vignette", 1)) {
        ImGui::Indent();
        settings_group("display", { "vignette_strength" });
        ImGui::Unindent();
    }
    settings_group("display", { "crowd_near" });
    ImGui::TextWrapped("Full screen, window size, filter, vsync, anti-aliasing, sharpening, anisotropic filtering, "
                       "the 4:3 and stretch shapes, brightness and the vignette apply as you change them. The widescreen shapes, render scale and the brightness curve apply the "
                       "next time the game starts. F11 or Alt+Enter switches full screen while playing.");
}

// Make the HD packs here when setup did not: the same local upscale, with a bar, and turn them on.
static void hd_build_section()
{
    int done = 0, total = 0;
    char text[256], packs[256];
    static bool applied;
    HdBuildState state = hd_build_status(&done, &total, text, sizeof(text), packs, sizeof(packs));
    ImGui::SeparatorText("Make HD textures");
    // Players reported white screens and wrong pictures with the packs on: say so, and offer the way back.
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.3f, 1),
                       "Experimental: HD textures can cause a white screen, white boxes or wrong pictures.");
    if (recomp_settings_get("textures", "enabled", 0) && state != HD_BUILD_RUNNING) {
        ImGui::TextWrapped("If you see that, turn them off here and restart the game. Your packs stay on disk.");
        if (ImGui::Button("Turn HD textures off", ImVec2(ImGui::GetFontSize() * 12, 0))) {
            recomp_settings_set("textures", "enabled", 0);
            commit();
        }
        ImGui::Spacing();
    }
    if (state == HD_BUILD_DONE && !applied) {
        // Switch the new packs on, once, from this thread (the settings belong to the screen).
        recomp_settings_set_text("textures", "packs", packs);
        recomp_settings_set("textures", "enabled", 1);
        commit();
        applied = true;
    }
    if (state == HD_BUILD_RUNNING) {
        float f = total > 0 ? (float)done / (float)total : 0.0f;
        char overlay[64];
        if (total > 0) snprintf(overlay, sizeof(overlay), "%d / %d", done, total);
        else snprintf(overlay, sizeof(overlay), "preparing...");
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, k_red);
        ImGui::ProgressBar(total > 0 ? f : -1.0f * (float)ImGui::GetTime(), ImVec2(-1, 0), overlay);
        ImGui::PopStyleColor();
        ImGui::TextWrapped("%s", text);
        if (ImGui::Button("Stop")) hd_build_cancel();
        ImGui::SameLine();
        ImGui::TextDisabled("Play is available again when it has finished.");
        return;
    }
    ImGui::TextWrapped("Upscales every texture of your own game four times, on this PC, with no download and no GPU. "
                       "It takes about 5 to 20 minutes and about 6 GB (15 GB free space while it works).");
    double gib = hd_build_free_gib();
    if (gib >= 0) ImGui::TextDisabled("Free space on the data drive: %.0f GB", gib);
    if (state == HD_BUILD_DONE || state == HD_BUILD_FAILED)
        ImGui::TextColored(state == HD_BUILD_DONE ? ImVec4(0.45f, 0.85f, 0.45f, 1) : ImVec4(1.0f, 0.45f, 0.4f, 1), "%s", text);
    ImGui::PushStyleColor(ImGuiCol_Button, k_red);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, k_red_hi);
    if (ImGui::Button(state == HD_BUILD_DONE ? "Make them again" : "Make HD textures", ImVec2(ImGui::GetFontSize() * 12, 0))) {
        applied = false;
        hd_build_start();
    }
    ImGui::PopStyleColor(2);
}

static std::vector<pcui::Pack> g_packs;
static std::vector<pcui::ModGroup> g_mod_groups;
static std::string g_pack_key, g_pack_path, g_pack_status;
static std::map<std::string,std::string> g_pack_conflicts;
static void refresh_packs(bool force = false)
{
    std::string packs = get_text("textures", "packs"), language = get_text("language", "pack");
    std::string key = packs + "\n" + language, path = pcui::folder_path(pcui::Folder::Mods);
    if (force || key != g_pack_key || path != g_pack_path)
    {
        g_pack_key = key;
        g_pack_path = path;
        g_packs = pcui::inventory(std::filesystem::u8path(path), packs, language);
        g_mod_groups = pcui::mod_groups(std::filesystem::u8path(path),g_packs);
        g_pack_conflicts = pcui::pack_conflicts(std::filesystem::u8path(path),g_packs);
    }
}
static bool packs_available()
{
    refresh_packs();
    for (auto &p : g_packs)
        if (p.selected && p.problem.empty() && !p.language)
            return true;
    return false;
}
static void save_packs()
{
    auto text = pcui::selected_packs(g_packs);
    if (text.size() >= RECOMP_SETTING_TEXT_MAX)
    {
        g_pack_status = "Pack list is too long; change was not saved.";
        g_pack_path.clear(); // Reload inventory next frame, even when the saved list is empty.
        return;
    }
    auto language = pcui::selected_language(g_packs);
    recomp_settings_set_text("textures", "packs", text.c_str());
    // A language mod is on or off here too; it is saved as [language] pack, not in the order.
    if (find("language", "pack")->source != RECOMP_SETTING_FROM_ENV)
        recomp_settings_set_text("language", "pack", language.c_str());
    commit();
    g_pack_key = text + "\n" + get_text("language", "pack");
    g_pack_conflicts = pcui::pack_conflicts(std::filesystem::u8path(g_pack_path),g_packs);
    g_pack_status = "Saved. Higher priority overrides lower priority; applies at next launch.";
}
// Upstream's Mods page (installed packs, load order, the signed project catalogue through the mod
// helper) is beta and not wired into FFNY Online's launcher and updater yet: the Textures page below
// stays as it was, and RECOMP_MODS_PAGE=1 shows the Mods page in its place (tests).
static bool mods_page_enabled()
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_MODS_PAGE");
        on = e && *e == '1';
    }
    return on != 0;
}

static void page_mods();

static void page_textures()
{
    if (mods_page_enabled()) {
        page_mods();
        return;
    }
    hd_build_section();
    ImGui::SeparatorText("HD texture packs");
    settings_group("textures", { "enabled", "packs", "cache_mb" });
    ImGui::TextWrapped("Install packs under mods in the data folder. Enter folder names separated by semicolons; "
                       "the last pack wins when more than one replaces the same image. Changes apply after a restart.");
    ImGui::SeparatorText("Making a pack");
    settings_group("textures", { "dump", "dump_limit" });
    ImGui::TextWrapped("Captures are saved under hd-work/runtime in the data folder. Turn capture off when finished.");
}

static void page_mods()
{
    const bool launcher = g_mode == UI_LAUNCHER;
    static bool requested = false;
    if (launcher && !requested) { pcui::mod_start("status"); requested = true; }
    refresh_packs();
    bool locked = find("textures", "packs")->source == RECOMP_SETTING_FROM_ENV;
    bool language_locked = find("language", "pack")->source == RECOMP_SETTING_FROM_ENV;
    ImGui::SeparatorText("Installed mods");
    if (pcui::mod_recovery_needed()) {
        ImGui::TextWrapped("An interrupted installation needs recovery before Play. If recovery fails, files are preserved in the data folder under mod-manager; see the status below.");
        ImGui::BeginDisabled(!launcher || pcui::mod_busy());
        if (ImGui::Button("Retry recovery")) pcui::mod_start("recover");
        ui_target("mods.recover");
        ImGui::EndDisabled();
    }
    settings_group("textures", {"enabled"});
    if (locked) ImGui::TextWrapped("Pack selection is set for this run by RECOMP_TEXTURE_PACKS.");
    if (language_locked) ImGui::TextWrapped("The language is set for this run by RECOMP_LANGUAGE_PACK.");
    if (ImGui::Button("Refresh local mods")) {
        refresh_packs(true);
        if (launcher) pcui::mod_start("status");
    }
    ui_target("mods.local-refresh");
    ImGui::SameLine();
    if (ImGui::Button("Open Mods Folder")) pcui::open_path(g_pack_path);
    if (ImGui::Button("Load Order...")) ImGui::OpenPopup("Load Order");
    ui_target("mods.order");
    ImGui::TextWrapped("Enable installed mods below. Load Order sets which mod wins when textures overlap. "
                       "A language mod translates the game itself, sits beneath every texture mod, and only one is on "
                       "at a time; with none the game is in English.");
    const auto &managed = pcui::mod_view().installed;
    auto display_name = [&](const pcui::ModGroup &group) {
        const auto &first=g_packs[group.members.front()];
        auto found=managed.find(first.name);
        if (found!=managed.end()) return found->second.name;
        return first.language && !first.title.empty() ? first.title : group.name;
    };
    const float scale=ImGui::GetStyle().FontScaleMain;
    const float available=ImGui::GetContentRegionAvail().x;
    ImGui::BeginDisabled(pcui::mod_busy());
    if(ImGui::BeginTable("installed mod table",3,ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("On",ImGuiTableColumnFlags_WidthFixed,ImGui::GetFrameHeight()+8);
        ImGui::TableSetupColumn("Mod",ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Status",ImGuiTableColumnFlags_WidthFixed,std::min(145*scale,available*.30f));
        ImGui::TableHeadersRow();
        for(const auto &group:g_mod_groups) {
            // Missing saved names are warnings, not installed mods to download.
            if(!group.builtin && g_packs[group.members.front()].problem=="Not installed") continue;
            auto &p=g_packs[group.members.front()];
            const std::string pack_id=p.name;
            auto found=managed.find(pack_id);
            size_t selected=0; bool valid=true;
            for(auto i:group.members) { selected+=g_packs[i].selected; valid &= g_packs[i].problem.empty(); }
            ImGui::PushID(group.id.c_str());
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            bool checked=selected==group.members.size();
            ImGui::BeginDisabled((p.language ? language_locked : locked) || (!valid && !selected));
            if(ImGui::Checkbox("##enabled",&checked)) { pcui::select_mod(g_packs,group,checked); save_packs(); }
            ui_target(("pack."+group.id).c_str());
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s",display_name(group).c_str());
            if(p.language) ImGui::TextDisabled(found==managed.end() ? "Language mod (local)" : "Language mod (project catalogue)");
            else ImGui::TextDisabled(group.builtin ? "Built-in / generated locally" : found==managed.end() ? "Local mod" : "Project catalogue");
            if(group.builtin && ImGui::TreeNode("Components and details")) {
                ImGui::TextWrapped("Generated from your own dump. Transparency textures preserve menu edges; material-channel textures preserve surface data. Both belong to Recomp HD.");
                for(auto i:group.members) ImGui::TextWrapped("%s: %s",g_packs[i].name.c_str(),g_packs[i].selected?"Enabled":"Disabled");
                ImGui::TreePop();
            }
            for(auto i:group.members) {
                if(!g_packs[i].problem.empty()) ImGui::TextWrapped("%s",g_packs[i].problem.c_str());
                if(!g_pack_conflicts[g_packs[i].name].empty()) ImGui::TextWrapped("%s",g_pack_conflicts[g_packs[i].name].c_str());
            }
            if(found!=managed.end() && launcher) {
                if(found->second.rollback) {
                    if(ImGui::SmallButton("Restore previous version")) pcui::mod_start("rollback",pack_id);
                    ui_target(("mod.rollback."+pack_id).c_str());
                }
                ImGui::BeginDisabled(p.selected);
                if(ImGui::SmallButton("Remove download")) pcui::mod_start("remove",pack_id);
                ui_target(("mod.remove."+pack_id).c_str());
                ImGui::EndDisabled();
                if(p.selected) ImGui::TextWrapped("Disable before removing its download.");
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s",!valid?"Needs attention":selected && !checked?"Partly enabled":"Installed");
            if(group.builtin) {
                ImGui::TextWrapped("%zu component%s",group.members.size(),group.members.size()==1?"":"s");
                if(group.members.size()==1) ImGui::TextWrapped("Only one generated component found. Setup can generate the full set.");
            } else if(found!=managed.end()) ImGui::TextWrapped("%s",found->second.version.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndDisabled();
    bool missing=false;
    for(const auto &p:g_packs) if(p.problem=="Not installed") missing=true;
    if(missing && ImGui::CollapsingHeader("Unavailable saved pack selections")) {
        ImGui::TextWrapped("These saved names have no installed folder. They are not extra components that need downloading. Existing selections are kept until you change them.");
        for(auto &p:g_packs) if(p.problem=="Not installed") {
            ImGui::PushID(p.name.c_str());
            bool selected=p.selected;
            ImGui::BeginDisabled((p.language ? language_locked : locked) || pcui::mod_busy());
            if(ImGui::Checkbox(p.name.c_str(),&selected)) { p.selected=selected; save_packs(); }
            ImGui::EndDisabled();
            if(p.name=="faithful-hd") ImGui::TextWrapped("Legacy default name. The generated Recomp HD components appear together in the table above when installed.");
            ImGui::PopID();
        }
    }
    if(g_packs.empty()) ImGui::TextWrapped("No local packs found. Setup can generate Recomp HD textures from your own dump.");
    const float modal_scale = ImGui::GetStyle().FontScaleMain;
    const auto viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(760 * modal_scale, viewport->WorkSize.x - 24), std::min(460 * modal_scale, viewport->WorkSize.y - 24)), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * .5f, viewport->WorkPos.y + viewport->WorkSize.y * .5f), ImGuiCond_Appearing, ImVec2(.5f,.5f));
    if (ImGui::BeginPopupModal("Load Order", nullptr, ImGuiWindowFlags_None)) {
        ImGui::TextWrapped("Highest priority at the top. Mods above override matching textures from mods below. Priority is shown in descending order.");
        ImGui::BeginChild("ordered mods", ImVec2(0, std::min(250 * modal_scale, viewport->WorkSize.y * .35f)));
        ImGui::BeginDisabled(locked || pcui::mod_busy());
        auto order=pcui::priority_groups(g_packs,g_mod_groups);
        size_t priority=0;
        for(const auto &p:g_packs) if(p.selected && !p.language) ++priority;
        if(ImGui::BeginTable("priority table",3,ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Priority",ImGuiTableColumnFlags_WidthFixed,75*modal_scale);
            ImGui::TableSetupColumn("Mod",ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Change",ImGuiTableColumnFlags_WidthFixed,85*modal_scale);
            ImGui::TableHeadersRow();
            for(size_t n=0;n<order.size();++n) {
                const auto &group=order[n];
                ImGui::PushID(group.id.c_str());
                ImGui::TableNextRow(); ImGui::TableNextColumn();
                if(group.members.size()>1) ImGui::Text("%zu - %zu",priority,priority-group.members.size()+1);
                else ImGui::Text("%zu",priority);
                priority-=group.members.size();
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s",display_name(group).c_str());
                if(group.builtin && group.members.size()>1) ImGui::TextWrapped("Both built-in components");
                if(!g_packs[group.members.front()].problem.empty()) ImGui::TextWrapped("%s (saved selection)",g_packs[group.members.front()].problem.c_str());
                ImGui::TableNextColumn();
                bool moved=false;
                ImGui::BeginDisabled(n==0);
                if(ImGui::SmallButton("Higher")) moved=pcui::move_priority(g_packs,g_mod_groups,n,true);
                ui_target(("pack.higher."+group.id).c_str());
                ui_target(("pack.later."+group.id).c_str()); // Existing automation alias, same loader direction.
                ImGui::EndDisabled();
                ImGui::BeginDisabled(n+1==order.size());
                if(ImGui::SmallButton("Lower")) moved=pcui::move_priority(g_packs,g_mod_groups,n,false);
                ui_target(("pack.lower."+group.id).c_str());
                ui_target(("pack.earlier."+group.id).c_str());
                ImGui::EndDisabled(); ImGui::PopID();
                if(moved) { save_packs(); refresh_packs(true); break; }
            }
            ImGui::EndTable();
        }
        ImGui::EndDisabled(); ImGui::EndChild();
        ImGui::TextWrapped("Changes apply on the next game start.");
        if (ImGui::Button("Done") || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) ImGui::CloseCurrentPopup();
        ui_target("mods.order-done");
        ImGui::EndPopup();
    }
    if (!g_pack_status.empty()) ImGui::TextWrapped("%s",g_pack_status.c_str());
    ImGui::SeparatorText("Project catalogue");
    if (!launcher) ImGui::TextWrapped("Return to the launcher to download, update or remove mods. Current packs stay in use during this game.");
    ImGui::BeginDisabled(!launcher || pcui::mod_busy());
    bool testing_versions = pcui::mod_prerelease();
    if (ImGui::Checkbox("Show testing versions (release candidates)", &testing_versions)) {
        pcui::mod_set_prerelease(testing_versions); pcui::mod_start("status");
    }
    ui_target("mods.testing-versions");
    if (ImGui::Button("Refresh catalogue")) pcui::mod_start("refresh");
    ui_target("mods.catalogue-refresh");
    ImGui::EndDisabled();
    if (pcui::mod_busy()) {
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) pcui::mod_cancel();
        ui_target("mods.cancel");
    }
    if (!pcui::mod_status().empty()) ImGui::TextWrapped("%s",pcui::mod_status().c_str());
    if (!pcui::mod_view().catalogue.empty()) ImGui::TextWrapped("%s",pcui::mod_view().catalogue.c_str());
    for (const auto &mod : pcui::mod_view().catalogue_mods) {
        ImGui::PushID(mod.id.c_str());
        ImGui::Separator();
        ImGui::TextUnformatted(mod.name.c_str());
        if(!mod.authors.empty()) ImGui::TextWrapped("By %s",mod.authors.c_str());
        ImGui::TextWrapped("%s",mod.description.c_str());
        if (mod.revoked) ImGui::TextWrapped("Installed version withdrawn from the catalogue. Disable it or choose a reviewed replacement.");
        if (!mod.installed.empty()) ImGui::Text("Installed: %s",mod.installed.c_str());
        if (!mod.latest.empty()) ImGui::Text("Available: %s / %.1f MB",mod.latest.c_str(),mod.bytes/1000000.0);
        else ImGui::TextWrapped("No compatible version for this runtime and selected channel.");
        if (mod.channel == "prerelease") ImGui::TextWrapped("Testing version: please report problems before the final release.");
        if (!mod.load_after.empty()) ImGui::TextWrapped("Suggested after: %s",mod.load_after.c_str());
        ImGui::BeginDisabled(!launcher || pcui::mod_busy() || !mod.compatible || (!mod.installed.empty() && !mod.update));
        if (ImGui::Button(mod.installed.empty() ? "Download and install" : "Update available")) pcui::mod_start("install",mod.id);
        ui_target(("mod.install."+mod.id).c_str());
        ImGui::EndDisabled(); ImGui::PopID();
    }
    if (ImGui::CollapsingHeader("Memory and manual pack list")) settings_group("textures", {"cache_mb", "packs"});
}

void ui_home_fields()
{
    bool two = ImGui::GetContentRegionAvail().x > 390 * ImGui::GetStyle().FontScaleMain;
    auto begin = [](const char *id) {
        ImGui::TableNextColumn();
        ImGui::BeginChild(id, ImVec2(0, 80 * ImGui::GetStyle().FontScaleMain), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    };
    if (ImGui::BeginTable("quick fields", two ? 2 : 1, ImGuiTableFlags_SizingStretchSame))
    {
        begin("mode");
        setting_widget(find("display", "fullscreen"), "Display mode", true);
        ImGui::EndChild();
        begin("size");
        ImGui::TextDisabled("Window size");
        int w = pc_display("window_width", 1280), h = pc_display("window_height", 960);
        char label[48];
        snprintf(label, sizeof label, "%d x %d", w, h);
        bool locked = find("display", "window_width")->source == RECOMP_SETTING_FROM_ENV ||
                      find("display", "window_height")->source == RECOMP_SETTING_FROM_ENV;
        ImGui::BeginDisabled(pc_display("fullscreen", 0) != 0 || locked);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##window size", label))
        {
            const int sizes[][2] = {{1280, 960}, {1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1440}};
            bool custom = true;
            for (auto &size : sizes)
            {
                char name[48];
                snprintf(name, sizeof name, "%d x %d", size[0], size[1]);
                bool selected = w == size[0] && h == size[1];
                custom &= !selected;
                if (ImGui::Selectable(name, selected))
                {
                    pc_display_set("window_width", size[0]);
                    pc_display_set("window_height", size[1]);
                }
            }
            if (custom)
                ImGui::TextDisabled("Custom: %s (kept)", label);
            ImGui::EndCombo();
        }
        ui_target("display.window_size");
        ImGui::EndDisabled();
        ImGui::EndChild();
        begin("aspect");
        setting_widget(find("display", "aspect"), "Picture shape", true);
        ImGui::EndChild();
        begin("render_scale");
        setting_widget(find("display", "render_scale"), "Render scale", true);
        ImGui::EndChild();
        begin("vsync");
        setting_widget(find("display", "vsync"), "VSync", true);
        ImGui::EndChild();
        begin("textures");
        bool available = packs_available();
        ImGui::BeginDisabled(!available && !recomp_settings_get("textures", "enabled", 0));
        setting_widget(find("textures", "enabled"), available ? "HD textures" : "HD textures (not installed)",
                       true);
        ImGui::EndDisabled();
        ImGui::EndChild();
        ImGui::EndTable();
    }
}
void ui_home_devices()
{
    bool any = false;
    for (int i = 0; i < 4; i++)
    {
        char name[64];
        if (xbox_HostInputSlotInfo(i, name, sizeof name))
        {
            ImGui::TextWrapped("Player %d: %s", i + 1, name);
            any = true;
        }
    }
    if (!any)
        ImGui::TextDisabled("No controller connected / keyboard available");
}

// ui.button_icons, for the online screens and the game's own (button_glyphs.c): the setting, and for auto
// what drives player 1. The pad's
// name comes from the input host (SDL's name); SDL's own type of the pad by that name settles a
// PlayStation-compatible pad with another name. Looked at twice a second; logged when it changes.
extern "C" int pc_ui_button_icons(void)
{
    int setting = recomp_settings_get("ui", "button_icons", PC_UI_ICONS_AUTO);
    if (setting != PC_UI_ICONS_AUTO) return setting == PC_UI_ICONS_PLAYSTATION ? PC_UI_ICONS_PLAYSTATION : PC_UI_ICONS_XBOX;
    static std::atomic<int> cached{-1};
    static std::atomic<long long> next{0};
    static std::string last_name;           // the drawing thread's only (the hub and the overlay draw there)
    static int last_sdl = -1;
    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    int have = cached.load();
    if (have >= 0 && now < next.load()) return have;
    next = now + 500;
    char name[96];
    int what = xbox_HostInputSlotInfo(0, name, sizeof name);
    if (!(what & 1)) name[0] = 0;
    if (last_name != name) {        // a new pad on player 1: ask SDL what it is
        last_name = name;
        last_sdl = -1;
#if defined(XBOXRECOMP_HAVE_SDL3)
        int count = 0;
        SDL_JoystickID *ids = name[0] ? SDL_GetGamepads(&count) : nullptr;
        for (int i = 0; ids && i < count; i++) {
            const char *n = SDL_GetGamepadNameForID(ids[i]);
            if (!n || !*n || strncmp(name, n, strlen(n))) continue;      // "<name>" or "<name> + keyboard"
            SDL_GamepadType t = SDL_GetGamepadTypeForID(ids[i]);
            last_sdl = t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5;
            break;
        }
        SDL_free(ids);
#endif
    }
    int pick = pc_ui_button_icons_pick(setting, what, name, last_sdl);
    if (pick != cached.exchange(pick))
        fprintf(stderr, "[UI] button icons: %s (player 1: %s)\n", pick == PC_UI_ICONS_PLAYSTATION ? "PlayStation" : "Xbox",
                name[0] ? name : (what & 2) ? "keyboard" : "nothing");
    return pick;
}

// The game's own button pictures follow the same choice (button_glyphs.c); once a frame, before the overlay draws.
static void button_glyphs_frame(unsigned height)
{
    button_glyphs_set(pc_ui_button_icons() == PC_UI_ICONS_PLAYSTATION, button_glyphs_size(height, texture_pack_active()));
}

static void draw_stick(const char *id, float x, float y, float radius)
{
    ImVec2 c = ImGui::GetCursorScreenPos();
    c.x += radius; c.y += radius;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddCircle(c, radius, IM_COL32(150, 150, 150, 255), 24, 2.0f);
    dl->AddCircleFilled(ImVec2(c.x + x * radius * 0.9f, c.y - y * radius * 0.9f), radius * 0.16f, IM_COL32(255, 190, 50, 255));
    ImGui::Dummy(ImVec2(radius * 2, radius * 2));
    (void)id;
}

static void page_controllers()
{
    ImGui::SeparatorText("Players");
    InputPadMap map;
    pc_input_current_padmap(&map);
    for (int slot = 0; slot < 4; slot++) {
        char name[64];
        int what = xbox_HostInputSlotInfo(slot, name, sizeof(name));
        ImGui::PushID(slot);
        ImGui::Text("Player %d:", slot + 1);
        ImGui::SameLine();
        if (!what) { ImGui::TextDisabled("nothing connected"); ImGui::PopID(); continue; }
        ImGui::TextUnformatted(name);
        InputRaw raw;
        if (what & 1) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Test rumble")) xbox_HostInputRumbleTest(slot);
            if (xbox_HostInputRawPad(slot, &raw)) {
                XBOX_GAMEPAD pad;
                xbox_InputMap_PadMap(&map, &raw, &pad);
                ImGui::Indent();
                draw_stick("l", pad.sThumbLX / 32767.0f, pad.sThumbLY / 32767.0f, ImGui::GetFontSize() * 1.6f);
                ImGui::SameLine();
                draw_stick("r", pad.sThumbRX / 32767.0f, pad.sThumbRY / 32767.0f, ImGui::GetFontSize() * 1.6f);
                ImGui::SameLine();
                static const char *btn[8] = { "A", "B", "X", "Y", "Black", "White", "LT", "RT" };
                ImGui::BeginGroup();
                std::string pressed;
                for (int i = 0; i < 8; i++)
                    if (pad.bAnalogButtons[i] > 30) { pressed += btn[i]; pressed += ' '; }
                static const char *dig[8] = { "Up", "Down", "Left", "Right", "Start", "Back", "LS", "RS" };
                for (int i = 0; i < 8; i++)
                    if (pad.wButtons & (1 << i)) { pressed += dig[i]; pressed += ' '; }
                ImGui::TextDisabled("what the game sees:");
                ImGui::TextUnformatted(pressed.empty() ? "-" : pressed.c_str());
                ImGui::EndGroup();
                ImGui::Unindent();
            }
        }
        ImGui::PopID();
    }
    ImGui::TextWrapped("Press buttons and push the sticks to check them. The circles show the sticks after the dead zones below.");

    ImGui::SeparatorText("Who plays");
    settings_group("input", { "keyboard_player", "ports", "backend" });
    settings_group("ui", { "button_icons" });
    ImGui::SeparatorText("Sticks and triggers");
    settings_group("gamepad", { "left_deadzone", "right_deadzone", "trigger_threshold", "button_threshold",
                                "left_stick", "right_stick" });
    ImGui::SeparatorText("Rumble");
    settings_group("input", { "rumble", "rumble_floor", "rumble_min_ms", "rumble_on_connect" });
    ImGui::SeparatorText("Pointer");
    settings_group("input", { "hide_cursor", "confine_cursor" });
}

static void page_pad_buttons()
{
    ImGui::TextWrapped("Which physical button acts as each Xbox control. Choose from the list, or press Detect and then the "
                       "button on your pad. Names are positional: south is the bottom face button (Xbox A, PlayStation cross), "
                       "east the right one, west the left, north the top.");
    {   // One-click layouts (Farouk, 2026-11-07): the PS2 version blocks, grabs and hits hard with R1/L1, the Xbox one
        // with the triggers, so "PS2" swaps the shoulder buttons and the triggers. The other buttons stay as they are.
        static const char *const keys[4] = { "black", "white", "left_trigger", "right_trigger" };
        static const char *const xbox[4] = { "left_shoulder", "right_shoulder", "left_trigger", "right_trigger" };
        static const char *const ps2[4] = { "left_trigger", "right_trigger", "left_shoulder", "right_shoulder" };
        bool is_xbox = true, is_ps2 = true;
        for (int i = 0; i < 4; i++) {
            RecompSetting *s = find("gamepad", keys[i]);
            int cur = s ? xbox_InputMap_SourceFromName(s->stored_text) : -1;
            if (cur != xbox_InputMap_SourceFromName(xbox[i])) is_xbox = false;
            if (cur != xbox_InputMap_SourceFromName(ps2[i])) is_ps2 = false;
        }
        const char *now = is_xbox ? "Xbox (original)" : is_ps2 ? "PS2 (R1/L1 block and grab)" : "Custom";
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Button layout");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(260);
        if (ImGui::BeginCombo("##layout", now)) {
            if (ImGui::Selectable("Xbox (original)", is_xbox) && !is_xbox) {
                for (int i = 0; i < 4; i++) recomp_settings_set_text("gamepad", keys[i], xbox[i]);
                commit();
            }
            if (ImGui::Selectable("PS2 (R1/L1 block and grab)", is_ps2) && !is_ps2) {
                for (int i = 0; i < 4; i++) recomp_settings_set_text("gamepad", keys[i], ps2[i]);
                commit();
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("PS2 swaps the shoulder buttons and the triggers.");
    }
    if (ImGui::Button("Reset all to default")) {
        for (int i = 0; i < INPUT_PAD_CONTROL_COUNT; i++) recomp_settings_reset_to_default("gamepad", xbox_InputMap_ControlName(i));
        commit();
    }
    ImGui::Spacing();
    if (ImGui::BeginTable("padmap", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Xbox control", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Pad button", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 0; i < INPUT_PAD_CONTROL_COUNT; i++) {
            const char *key = xbox_InputMap_ControlName(i);
            RecompSetting *s = find("gamepad", key);
            if (!s) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(k_control_labels[i]);
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            int cur = xbox_InputMap_SourceFromName(s->stored_text);
            if (cur < 0) cur = 0;
            bool detecting = g_capture.kind == Capture::PAD && g_capture.key == key;
            ImGui::SetNextItemWidth(-1);
            if (detecting) {
                ImGui::TextColored(ImVec4(1, 0.75f, 0.2f, 1), "Press a button on your pad...");
            } else if (ImGui::BeginCombo("##src", xbox_InputMap_SourceName(cur))) {
                for (int n = 0; n < INPUT_SRC_COUNT; n++)
                    if (ImGui::Selectable(xbox_InputMap_SourceName(n), n == cur)) {
                        recomp_settings_set_text("gamepad", key, xbox_InputMap_SourceName(n));
                        commit();
                    }
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            if (detecting) {
                if (ImGui::Button("Cancel")) capture_cancel();
            } else {
                if (ImGui::Button("Detect")) capture_start(Capture::PAD, "gamepad", key, false);
                ImGui::SameLine();
                if (ImGui::Button("Default")) { recomp_settings_reset_to_default("gamepad", key); commit(); }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

static void page_keyboard()
{
    ImGui::TextWrapped("The keys and mouse buttons that press each Xbox control. Each control takes up to four. Press Add, then a key, "
                       "a side or middle mouse button or a wheel notch (Esc cancels); the left and right buttons have buttons of "
                       "their own while you are adding. F11 and Alt+Enter are full screen and cannot be bound.");
    if (ImGui::Button("Reset all to default")) {
        for (int i = 0; i < INPUT_CONTROL_COUNT; i++) recomp_settings_reset_to_default("keyboard", xbox_InputMap_ControlName(i));
        commit();
    }
    ImGui::SameLine();
    RecompSetting *kp = find("input", "keyboard_player");
    if (kp) {
        ImGui::SameLine();
        ImGui::TextDisabled("Keyboard and mouse play as: %s", kp->choices[kp->stored]);
    }
    ImGui::Spacing();
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Xbox control", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch, 1.8f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 0; i < INPUT_CONTROL_COUNT; i++) {
            const char *key = xbox_InputMap_ControlName(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(k_control_labels[i]);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            bool capturing = g_capture.kind == Capture::KEY && g_capture.key == key;
            if (capturing)
                ImGui::TextColored(ImVec4(1, 0.75f, 0.2f, 1), "Press a key, side button or wheel...");
            else {
                std::string t = get_text("keyboard", key);
                ImGui::TextUnformatted(t.empty() ? "none" : t.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            if (capturing) {
                if (ImGui::Button("Left click")) capture_commit_key(VK_LBUTTON);
                ImGui::SameLine();
                if (ImGui::Button("Right click")) capture_commit_key(VK_RBUTTON);
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) capture_cancel();
            } else {
                if (ImGui::Button("Add")) capture_start(Capture::KEY, "keyboard", key, true);
                ImGui::SameLine();
                if (ImGui::Button("Clear")) { recomp_settings_set_text("keyboard", key, "none"); commit(); }
                ImGui::SameLine();
                if (ImGui::Button("Default")) { recomp_settings_reset_to_default("keyboard", key); commit(); }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

static const char *k_show_file_label = "Show settings file";
static void open_folder()
{
    pcui::open_path(pcui::folder_path(pcui::Folder::Settings), true);
}

// Sign in without Discord's dialog (pc_launcher_password.inc, after the glass helpers below): mode 0 signs in,
// 3 adds a password to a Discord account, 4 changes it.
static void password_dialog_open(int mode);
static void password_dialog_plain();

// The optional FFNY Online account: sign-in with Discord (src/hooks/account.c), or without it (a username and
// a password, pc_launcher_password.inc).
static void page_account()
{
    account_init();             // the launcher shows before main() loads the saved session
    account_refresh();
    enum AccountState state = account_state();
    char text[256];
    account_text(text, sizeof(text));
    float w = ImGui::GetFontSize() * 11;
    if (state == ACCOUNT_IN) {
        if (account_has_discord()) ImGui::TextColored(k_gold, "Signed in with Discord: %s", textfold_display(text, TEXTFOLD_WIDE));
        else ImGui::TextColored(k_gold, "Signed in without Discord: %s", textfold_display(text, TEXTFOLD_WIDE));
        if (ImGui::Button("Sign out", ImVec2(w * 0.7f, 0))) account_sign_out();
        ImGui::SameLine();
        if (account_has_password() || account_password_offered(nullptr, nullptr, 0)) {
            if (ImGui::Button(account_has_password() ? "Change password..." : "Add a password...", ImVec2(w, 0)))
                password_dialog_open(account_has_password() ? 4 : 3);
            ImGui::SetItemTooltip(account_has_password() ? "A new password for signing in without Discord."
                                  : "A username and password for this account, to sign in without Discord too.");
            ImGui::SameLine();
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete account...", ImVec2(w, 0))) ImGui::OpenPopup("Delete account");
        if (ImGui::BeginPopupModal("Delete account", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Delete your FFNY Online account and everything stored with it?");
            if (ImGui::Button("Delete", ImVec2(w * 0.7f, 0))) { account_delete(); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Keep it", ImVec2(w * 0.7f, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        // The Social Update (stage 2c): the picture beside this player's name in chats, friends and crews
        // is the account service's small copy of the Discord picture; only while the chat is offered.
        if (social_enabled()) {
            static social::View v;
            static bool have = false;
            if (social::snapshot(v, have ? v.version : 0xFFFFFFFFu)) have = true;
            bool show = v.show_avatar;
            if (v.ready && ImGui::Checkbox("Show my Discord picture", &show)) social::set_show_avatar(show);
            ImGui::SetItemTooltip("Other players see your Discord picture beside your name in the chat, friends and "
                                  "crews. Our server keeps a small copy, so their games never contact Discord.");
        }
    } else if (state == ACCOUNT_WAITING) {
#if defined(_WIN32)
        ImGui::TextColored(k_gold, "Finish signing in with Discord in your browser...");
#else
        ImGui::TextColored(k_gold, "Scan this with your phone's camera, or finish signing in in your browser.");
        float side = ImGui::GetFontSize() * 14;
        if (sign_in_qr(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), side)) ImGui::Dummy(ImVec2(side, side));
#endif
        if (ImGui::Button("Cancel", ImVec2(w * 0.7f, 0))) account_cancel();
    } else if (state == ACCOUNT_CHECKING) {
        ImGui::TextDisabled("Checking your account...");
    } else {
#if defined(_WIN32) || DEFJAM_ONLINE_POSIX
        if (ImGui::Button("Sign in with Discord", ImVec2(w, 0))) account_sign_in();
        ImGui::SameLine();
        if (account_password_offered(nullptr, nullptr, 0)) {
            if (ImGui::Button("Sign in without Discord...", ImVec2(w * 1.3f, 0))) password_dialog_open(0);
            ImGui::SetItemTooltip("An FFNY Online account with a username and a password: for players without Discord.");
        } else {
            ImGui::TextDisabled("Optional: online you appear with your Discord name.");
        }
#else
        ImGui::TextDisabled("Signing in with Discord comes to this system with online play.");
#endif
        if (text[0]) ImGui::TextColored(state == ACCOUNT_FAILED ? ImVec4(1.0f, 0.45f, 0.4f, 1) : ImVec4(0.6f, 0.6f, 0.64f, 1),
                                        "%s", text);
    }
#if defined(_WIN32)
    if (ImGui::SmallButton("Privacy")) ShellExecuteA(nullptr, "open", account_privacy_url(), nullptr, nullptr, SW_SHOWNORMAL);
#elif DEFJAM_ONLINE_POSIX
    if (ImGui::SmallButton("Privacy")) SDL_OpenURL(account_privacy_url());
#endif
    password_dialog_plain();
}

// Voice chat's settings, the microphone's level and what to know about it: the overlay's Online page
// and the launcher's own Voice chat page (the launcher signs in on its start page, and the server and
// the name are not for players to change there).
static void voice_settings()
{
    settings_group("online", { "voice", "voice_key", "voice_pad", "voice_volume", "voice_mic_volume", "voice_auto_level" });
    {
        float meter = voice_mic_meter();
        char blocked[160];
        if (voice_mic_blocked(blocked, sizeof(blocked))) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(k_gold, "%s", blocked);
            ImGui::PopTextWrapPos();
        } else if (meter >= 0.0f) {
            ImGui::ProgressBar(meter, ImVec2(ImGui::GetFontSize() * 16, 0), "your microphone");
            ImGui::SameLine();
            ImGui::TextDisabled(meter > 0.95f ? "too loud: lower your microphone volume" : "");
        } else {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("The level of your microphone shows here while you are in a room and it is open "
                                "(after your first push-to-talk press).");
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Everyone in your room hears you, in the room and in the fight. Push-to-talk: hold the key "
                        "above while the game window has the focus. Your voice goes live through the project's server "
                        "and is not recorded.");
    ImGui::PopTextWrapPos();
}

// Discord status (discord_presence.c): on and off at once, in the launcher's options and the overlay.
static void discord_status_setting()
{
    settings_group("online", { "discord_status" });
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Shows \"Playing FFNY Online\" in your Discord profile; online with the mode, the venue, your "
                        "fighter and the other players' names.");
    ImGui::PopTextWrapPos();
}

static void run_end_setting();      // pc_launcher_run_end.inc

// Online: the connection settings. The hub itself (quick match, rooms, the venue vote) is in the
// game, behind the main menu's ONLINE entry (src/hooks/online_screen.cpp).
static void page_online(UiMode mode)
{
    enum NetplayState state = netplay_state();
    char status[256];
    netplay_status(status, sizeof(status));

    ImGui::SeparatorText("Account");
    page_account();
    ImGui::SeparatorText("Connection");
    settings_group("online", { "name" });  // build 91: no server choice
    {
        char shown[32];
        if (account_game_name(shown, sizeof(shown)))
            ImGui::TextDisabled(account_has_discord() ? "Online you appear as %s, from your Discord account."
                                                      : "Online you appear as %s, your FFNY name.", textfold_display(shown, TEXTFOLD_WIDE));
    }
    discord_status_setting();
    settings_group("online", { "hill_watch", "name_tags", "perfect_banner", "delay_display" });
    rollback_choice_setting();      // build 110
    settings_group("online", { "quick_max_ping", "quick_far" });     // build 97; 109: far opponents
    crossplay_setting();
    p2p_setting();
    run_end_setting();
    ImGui::Spacing();
    ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.1f);
    ImGui::TextColored(k_gold, "Online play is in the game: choose ONLINE in the main menu.");
    ImGui::PopFont();
    ImGui::TextWrapped("Quick match puts you straight into a room; or pick a room from the list, or open your own with "
                       "the mode, the players and the venues to vote on. In the room you choose your fighter from the "
                       "roster and ready up; then the room votes on the venue and the match starts by itself.%s",
                       mode == UI_LAUNCHER ? " Press PLAY to start the game." : "");
    if (state != NETPLAY_OFF) {
        ImGui::Spacing();
        ImVec4 tone = state == NETPLAY_FAILED ? ImVec4(1.0f, 0.45f, 0.4f, 1) : ImVec4(0.6f, 0.6f, 0.64f, 1);
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(tone, "%s", status);
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Go offline", ImVec2(ImGui::GetFontSize() * 7, 0))) netplay_stop();
    }
    ImGui::SeparatorText("Voice chat");
    voice_settings();
    ImGui::SeparatorText("How it works");
    ImGui::TextWrapped("Everyone needs their own copy of the game and this same version. In a fight the games run in "
                       "lockstep through the relay server, so it is the same fight on every screen.");
}

// An update in progress, as the launcher's GAME card and its "Update available" window show it:
// "Step 6 of 8 · Translating the game code", the setup's own line of what it is doing (or the MB
// downloaded), the percentage and the time so far. The steps come from updater_stage (1 is the
// download, then setup/engine.py STAGE_NAMES); with a setup that reports none, "Installing build N".
struct UpdateProgress {
    float fraction = 0;
    int percent = 0;
    char counter[32] = "";      // "Step 6 of 8", or "" when the setup reports no steps
    char name[96] = "";         // "Translating the game code" (or "Installing build 32")
    char name_short[96] = "";   // the name without a "(...)" remark, for narrow places
    char step[128] = "";        // "Step 6 of 8 · Translating the game code"
    char step_short[128] = "";  // the same with the short name
    char detail[256] = "";
    char elapsed[32] = "";      // "2:41 so far"
};

static UpdateProgress update_progress(UpdaterState state, int build)
{
    UpdateProgress p;
    int index = 0, total = 0;
    p.fraction = (float)updater_progress();
    p.percent = (int)(p.fraction * 100.0f + 0.5f);
    if (updater_stage(&index, &total, p.name, sizeof(p.name)) && total >= index)
        snprintf(p.counter, sizeof(p.counter), "Step %d of %d", index, total);
    else
        snprintf(p.name, sizeof(p.name), "%s build %d", state == UPDATER_DOWNLOADING ? "Downloading" : "Installing", build);
    snprintf(p.name_short, sizeof(p.name_short), "%s", p.name);
    if (char *remark = strstr(p.name_short, " (")) *remark = 0;
    snprintf(p.step, sizeof(p.step), "%s%s%s", p.counter, p.counter[0] ? "  \xC2\xB7  " : "", p.name);
    snprintf(p.step_short, sizeof(p.step_short), "%s%s%s", p.counter, p.counter[0] ? "  \xC2\xB7  " : "", p.name_short);
    unsigned long long got = 0, size = 0;
    if (state == UPDATER_DOWNLOADING && updater_download(&got, &size) && size)
        snprintf(p.detail, sizeof(p.detail), "%.1f MB of %.1f MB", got / 1048576.0, size / 1048576.0);
    else
        updater_message(p.detail, sizeof(p.detail));
    for (char *c = p.detail; *c; c++)
        if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
    int secs = updater_elapsed();
    if (secs >= 3600)
        snprintf(p.elapsed, sizeof(p.elapsed), "%d:%02d:%02d so far", secs / 3600, secs / 60 % 60, secs % 60);
    else if (secs > 0)
        snprintf(p.elapsed, sizeof(p.elapsed), "%d:%02d so far", secs / 60, secs % 60);
    return p;
}

// text cut to one line of at most max_w, ending in "..." when it had to be cut (never inside a
// UTF-8 sequence).
static void fit_line(ImFont *font, float size, const char *text, float max_w, char *out, size_t out_size)
{
    snprintf(out, out_size, "%s", text);
    if (font->CalcTextSizeA(size, FLT_MAX, 0, out).x <= max_w) return;
    size_t n = strlen(out);
    while (n > 0) {
        do n--; while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80);
        while (n > 0 && out[n - 1] == ' ') n--;
        if (n + 4 > out_size) continue;
        memcpy(out + n, "...", 4);
        if (font->CalcTextSizeA(size, FLT_MAX, 0, out).x <= max_w) return;
    }
    snprintf(out, out_size, "...");
}

// A step name for a place max_w wide: whole, then without its remark, then cut.
static void fit_step(ImFont *font, float size, const char *whole, const char *shorter, float max_w, char *out,
                     size_t out_size)
{
    if (font->CalcTextSizeA(size, FLT_MAX, 0, whole).x <= max_w) snprintf(out, out_size, "%s", whole);
    else fit_line(font, size, shorter, max_w, out, out_size);
}

// Game language: the game's English and French, and every language pack from the Content page that is
// on (a synced pack sets [language] pack; English or French clear it). A pack set by hand stays listed.
static void game_language_combo()
{
    static PcContentPack packs[PC_CONTENT_MAX];
    int n = pc_content_list(packs, PC_CONTENT_MAX);
    RecompSetting *game = find("language", "game"), *pack = find("language", "pack");
    if (!game || !pack) return;
    std::string current_pack = get_text("language", "pack");
    std::vector<std::pair<std::string, std::string>> rows = {{"", "English (the game's own)"}, {"", "French (built into the game)"}};
    int current = current_pack.empty() ? (recomp_settings_get("language", "game", 0) == 1 ? 1 : 0) : -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(packs[i].type, "language") || pc_content_is_off(packs[i].id)) continue;
        rows.push_back({packs[i].id, std::string(packs[i].name[0] ? packs[i].name : packs[i].id) + "  (community pack)"});
        if (current_pack == packs[i].id) current = (int)rows.size() - 1;
    }
    if (current < 0) { rows.push_back({current_pack, current_pack + "  (language mod)"}); current = (int)rows.size() - 1; }
    bool locked = pack->source == RECOMP_SETTING_FROM_ENV || game->source == RECOMP_SETTING_FROM_ENV;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Game language:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
    ImGui::BeginDisabled(locked);
    if (ImGui::BeginCombo("##game_language", rows[current].second.c_str())) {
        for (int i = 0; i < (int)rows.size(); i++) {
            if (ImGui::Selectable(rows[i].second.c_str(), i == current) && i != current) {
                recomp_settings_set_text("language", "pack", rows[i].first.c_str());
                recomp_settings_set("language", "game", i == 1 ? 1 : 0);
                pc_settings_save();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ui_target("Game language");
    if (locked) ImGui::TextDisabled("Set for this run by the environment.");
}

static void page_general(UiMode mode)
{
    (void)mode;
    ImGui::SeparatorText("In-game overlay");
    {
        RecompSetting *k = find("ui", "overlay_key");
        if (k) {
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s:", friendly("ui", "overlay_key"));
            ImGui::SameLine();
            bool capturing = g_capture.kind == Capture::KEY && g_capture.key == "overlay_key";
            if (capturing) {
                ImGui::TextColored(ImVec4(1, 0.75f, 0.2f, 1), "Press a key...");
            } else {
                ImGui::TextUnformatted(k->stored_text);
                ImGui::SameLine();
                if (ImGui::Button("Change##overlaykey")) capture_start(Capture::KEY, "ui", "overlay_key", false);
            }
        }
        RecompSetting *p = find("ui", "overlay_pad");
        if (p) setting_widget(p);
        ImGui::TextWrapped("The overlay opens and closes with the key above or the pad buttons. A combination joined with + (for "
                           "example left_stick_click+right_stick_click) is held for half a second. While it is open the game "
                           "sees no input and keeps running.");
    }
    ImGui::SeparatorText("Gameplay");
    offline_countdown_setting();
    ImGui::SeparatorText("Recording mode");
    settings_group("recording", { "key", "pad" });
    ImGui::TextWrapped("The key or the buttons hide the fight's HUD and everything the overlay draws over the fight, "
                       "on this PC only (offline and online). Press again to show them.");
    ImGui::SeparatorText("Language and subtitles");
    game_language_combo();
    settings_group("language", { "story_subtitles" });
    ImGui::TextWrapped("French is built into the game: menus and Story subtitles in French, with the voices and "
                       "menu icons in English. The game has English subtitles for every Story cutscene but shows "
                       "them only in the opening one (in French, in all of them). Choose all cutscenes to see them "
                       "everywhere; a language mod asks for them itself. Both apply on the next launch.");
    ImGui::SeparatorText("Appearance");
    settings_group("ui", { "scale" });
    if (k_online_built) {
    ImGui::SeparatorText("Bug reports");
#if defined(_WIN32)
    ImGui::TextWrapped("Something wrong in the game? Press F9 while it is on screen, or hold both shoulder buttons and "
                       "both triggers of your pad for two seconds: the game takes a picture and sends it with its log to "
                       "the developers, and shows a code you can quote on Discord. Afterwards the launcher's Report a bug "
                       "sends the log of your last game, and after a crash it offers to by itself. Your Windows user "
                       "folder is blanked in the log.");
#else
    ImGui::TextWrapped("Something wrong in the game? Press F9, or hold both shoulder buttons and both triggers of "
                       "your pad for two seconds: the game sends its log to the developers and shows a code you can quote on Discord. "
                       "Afterwards the launcher's Report a bug sends the log of your last game, and after a crash it "
                       "offers to by itself. Your user folder is blanked in the log.");
#endif
    }
    ImGui::SeparatorText("Startup movies");
    settings_group("debug", {"skip_intro"});
    ImGui::TextWrapped("Start at Press Start. Story cutscenes still play. Applies on the next launch.");
}
static void page_maintenance(UiMode mode)
{
    const char *names[] = {"Data", "Saves", "Mods", "Installation", "Settings file", "Play logs"};
    pcui::Folder paths[] = {pcui::Folder::Data,    pcui::Folder::Saves,    pcui::Folder::Mods,
                            pcui::Folder::Install, pcui::Folder::Settings, pcui::Folder::Logs};
    for (int i = 0; i < 6; i++)
    {
        ImGui::PushID(i);
        auto path = pcui::folder_path(paths[i]);
        ImGui::SeparatorText(names[i]);
        ImGui::TextWrapped("%s", path.empty() ? "Not available for this run" : path.c_str());
        if (ImGui::Button("Open"))
            pcui::open_path(path, i == 4);
        ImGui::SameLine();
        if (ImGui::Button("Copy path"))
            pcui::copy_text(path);
        ui_target((std::string("Copy ") + names[i]).c_str());
        ImGui::PopID();
    }
    ImGui::SeparatorText("Update / Repair");
    if (mode == UI_OVERLAY)
        ImGui::TextWrapped("Close the game and open Update / Repair in the launcher to continue in Setup.");
    else
    {
        if (ImGui::Button("Choose Setup application"))
            pcui::setup_choose();
    }
    ImGui::TextWrapped("Setup: %s", pcui::setup_path().empty() ? "not selected" : pcui::setup_path().c_str());
    ImGui::TextWrapped("Use Update / Repair on the launcher's Home screen to open the wizard and close the "
                       "game. Setup verifies releases and builds your dump locally.");
    ImGui::SeparatorText("Files");
    ImGui::TextWrapped("Settings are saved as you change them in: %s", pc_settings_path());
    if (ImGui::Button(k_show_file_label)) open_folder();
    ImGui::SameLine();
    static bool confirm_reset;
    if (ImGui::Button("Reset every setting to default")) confirm_reset = true;
    if (confirm_reset) ImGui::OpenPopup("Reset every setting?");
    if (ImGui::BeginPopupModal("Reset every setting?", &confirm_reset, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Display, controller, key and launcher settings all go back to their defaults.");
        if (ImGui::Button("Reset")) {
            for (size_t i = 0; i < recomp_settings_count(); i++) {
                RecompSetting *s = recomp_settings_at(i);
                recomp_settings_reset_to_default(s->section, s->key);
            }
            commit();
            confirm_reset = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { confirm_reset = false; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    ImGui::SeparatorText("Updates");
    {
        char message[512];
        UpdaterState state = updater_state();
        updater_message(message, sizeof(message));
#if FFNY_PLATFORMS
        char label[64];
        platform_label(label, sizeof(label), updater_local_build());
        ImGui::TextUnformatted(label);
#else
        ImGui::Text("This is build %d.", updater_local_build());
#endif
        if (state == UPDATER_DOWNLOADING || state == UPDATER_INSTALLING) {
            int build = 0;
            updater_info(&build, nullptr, 0, nullptr, 0);
            UpdateProgress p = update_progress(state, build);
            ImGui::SameLine();
            ImGui::TextDisabled("%s  %d%%%s%s", p.step, p.percent, p.elapsed[0] ? "  \xC2\xB7  " : "", p.elapsed);
        } else if (message[0]) { ImGui::SameLine(); ImGui::TextDisabled("%s", message); }
        if (!k_online_built) {
            ImGui::TextWrapped("For a new version, open its FFNY Online Setup and press Update.");
        } else if (state != UPDATER_CHECKING && state != UPDATER_DOWNLOADING && state != UPDATER_INSTALLING
                && state != UPDATER_STARTED) {
            if (ImGui::Button("Check for updates")) updater_check();
            if (state == UPDATER_AVAILABLE && mode == UI_LAUNCHER) {
                ImGui::SameLine();
                if (ImGui::Button("Install the update")) updater_install();
            }
        }
    }
    ImGui::SeparatorText("About");
    ImGui::Text("Def Jam: Fight for NY - Recompiled, version %s", DEFJAM_VERSION);
    ImGui::TextDisabled("Dear ImGui %s (MIT)  -  SDL3 (zlib)", IMGUI_VERSION);
}

static void page_debug(UiMode mode)
{
#ifndef DEFJAM_APP
    if (mode == UI_LAUNCHER) {
        static bool failed;
        ImGui::SeparatorText("Test fight");
        if (ImGui::Button("Record the test fight")) failed = !fight_check_start();
        ImGui::TextWrapped("Plays one fixed fight by itself, about two minutes with the start, then opens the folder with one "
                           "file: send us that file. It shows whether this computer calculates a fight exactly as others do. "
                           "Your saves and settings are not touched. Please leave the game alone until it closes.");
        if (failed) ImGui::TextColored(k_gold, "The test fight could not be started.");
    }
#endif
    ImGui::SeparatorText("Developer tools");
    settings_group("debug", {"unlock_all"});
    ImGui::TextWrapped("For testing: unlocks fighters and venues and can save the change to your profile. "
                       "Keep off for a save you care about.");
    ImGui::SeparatorText("Texture authoring");
    settings_group("textures", {"dump", "dump_limit"});
    ImGui::TextWrapped("Source captures go to hd-work/runtime. Turn capture off when finished.");
    ImGui::SeparatorText("Play-test recorder");
    settings_group("debug", { "record" });
    ImGui::TextWrapped("Keeps logs/sessions/<time>/ for every run: each frame's timing, what the game was doing, the sound, "
                       "and the last seconds of pictures. The mark key, the mark pad buttons (View and the left stick "
                       "click held together, by default) or the button below save a bug bundle of the "
                       "seconds before it; a crash or a hang saves one by itself. Bundles hold the game's own pictures "
                       "and sound: keep them on this computer. Read one with scripts/bug-bundle.py.");
    ImGui::Indent();
    settings_group("debug", { "mark_key", "mark_pad", "record_fps", "record_seconds", "record_audio", "record_game_state",
                              "auto_bundle_hitch_ms", "hang_seconds", "keep_sessions", "record_guest_ram" });
    ImGui::Unindent();
    if (mode == UI_OVERLAY) {
        char status[1024];
        recorder_status(status, sizeof status);
        ImGui::SeparatorText("This run");
        ImGui::TextWrapped("%s", status);
        if (recorder_on()) {
            if (ImGui::Button("Mark a bug here")) recorder_mark("overlay");
            item_tooltip("Saves the last seconds of play, from before the overlay was opened, as a bug bundle.");
        } else {
            ImGui::TextDisabled("Turn recording on above and restart the game to record.");
        }

        /* Story scenes through the game's developer module (src/hooks/dev_module.c, scene_launcher.c). */
        ImGui::SeparatorText("Story scenes");
        static int pick = 0;
        int count = scene_launcher_count();
        if (count <= 0) {
            ImGui::TextDisabled("The game's scene list is not readable yet.");
            return;
        }
        if (pick >= count) pick = 0;
        char current[16];
        scene_launcher_name(pick, current, sizeof current);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
        if (ImGui::BeginCombo("Scene", current)) {
            for (int i = 0; i < count; i++) {
                char name[16];
                scene_launcher_name(i, name, sizeof name);
                if (ImGui::Selectable(name, i == pick)) pick = i;
                if (i == pick) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        int playing = scene_launcher_playing();
        bool active = dev_module_active() != 0;
        bool can_start = active || dev_module_can_start() != 0;
        ImGui::BeginDisabled(playing >= 0 || !can_start);
        ImGui::SameLine();
        if (ImGui::Button("Play scene")) {
            scene_launcher_request(pick);
            dev_module_request(active ? 0 : 1);
        }
        item_tooltip("Plays the scene in the game's developer cinema mode, then returns to the main menu. "
                              "Only from the main menu. Close the overlay to watch.");
        ImGui::EndDisabled();
        if (!active) {
            ImGui::BeginDisabled(!can_start);
            if (ImGui::Button("Developer menu")) dev_module_request(0);
            item_tooltip("EA's own debug menu, driven by pad 1 (try the d-pad and A). "
                                  "Only from the main menu: the Story and fights cannot be left for it.");
            ImGui::EndDisabled();
        } else if (ImGui::Button("Back to the main menu")) {
            dev_module_leave();
        }
        if (playing >= 0) {
            char name[16];
            scene_launcher_name(playing, name, sizeof name);
            ImGui::Text("Playing %s.", name);
        } else {
            ImGui::TextDisabled(active ? "The developer module is running." : "The developer module is not running.");
        }
    }
}

static int g_page = 0;
static bool g_advanced = false, g_select_page = false, g_return_focus = false, g_setup_request = false;
static std::string g_home_return = "Advanced";
static const char *page_names[] = {"Display", "Controls", "Textures", "Online", "Interface", "Diagnostics", "Maintenance"};
static void controls_page()
{
    if (ImGui::CollapsingHeader("Players, devices and feel", ImGuiTreeNodeFlags_DefaultOpen))
        page_controllers();
    if (ImGui::CollapsingHeader("Gamepad button mapping"))
        page_pad_buttons();
    if (ImGui::CollapsingHeader("Keyboard and mouse bindings"))
        page_keyboard();
}

// ---- the launcher's own layout ------------------------------------------------------------------------
//
// One screen over a living picture (the background breathes in a slow zoom and embers rise over it):
// the logo and a large PLAY on the left, frosted-glass cards for the account, the game's build and the
// news on the right. The settings open as a glass dialog: the few that matter first, every page under
// Advanced. The overlay keeps the compact tabbed screen below.

struct LauncherArt { ImTextureID tex; float w, h; };
static LauncherArt g_banner_art, g_logo_art, g_bg_art, g_blur_art;

void ui_set_launcher_art(ImTextureID banner, float banner_w, float banner_h,
                         ImTextureID logo, float logo_w, float logo_h)
{
    g_banner_art = { banner, banner_w, banner_h };
    g_logo_art = { logo, logo_w, logo_h };
}

void ui_set_launcher_backdrop(ImTextureID picture, float picture_w, float picture_h,
                              ImTextureID blurred, float blurred_w, float blurred_h)
{
    g_bg_art = { picture, picture_w, picture_h };
    g_blur_art = { blurred, blurred_w, blurred_h };
}

static ImU32 col(const ImVec4 &v, float alpha = 1.0f) { return ImGui::GetColorU32(ImVec4(v.x, v.y, v.z, v.w * alpha)); }

static const ImVec4 k_white(1, 1, 1, 1), k_black(0, 0, 0, 1), k_glass(0.07f, 0.07f, 0.085f, 1.0f);
static const ImVec4 k_green(0.35f, 0.85f, 0.45f, 1.0f), k_error(1.0f, 0.45f, 0.4f, 1.0f);
static const ImVec4 k_discord(0.345f, 0.396f, 0.949f, 1.0f);
static const char *const k_discord_invite = "https://discord.gg/zCZKVDnKaP";

// Where the background picture lies this frame, in screen pixels (larger than the window while it
// zooms). The glass samples the blurred copy at the same place, so it looks like frosted glass over it.
static ImVec2 g_pic_a, g_pic_b;
// The strip along the top that drags the borderless window, and where its buttons start (pixels).
static float g_caption_h, g_controls_x;

static ImFont *display_font() { return g_font_display ? g_font_display : g_font_black ? g_font_black : ImGui::GetFont(); }
static ImFont *bold_font() { return g_font_bold ? g_font_bold : ImGui::GetFont(); }

static void open_url(const char *url)
{
#if defined(_WIN32)
    ShellExecuteA(nullptr, "open", url, nullptr, nullptr, SW_SHOWNORMAL);
#else
    SDL_OpenURL(url);
#endif
}

// Frosted glass: the blurred picture behind the panel, a dark translucent fill in one even tone, a soft
// highlight along the top edge that fades out to the sides, and a faint dark edge. No light frame and
// no step across the middle.
static void glass(ImDrawList *dl, ImVec2 a, ImVec2 b, float rounding, const ImVec4 &tint = k_glass, float alpha = 0.55f)
{
    float pw = g_pic_b.x - g_pic_a.x, ph = g_pic_b.y - g_pic_a.y;
    if (g_blur_art.tex && pw > 0 && ph > 0)
        dl->AddImageRounded(g_blur_art.tex, a, b, ImVec2((a.x - g_pic_a.x) / pw, (a.y - g_pic_a.y) / ph),
                            ImVec2((b.x - g_pic_a.x) / pw, (b.y - g_pic_a.y) / ph), IM_COL32_WHITE, rounding);
    dl->AddRectFilled(a, b, col(tint, alpha), rounding);
    dl->AddRectFilled(a, b, col(k_white, 0.035f), rounding);       // one tone, the lighter one, top to bottom
    float mid = (a.x + b.x) / 2, y = a.y + 1.0f, t = y + (rounding > 10 ? 1.5f : 1.0f);
    dl->AddRectFilledMultiColor(ImVec2(a.x + rounding, y), ImVec2(mid, t), col(k_white, 0), col(k_white, 0.24f),
                                col(k_white, 0.24f), col(k_white, 0));
    dl->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(b.x - rounding, t), col(k_white, 0.24f), col(k_white, 0),
                                col(k_white, 0), col(k_white, 0.24f));
    dl->AddRect(a, b, col(k_black, 0.35f), rounding, 0, 1.0f);
}

// A soft light around a rectangle, for the PLAY button.
static void glow(ImDrawList *dl, ImVec2 a, ImVec2 b, float rounding, const ImVec4 &c, float strength, float s)
{
    for (int i = 6; i >= 1; i--) {
        float g = i * 3.5f * s;
        dl->AddRectFilled(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), col(c, strength * 0.05f * (7 - i) / 6.0f), rounding + g);
    }
}

static ImVec2 text_size(ImFont *font, float size, const char *s, float wrap = 0.0f)
{
    return font->CalcTextSizeA(size, FLT_MAX, wrap, s);
}

static void text_center(ImDrawList *dl, ImFont *font, float size, ImVec2 a, ImVec2 b, ImU32 c, const char *s)
{
    ImVec2 ts = text_size(font, size, s);
    dl->AddText(font, size, ImVec2(floorf((a.x + b.x - ts.x) / 2), floorf((a.y + b.y - ts.y) / 2)), c, s);
}

enum GlassKind { GLASS_PLAIN, GLASS_RED, GLASS_DISCORD };

// A button made of glass at a screen position; the label is drawn centred in the given font.
static bool glass_button(const char *id, const char *label, ImVec2 a, ImVec2 size, float s, GlassKind kind = GLASS_PLAIN,
                         ImFont *font = nullptr, float font_size = 0.0f, bool enabled = true)
{
    ImGui::SetCursorScreenPos(a);
    if (!enabled) ImGui::BeginDisabled();
    bool pressed = ImGui::InvisibleButton(id, size);
    if (!enabled) ImGui::EndDisabled();
    bool hot = enabled && (ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible));
    bool held = enabled && ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 b(a.x + size.x, a.y + size.y);
    float r = std::min(9.0f * s, size.y * 0.3f);
    if (kind == GLASS_RED) {
        float pulse = 0.5f + 0.5f * sinf((float)ImGui::GetTime() * 2.2f);
        if (enabled) glow(dl, a, b, r, k_red_hi, hot ? 1.0f : 0.5f + 0.3f * pulse, s);
        glass(dl, a, b, r, !enabled ? ImVec4(0.30f, 0.30f, 0.32f, 1) : held ? k_red_lo : hot ? k_red_hi : k_red, 0.84f);
    } else if (kind == GLASS_DISCORD) {
        glass(dl, a, b, r, k_discord, hot ? 0.88f : 0.68f);
    } else {
        glass(dl, a, b, r, hot ? ImVec4(0.20f, 0.20f, 0.24f, 1) : k_glass, hot ? 0.62f : 0.5f);
    }
    text_center(dl, font ? font : ImGui::GetFont(), font_size > 0 ? font_size : ImGui::GetFontSize(), a, b,
                col(k_white, enabled ? 1.0f : 0.45f), label);
    return pressed && enabled;
}

// Embers rising over the right of the picture, drifting in a draught and cooling as they climb.
struct Ember { float x, y, vx, vy, age, life, size, heat, phase; };

static float ember_random()
{
    static unsigned seed = 0x2468ACEu;
    seed = seed * 1664525u + 1013904223u;
    return (float)(seed >> 8) * (1.0f / 16777216.0f);
}

static void ember_spawn(Ember &p, float w, float h, float s, bool anywhere)
{
    p.x = w * (0.28f + 0.74f * ember_random());
    p.y = anywhere ? h * ember_random() : h + 8 * s;
    p.vx = (3 + 10 * ember_random()) * s;
    p.vy = -(20 + 48 * ember_random()) * s;
    p.life = 4.0f + 6.0f * ember_random();
    p.age = anywhere ? p.life * ember_random() : 0.0f;
    p.size = (0.8f + 1.9f * ember_random() * ember_random()) * s;
    p.heat = ember_random();
    p.phase = 6.2832f * ember_random();
}

static void embers(ImDrawList *dl, ImVec2 o, float w, float h, float s)
{
    static Ember e[150];
    static bool started;
    if (!started) {
        for (Ember &p : e) ember_spawn(p, w, h, s, true);
        started = true;
    }
    float dt = std::min(ImGui::GetIO().DeltaTime, 0.05f), t = (float)ImGui::GetTime();
    for (Ember &p : e) {
        p.age += dt;
        p.x += (p.vx + sinf(t * 1.3f + p.phase) * 9 * s) * dt;
        p.y += p.vy * dt;
        if (p.age >= p.life || p.y < -10 * s || p.x > w + 10 * s) { ember_spawn(p, w, h, s, false); continue; }
        float k = p.age / p.life;
        float a = std::min(1.0f, p.age / 0.6f) * (k > 0.6f ? (1.0f - k) / 0.4f : 1.0f);
        a *= 0.7f + 0.3f * sinf(t * 11.0f + p.phase * 3.0f);
        float cool = k * 0.6f + (1.0f - p.heat) * 0.4f;
        ImVec4 c(1.0f, 0.78f - 0.45f * cool, 0.38f - 0.32f * cool, 1.0f);
        ImVec2 q(o.x + p.x, o.y + p.y);
        dl->AddCircleFilled(q, p.size * 4.5f, col(c, 0.07f * a), 10);
        dl->AddCircleFilled(q, p.size * 2.0f, col(c, 0.22f * a), 8);
        dl->AddLine(q, ImVec2(q.x - p.vx * 0.06f, q.y - p.vy * 0.06f), col(c, 0.5f * a), p.size);
        dl->AddCircleFilled(q, p.size, col(ImVec4(1.0f, 0.92f - 0.4f * cool, 0.62f - 0.4f * cool, 1.0f), a), 6);
    }
}

// The picture: it covers the window and breathes (a slow zoom in and out over 48 s, a little drift),
// darker on the left under the logo and PLAY, with a fire's flicker along the bottom and the embers.
static void backdrop(ImDrawList *dl, ImVec2 o, float w, float h, float s)
{
    float t = (float)ImGui::GetTime();
    if (g_bg_art.tex && g_bg_art.w > 0 && g_bg_art.h > 0) {
        float cover = std::max(w / g_bg_art.w, h / g_bg_art.h);
        float zoom = 1.03f + 0.035f * (0.5f - 0.5f * cosf(t * 6.2832f / 48.0f));
        float pw = g_bg_art.w * cover * zoom, ph = g_bg_art.h * cover * zoom;
        float cx = o.x + w * 0.5f + sinf(t * 6.2832f / 70.0f) * 6 * s;
        float cy = o.y + h * 0.5f + cosf(t * 6.2832f / 90.0f) * 4 * s;
        g_pic_a = ImVec2(cx - pw * 0.5f, cy - ph * 0.5f);
        g_pic_b = ImVec2(cx + pw * 0.5f, cy + ph * 0.5f);
        dl->AddImage(g_bg_art.tex, g_pic_a, g_pic_b);
    } else {
        g_pic_a = g_pic_b = o;
        dl->AddRectFilledMultiColor(o, ImVec2(o.x + w, o.y + h), col(k_bg), col(k_red_lo, 0.5f), col(k_red_lo, 0.7f), col(k_bg));
    }
    dl->AddRectFilledMultiColor(o, ImVec2(o.x + w * 0.45f, o.y + h), col(k_black, 0.35f), col(k_black, 0),
                                col(k_black, 0), col(k_black, 0.35f));
    float flicker = 0.75f + 0.15f * sinf(t * 1.7f) + 0.10f * sinf(t * 4.3f + 1.0f);
    dl->AddRectFilledMultiColor(ImVec2(o.x, o.y + h * 0.6f), ImVec2(o.x + w, o.y + h), col(k_red, 0), col(k_red, 0),
                                col(k_red, 0.16f * flicker), col(k_red, 0.08f * flicker));
    embers(dl, o, w, h, s);
}

static void card_title(ImDrawList *dl, ImVec2 a, float s, const char *title)
{
    dl->AddText(display_font(), 17 * s, ImVec2(a.x + 20 * s, a.y + 11 * s), col(ImVec4(0.86f, 0.84f, 0.80f, 1)), title);
}

// One line of a card: a bold headline or a quieter detail, optionally wrapped to the card.
static float card_line(ImDrawList *dl, ImVec2 at, float s, const ImVec4 &c, const char *text, bool bold, float wrap = 0.0f)
{
    ImFont *f = bold ? bold_font() : ImGui::GetFont();
    float size = (bold ? 16.5f : 13.5f) * s;
    dl->AddText(f, size, at, col(c), text, nullptr, wrap);
    return text_size(f, size, text, wrap).y;
}

struct AccountNumbers { int rank = 0, wins = 0, losses = 0, matches = 0; bool have = false; };

static AccountNumbers account_numbers()
{
    static char buf[16384];
    AccountNumbers n;
    if (!account_stats(buf, sizeof(buf))) return n;
    n.have = true;
    for (const char *line = buf; line && *line;) {
        const char *eq = strchr(line, '='), *end = strchr(line, '\n');
        if (eq && (!end || eq < end)) {
            size_t k = (size_t)(eq - line);
            int v = atoi(eq + 1);
            if (k == 4 && !strncmp(line, "rank", 4)) n.rank = v;
            else if (k == 4 && !strncmp(line, "wins", 4)) n.wins = v;
            else if (k == 6 && !strncmp(line, "losses", 6)) n.losses = v;
            else if (k == 7 && !strncmp(line, "matches", 7)) n.matches = v;
        }
        line = end ? end + 1 : nullptr;
    }
    return n;
}

static void name_dialog_open();     // pc_launcher_name.inc
static bool begin_glass_modal(const char *name, float width);
static void end_glass_modal();

#if DEFJAM_ONLINE_POSIX && !defined(_WIN32)
// While the sign-in waits: the code for the player's phone, large enough to scan from a Steam Deck.
static void sign_in_popup()
{
    static const char name[] = "Sign in with your phone";
    static bool shown;
    bool waiting = account_state() == ACCOUNT_WAITING;
    char url[200];
    if (waiting && !shown && account_sign_in_url(url, sizeof(url)) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
        ImGui::OpenPopup(name), shown = true;
    if (!waiting) shown = false;
    if (!begin_glass_modal(name, ImGui::GetFontSize() * 26)) return;
    float side = ImGui::GetFontSize() * 17, room = ImGui::GetContentRegionAvail().x;
    ImGui::TextWrapped("Point your phone's camera at the code and sign in with Discord there.");
    ImGui::Spacing();
    ImVec2 at = ImGui::GetCursorScreenPos();
    if (sign_in_qr(ImGui::GetWindowDrawList(), ImVec2(at.x + (room - side) / 2, at.y), side)) ImGui::Dummy(ImVec2(room, side));
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, k_gold);
    ImGui::TextWrapped("Waiting for you. This closes by itself.");
    ImGui::PopStyleColor();
    if (ImGui::Button("Cancel", ImVec2(ImGui::GetFontSize() * 8, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
        ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) account_cancel();
    if (!waiting) ImGui::CloseCurrentPopup();
    end_glass_modal();
}
#endif

static void account_card(ImVec2 a, ImVec2 b, float s)
{
    static bool fetched;
    account_init();             // the launcher shows before main() loads the saved session
    account_refresh();
    enum AccountState state = account_state();
    char text[256];
    account_text(text, sizeof(text));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    glass(dl, a, b, 14 * s);
    card_title(dl, a, s, "ACCOUNT");
    ImVec2 at(a.x + 20 * s, a.y + 40 * s);
    float wrap = b.x - a.x - 40 * s;
    if (state == ACCOUNT_IN) {
        if (!fetched) { fetched = true; account_fetch_stats(); }
        card_line(dl, at, s, k_white, text, true);
        AccountNumbers n = account_numbers();
        char line[160];
        const char *how = account_has_discord() ? "signed in with Discord" : "no Discord";
        if (!n.have) snprintf(line, sizeof(line), "%s", account_has_discord() ? "Signed in with Discord" : "Signed in without Discord");
        else if (n.matches == 0) snprintf(line, sizeof(line), "No online matches yet  \xC2\xB7  %s", how);
        else if (n.rank > 0) snprintf(line, sizeof(line), "Rank %d  \xC2\xB7  %d wins  \xC2\xB7  %d losses", n.rank, n.wins, n.losses);
        else snprintf(line, sizeof(line), "%d wins  \xC2\xB7  %d losses", n.wins, n.losses);
        bool options = account_has_password() || account_password_offered(nullptr, nullptr, 0);
        dl->PushClipRect(a, ImVec2(options ? b.x - 118 * s : b.x, b.y), true);
        card_line(dl, ImVec2(at.x, at.y + 26 * s), s, ImVec4(0.80f, 0.80f, 0.82f, 1), line, false);
        dl->PopClipRect();
        // sign-in without Discord: add or change the password, link Discord (pc_launcher_password.inc)
        if (options && glass_button("##pwopts", account_has_password() ? "Password..." : "Add password...",
                                    ImVec2(b.x - 112 * s, b.y - 32 * s), ImVec2(94 * s, 22 * s), s, GLASS_PLAIN, nullptr, 12 * s))
            password_dialog_open(account_has_password() ? 4 : 3);
        if (glass_button("##signout", "Sign out", ImVec2(b.x - 96 * s, a.y + 10 * s), ImVec2(78 * s, 24 * s), s,
                         GLASS_PLAIN, nullptr, 12.5f * s))
            account_sign_out();
        if (glass_button("##rename", "Change name", ImVec2(b.x - 96 * s - 112 * s, a.y + 10 * s), ImVec2(104 * s, 24 * s), s,
                         GLASS_PLAIN, nullptr, 12.5f * s))
            name_dialog_open();
    } else if (state == ACCOUNT_WAITING) {
        card_line(dl, at, s, k_gold, "Finish signing in with Discord in your browser...", false, wrap);
        if (glass_button("##cancel", "Cancel", ImVec2(at.x, b.y - 38 * s), ImVec2(100 * s, 28 * s), s))
            account_cancel();
    } else if (state == ACCOUNT_CHECKING) {
        card_line(dl, at, s, ImVec4(0.75f, 0.75f, 0.78f, 1), "Checking your account...", false);
    } else {
#if defined(_WIN32) || DEFJAM_ONLINE_POSIX
        bool offered = account_password_offered(nullptr, nullptr, 0) != 0;
        // a refusal (a banned account or PC, a virtual machine) is up to three lines: smaller, from the title down, over
        // lower buttons
        ImFont *font = ImGui::GetFont();
        bool tall = state == ACCOUNT_FAILED && text[0] && font->CalcTextSizeA(14 * s, FLT_MAX, wrap, text).y > 22 * s;
        float top = b.y - (tall ? 28 : 40) * s, height = (tall ? 22 : 30) * s;
        if (tall)
            dl->AddText(font, 12 * s, ImVec2(at.x, a.y + 28 * s), col(k_error), text, nullptr, wrap);
        else
            card_line(dl, at, s, state == ACCOUNT_FAILED ? k_error : ImVec4(0.80f, 0.80f, 0.82f, 1),
                  state == ACCOUNT_FAILED && text[0] ? text : offered ? "Sign in to fight online and to play ranked."
#if defined(_WIN32)
                  : "Sign in to play ranked and to fight under your Discord name.",
#else
                  : "Sign in to play ranked under your name.",      // D-DIN is wider: one line, clear of the button
#endif
                  false, wrap);
        if (glass_button("##signin", "Sign in with Discord", ImVec2(at.x, top), ImVec2(offered ? 170 * s : 190 * s, height), s,
                         GLASS_DISCORD, bold_font(), 14 * s))
            account_sign_in();
        // no Discord (blocked in some countries, or none): a username and a password (pc_launcher_password.inc)
        if (offered && glass_button("##signin_pw", "Without Discord", ImVec2(at.x + 178 * s, top),
                                    ImVec2(b.x - 20 * s - (at.x + 178 * s), height), s, GLASS_PLAIN, bold_font(), 13 * s))
            password_dialog_open(0);
#else
        card_line(dl, at, s, ImVec4(0.80f, 0.80f, 0.82f, 1), "Signing in with Discord comes to this system with online play.",
                  false, wrap);
#endif
    }
}

static void status_dot(ImDrawList *dl, ImVec2 at, float s, const ImVec4 &c)
{
    ImVec2 q(at.x + 5 * s, at.y + 10 * s);
    dl->AddCircleFilled(q, 7 * s, col(c, 0.18f), 16);
    dl->AddCircleFilled(q, 4 * s, col(c), 12);
}

#if FFNY_PLATFORMS
// The platform's own small line drawing (a monitor, a console, a handheld, a laptop) in a 26 x 18 box at `a`. Every edge
// sits on a whole pixel at every window size, so the lines stay sharp.
static void platform_icon(ImDrawList *dl, ImVec2 a, float s, PlatformKind kind, ImU32 ink)
{
    auto r = [&](float v) { return floorf(v * s + 0.5f); };
    const ImVec2 o(floorf(a.x + 0.5f), floorf(a.y + 0.5f));
    const float t = std::max(1.0f, r(1.7f));                       // the line's width in whole pixels
    auto frame = [&](float x0, float y0, float x1, float y1, float round) {
        dl->PathRect(ImVec2(o.x + r(x0) + t / 2, o.y + r(y0) + t / 2), ImVec2(o.x + r(x1) - t / 2, o.y + r(y1) - t / 2), round * s);
        dl->PathStroke(ink, ImDrawFlags_Closed, t);
    };
    auto bar = [&](float x0, float y0, float w, float h, ImU32 c) {     // w or h 0: as thick as the lines
        ImVec2 p(o.x + r(x0), o.y + r(y0));
        dl->AddRectFilled(p, ImVec2(p.x + (w > 0 ? r(w) : t), p.y + (h > 0 ? r(h) : t)), c);
    };
    auto dot = [&](float x, float y, float radius, ImU32 c) { dl->AddCircleFilled(ImVec2(o.x + r(x), o.y + r(y)), radius * s, c, 16); };
    if (kind == PLATFORM_STEAM_DECK) {
        frame(0, 1, 26, 17, 5);
        dl->AddRectFilled(ImVec2(o.x + r(8), o.y + r(5)), ImVec2(o.x + r(18), o.y + r(13)), ink, 1 * s);
        dot(5, 9, 1.4f, ink); dot(21, 9, 1.4f, ink);
    } else if (kind == PLATFORM_XBOX) {
        frame(1, 3, 25, 15, 2.5f);
        bar(5, 8, 9, 0, ink);
        dot(20, 9, 1.8f, ink);
    } else {
        if (kind == PLATFORM_MACOS) {
            frame(4, 0, 22, 14, 2);
            bar(1, 16, 24, 0, ink);
        } else {
            frame(2, 0, 24, 14, 2.5f);
            bar(12, 14, 2, 3, ink);
            bar(8, 16, 10, 0, ink);
        }
        ImVec2 c(o.x + r(13), o.y + r(7));
        dl->AddTriangleFilled(ImVec2(c.x - 2.2f * s, c.y - 3.2f * s), ImVec2(c.x + 3.4f * s, c.y), ImVec2(c.x - 2.2f * s, c.y + 3.2f * s), ink);
    }
}

// The badge under the launcher's buttons: the platform's icon on red, its name in the headline font, the build
// quieter at the right edge, "BETA" between them when this build is newer than the one everyone gets.
static void platform_badge(ImDrawList *dl, ImVec2 a, ImVec2 b, float s)
{
    auto whole = [](float v) { return floorf(v + 0.5f); };
    a = ImVec2(whole(a.x), whole(a.y));
    b = ImVec2(whole(b.x), whole(b.y));
    const float r = 9 * s, cy = (a.y + b.y) / 2, split = whole(a.x + 54 * s);
    glass(dl, a, b, r, k_glass, 0.62f);
    dl->AddRectFilled(ImVec2(a.x + 1, a.y + 1), ImVec2(split, b.y - 1), col(k_red, 0.84f), r - 1, ImDrawFlags_RoundCornersLeft);
    platform_icon(dl, ImVec2(a.x + 14 * s, cy - 9 * s), s, platform_kind(), col(k_white));

    char name[32], build[32];
    snprintf(name, sizeof(name), "%s", platform_name(platform_kind()));
    for (char *p = name; *p; p++) *p = (char)toupper((unsigned char)*p);
    const int local = updater_local_build(), everyone = updater_public_build();
    snprintf(build, sizeof(build), "Build %d", local);
    const float name_px = 18 * s, build_px = 13.5f * s, beta_px = 11 * s;
    ImVec2 ns = text_size(display_font(), name_px, name), bs = text_size(ImGui::GetFont(), build_px, build);
    float x = split + 14 * s;
    dl->AddText(display_font(), name_px, ImVec2(whole(x), whole(cy - ns.y / 2)), col(k_white), name);
    dl->AddText(ImGui::GetFont(), build_px, ImVec2(whole(b.x - 16 * s - bs.x), whole(cy - bs.y / 2)),
                col(ImVec4(0.80f, 0.80f, 0.82f, 1)), build);
    if (everyone > 0 && local > everyone) {
        ImVec2 ts = text_size(bold_font(), beta_px, "BETA");
        ImVec2 ta(whole(x + ns.x + 12 * s), whole(cy - 9 * s)), tb(whole(ta.x + ts.x + 14 * s), whole(cy + 9 * s));
        dl->AddRectFilled(ta, tb, col(k_gold, 0.16f), 5 * s);
        dl->AddRect(ta, tb, col(k_gold, 0.75f), 5 * s, 0, 1.0f);
        text_center(dl, bold_font(), beta_px, ta, tb, col(k_gold), "BETA");
    }
}
#endif

// In the account's place on a build without online play.
static void offline_card(ImVec2 a, ImVec2 b, float s)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    glass(dl, a, b, 14 * s);
    card_title(dl, a, s, "ONLINE");
    ImVec2 at(a.x + 20 * s, a.y + 40 * s);
    card_line(dl, at, s, k_white, "You are playing offline", true);
    card_line(dl, ImVec2(at.x, at.y + 26 * s), s, ImVec4(0.80f, 0.80f, 0.82f, 1), OFFLINE_LINE, false);
}

static void game_card(ImVec2 a, ImVec2 b, float s, UiResult &result)
{
    UpdaterState state = updater_state();
    int build = 0, local = updater_local_build();
    char version[64], notes[8], message[512], line[200];
    updater_info(&build, version, sizeof(version), notes, sizeof(notes));
    updater_message(message, sizeof(message));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    glass(dl, a, b, 14 * s);
    card_title(dl, a, s, "GAME");
    ImVec2 at(a.x + 20 * s, a.y + 40 * s), head(at.x + 18 * s, at.y);
    ImVec4 detail(0.80f, 0.80f, 0.82f, 1);
    snprintf(line, sizeof(line), "Build %d  \xC2\xB7  v%s", local, DEFJAM_VERSION);
    switch (state) {
    case UPDATER_CURRENT:
        status_dot(dl, at, s, k_green);
        card_line(dl, head, s, k_white, "Ready to play", true);
        if (updater_elsewhere_build())      // out for Windows only: nothing to press here
            snprintf(line, sizeof(line), "Build %d is not on " ONLINE_PLATFORM_NAME " yet", updater_elsewhere_build());
        else
            snprintf(line, sizeof(line), "Build %d  \xC2\xB7  up to date", local);
        break;
    case UPDATER_AVAILABLE: {
        char title[64];
        status_dot(dl, at, s, k_gold);
        snprintf(title, sizeof(title), updater_is_beta() ? "Beta build %d for you" : "Build %d is out", build);
        card_line(dl, head, s, k_white, title, true);
        snprintf(line, sizeof(line), "You have build %d", local);
        if (glass_button("##update", "Update", ImVec2(b.x - 112 * s, a.y + 40 * s), ImVec2(92 * s, 30 * s), s, GLASS_RED,
                         bold_font(), 14 * s))
            ImGui::OpenPopup("Update available");
        break;
    }
    case UPDATER_DOWNLOADING:
    case UPDATER_INSTALLING: {
        // Step and percentage, what the setup is doing, the bar, then the build and the time so far
        // (the card is taller while an update runs: launcher_screen).
        UpdateProgress p = update_progress(state, build);
        char text[256], pct[16];
        float right = b.x - 20 * s, head_px = 16.5f * s, detail_px = 13.5f * s, note_px = 12.5f * s;
        status_dot(dl, at, s, k_gold);
        snprintf(pct, sizeof(pct), "%d%%", p.percent);
        float pw = text_size(bold_font(), head_px, pct).x;
        dl->AddText(bold_font(), head_px, ImVec2(right - pw, head.y), col(k_gold), pct);
        // the card is narrow: the step's name heads it, "Step 6 of 8" goes on the line under the bar
        fit_step(bold_font(), head_px, p.name, p.name_short, right - pw - 12 * s - head.x, text, sizeof(text));
        card_line(dl, head, s, k_white, text, true);
        fit_line(ImGui::GetFont(), detail_px, p.detail, right - at.x, text, sizeof(text));
        card_line(dl, ImVec2(at.x, at.y + 26 * s), s, detail, text, false);
        ImVec2 ba(at.x, at.y + 49 * s), bb(right, at.y + 55 * s);
        dl->AddRectFilled(ba, bb, col(k_white, 0.10f), 3 * s);
        if (p.fraction > 0)
            dl->AddRectFilled(ba, ImVec2(ba.x + (bb.x - ba.x) * std::min(p.fraction, 1.0f), bb.y), col(k_red_hi), 3 * s);
        if (p.counter[0])
            snprintf(text, sizeof(text), "%s  \xC2\xB7  build %d", p.counter, build);
        else
            snprintf(text, sizeof(text), "Updating to build %d", build);
        dl->AddText(ImGui::GetFont(), note_px, ImVec2(at.x, at.y + 63 * s), col(k_white, 0.55f), text);
        if (p.elapsed[0]) {
            float ew = text_size(ImGui::GetFont(), note_px, p.elapsed).x;
            dl->AddText(ImGui::GetFont(), note_px, ImVec2(right - ew, at.y + 63 * s), col(k_white, 0.55f), p.elapsed);
        }
        line[0] = 0;
        break;
    }
    case UPDATER_INSTALLED: {
        char title[64];
        status_dot(dl, at, s, k_green);
        snprintf(title, sizeof(title), "Build %d is installed", build);
        card_line(dl, head, s, k_white, title, true);
        snprintf(line, sizeof(line), "Restart the launcher to use it");
        if (glass_button("##restart", "Restart", ImVec2(b.x - 112 * s, a.y + 40 * s), ImVec2(92 * s, 30 * s), s, GLASS_RED,
                         bold_font(), 14 * s)) {
            updater_restart();
            result.leave = true;        // this copy closes; the helper starts the new launcher
        }
        break;
    }
    case UPDATER_FAILED:
        status_dot(dl, at, s, k_error);
        card_line(dl, head, s, k_white, "Ready to play", true);
        snprintf(line, sizeof(line), "Update check failed: %s", message);
        break;
    case UPDATER_STARTED:
        status_dot(dl, at, s, k_gold);
        card_line(dl, head, s, k_white, "The update is starting", true);
        break;
    default:
        status_dot(dl, at, s, ImVec4(0.6f, 0.6f, 0.64f, 1));
        card_line(dl, head, s, k_white, "Ready to play", true);
        snprintf(line, sizeof(line), "Build %d  \xC2\xB7  looking for updates...", local);
        break;
    }
#if FFNY_PLATFORMS
    // the badge (platform_badge) has this build's number: these lines leave it out
    if (state == UPDATER_CURRENT) {
        if (!updater_elsewhere_build()) snprintf(line, sizeof(line), "Up to date");
    } else if (state == UPDATER_AVAILABLE) snprintf(line, sizeof(line), "Press Update to get it");
    else if (state == UPDATER_STARTED) snprintf(line, sizeof(line), "v%s", DEFJAM_VERSION);
    else if (state == UPDATER_IDLE || state == UPDATER_CHECKING) snprintf(line, sizeof(line), "Looking for updates...");
#endif
    if (!k_online_built) snprintf(line, sizeof(line), "New version: open its setup");
    if (line[0]) {
        dl->PushClipRect(a, b, true);
        card_line(dl, ImVec2(at.x, at.y + 26 * s), s, detail, line, false);
        dl->PopClipRect();
    }
}

#if defined(_WIN32)
#define UPDATE_SIZE "55"
#elif defined(__APPLE__)
#define UPDATE_SIZE "80"
#else
#define UPDATE_SIZE "160"
#endif

static void news_card(ImVec2 a, ImVec2 b, float s)
{
    int build = 0, local = updater_local_build();
    char version[64], notes[1024], title[64];
    updater_info(&build, version, sizeof(version), notes, sizeof(notes));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    glass(dl, a, b, 14 * s);
    card_title(dl, a, s, "NEWS");
    ImVec2 at(a.x + 20 * s, a.y + 40 * s);
    // The same layout as the Graphics and Music cards: a title, one line under it, the button on the right.
    // The notes were drawn wrapped under the title and the shortened card cut their second line in half
    // behind the button (build 57); now they are one line that ends in "..." where it does not fit.
    float right = b.x - 124 * s;
    const char *line = "Patch notes, tournaments and players to fight: the FFNY Online community is on Discord.";
    if (notes[0] && build > 0) {
        snprintf(title, sizeof(title), build > local ? "New in build %d" : "What's new in build %d", build);
#if FFNY_PLATFORMS
        if (build == local) snprintf(title, sizeof(title), "What's new in this build");     // the badge has the number
#endif
        line = notes;
        if (!strncmp(line, "Build ", 6)) {                  // "Build 57: ..." repeats the title
            const char *colon = strchr(line, ':');
            if (colon && colon - line < 12) line = colon + 1;
            while (*line == ' ') line++;
        }
    } else {
        snprintf(title, sizeof(title), "News and events");
    }
    char shown[1024];
    snprintf(shown, sizeof(shown), "%s", line);
    for (char *p = shown; *p; p++)
        if (*p == '\n' || *p == '\r') *p = ' ';
    float size = 13.5f * s, room = right - at.x;
    if (text_size(ImGui::GetFont(), size, shown).x > room) {
        size_t n = strlen(shown);
        while (n > 0) {
            do n--; while (n > 0 && (shown[n] & 0xC0) == 0x80);     // whole UTF-8 characters only
            snprintf(shown + n, sizeof(shown) - n, "...");
            if (text_size(ImGui::GetFont(), size, shown).x <= room) break;
        }
    }
    dl->PushClipRect(a, ImVec2(right, b.y), true);
    card_line(dl, at, s, k_white, title, true);
    card_line(dl, ImVec2(at.x, at.y + 26 * s), s, ImVec4(0.82f, 0.82f, 0.84f, 1), shown, false);
    dl->PopClipRect();
    if (glass_button("##news_discord", "News", ImVec2(b.x - 112 * s, a.y + 40 * s), ImVec2(92 * s, 30 * s), s,
                     GLASS_PLAIN, bold_font(), 14 * s))
        open_url(k_discord_invite);
}

enum { PAGE_DISPLAY, PAGE_TEXTURES, PAGE_CONTROLLERS, PAGE_PAD, PAGE_KEYBOARD, PAGE_ONLINE, PAGE_GENERAL,
       PAGE_DEBUG, PAGE_MAINTENANCE, PAGE_COUNT };
static const char *const k_page_names[PAGE_COUNT] = {
    "Display", "Textures", "Controllers", "Pad buttons", "Keyboard & mouse", "Voice chat", "General",
    "Diagnostics", "Maintenance" };
static const char *const k_page_hints[PAGE_COUNT] = {
    "Window, picture shape, resolution and image quality",
    "HD texture packs and making your own",
    "Who plays with which pad, rumble and dead zones",
    "Remap every button of a gamepad",
    "Keys and mouse buttons for the keyboard player",
    "Push-to-talk, the key and the volumes",
    "Start-up, the in-game overlay and files",
    "Developer tools, texture capture and the play-test recorder",
    "Folders, setup and update / repair" };

static void draw_page(int page, UiMode mode)
{
    switch (page) {
    case PAGE_ONLINE: voice_settings(); break;        // the rest of Online is the start page's Account card
    case PAGE_DISPLAY: page_display(); break;
    case PAGE_TEXTURES: page_textures(); break;
    case PAGE_CONTROLLERS: page_controllers(); break;
    case PAGE_PAD: page_pad_buttons(); break;
    case PAGE_KEYBOARD: page_keyboard(); break;
    case PAGE_DEBUG: page_debug(mode); break;
    case PAGE_MAINTENANCE: page_maintenance(mode); break;
    default: page_general(mode); break;
    }
}

// The picture quality as one choice: render scale, anti-aliasing and texture filtering together.
static void quality_widget()
{
    struct Preset { const char *name; int scale, aa, anisotropy; };
    static const Preset presets[] = {
        { "Low (fastest)", 1, 0, 0 }, { "Medium", 2, 1, 4 }, { "High", 3, 1, 4 }, { "Ultra (strong graphics cards)", 4, 1, 4 } };
    int scale = recomp_settings_get("display", "render_scale", 2), aa = recomp_settings_get("display", "anti_aliasing", 1);
    int anisotropy = recomp_settings_get("display", "anisotropy", 4), current = -1;
    for (int i = 0; i < 4; i++)
        if (presets[i].scale == scale && presets[i].aa == aa && presets[i].anisotropy == anisotropy) current = i;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo("Picture quality", current >= 0 ? presets[current].name : "Custom (see Advanced)")) {
        for (int i = 0; i < 4; i++) {
            if (ImGui::Selectable(presets[i].name, i == current) && i != current) {
                recomp_settings_set("display", "render_scale", presets[i].scale);
                recomp_settings_set("display", "anti_aliasing", presets[i].aa);
                recomp_settings_set("display", "anisotropy", presets[i].anisotropy);
                commit();
            }
            if (i == current) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Render scale, anti-aliasing and texture filtering together. The render scale applies the "
                          "next time the game starts.");
}

// The online server (build 30; build 91: the relay table): Automatic or one of the relays (Europe, US East, Asia, South America, Miami), each with
// its ping and players as the relays answer (netplay_servers.c), or All servers. A custom address
// (Advanced, Online) shows as such.
static std::string server_line(const NetServerInfo &s)
{
    char line[128];
    if (s.state == NETSERVER_UP)
        snprintf(line, sizeof(line), "%s  \xC2\xB7  %d ms  \xC2\xB7  %d online", s.name, s.ping_ms, s.online);
    else if (s.state == NETSERVER_OFFLINE)
        snprintf(line, sizeof(line), "%s  \xC2\xB7  offline", s.name);
    else
        snprintf(line, sizeof(line), "%s  \xC2\xB7  checking...", s.name);
    return line;
}

[[maybe_unused]] static void server_widget()  // build 91: no longer shown (no server choice)
{
    netservers_probe();
    NetServerInfo s[NETSERVER_COUNT];
    int n = netservers_get(s, NETSERVER_COUNT);
    enum NetServerChoice choice = netservers_choice();
    int nearest = -1;
    for (int i = 0; i < n; i++)
        if (s[i].state == NETSERVER_UP && (nearest < 0 || s[i].ping_ms < s[nearest].ping_ms)) nearest = i;
    std::string automatic = nearest >= 0 ? std::string("Automatic (now ") + s[nearest].name + ")" : "Automatic (lowest ping)";
    // All (build 31 "both"; build 38 three relays): the rooms of every relay in one list
    std::string all = nearest >= 0 ? std::string("All servers (home: ") + s[nearest].name + ")" : "All servers";
    char buf[128];
    int fixed = netservers_choice_relay(choice);
    std::string preview = choice == NETCHOICE_AUTO ? automatic : choice == NETCHOICE_ALL ? all :
        choice == NETCHOICE_CUSTOM ? std::string("Custom: ") + recomp_settings_get_text("online", "server_debug", buf, sizeof(buf), "") :
        fixed >= 0 && fixed < n ? server_line(s[fixed]) : automatic;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20);
    if (ImGui::BeginCombo("Server", preview.c_str())) {
        if (ImGui::Selectable(automatic.c_str(), choice == NETCHOICE_AUTO)) netservers_set_choice(NETCHOICE_AUTO);
        for (int i = 0; i < n; i++) {
            enum NetServerChoice c = netservers_relay_choice(i);
            if (ImGui::Selectable(server_line(s[i]).c_str(), choice == c)) netservers_set_choice(c);
        }
        if (ImGui::Selectable(all.c_str(), choice == NETCHOICE_ALL)) netservers_set_choice(NETCHOICE_ALL);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Where you play online. Automatic takes the server with the lowest ping when you go online. "
                          "Quick Match looks on your server first, then (when nobody is there) on every server after 30 s; "
                          "accounts and stats are shared. All servers: the rooms of every server in one list; matches across the ocean have higher ping.");
}

// Build 95: Run the Streets' own camera and minimap choices, for players who have the mode (rts_access; the launcher
// app without the game has none of these settings and shows nothing). Only this PC sees them.
static void rts_settings()
{
#ifndef DEFJAM_APP
    if (!rts_access()) return;
    if (!find("openworld", "fov")) return;
    ImGui::SeparatorText("Run the Streets");
    settings_group("openworld", { "fov", "camera_distance", "minimap_team" });
    ImGui::TextDisabled("Only your PC sees these; the fight is the same for everyone. 0: the game's own field of view.");
#endif
}

static void page_basics_online()
{
    {   // RECOMP_LAUNCHER_PAGE=basics-online (screenshots, build 110): the page opens scrolled to its Online part
        static bool scrolled;
        const char *want = getenv("RECOMP_LAUNCHER_PAGE");
        if (!scrolled && want && !strcmp(want, "basics-online")) { ImGui::SetScrollHereY(0.0f); scrolled = true; }
    }
    ImGui::SeparatorText("Online");
    settings_group("ui", { "button_icons" });
    discord_status_setting();
    settings_group("online", { "hill_watch", "name_tags", "perfect_banner", "delay_display" });
    // build 52: while the server makes rollback mandatory (its last answer, kept) there is no choice to offer
    // (build 120: also before the first answer, as rollback.c's server_mandates)
    if (!rollback_in_build() || !recomp_settings_get("online", "rollback_known", 0) ||
        (recomp_settings_get("online", "rollback_server", 0) && recomp_settings_get("online", "rollback_modes", 0))) {
        rollback_choice_setting();      // build 110: the player's own On / Off
    } else {
        settings_group("online", { "rollback" });
        ImGui::TextDisabled("Beta: used only when the other player has it on too. Applies the next time the game starts.");
    }
    settings_group("online", { "quick_max_ping", "quick_far" });     // build 97; 109: far opponents
    crossplay_setting();
    p2p_setting();
    run_end_setting();
}

static void page_basics()
{
    ImGui::SeparatorText("Picture");
    window_size_widget();
    quality_widget();
    settings_group("display", { "widescreen", "crowd_near" });
    if (k_online_built) {
        ImGui::SeparatorText("Voice chat");
        settings_group("online", { "voice", "voice_key", "voice_pad" });
    }
    ImGui::SeparatorText("Music");
    settings_group("audio", { "next_song_key", "next_song_pad", "prev_song_key", "prev_song_pad" });
    ImGui::TextDisabled(k_online_built ? "Next or previous song in the menus and in fights. Only you hear it, online too."
                                       : "Next or previous song in the menus and in fights.");
    if (k_online_built) page_basics_online();
    else settings_group("ui", { "button_icons" });
    ImGui::SeparatorText("Gameplay");
    offline_countdown_setting();
    if (k_online_built) {
        rts_settings();
        ImGui::SeparatorText("Community content");
        settings_group("content", { "community_offline" });
        ImGui::TextDisabled("Off: offline play has only the game's own fighters and venues, so your own mods do not clash with "
                            "the community packs (they stay installed). Online asks to restart with it on. Applies on the next start.");
    }
    ImGui::SeparatorText("HD textures");
    settings_group("textures", { "enabled" });
    ImGui::TextDisabled("Experimental: they can cause white screens or wrong pictures. Make them under Advanced, Textures.");
}

// RECOMP_LAUNCHER_PAGE=basics (or a page's name: display, voice, ...): open the settings there, for
// screenshots.
static int initial_page()
{
    static const char *const names[] = { "display", "textures", "controllers", "pad", "keyboard", "voice", "general" };
    const char *want = getenv("RECOMP_LAUNCHER_PAGE");
    if (want && (!strcmp(want, "basics") || !strcmp(want, "basics-online"))) return PAGE_COUNT;
    // names has fewer entries than PAGE_COUNT: an unknown name ("saves", the Saves dialog) read past it
    for (int i = 0; want && i < (int)(sizeof(names) / sizeof(names[0])); i++)
        if (!strcmp(want, names[i])) return i;
    return -1;
}

// The dialog's own style: translucent fields and buttons on the glass.
static void push_glass_style()
{
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(1, 1, 1, 0.12f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(1, 1, 1, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.15f));
}

static void pop_glass_style() { ImGui::PopStyleColor(5); }

// A modal on glass, with its name (up to "##") as the heading in the display font.
static bool begin_glass_modal(const char *name, float width)
{
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ImGui::GetFontSize() * 1.4f, ImGui::GetFontSize() * 1.2f));
    bool open = ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                                      ImGuiWindowFlags_NoTitleBar);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (!open) return false;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetWindowPos(), b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
    dl->PushClipRect(a, b, false);
    glass(dl, a, b, 14 * ImGui::GetFontSize() / 17.0f, k_glass, 0.80f);
    dl->PopClipRect();
    const char *end = strstr(name, "##");
    ImGui::PushFont(display_font(), ImGui::GetStyle().FontSizeBase * 1.45f);
    ImGui::TextUnformatted(name, end);
    ImGui::PopFont();
    push_glass_style();
    return true;
}

static void end_glass_modal()
{
    pop_glass_style();
    ImGui::EndPopup();
}

// After a crash, an offer to send that run's log (bug_report.c); F9 cannot, the game is gone.
static bool g_crash_checked;        // crash_popup has looked: the one-time notices may come after it
#if defined(_WIN32)
#define USER_FOLDER "Windows user folder"
#else
#define USER_FOLDER "user folder"
#endif
static void crash_popup()
{
    static bool checked, sent;
    static char log_path[300];
    // After the update check, so the two modals never replace each other: an offered update comes
    // first, this after "Later".
    UpdaterState upd = updater_state();
    if (ImGui::IsPopupOpen("Update available")) return;
    if (!checked && ((upd != UPDATER_IDLE && upd != UPDATER_CHECKING) || ImGui::GetTime() > 8.0)) {
        checked = true;
        g_crash_checked = true;
        if (bug_report_last_crash(log_path, sizeof(log_path))) ImGui::OpenPopup("The game crashed");
    }
    if (!begin_glass_modal("The game crashed", ImGui::GetFontSize() * 30)) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
    ImGui::TextUnformatted(bug_report_last_was_hang()
                               ? "The game froze last time. Send its log to the developers? It shows where it "
                                 "got stuck, so it can be fixed."
                               : "The game crashed last time. Send its log to the developers? It shows where the crash "
                                 "happened, so it can be fixed.");
    ImGui::TextDisabled("Only that session's log is sent, with your " USER_FOLDER " blanked. See Privacy.");
    char status[160];
    bool busy = bug_report_busy();
    if (sent && bug_report_toast(status, sizeof(status))) ImGui::TextColored(k_gold, "%s", status);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (!sent) {
        ImGui::PushStyleColor(ImGuiCol_Button, k_red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, k_red_hi);
        if (ImGui::Button("Send crash report", ImVec2(ImGui::GetFontSize() * 11, 0))) {
            bug_report_send("crash", log_path, nullptr);
            bug_report_crash_seen(log_path);
            sent = true;
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (ImGui::Button("No thanks", ImVec2(ImGui::GetFontSize() * 8, 0))) {
            bug_report_crash_seen(log_path);
            ImGui::CloseCurrentPopup();
        }
    } else {
        if (busy) ImGui::BeginDisabled();
        if (ImGui::Button("Close", ImVec2(ImGui::GetFontSize() * 8, 0))) ImGui::CloseCurrentPopup();
        if (busy) ImGui::EndDisabled();
    }
    end_glass_modal();
}

#if defined(_WIN32)
#define REPORT_IN_GAME "While you play: F9, or hold both shoulder buttons and both triggers for two seconds. " \
                       "That sends a picture too."
#else       // no picture there (report_now)
#define REPORT_IN_GAME "While you play: F9, or hold both shoulder buttons and both triggers for two seconds."
#endif

// "Report a bug" under the small buttons: the log of the last game, sent afterwards and without a keyboard's F9
// (bug_report_last_session: starts that never left the launcher do not count). No picture: the game is gone.
static void report_dialog()
{
    static BugReportSession session;
    static bool found, sent;
    static char note[BUG_REPORT_NOTE_MAX + 1];
    const float em = ImGui::GetFontSize();
    static bool was_open;
    if (!begin_glass_modal("Report a bug", em * 32)) { was_open = false; return; }
    if (!was_open) {                    // just opened: the last game as it is now
        was_open = true;
        sent = false;
        note[0] = 0;
        found = bug_report_last_session(&session) != 0;
    }
    ImGui::PushTextWrapPos(em * 30);
    if (found) {
        ImGui::TextUnformatted("Something went wrong in your last game? Send its log to the developers.");
        ImGui::TextColored(k_gold, "Last game: %s%s", session.when,
                           session.crashed ? "  \xC2\xB7  it crashed" : session.froze ? "  \xC2\xB7  it froze" : "");
    } else {
        ImGui::TextUnformatted("There is no game to report on this PC yet. Play first, then come back here.");
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    char status[160];
    bool busy = bug_report_busy();
    if (found && !sent) {
        ImGui::SetNextItemWidth(em * 29);
        ImGui::InputTextWithHint("##reportnote", "What went wrong? (optional)", note, sizeof(note));
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, k_red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, k_red_hi);
        if (busy) ImGui::BeginDisabled();
        if (ImGui::Button("Send report", ImVec2(em * 9, 0))) {
            bool crash = session.crashed || session.froze;
            bug_report_send_note(crash ? "crash" : "session", session.path, nullptr, note);
            if (crash) bug_report_crash_seen(session.path);     // the offer after a crash has its answer
            sent = true;
        }
        if (busy) ImGui::EndDisabled();
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(em * 7, 0))) ImGui::CloseCurrentPopup();
    } else {
        if (sent && bug_report_toast(status, sizeof(status))) snprintf(note, sizeof(note), "%s", status);  // it stays up here
        if (sent) {
            ImGui::PushTextWrapPos(em * 30);
            ImGui::TextColored(k_gold, "%s", note);
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
        }
        if (busy) ImGui::BeginDisabled();
        if (ImGui::Button("Close", ImVec2(em * 8, 0))) ImGui::CloseCurrentPopup();
        if (busy) ImGui::EndDisabled();
    }
    ImGui::Spacing();
    ImGui::PushTextWrapPos(em * 30);
    ImGui::TextDisabled("Only that game's log is sent, with your " USER_FOLDER " blanked. See Privacy.\n"
                        REPORT_IN_GAME);
    ImGui::PopTextWrapPos();
    end_glass_modal();
}

// RECOMP_TEST_NOTICE=gpu|launcher (screenshots): that one-time notice at once, whatever the PC.
static bool notice_test(const char *which)
{
    const char *t = getenv("RECOMP_TEST_NOTICE");
    return t && !strcmp(t, which);
}

// A one-time notice may open: the update offer and the crash report came first, nothing else is open.
static bool notice_may_open()
{
    return (g_crash_checked || !k_online_built || getenv("RECOMP_TEST_NOTICE")) &&
           !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

// The graphics card the game draws with: the first adapter, as the game's D3D11 device takes it
// (its log says "D3D8: graphics card ..."). False when it cannot be read (or off Windows).
static bool first_gpu(char *name, size_t size, unsigned *vendor, unsigned *mb)
{
    const char *t = getenv("RECOMP_TEST_GPU");     // tests: "vendor,MB", e.g. 8086,128
    if (t && *t) {
        *vendor = (unsigned)strtoul(t, nullptr, 16);
        const char *c = strchr(t, ',');
        *mb = c ? (unsigned)atoi(c + 1) : 128;
        snprintf(name, size, "Intel(R) UHD Graphics (test)");
        return true;
    }
#if defined(_WIN32)
    IDXGIFactory1 *factory = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    DXGI_ADAPTER_DESC1 desc;
    bool ok = false;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) &&
        SUCCEEDED(factory->EnumAdapters1(0, &adapter)) && SUCCEEDED(adapter->GetDesc1(&desc))) {
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, (int)size, nullptr, nullptr);
        *vendor = desc.VendorId;
        *mb = (unsigned)(desc.DedicatedVideoMemory / (1024 * 1024));
        ok = true;
    }
    if (adapter) adapter->Release();
    if (factory) factory->Release();
    return ok;
#else
    (void)name; (void)size; (void)vendor; (void)mb;
    return false;
#endif
}

// Players on laptops with an integrated graphics card (Intel, or less than 1 GB of its own memory)
// got a slow game or white boxes with HD textures on. Once, while HD textures are on: recommend
// them off and render scale 1; either answer is remembered in settings.ini ([launcher]
// gpu_notice_seen).
static void gpu_notice()
{
    static bool decided;
    static char name[128];
    static unsigned vendor, mb;
    if (!decided && notice_may_open()) {
        decided = true;
        bool test = notice_test("gpu");
        bool weak = first_gpu(name, sizeof(name), &vendor, &mb) && (vendor == 0x8086 || mb < 1024);
        if (test || (weak && recomp_settings_get("textures", "enabled", 0) &&
                     !recomp_settings_get("launcher", "gpu_notice_seen", 0))) {
            fprintf(stderr, "[UI] graphics card notice: %s (vendor %04X, %u MB)\n", name, vendor, mb);
            ImGui::OpenPopup("Graphics card");
        }
    }
    if (!begin_glass_modal("Graphics card", ImGui::GetFontSize() * 30)) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
    ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.15f);
    ImGui::TextColored(k_gold, "%s", name);
    ImGui::PopFont();
    ImGui::TextDisabled(vendor == 0x8086 ? "Built into the processor, %u MB of its own memory" : "%u MB of its own memory", mb);
    ImGui::Spacing();
    ImGui::TextUnformatted("This graphics card is on the weak side for HD textures. With them on, the game can run "
                           "slowly or show white boxes. We recommend HD textures off and render scale 1.");
    ImGui::TextDisabled("You can change both any time under Settings.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    bool close = false;
    ImGui::PushStyleColor(ImGuiCol_Button, k_red);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, k_red_hi);
    if (ImGui::Button("Use the recommended settings", ImVec2(ImGui::GetFontSize() * 14, 0))) {
        recomp_settings_set("textures", "enabled", 0);
        recomp_settings_set("display", "render_scale", 1);
        fprintf(stderr, "[UI] graphics card notice: HD textures off, render scale 1\n");
        close = true;
    }
    ImGui::PopStyleColor(2);
    ImGui::SameLine();
    if (ImGui::Button("Keep my settings", ImVec2(ImGui::GetFontSize() * 9, 0))) close = true;
    if (close) {
        recomp_settings_set("launcher", "gpu_notice_seen", 1);
        commit();
        ImGui::CloseCurrentPopup();
    }
    end_glass_modal();
}

// Started from the setup's build folder instead of with the launcher (pc_settings.c): say how to
// start it properly, every time; the game still plays.
static void outside_launcher_notice()
{
    static bool decided;
    if (!decided && notice_may_open()) {
        decided = true;
        if (pc_settings_started_outside_launcher() || notice_test("launcher")) ImGui::OpenPopup("Start with the launcher");
    }
    if (!begin_glass_modal("Start with the launcher", ImGui::GetFontSize() * 30)) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
    ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.15f);
    ImGui::TextColored(k_gold, "Start FFNY Online with the launcher");
    ImGui::PopFont();
    ImGui::TextUnformatted("Use the desktop shortcut, or DefJamLauncher.exe in your install folder.");
    ImGui::Spacing();
    ImGui::TextDisabled("This copy was started from the setup's build folder. From there it finds none of your "
                        "data: it runs as build 0, gets no updates and cannot play online.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (ImGui::Button("OK", ImVec2(ImGui::GetFontSize() * 8, 0))) ImGui::CloseCurrentPopup();
    end_glass_modal();
}

// The update offer: a modal over the launcher when a newer build is signed and published.
static void update_popup(UiResult &result)
{
    static int offered;             // the build offered last: each new one is offered once
    static bool restarted;
    // A beta installs and restarts by itself, without this window: its players applied for it (updater.h). The Game card shows
    // the progress, and has the Update button when it did not work.
    const bool by_itself = updater_beta_auto() != 0;
    UpdaterState state = updater_state();
    if (by_itself && state == UPDATER_INSTALLED && !restarted) {
        restarted = true;                   // this copy closes and the helper starts the new launcher
        updater_restart();
        result.leave = true;
    }
    char message[512];
    updater_message(message, sizeof(message));
    if (state == UPDATER_AVAILABLE) {
        int newest = 0;
        updater_info(&newest, nullptr, 0, nullptr, 0);
        if (newest > 0 && newest != offered && !updater_is_beta()) {
            ImGui::OpenPopup("Update available");
            offered = newest;
        }
    }
    if (!begin_glass_modal("Update available", ImGui::GetFontSize() * 30)) return;
    int build = 0;
    char version[64], notes[1024];
    updater_info(&build, version, sizeof(version), notes, sizeof(notes));
    ImGui::PushFont(g_font_bold, ImGui::GetStyle().FontSizeBase * 1.15f);
    ImGui::TextColored(k_gold, "Version %s", version);
    ImGui::PopFont();
    ImGui::TextDisabled("Build %d - you have build %d", build, updater_local_build());
    if (updater_is_beta()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
        ImGui::TextUnformatted(updater_beta_with_everyone()
                                   ? "This is a beta the FFNY team unlocked for your account. It may have bugs. Online you play with "
                                     "everyone, as before."
                                   : "This is a beta the FFNY team unlocked for your account. It may have bugs, and online you only "
                                     "meet players who have the same beta.");
        ImGui::PopTextWrapPos();
    }
    if (notes[0]) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
        ImGui::TextUnformatted(notes);
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    if (state == UPDATER_DOWNLOADING || state == UPDATER_INSTALLING) {
        // "Step 6 of 8 · Translating the game code", the bar with the percentage, what the setup is
        // doing on one line, and the time so far.
        UpdateProgress p = update_progress(state, build);
        char text[256], overlay[16];
        float width = ImGui::GetFontSize() * 28;
        ImGui::PushFont(g_font_bold, 0.0f);
        fit_step(ImGui::GetFont(), ImGui::GetFontSize(), p.step, p.step_short, width, text, sizeof(text));
        ImGui::TextUnformatted(text);
        ImGui::PopFont();
        snprintf(overlay, sizeof(overlay), "%d%%", p.percent);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, k_red);
        ImGui::ProgressBar(std::min(p.fraction, 1.0f), ImVec2(width, 0), overlay);
        ImGui::PopStyleColor();
        fit_line(ImGui::GetFont(), ImGui::GetFontSize(), p.detail, width, text, sizeof(text));
        ImGui::TextUnformatted(text);
        if (p.elapsed[0]) ImGui::TextDisabled("%s", p.elapsed);
        ImGui::TextDisabled("The game stays as it is until you restart.");
        if (ImGui::Button("Hide", ImVec2(ImGui::GetFontSize() * 8, 0))) ImGui::CloseCurrentPopup();
    } else if (state == UPDATER_INSTALLED) {
        ImGui::TextColored(k_green, "%s", message);
        ImGui::PushStyleColor(ImGuiCol_Button, k_red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, k_red_hi);
        if (ImGui::Button("Restart now", ImVec2(ImGui::GetFontSize() * 10, 0))) {
            updater_restart();
            result.leave = true;        // this copy closes; the helper starts the new launcher
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (ImGui::Button("Later", ImVec2(ImGui::GetFontSize() * 8, 0))) ImGui::CloseCurrentPopup();
    } else if (state == UPDATER_STARTED) {
        ImGui::TextWrapped("%s", message);
        result.leave = true;            // the setup takes over; it waits for this window to close
    } else if (!updater_can_install()) {
        ImGui::TextWrapped("This copy was built from a source checkout, not installed by setup: get the new version "
                           "from the source and build it again.");
        if (ImGui::Button("OK", ImVec2(ImGui::GetFontSize() * 8, 0))) ImGui::CloseCurrentPopup();
    } else {
        if (state == UPDATER_FAILED) ImGui::TextColored(k_error, "%s", message);
        ImGui::TextWrapped("The update downloads (about " UPDATE_SIZE " MB), is checked, and is built from your installed game "
                           "files right here, usually in a few minutes. Saves, settings and HD textures stay.");
        ImGui::PushStyleColor(ImGuiCol_Button, k_red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, k_red_hi);
        if (ImGui::Button("Install now", ImVec2(ImGui::GetFontSize() * 10, 0))) updater_install();
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (ImGui::Button("Later", ImVec2(ImGui::GetFontSize() * 8, 0))) ImGui::CloseCurrentPopup();
    }
    end_glass_modal();
}

// The settings as a glass dialog over the launcher: Basics (window, quality, voice, HD), and every
// page under Advanced.
static void settings_dialog(ImVec2 o, float w, float h, float s, int &tab, int &page)
{
    ImVec2 size(std::min(w - 40 * s, 840 * s), std::min(h - 40 * s, 610 * s));
    ImGui::SetNextWindowPos(ImVec2(o.x + (w - size.x) / 2, o.y + (h - size.y) / 2));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool open = ImGui::BeginPopupModal("Settings", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (!open) return;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetWindowPos(), b(a.x + size.x, a.y + size.y);
    glass(dl, a, b, 16 * s, k_glass, 0.80f);
    dl->AddText(display_font(), 30 * s, ImVec2(a.x + 30 * s, a.y + 18 * s), col(k_white), "SETTINGS");
    static const char *const tabs[] = { "Basics", "Advanced" };
    for (int i = 0; i < 2; i++) {
        ImVec2 ta(b.x - 30 * s - (2 - i) * 118 * s, a.y + 22 * s);
        if (glass_button(i ? "##tab_advanced" : "##tab_basics", tabs[i], ta, ImVec2(110 * s, 32 * s), s,
                         tab == i ? GLASS_RED : GLASS_PLAIN, bold_font(), 14 * s))
            tab = i;
    }
    push_glass_style();
    float top = 72 * s, foot = 64 * s;
    ImVec2 body(size.x - 60 * s, size.y - top - foot);
    ImGui::SetCursorPos(ImVec2(30 * s, top));
    if (tab == 0) {
        ImGui::BeginChild("##basics", body, ImGuiChildFlags_None);
        page_basics();
        ImGui::EndChild();
    } else {
        float side = 180 * s;
        ImGui::BeginChild("##pages", ImVec2(side, body.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        for (int i = 0; i < PAGE_COUNT; i++) {
            if (i == PAGE_ONLINE && !k_online_built) continue;
            ImVec2 pa = ImGui::GetCursorScreenPos();
            float item_h = 34 * s;
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##page", ImVec2(side - 10 * s, item_h))) page = i;
            bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            ImDrawList *sd = ImGui::GetWindowDrawList();
            ImVec2 pb(pa.x + side - 10 * s, pa.y + item_h);
            if (page == i) {
                sd->AddRectFilled(pa, pb, col(k_red, 0.55f), 7 * s);
            } else if (hovered) {
                sd->AddRectFilled(pa, pb, col(k_white, 0.06f), 7 * s);
            }
            float fs = 14.5f * s;
            sd->AddText(page == i ? bold_font() : ImGui::GetFont(), fs, ImVec2(pa.x + 14 * s, pa.y + (item_h - fs) / 2 - 1 * s),
                        col(k_white, page == i ? 1.0f : 0.72f), k_page_names[i]);
        }
        ImGui::EndChild();
        ImGui::SameLine(0, 14 * s);
        ImGui::BeginChild("##page", ImVec2(body.x - side - 14 * s, body.y), ImGuiChildFlags_None);
        ImGui::TextDisabled("%s", k_page_hints[page]);
        draw_page(page, UI_LAUNCHER);
        ImGui::EndChild();
    }
    pop_glass_style();
    {
        std::string restart = restart_needed();
        const char *note = restart.empty() ? "Changes are saved as you make them." : nullptr;
        char buf[300];
        if (!note) { snprintf(buf, sizeof(buf), "Applies at the next start: %s", restart.c_str()); note = buf; }
        dl->PushClipRect(a, ImVec2(b.x - 170 * s, b.y), true);
        dl->AddText(ImGui::GetFont(), 13.5f * s, ImVec2(a.x + 30 * s, b.y - foot / 2 - 8 * s),
                    restart.empty() ? col(k_white, 0.55f) : col(k_gold), note);
        dl->PopClipRect();
    }
    if (glass_button("##done", "DONE", ImVec2(b.x - 30 * s - 130 * s, b.y - foot / 2 - 19 * s), ImVec2(130 * s, 38 * s), s,
                     GLASS_RED, display_font(), 18 * s) ||
        (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

#include "pc_launcher_saves.inc"      // the Saves dialog, drawn with the glass above
#include "pc_launcher_music.inc"      // the Music card and dialog (custom music), the same glass
#include "pc_launcher_name.inc"       // the Account card's Change name dialog (the FFNY name)
#include "pc_launcher_password.inc"   // sign in without Discord (username and password)
#include "pc_launcher_graphics.inc"   // the Graphics card and dialog (Enhanced graphics), the same glass
#include "pc_launcher_content.inc"    // the Content page (community packs from our signed catalogue)
#include "pc_launcher_run_end.inc"    // "Help us find crashes?": the question and the setting
#include "pc_launcher_studio.inc"     // the FFNY Studio card (get, open and update Studio)

#if defined(_WIN32)
// The borderless window's own minimise and close buttons, top right.
static bool window_controls(ImVec2 o, float w, float s)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    float bw = 46 * s, bh = 34 * s;
    bool close = false;
    for (int i = 0; i < 2; i++) {
        ImVec2 a(o.x + w - (2 - i) * bw, o.y), b(a.x + bw, a.y + bh);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        bool pressed = ImGui::InvisibleButton("##window", ImVec2(bw, bh), ImGuiButtonFlags_None);
        ImGui::PopID();
        bool hot = ImGui::IsItemHovered();
        if (hot) dl->AddRectFilled(a, b, i ? col(ImVec4(0.85f, 0.10f, 0.15f, 1)) : col(k_white, 0.10f));
        ImVec2 c((a.x + b.x) / 2, (a.y + b.y) / 2);
        float r = 5 * s;
        ImU32 ink = col(k_white, hot ? 1.0f : 0.75f);
        if (i == 0) {
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), ink, 1.2f * s);
            if (pressed) ShowWindow((HWND)ImGui::GetMainViewport()->PlatformHandleRaw, SW_MINIMIZE);
        } else {
            dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), ink, 1.2f * s);
            dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), ink, 1.2f * s);
            close = close || pressed;
        }
    }
    return close;
}
#endif

bool ui_launcher_caption(float x, float y)
{
    if (!ImGui::GetCurrentContext() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        return false;
    return y >= 0 && y < g_caption_h && x < g_controls_x;
}

static UiResult draw_launcher(float x, float y, float width, float height)
{
    UiResult result;
    static int start_page = initial_page();
    static int tab = start_page == PAGE_COUNT || start_page < 0 ? 0 : 1;
    static int page = start_page >= 0 && start_page < PAGE_COUNT ? start_page : PAGE_DISPLAY;
    // At the start and every five minutes while it stays open: a build published meanwhile shows at
    // once (the Game card, the update offer), without starting the launcher again.
    static UiTick next_check;
    if (ui_ticks() >= next_check) {
        UpdaterState st = updater_state();
        next_check = ui_ticks() + 5 * 60000;
        if (st == UPDATER_IDLE || st == UPDATER_CURRENT || st == UPDATER_FAILED) updater_check();
        if (k_online_built) beta_files_check(pcui::folder_path(pcui::Folder::Data).c_str());
    }
    // One design pixel: the layout is drawn for 1100 x 688 and scaled to the window, centred.
    const float s = std::min(width / 1100.0f, height / 688.0f);

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##launcher", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 origin = ImGui::GetWindowPos();
    backdrop(dl, origin, width, height, s);
    ImVec2 o(origin.x + (width - 1100 * s) / 2, origin.y + (height - 688 * s) / 2);
    auto at = [&](float dx, float dy) { return ImVec2(o.x + dx * s, o.y + dy * s); };

    // The logo, or the name in the display font without it.
    if (g_logo_art.tex && g_logo_art.w > 0) {
        float lw = 300 * s, lh = lw * g_logo_art.h / g_logo_art.w;
        if (lh > 300 * s) { lh = 300 * s; lw = lh * g_logo_art.w / g_logo_art.h; }
        ImVec2 la = at(48, 64);
        dl->AddImage(g_logo_art.tex, la, ImVec2(la.x + lw, la.y + lh));
    } else {
        dl->AddText(display_font(), 64 * s, at(48, 150), col(k_white), "FFNY");
        dl->AddText(display_font(), 40 * s, at(48, 222), col(k_red_hi), "ONLINE");
    }

    // The top strip: it drags the window; the name and build, and the window's buttons.
    g_caption_h = 44 * s;
    g_controls_x = width;
    {
#if !FFNY_PLATFORMS
        char label[96];
        snprintf(label, sizeof(label), "FFNY Online  \xC2\xB7  build %d", updater_local_build());
#endif
        float right = width;
#if defined(_WIN32)
        right = width - 92 * s;
        g_controls_x = right;
        if (window_controls(origin, width, s)) result.leave = true;
#endif
#if !FFNY_PLATFORMS     // with it, the badge under the buttons has the build
        ImVec2 ts = text_size(ImGui::GetFont(), 13 * s, label);
        dl->AddText(ImGui::GetFont(), 13 * s, ImVec2(origin.x + right - ts.x - 18 * s, origin.y + (34 * s - ts.y) / 2),
                    col(k_white, 0.62f), label);
#endif
    }

    // The left column under the logo, design pixels: PLAY, the four buttons, the report, and the line at the very bottom.
#if FFNY_PLATFORMS
    constexpr float play_h = 50, row_y = 555, report_y = 596, report_h = 25, legal_y = 667;     // room for the badge
#else
    constexpr float play_h = 64, row_y = 578, report_y = 622, report_h = 30, legal_y = 661;
#endif

    // PLAY and the two small buttons under it.
    UpdaterState upd = updater_state();
    bool busy = hd_build_status(nullptr, nullptr, nullptr, 0, nullptr, 0) == HD_BUILD_RUNNING ||
                upd == UPDATER_DOWNLOADING || upd == UPDATER_INSTALLING;
    {
        std::string restart = restart_needed();
        const char *note = busy ? (upd == UPDATER_DOWNLOADING || upd == UPDATER_INSTALLING ? "PLAY is back when the update is in."
                                                                                           : "PLAY is back when the HD textures are made.")
                                : nullptr;
        char buf[300];
        if (!note && !restart.empty()) { snprintf(buf, sizeof(buf), "Applies at the next start: %s", restart.c_str()); note = buf; }
        if (!note && k_online_built) note = content_play_note();     // build 82: PLAY waits for new community content
        if (note) dl->AddText(ImGui::GetFont(), 13 * s, at(48, 472), col(k_gold), note, nullptr, 270 * s);
    }
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (k_online_built) content_sync_tick();
    {
        bool pressed = glass_button("##play", g_content_play_waiting ? (g_content_play_skip ? "WAIT" : "PLAY NOW") : "PLAY",
                                    at(48, 498), ImVec2(270 * s, play_h * s), s, GLASS_RED, display_font(), 36 * s,
                                    !busy && !g_content_play_skip);
        // build 86: started by the game's UPDATE NOW: PLAY by itself, which waits for the sync (and its compose)
        if (k_online_built) {
            if (!busy && content_update_auto_play()) pressed = true;
            pressed = content_play_gate(pressed);
        }
        if (pressed) result.play = true;
    }
    // Four small buttons under PLAY (61.5 wide, 8 apart); three without online play (84.6 wide).
    const float small_w = k_online_built ? 61.5f : 84.6f, step = small_w + 8;
    if (glass_button("##settings", "Settings", at(48, row_y), ImVec2(small_w * s, 36 * s), s, GLASS_PLAIN, nullptr, 13.5f * s))
        ImGui::OpenPopup("Settings");
    if (glass_button("##saves", "Saves", at(48 + step, row_y), ImVec2(small_w * s, 36 * s), s, GLASS_PLAIN, nullptr, 13.5f * s))
        ImGui::OpenPopup("Saves");
    if (k_online_built && glass_button("##content", "Content", at(187, row_y), ImVec2(small_w * s, 36 * s), s, GLASS_PLAIN, nullptr, 13.5f * s))
        ImGui::OpenPopup("Content");
    if (glass_button("##discord", "Discord", at(318 - small_w, row_y), ImVec2(small_w * s, 36 * s), s, GLASS_PLAIN, nullptr, 13.5f * s))
        open_url(k_discord_invite);
    if (k_online_built && glass_button("##report", "Report a bug", at(48, report_y), ImVec2(270 * s, report_h * s), s,
                                       GLASS_PLAIN, nullptr, 13.5f * s))
        ImGui::OpenPopup("Report a bug");
#if FFNY_PLATFORMS
    platform_badge(dl, at(48, 626), at(318, 660), s);
#endif
    dl->AddText(ImGui::GetFont(), 12.5f * s, at(48, legal_y), col(k_white, 0.5f), "Fan project, not affiliated with EA.");

    // FFNY Studio between the logo and PLAY (hidden until Studio is published or installed).
    if (k_online_built) studio_card(at(48, 372), at(318, 462), s);

    // The cards. While an update runs the GAME card is taller (step, what it is doing, bar, time)
    // and the news gives it the room.
    float grow = upd == UPDATER_DOWNLOADING || upd == UPDATER_INSTALLING ? 24 : 0;
    if (k_online_built) account_card(at(740, 64), at(1060, 168), s);
    else offline_card(at(740, 64), at(1060, 168), s);
    game_card(at(740, 184), at(1060, 288 + grow), s, result);
    news_card(at(740, 304 + grow), at(1060, 424), s);
    graphics_card(at(740, 440), at(1060, 536), s);
    music_card(at(740, 552), at(1060, 648), s);

    {
        static bool opened;
        const char *want = getenv("RECOMP_LAUNCHER_PAGE");
        if (!opened && want && !strcmp(want, "saves")) ImGui::OpenPopup("Saves");
        else if (!opened && want && !strcmp(want, "saves-cloud")) {
            g_sp.cloud_tab = true;      // the Saves page on its CLOUD view (cloud saves, build 91)
            ImGui::OpenPopup("Saves");
        }
        else if (!opened && want && !strcmp(want, "content")) ImGui::OpenPopup("Content");
        else if (!opened && want && !strcmp(want, "report")) ImGui::OpenPopup("Report a bug");
        else if (!opened && start_page >= 0) ImGui::OpenPopup("Settings");
        opened = true;
    }
    settings_dialog(origin, width, height, s, tab, page);
    saves_dialog(origin, width, height, s);
    music_dialog(origin, width, height, s);
    graphics_dialog(origin, width, height, s);
    if (k_online_built) {
        name_dialog(origin, width, height, s);
        password_dialog(origin, width, height, s);
        content_dialog(origin, width, height, s);
#if DEFJAM_ONLINE_POSIX && !defined(_WIN32)
        sign_in_popup();
#endif
        update_popup(result);
        crash_popup();
        report_dialog();
    }
    outside_launcher_notice();
    gpu_notice();
    if (k_online_built) run_end_question(result);
    // Cloud saves (build 91): once per run, signed in: the saves go up when they changed here, or a question
    // when the cloud has saves this PC does not (pc_launcher_cloud.h). The launcher opens again when the game
    // closes, so this is also the upload after a game.
    if (k_online_built) {
        account_init();
        pccloud::check(true);
        cloud_start_prompt();
    }
    ImGui::End();
    return result;
}

UiResult ui_draw(UiMode mode, float x, float y, float width, float height)
{
    UiResult result;
    g_mode = mode;
    capture_poll_pad();
    g_targets.clear();
    g_help.clear();
    pcui::setup_poll();
    if (pcui::mod_poll()) refresh_packs(true);
    static bool recovery_attempted = false;
    if (mode == UI_LAUNCHER && pcui::mod_recovery_needed() && !pcui::mod_busy() && !recovery_attempted) {
        recovery_attempted = true; pcui::mod_start("recover");
    }
    if (!pcui::mod_recovery_needed()) recovery_attempted = false;
    if (mode == UI_LAUNCHER)
        return draw_launcher(x, y, width, height);

    float scale = ImGui::GetStyle().FontScaleMain;
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
                 ImGuiWindowFlags_NoScrollWithMouse;
    // At maximum text size, keep enough height for the independently scrolling controls.
    bool tight = height < 250 * scale;
    ImVec2 padding = ImGui::GetStyle().WindowPadding;
    if (tight)
        padding.y = std::min(padding.y, 8 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::Begin("##settings", nullptr, flags);
    ImGui::PopStyleVar();
    const char *brand = tight ? "DEF JAM" : "DEF JAM RECOMPILED";
    float header_width = ImGui::CalcTextSize(brand).x +
                         ImGui::CalcTextSize("/ v" DEFJAM_VERSION).x + ImGui::GetStyle().ItemSpacing.x;
    bool version_inline = header_width < ImGui::GetContentRegionAvail().x;
    ImGui::TextUnformatted(brand);
    if (version_inline)
        ImGui::SameLine();
    ImGui::TextDisabled("/ v%s", DEFJAM_VERSION);
    ImGui::Separator();
    bool advanced = mode == UI_OVERLAY || g_advanced;
    bool compact_footer = height < 600 * scale && pcui::action_status().empty();
    float footer = ImGui::GetFrameHeightWithSpacing() * (compact_footer ? 1.0f : 2.1f) +
                   (compact_footer && tight ? 8 : 25) * scale;
    ImGui::BeginChild("page", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    if (!advanced)
    {
        auto home = ui_launcher_home(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y,
                                     g_return_focus ? g_home_return.c_str() : nullptr);
        g_return_focus = false;
        result.play = home.play && !pcui::mod_busy() && !pcui::mod_recovery_needed();
        if (home.route >= 1 && home.route <= 3)
        {
            g_advanced = true;
            ImGui::SetScrollY(0);
            g_page = home.route == 2 ? 1 : home.route == 3 ? 2 : g_page;
            g_select_page = true;
            g_home_return = home.route == 2 ? "Configure" : home.route == 3 ? "Mods" : "Advanced";
        }
        if (home.route == 4)
            g_setup_request = true;
    }
    else
    {
        bool compact_header = height < 500 * scale;
        if (mode == UI_LAUNCHER)
        {
            if (ImGui::Button(compact_header ? "< Back" : "< Back to launcher"))
            {
                g_advanced = false;
                ImGui::SetScrollY(0);
                g_return_focus = true;
            }
            ui_target("Back");
            if (compact_header || width > 650 * scale)
                ImGui::SameLine();
        }
        if (!compact_header)
            pcui::heading("ADVANCED SETTINGS", 24 * scale);
        bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        if (!ui_capturing() && !popup)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false))
            {
                g_page = (g_page + 1) % 7;
                g_select_page = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false))
            {
                g_page = (g_page + 6) % 7;
                g_select_page = true;
            }
            if (mode == UI_LAUNCHER && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                                        ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)))
            {
                g_advanced = false;
                ImGui::SetScrollY(0);
                g_return_focus = true;
            }
        }
        // At large text sizes a vertical selector keeps every category available.
        bool narrow = ImGui::GetContentRegionAvail().x < 680 * scale;
        if (narrow)
        {
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##category", page_names[g_page]))
            {
                for (int i = 0; i < 7; i++)
                    if (ImGui::Selectable(page_names[i], g_page == i))
                        g_page = i;
                ImGui::EndCombo();
            }
            ui_target("Category");
        }
        else if (ImGui::BeginTabBar("categories", ImGuiTabBarFlags_NoCloseWithMiddleMouseButton))
        {
            int requested = g_page;
            for (int i = 0; i < 7; i++)
            {
                bool active =
                    ImGui::BeginTabItem(page_names[i], nullptr,
                                        g_select_page && requested == i ? ImGuiTabItemFlags_SetSelected : 0);
                ui_target(page_names[i]);
                if (active)
                {
                    g_page = i;
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        g_select_page = false;
        bool inspector = ImGui::GetContentRegionAvail().x >= 900 * scale;
        ImGui::BeginChild("settings content",
                          ImVec2(inspector ? ImGui::GetContentRegionAvail().x - 280 * scale : 0, 0),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        switch (g_page)
        {
        case 0:
            page_display();
            break;
        case 1:
            controls_page();
            break;
        case 2:
            page_textures();
            break;
        case 3:
            page_online(mode);
            break;
        case 4:
            page_general(mode);
            break;
        case 5:
            page_debug(mode);
            break;
        case 6:
            page_maintenance(mode);
            break;
        }
        ImGui::EndChild();
        if (inspector)
        {
            ImGui::SameLine();
            ImGui::BeginChild("context help", ImVec2(0, 0),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            pcui::heading("ABOUT THIS OPTION", 18 * scale);
            ImGui::Spacing();
            ImGui::TextWrapped(
                "%s", g_help.empty()
                          ? "Focus or hover a setting to see what it does. Changes save as you make them."
                          : g_help.c_str());
            ImGui::Spacing();
            ImGui::TextColored(pcui::gold(), mode == UI_LAUNCHER ? "Startup changes apply on Play."
                                                                 : "Startup changes apply next launch.");
            ImGui::EndChild();
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    std::string restart = restart_needed();
    if (!compact_footer && !pcui::action_status().empty())
    {
        ImGui::BeginChild("last action", ImVec2(0, ImGui::GetTextLineHeight() * 2), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        ImGui::TextWrapped("%s", pcui::action_status().c_str());
        ImGui::EndChild();
    }
    else if (!compact_footer && !restart.empty())
        ImGui::TextWrapped("%s: %s", mode == UI_LAUNCHER ? "Applies on Play" : "Next launch",
                           restart.c_str());
    else if (!compact_footer)
        ImGui::TextDisabled(mode == UI_LAUNCHER ? "Saved as you change / startup options apply on Play"
                                                : "Saved as you change / startup options apply next launch");
    // Keep actions reachable even at 250% text scale; the body scrolls independently.
    if (mode == UI_LAUNCHER)
    {
        if (ImGui::Button("Quit"))
            result.leave = true;
        ui_target("Quit");
        ImGui::SameLine();
        if (advanced || width < 900 * scale)
        {
            ImGui::BeginDisabled(pcui::mod_busy() || pcui::mod_recovery_needed());
            if (pcui::play_button("PLAY", ImVec2(100 * scale, 0),
                                  tight ? ImGui::GetFontSize() / scale : 30.0f))
                result.play = true;
            ui_target("Play");
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (!compact_footer)
            setting_widget(find("launcher", "skip"), "Skip launcher next time");
        else
        {
            const char *status = mode == UI_LAUNCHER || restart.empty() ? "Saved" : "Next launch";
            if (ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize(status).x)
                ImGui::TextDisabled("%s", status);
        }
    }
    else
    {
        if (ImGui::Button("Close"))
            result.leave = true;
        ImGui::SameLine();
        if (!compact_footer)
            setting_widget(find("launcher", "skip"), "Skip launcher next time");
        else
        {
            const char *status = mode == UI_LAUNCHER || restart.empty() ? "Saved" : "Next launch";
            if (ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize(status).x)
                ImGui::TextDisabled("%s", status);
        }
    }
    if (mode == UI_LAUNCHER && pcui::mod_busy()) {
        result.play = false;
        ImGui::TextWrapped("%s", pcui::mod_status().c_str());
    }
    if (g_setup_request)
    {
        ImGui::OpenPopup("Update / Repair");
        g_setup_request = false;
    }
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0, 0), ImVec2(std::max(200.0f, width - 32 * scale), std::max(160.0f, height - 32 * scale)));
    if (ImGui::BeginPopupModal("Update / Repair", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushTextWrapPos(std::min(ImGui::GetFontSize() * 34, std::max(120.0f, width - 100 * scale)));
        ImGui::TextWrapped("Open FFNY Online Setup to choose a release, update or repair. The launcher will "
                           "close. No installation starts until you choose it in the wizard.");
        ImGui::TextWrapped("Setup: %s",
                           pcui::setup_path().empty() ? "not selected" : pcui::setup_path().c_str());
        if (ImGui::Button("Choose Setup..."))
            pcui::setup_choose();
        if (width > 650 * scale)
            ImGui::SameLine();
        if (ImGui::Button("Download Setup"))
            pcui::open_path("https://github.com/sweeax-exe/ffny-online/releases/latest");
        ImGui::BeginDisabled(!pcui::setup_ready());
        if (ImGui::Button("Open Setup"))
        {
            result.setup = true;
            result.leave = true;
            ImGui::CloseCurrentPopup();
        }
        ui_target("SetupOpen");
        ImGui::EndDisabled();
        if (ImGui::Button("Cancel"))
            ImGui::CloseCurrentPopup();
        ImGui::PopTextWrapPos();
        ImGui::EndPopup();
    }
    ImGui::End();
    return result;
}

// ---- the overlay ----------------------------------------------------------------------------------------------------

#if !defined(_WIN32)
extern "C" void host_posix_overlay_changed(int open);      // src/host_posix.c
#endif

namespace {

std::atomic<bool> g_open(false);
std::atomic<bool> g_toggle(false);
std::atomic<bool> g_note_shown(false);  // F9's "What's wrong?" box is up (pc_ui_report_ask)
bool g_online = false;              // the overlay shows the online screens (the main menu's ONLINE)
bool g_exit = false;                // the overlay shows the main menu's QUIT FFNY ONLINE? prompt
bool g_cupd = false;                // build 86: the main menu's "New community content is out" popup
std::atomic<bool> g_exit_req{false};    // ESC or a click on the EXIT chip (window thread)
bool g_ms = false;                  // the overlay shows MILESTONES (the user-ID screen, the Story crib)
bool g_community = false;           // the overlay shows the community window (MORE on a select screen)
bool g_skin = false;                // build 85: the overlay shows the skin window over a select screen
bool g_towers = false;              // Towers: the overlay shows the climb window between floors (towers_ui.inc)
// Build 112 (#227): the overlay key over one of the overlay's own screens (an online page, a room, the windows
// above) opens the settings panel over that screen, which stays drawn behind it and keeps running (a match that
// starts still closes it all); the key again, ESC, B or the panel's Close goes back to that screen. Before, the key
// shut the screen itself: the game's own menus showed behind the panel, and they took the input once it closed.
bool g_settings_over = false;
std::atomic<bool> g_ms_req{false};      // a click on the MILESTONES chip (window thread)
std::atomic<int> g_menu_eats_back{0};   // the title reads no BACK (VIEW) on the main menu (game thread)
bool g_exit_view_down = true;       // the pad's VIEW was held last frame (true: a held one never opens it)
// A VIEW press the title's own pad read saw and lost to g_menu_eats_back (game thread,
// pc_ui_menu_back_pressed). The overlay samples the pads once a frame, so a short press during a
// slow frame never reached it: the press was eaten and nothing opened (build 69's boot --goto exit).
std::atomic<bool> g_exit_view_latch{false};
bool g_just_opened = false;
bool g_ready = false;               // the context and backends exist (under the lock)
#if defined(_WIN32)
HWND g_window = nullptr;
ID3D11Device *g_device = nullptr;
#else
UiWindow g_window = nullptr;        // unused: the overlay is drawn in the picture's own window
#endif
int g_overlay_vk = VK_F1;

struct Chord { int src[3]; int n; UiTick since; bool fired; };
std::vector<Chord> g_chords;        // read and written on the drawing thread, and by apply_settings under the lock
std::vector<Chord> g_mark_chords;   // [debug] mark_pad: the recorder's mark, from a pad
std::vector<Chord> g_song_chords;   // [audio] next_song_pad (next_song.h)
std::atomic<int> g_next_song_vk{'M'};   // [audio] next_song_key (0: none)
std::vector<Chord> g_prev_song_chords;   // [audio] prev_song_pad
std::atomic<int> g_prev_song_vk{'N'};   // [audio] prev_song_key (0: none)
std::vector<Chord> g_rec_chords;    // [recording] pad (recording_mode.h)
std::atomic<int> g_rec_vk{0x79};    // [recording] key, VK_F10 by default (0: none)

void parse_chord_list(const std::string &text, std::vector<Chord> &chords)
{
    chords.clear();
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t comma = text.find(',', pos);
        std::string alt = text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = comma == std::string::npos ? text.size() + 1 : comma + 1;
        Chord c = {};
        size_t p = 0;
        while (p <= alt.size() && c.n < 3) {
            size_t plus = alt.find('+', p);
            std::string name = alt.substr(p, plus == std::string::npos ? std::string::npos : plus - p);
            p = plus == std::string::npos ? alt.size() + 1 : plus + 1;
            size_t a = name.find_first_not_of(" \t"), b = name.find_last_not_of(" \t");
            if (a == std::string::npos) continue;
            int src = xbox_InputMap_SourceFromName(name.substr(a, b - a + 1).c_str());
            if (src > INPUT_SRC_NONE) c.src[c.n++] = src;
        }
        if (c.n) chords.push_back(c);
    }
}

void parse_chords()
{
    parse_chord_list(get_text("ui", "overlay_pad"), g_chords);
    parse_chord_list(get_text("debug", "mark_pad"), g_mark_chords);
    parse_chord_list(get_text("audio", "next_song_pad"), g_song_chords);
    parse_chord_list(get_text("audio", "prev_song_pad"), g_prev_song_chords);
    parse_chord_list(get_text("recording", "pad"), g_rec_chords);
}

// [audio] next_song_pad: a chord acts at once, when its last button goes down, on any pad, while the
// overlay is shut (its own screens read the pads). Not while the left stick is in as well, unless the
// chord names it (L3+R3 is the overlay's chord).
void next_song_pad_poll()
{
    if (g_song_chords.empty() && g_prev_song_chords.empty()) return;
    InputRaw all;
    memset(&all, 0, sizeof(all));
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (!xbox_HostInputRawPad(slot, &raw)) continue;
        for (int s = 0; s < INPUT_SRC_COUNT; s++)
            if (raw.src[s] > all.src[s]) all.src[s] = raw.src[s];
    }
    bool shut = !g_open.load() && !g_note_shown.load() && !ui_capturing();
    for (int back = 0; back < 2; back++)
        for (Chord &c : back ? g_prev_song_chords : g_song_chords) {
            bool held = true, names_l3 = false;
            for (int i = 0; i < c.n; i++) {
                held = held && all.src[c.src[i]] >= 16384;
                names_l3 = names_l3 || c.src[i] == INPUT_SRC_LEFT_STICK_CLICK;
            }
            if (!names_l3 && all.src[INPUT_SRC_LEFT_STICK_CLICK] >= 16384) held = false;
            if (held && !c.fired && shut) {
                if (back) next_song_back_request("pad");
                else next_song_request("pad");
            }
            c.fired = held;
        }
}

// A chord of `chords` was just completed, on any pad: one button at once, two or three held half a second.
bool chords_pressed(std::vector<Chord> &chords)
{
    InputRaw all;
    memset(&all, 0, sizeof(all));
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (!xbox_HostInputRawPad(slot, &raw)) continue;
        for (int s = 0; s < INPUT_SRC_COUNT; s++)
            if (raw.src[s] > all.src[s]) all.src[s] = raw.src[s];
    }
    UiTick now = ui_ticks();
    bool fire = false;
    for (Chord &c : chords) {
        bool held = true;
        for (int i = 0; i < c.n; i++) held = held && all.src[c.src[i]] >= 16384;
        if (!held) { c.since = 0; c.fired = false; continue; }
        if (!c.since) c.since = now;
        if (!c.fired && now - c.since >= (c.n > 1 ? 500u : 0u)) { c.fired = true; fire = true; }
    }
    return fire;
}

// After the overlay closes the game gets its controls back only once every button and key is
// released: the A or B that closed it would otherwise reach the menu underneath (and A on ONLINE
// would open the online screens again at once).
bool g_hold_input = false;

bool controls_released()
{
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (!xbox_HostInputRawPad(slot, &raw)) continue;
        for (int s = 0; s < INPUT_SRC_COUNT; s++)
            if (raw.src[s] >= 12000) return false;
    }
#if defined(_WIN32)
    static const int keys[] = { VK_RETURN, VK_ESCAPE, VK_SPACE, VK_BACK, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT,
                                'K', 'L', 'J', 'I', 'W', 'A', 'S', 'D', VK_LBUTTON };
    for (int k : keys)
        if (GetAsyncKeyState(k) & 0x8000) return false;
#endif
    return true;
}

void release_input_when_idle()
{
    if (g_hold_input && !g_open.load() && !g_note_shown.load() && controls_released()) {
        g_hold_input = false;
        xbox_HostInputSetUiActive(0);
    }
}

// Pad buttons that open and close the overlay, from any pad.
bool pad_toggle_pressed() { return chords_pressed(g_chords); }

// The recorder's mark from a pad; checked once a frame wherever the overlay chord is.
void pad_mark_poll()
{
    if (recorder_on() && !g_mark_chords.empty() && !ui_capturing() && chords_pressed(g_mark_chords))
        recorder_mark("pad");
    // [recording] pad (build 99): recording mode, while the overlay is shut
    if (!g_rec_chords.empty() && !ui_capturing() && chords_pressed(g_rec_chords) && !g_open.load())
        recording_mode_toggle((unsigned long long)ui_ticks());
}

#if !defined(_WIN32)
// F9 off Windows: no picture is taken there, the log goes alone.
void report_now()
{
    if (bug_report_f9()) bug_report_send("picture", NULL, NULL);
}
#endif

// A bug report without a keyboard (report_chord.h): both shoulder buttons and both triggers of one pad held for two
// seconds are F9, over every screen as F9 is; after one second a line says so. Not while a pad button is being
// chosen in the settings, nor while F9's own box is up. In a fight the four buttons do what they always do: the
// report needs no pause.
void report_pad_poll()
{
    static ReportChord chord[4];
    static const int four[] = { INPUT_SRC_LEFT_SHOULDER, INPUT_SRC_RIGHT_SHOULDER, INPUT_SRC_LEFT_TRIGGER,
                                INPUT_SRC_RIGHT_TRIGGER };
    bool may = !ui_capturing() && !g_note_shown.load();
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        bool held = may && xbox_HostInputRawPad(slot, &raw);
        for (int s : four) held = held && raw.src[s] >= 16384;
        switch (report_chord_step(&chord[slot], held, (uint64_t)ui_ticks())) {
        case REPORT_CHORD_SAY: bug_report_hold_hint(1); break;
        case REPORT_CHORD_LET_GO: bug_report_hold_hint(0); break;
        case REPORT_CHORD_FIRE:
            fprintf(stderr, "[REPORT] pad %d: both shoulder buttons and both triggers held: as F9\n", slot + 1);
            bug_report_hold_hint(0);
#if defined(_WIN32)
            d3d11_translator_f9();
#else
            report_now();
#endif
            break;
        }
    }
}

void set_open(bool open)
{
    if (g_open.load() == open) return;
    g_open = open;
    g_just_opened = open;
    if (!open) g_online = g_exit = g_ms = g_skin = g_cupd = g_community = g_towers = g_settings_over = false;
    if (open) { g_hold_input = false; xbox_HostInputSetUiActive(1); }
    else g_hold_input = true;           // released in release_input_when_idle
#if !defined(_WIN32)
    host_posix_overlay_changed(open ? 1 : 0);       // the pointer shows, and typing is delivered
#endif
    fprintf(stderr, "[UI] overlay %s\n", open ? "opened" : "closed");
    fflush(stderr);
    recorder_event("overlay", open ? "\"open\":true" : "\"open\":false");
}

// One of the overlay's own screens is up (not the settings panel alone).
bool screen_up() { return g_online || g_exit || g_ms || g_skin || g_cupd || g_community || g_towers; }

const char *screen_name()
{
    return g_online ? "online" : g_exit ? "exit" : g_ms ? "milestones" : g_skin ? "skins" : g_cupd ? "update" :
           g_community ? "community" : g_towers ? "towers" : "";
}

// The settings panel over a screen, or back to that screen. The game's input stays held throughout.
void settings_over(bool on)
{
    if (g_settings_over == on) return;
    g_settings_over = on;
    if (on) g_just_opened = true;       // the panel takes the focus, as when the overlay opens
    fprintf(stderr, "[UI] settings %s the %s screen\n", on ? "opened over" : "closed: back to", screen_name());
    fflush(stderr);
    recorder_event("overlay", on ? "\"settings\":true" : "\"settings\":false");
}

// The overlay key (F1, the pad chord, the tests' control channel): the settings over a screen and back, else the
// overlay itself opens or shuts.
void overlay_key()
{
    if (g_settings_over) settings_over(false);
    else if (g_open.load() && screen_up()) settings_over(true);
    else set_open(!g_open.load());
}

// While the settings panel is over a screen, that screen still runs each frame (a room's match, a hub move) but
// sees no input: the panel has it. Everything ImGui answers input questions from is put aside for the screen's
// call and given back for the panel's.
struct InputHidden {
    ImGuiKeyData keys[ImGuiKey_NamedKey_COUNT];
    bool down[5], clicked[5], dbl[5], released[5];
    ImU16 count[5];
    float dur[5], dur_prev[5];
    ImVec2 pos, delta;
    float wheel, wheel_h;
    bool ctrl, shift, alt, super;
    ImGuiKeyChord mods;
    ImVector<ImWchar> chars;
    explicit InputHidden(ImGuiIO &io) : io_(io)
    {
        memcpy(keys, io.KeysData, sizeof(keys));
        for (ImGuiKeyData &k : io.KeysData) { k.Down = false; k.DownDuration = k.DownDurationPrev = -1.0f; k.AnalogValue = 0; }
        for (int b = 0; b < 5; b++) {
            down[b] = io.MouseDown[b]; clicked[b] = io.MouseClicked[b]; dbl[b] = io.MouseDoubleClicked[b];
            released[b] = io.MouseReleased[b]; count[b] = io.MouseClickedCount[b];
            dur[b] = io.MouseDownDuration[b]; dur_prev[b] = io.MouseDownDurationPrev[b];
            io.MouseDown[b] = io.MouseClicked[b] = io.MouseDoubleClicked[b] = io.MouseReleased[b] = false;
            io.MouseClickedCount[b] = 0;
            io.MouseDownDuration[b] = io.MouseDownDurationPrev[b] = -1.0f;
        }
        pos = io.MousePos; delta = io.MouseDelta; wheel = io.MouseWheel; wheel_h = io.MouseWheelH;
        io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX); io.MouseDelta = ImVec2(0, 0); io.MouseWheel = io.MouseWheelH = 0;
        ctrl = io.KeyCtrl; shift = io.KeyShift; alt = io.KeyAlt; super = io.KeySuper; mods = io.KeyMods;
        io.KeyCtrl = io.KeyShift = io.KeyAlt = io.KeySuper = false; io.KeyMods = 0;
        chars.swap(io.InputQueueCharacters);
    }
    ~InputHidden()
    {
        ImGuiIO &io = io_;
        memcpy(io.KeysData, keys, sizeof(keys));
        for (int b = 0; b < 5; b++) {
            io.MouseDown[b] = down[b]; io.MouseClicked[b] = clicked[b]; io.MouseDoubleClicked[b] = dbl[b];
            io.MouseReleased[b] = released[b]; io.MouseClickedCount[b] = count[b];
            io.MouseDownDuration[b] = dur[b]; io.MouseDownDurationPrev[b] = dur_prev[b];
        }
        io.MousePos = pos; io.MouseDelta = delta; io.MouseWheel = wheel; io.MouseWheelH = wheel_h;
        io.KeyCtrl = ctrl; io.KeyShift = shift; io.KeyAlt = alt; io.KeySuper = super; io.KeyMods = mods;
        io.InputQueueCharacters.swap(chars);
    }
    InputHidden(const InputHidden &) = delete;
    InputHidden &operator=(const InputHidden &) = delete;
private:
    ImGuiIO &io_;
};

// The screens draw on the foreground list, which ImGui puts over every window. Under the settings panel what they
// drew this frame (on a dark backdrop, so the game's own menus never show through) becomes the background list:
// behind the panel, and under the panel's own dimming.
void screen_under_begin(ImVec2 display)
{
    ImGui::GetBackgroundDrawList();     // both lists live this frame, so the swap moves two current ones
    ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(0, 0), display, IM_COL32(8, 8, 10, 255));
}

void screen_under_end()
{
    ImGuiViewportP *vp = (ImGuiViewportP *)ImGui::GetMainViewport();
    std::swap(vp->BgFgDrawLists[0], vp->BgFgDrawLists[1]);
}

} // namespace

#if defined(_WIN32)
extern "C" void pc_ui_set_window(HWND window) { g_window = window; }

// The window's finished picture, the overlay included, as rows of B, G, R, A from the top. It reads
// the swap chain's own buffer, never the screen, so nothing else on the desktop gets in.
static bool read_window_picture(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv,
                                std::vector<unsigned char> &out, unsigned &w, unsigned &h)
{
    ID3D11Resource *res = nullptr;
    ID3D11Texture2D *back = nullptr, *staging = nullptr;
    bool ok = false;
    rtv->GetResource(&res);
    if (!res) return false;
    if (FAILED(res->QueryInterface(IID_PPV_ARGS(&back)))) { res->Release(); return false; }
    res->Release();
    D3D11_TEXTURE2D_DESC desc;
    back->GetDesc(&desc);
    bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    bool rgba = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    if ((bgra || rgba) && SUCCEEDED(dev->CreateTexture2D(&desc, nullptr, &staging))) {
        D3D11_MAPPED_SUBRESOURCE map;
        ctx->CopyResource(staging, back);
        if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
            w = desc.Width;
            h = desc.Height;
            out.resize((size_t)w * h * 4);
            for (unsigned y = 0; y < h; y++) {
                const unsigned char *src = (const unsigned char *)map.pData + (size_t)y * map.RowPitch;
                unsigned char *dst = out.data() + (size_t)y * w * 4;
                for (unsigned x = 0; x < w; x++) {
                    dst[x * 4 + 0] = src[x * 4 + (bgra ? 0 : 2)];
                    dst[x * 4 + 1] = src[x * 4 + 1];
                    dst[x * 4 + 2] = src[x * 4 + (bgra ? 2 : 0)];
                    dst[x * 4 + 3] = 255;
                }
            }
            ctx->Unmap(staging, 0);
            ok = true;
        }
        staging->Release();
    }
    back->Release();
    return ok;
}

// RECOMP_OVERLAY_SHOT_DIR=<folder>: test runs write the finished picture, the overlay included,
// every RECOMP_OVERLAY_SHOT_MS (default 2000) while the overlay draws, as <ms since the first>.bmp
// (<ms>-<page>.bmp while RECOMP_TEST_ONLINE_GALLERY shows the online pages).
static void overlay_shot(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv)
{
    static const char *dir = getenv("RECOMP_OVERLAY_SHOT_DIR");
    static UiTick first, last;
    static unsigned period = 0;
    if (!dir || !*dir) return;
    if (!period) {
        const char *ms = getenv("RECOMP_OVERLAY_SHOT_MS");
        period = ms && atoi(ms) > 0 ? (unsigned)atoi(ms) : 2000;
    }
    UiTick now = ui_ticks();
    if (!first) first = now;
    const char *label = online_screen::shot_label();     // the online gallery's page
    // RECOMP_OVERLAY_SHOT_FAST="<ms>:<prefix>[|<prefix>...]" (build 108): pages whose label starts so are taken every
    // <ms> instead (a frame sequence of an animation, e.g. "120:faction-pick|faction-confirm")
    unsigned every = period;
    {
        static const char *fast = getenv("RECOMP_OVERLAY_SHOT_FAST");
        if (fast && *fast && label && strchr(fast, ':')) {
            for (const char *p = strchr(fast, ':') + 1; *p;) {
                const char *end = strchr(p, '|');
                size_t n = end ? (size_t)(end - p) : strlen(p);
                if (n && !strncmp(label, p, n)) { every = (unsigned)atoi(fast); break; }
                if (!end) break;
                p = end + 1;
            }
        }
    }
    if (last && now - last < every) return;
    last = now;
    std::vector<unsigned char> pic;
    unsigned w = 0, h = 0;
    if (!read_window_picture(dev, ctx, rtv, pic, w, h)) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%06u%s%s.bmp", dir, (unsigned)(now - first), label ? "-" : "",
             label ? label : "");
    FILE *f = fopen(path, "wb");
    if (!f) return;
    unsigned row = w * 4, size = 54 + row * h;
    unsigned char header[54] = { 'B', 'M' };
    memcpy(header + 2, &size, 4);
    header[10] = 54; header[14] = 40;
    memcpy(header + 18, &w, 4);
    int height = -(int)h;
    memcpy(header + 22, &height, 4);
    header[26] = 1; header[28] = 32;
    fwrite(header, 1, 54, f);
    fwrite(pic.data(), 1, pic.size(), f);
    fclose(f);
}

// F9's picture report. d3d11_translator.c takes the game's own frame, before this overlay draws, so a
// report sent from the online hub, a room or the settings showed only the main menu behind them. It
// asks here for the frame as the window shows it, and that picture replaces the game-only one before
// the report reads it (bug_report.c reads the file 2.5 s later). Written as the 24-bit bottom-up BMP
// the report reads, at most 720 lines high (a box average): the service takes 8 MB a report.
static std::atomic<bool> g_report_pending;
static char g_report_path[1024];

static void report_shot(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv)
{
    std::vector<unsigned char> pic;
    unsigned sw = 0, sh = 0;
    if (!read_window_picture(dev, ctx, rtv, pic, sw, sh) || !sw || !sh) {
        fprintf(stderr, "[REPORT] picture report: the window's picture could not be read; the game's frame is sent\n");
        return;
    }
    unsigned k = (sh + 719) / 720;
    unsigned w = sw / k, h = sh / k, row = ((w * 3) + 3) & ~3u, size = 54 + row * h;
    char tmp[1040];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_report_path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    unsigned char header[54] = { 'B', 'M' };
    memcpy(header + 2, &size, 4);
    header[10] = 54; header[14] = 40;
    memcpy(header + 18, &w, 4);
    memcpy(header + 22, &h, 4);
    header[26] = 1; header[28] = 24;
    fwrite(header, 1, 54, f);
    std::vector<unsigned char> line(row, 0);
    for (unsigned y = 0; y < h; y++) {
        unsigned sy = (h - 1 - y) * k;      // BMP rows run bottom to top
        for (unsigned x = 0; x < w; x++) {
            unsigned sum[3] = { 0, 0, 0 };
            for (unsigned j = 0; j < k; j++) {
                const unsigned char *src = pic.data() + ((size_t)(sy + j) * sw + (size_t)x * k) * 4;
                for (unsigned i = 0; i < k; i++)
                    for (unsigned c = 0; c < 3; c++) sum[c] += src[i * 4 + c];
            }
            for (unsigned c = 0; c < 3; c++) line[x * 3 + c] = (unsigned char)(sum[c] / (k * k));
        }
        fwrite(line.data(), 1, row, f);
    }
    bool ok = !ferror(f);
    fclose(f);
    if (!ok || !MoveFileExA(tmp, g_report_path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp);
        fprintf(stderr, "[REPORT] picture report: the window's picture could not be saved; the game's frame is sent\n");
        return;
    }
    fprintf(stderr, "[REPORT] picture report: the window's picture with the overlay, %ux%u (window %ux%u), to %s\n", w,
            h, sw, sh, g_report_path);
}

extern "C" void pc_ui_report_shot(const char *path)
{
    if (!path || !*path || g_report_pending.load()) return;
    snprintf(g_report_path, sizeof(g_report_path), "%s", path);
    g_report_pending = true;
}

// ---- F9's "What's wrong?" box ----------------------------------------------------------------------------------------
//
// Reports came with a picture and a log and no hint of what the player saw. After F9's picture is taken
// a small box asks for one optional line: typed, or picked letter by letter with the pad as on the
// online-name page. Enter or A sends it, Esc or B sends without text, and a minute with nothing pressed
// sends without text. The box is never in the picture: it opens the frame after report_shot (or after
// the frame F9's picture was the game's own). While it is up the game gets no input (offline the fight
// goes on without the player) and the screens under it (the settings, the online pages) get none either.
//
// Not in an online match (lockstep): it cannot pause, so a box that held the controls would leave the
// fighter standing while the player types, and one that did not would turn the typing into moves.
// There the report goes at once ("Bug report sent. Add a note after the match."), and once the match is
// over (back in the room or the menus) a small line offers the box for about 20 s: "Add a note to your bug
// report? (Y)". Y opens the same box; its line is added to that report (bug_report_add_note). A match
// that starts while the box is up sends it without text (the late box: with what is typed so far).

struct NoteBox {
    bool pending = false;           // asked for: opens the frame after the picture is taken
    bool open = false;
    bool swallow = false;           // closed over a screen: the keys that closed it stay away from it until let go
    bool pad_used = false;          // up/down picked a letter: show where
    bool late = false;              // the note for the report an online match sent (the offer's box)
    char path[1024] = "";
    char text[BUG_REPORT_NOTE_MAX + 1] = "";
    int pos = 0;                    // the cursor: before text[pos]
    float scroll = 0;               // the field's text, moved left to keep the cursor in sight
    UiTick opened = 0, last = 0;    // last: the last key, button or click
    ImVec4 send, skip;              // the buttons, as last drawn (x0, y0, x1, y1), for the mouse
    size_t test_at = 0;             // RECOMP_TEST_REPORT_NOTE: how much is typed
    int test_key = 0;               // and the key it holds down for a frame
};
static NoteBox g_note;
static const UiTick NOTE_TIMEOUT_MS = 60000;
// What up and down step through, as on the online-name page (online_screen.cpp NAME_CHARS), with the
// small letters first: a note is a sentence.
static const char NOTE_CHARS[] = " abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,!?'-:/()&";

extern "C" int pc_ui_report_ask(const char *path)
{
    if (!path || !*path) return 0;
    if (netplay_active()) {
        fprintf(stderr, "[REPORT] online match: no \"What's wrong?\" box, the report goes now; a note may follow "
                        "after the match\n");
        bug_report_send_online("picture", NULL, path);
        return 1;
    }
    ui_lock();
    bool asked = g_window && !g_note.open && !g_note.pending;
    if (asked) {
        snprintf(g_note.path, sizeof(g_note.path), "%s", path);
        g_note.pending = true;
    }
    ui_unlock();
    return asked ? 1 : 0;
}

static void note_open()
{
    NoteBox &n = g_note;
    n.pending = false;
    n.open = true;
    n.swallow = false;
    n.pad_used = false;
    n.text[0] = 0;
    n.pos = 0;
    n.scroll = 0;
    n.opened = n.last = ui_ticks();
    n.send = n.skip = ImVec4(0, 0, 0, 0);
    n.test_at = 0;
    n.test_key = 0;
    g_note_shown = true;
    g_hold_input = false;
    xbox_HostInputSetUiActive(1);       // the game gets no input while the box is up
    fprintf(stderr, "[REPORT] \"What's wrong?\" box open: Enter or A sends, Esc or B sends without text, %u s\n",
            (unsigned)(NOTE_TIMEOUT_MS / 1000));
    fflush(stderr);
}

static void note_finish(bool with_text, const char *how)
{
    NoteBox &n = g_note;
    if (!with_text) n.text[0] = 0;
    fprintf(stderr, "[REPORT] \"What's wrong?\" box closed (%s): %s\n", how,
            n.late ? (n.text[0] ? "the note goes to the match's report" : "no note") :
            n.text[0] ? "sent with the note" : "sent without text");
    fflush(stderr);
    if (n.late) bug_report_add_note(n.text);        // empty: the offer is dropped
    else bug_report_send_note("picture", NULL, n.path, n.text);
    n.late = false;
    n.open = false;
    g_note_shown = false;
    if (g_open.load()) {
        n.swallow = true;               // the screen under it: not the Enter or A that sent it
    } else if (netplay_active()) {
        g_hold_input = false;           // a match started: the fight's controls at once
        xbox_HostInputSetUiActive(0);
    } else {
        g_hold_input = true;            // released in release_input_when_idle, once everything is let go
    }
}

// RECOMP_TEST_REPORT_NOTE=<text>: a test types the text into the box, a character a frame through
// ImGui's own queue, then presses Enter. "<esc>" presses Esc instead, "<wait>" lets it run out. Only
// with RECOMP_ACCOUNT_SERVER set, like the test's F9. Called before NewFrame, so the frame reads it.
static void note_test_feed(ImGuiIO &io)
{
    static const char *text = (getenv("RECOMP_ACCOUNT_SERVER") && *getenv("RECOMP_ACCOUNT_SERVER"))
                                  ? getenv("RECOMP_TEST_REPORT_NOTE") : nullptr;
    NoteBox &n = g_note;
    if (!text || !*text || !n.open || strcmp(text, "<wait>") == 0) return;
    if (n.test_key) {                   // let go of the key pressed last frame
        io.AddKeyEvent((ImGuiKey)n.test_key, false);
        n.test_key = 0;
        return;
    }
    UiTick since = ui_ticks() - n.opened;
    if (since < 1500) return;           // up and empty a moment first, for the pictures
    bool esc = strcmp(text, "<esc>") == 0;
    size_t len = esc ? 0 : strlen(text);
    if (n.test_at < len) {
        io.AddInputCharacter((unsigned)(unsigned char)text[n.test_at++]);
        if (n.test_at == len) n.opened = ui_ticks() - 1500;    // typed: the text stays up a moment
        return;
    }
    if (since < 4000) return;
    n.test_key = esc ? ImGuiKey_Escape : ImGuiKey_Enter;
    io.AddKeyEvent((ImGuiKey)n.test_key, true);
}

// Before any screen reads this frame's input: the box takes every key, button and character. While it is
// up, and after it closed over a screen until everything is let go, nothing under it sees them.
static void note_input(ImGuiIO &io)
{
    NoteBox &n = g_note;
    const ImGuiID owner = ImHashStr("ffny-report-note");
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; k++)
        ImGui::SetKeyOwner((ImGuiKey)k, owner, ImGuiInputFlags_LockThisFrame);
    if (!n.open) {
        io.InputQueueCharacters.resize(0);
        if (controls_released()) n.swallow = false;
        return;
    }
    // RECOMP_TEST_REPORT_NOTE: the test types; the pad script's presses (a room's ready-ups) are not answers
    static const bool test_types = getenv("RECOMP_ACCOUNT_SERVER") && *getenv("RECOMP_ACCOUNT_SERVER") &&
                                   getenv("RECOMP_TEST_REPORT_NOTE") && *getenv("RECOMP_TEST_REPORT_NOTE");
    auto hit = [&](std::initializer_list<ImGuiKey> keys, bool repeat) {
        for (ImGuiKey k : keys) {
            if (test_types && k >= ImGuiKey_GamepadStart && k <= ImGuiKey_GamepadRStickDown) continue;
            if (ImGui::IsKeyPressed(k, repeat ? ImGuiInputFlags_Repeat : ImGuiInputFlags_None, owner)) return true;
        }
        return false;
    };
    auto inside = [&](const ImVec4 &r) {
        return r.z > r.x && io.MousePos.x >= r.x && io.MousePos.x < r.z && io.MousePos.y >= r.y && io.MousePos.y < r.w;
    };
    UiTick now = ui_ticks();
    if (now - n.opened < 400) {         // a button the fight already held is not an answer
        io.InputQueueCharacters.resize(0);
        return;
    }
    int len = (int)strlen(n.text);
    bool any = io.InputQueueCharacters.Size > 0;
    for (int i = 0; i < io.InputQueueCharacters.Size; i++) {    // typing: printable ASCII, at the cursor
        ImWchar c = io.InputQueueCharacters[i];
        if (c < 0x20 || c > 0x7E || len >= BUG_REPORT_NOTE_MAX) continue;
        memmove(n.text + n.pos + 1, n.text + n.pos, (size_t)(len - n.pos + 1));
        n.text[n.pos++] = (char)c;
        len++;
    }
    io.InputQueueCharacters.resize(0);
    bool left = hit({ ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft }, true);
    bool right = hit({ ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight }, true);
    bool up = hit({ ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp }, true);
    bool down = hit({ ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown }, true);
    bool back = hit({ ImGuiKey_Backspace, ImGuiKey_GamepadFaceLeft }, true);       // X: the character before
    bool del = hit({ ImGuiKey_Delete }, true);
    bool space = hit({ ImGuiKey_GamepadFaceUp }, true);                          // Y: a space
    bool home = hit({ ImGuiKey_Home }, false), end = hit({ ImGuiKey_End }, false);
    bool send = hit({ ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadStart }, false);
    bool skip = hit({ ImGuiKey_Escape, ImGuiKey_GamepadFaceRight }, false);
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None, owner)) {
        any = true;
        if (inside(n.send)) send = true;
        else if (inside(n.skip)) skip = true;
    }
    any = any || left || right || up || down || back || del || space || home || end || send || skip;
    if (left && n.pos > 0) n.pos--;
    if (right && n.pos < len) n.pos++;
    if (home) n.pos = 0;
    if (end) n.pos = len;
    if (back && n.pos > 0) {
        memmove(n.text + n.pos - 1, n.text + n.pos, (size_t)(len - n.pos + 1));
        n.pos--;
        len--;
    }
    if (del && n.pos < len) {
        memmove(n.text + n.pos, n.text + n.pos + 1, (size_t)(len - n.pos));
        len--;
    }
    if (space && len < BUG_REPORT_NOTE_MAX) {
        memmove(n.text + n.pos + 1, n.text + n.pos, (size_t)(len - n.pos + 1));
        n.text[n.pos++] = ' ';
        len++;
    }
    if ((up || down) && (n.pos < len || len < BUG_REPORT_NOTE_MAX)) {   // the letter at the cursor, a new one at the end
        const int count = (int)sizeof(NOTE_CHARS) - 1;
        if (n.pos == len) { n.text[len] = ' '; n.text[len + 1] = 0; len++; }
        const char *at = strchr(NOTE_CHARS, n.text[n.pos]);
        int i = at ? (int)(at - NOTE_CHARS) : 0;
        n.text[n.pos] = NOTE_CHARS[(i + (up ? 1 : count - 1)) % count];
        n.pad_used = true;
    }
    if (any) n.last = now;
    if (send) note_finish(true, "Send");
    else if (skip) note_finish(false, "Send without text");
    else if (netplay_active()) note_finish(n.late, "an online match started");
    else if (now - n.last >= NOTE_TIMEOUT_MS) note_finish(false, "no answer in 60 s");
}

// ---- the offer after an online match ---------------------------------------------------------------------------------
//
// The report an online match sent may get its note once the match is over: a line under the toast,
// "Add a note to your bug report? (Y)", for 20 s of being shown (it waits while a match runs, the overlay's
// QUIT prompt or F9's own box is up). Y on a pad (a new press) or the Y key (not while a text field has
// the keys, pc_ui_window_message) opens the box; the time running out drops the offer.
struct NoteOffer {
    bool active = false;
    UiTick left = 0, last = 0;      // left: of the 20 s, counted only while it shows
    bool pad_down = true;           // Y held when it came up: only a new press counts
    char id[8] = "";
};
static NoteOffer g_offer;
static std::atomic<bool> g_offer_visible(false), g_offer_key(false);
// build 86.1: the fight chat's hold on the window's keys and clicks, set once a frame (pc_ui_window_message, rts_chat_route)
static std::atomic<int> g_fc_keys(0);
static std::atomic<bool> g_fc_typing(false);
static const UiTick OFFER_MS = 20000;

// Called each frame under the lock, before F9's box opens: whether the line shows this frame.
static bool note_offer_update()
{
    NoteOffer &o = g_offer;
    char id[8];
    UiTick now = ui_ticks();
    bool pad = false;
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (xbox_HostInputRawPad(slot, &raw) && raw.src[INPUT_SRC_NORTH] >= 16384) pad = true;
    }
    bool press = pad && !o.pad_down;
    o.pad_down = pad;
    bool key = g_offer_key.exchange(false);
    if (!bug_report_note_waiting(id, sizeof(id))) {
        o.active = false;
        return false;
    }
    // after the room's whole match (a ranked set, a rematch run): the next fight would close the box
    if (netplay_active() || netplay_match_locked() || g_note.open || g_note.pending || g_exit || ui_capturing()) {
        o.last = 0;                 // waits; the time runs only while it shows
        return false;
    }
    if (!o.active || strcmp(o.id, id) != 0) {
        o.active = true;
        o.left = OFFER_MS;
        o.last = 0;
        press = key = false;
        snprintf(o.id, sizeof(o.id), "%s", id);
        fprintf(stderr, "[REPORT] note offer for report %s: Y adds a note, %u s\n", id, (unsigned)(OFFER_MS / 1000));
    }
    if (o.last) o.left = now - o.last >= o.left ? 0 : o.left - (now - o.last);
    o.last = now;
    // RECOMP_TEST_REPORT_NOTE (with RECOMP_ACCOUNT_SERVER, as for the box): Y 1.5 s after it shows
    static const bool test = getenv("RECOMP_ACCOUNT_SERVER") && *getenv("RECOMP_ACCOUNT_SERVER") &&
                             getenv("RECOMP_TEST_REPORT_NOTE") && *getenv("RECOMP_TEST_REPORT_NOTE");
    bool test_y = test && OFFER_MS - o.left >= 1500;     // 1.5 s of being shown (not of waiting)
    if (press || key || test_y) {
        fprintf(stderr, "[REPORT] note offer for report %s: taken (%s)\n", id,
                press ? "pad Y" : key ? "the Y key" : "test");
        o.active = false;
        g_note.path[0] = 0;
        g_note.late = true;
        g_note.pending = true;      // opens below, this frame
        return false;
    }
    if (!o.left) {
        fprintf(stderr, "[REPORT] note offer for report %s: no answer in %u s\n", id, (unsigned)(OFFER_MS / 1000));
        o.active = false;
        bug_report_note_drop();
        return false;
    }
    return true;
}

static void note_offer_draw(ImVec2 display)
{
    NoteOffer &o = g_offer;
    ImDrawList *fg = ImGui::GetForegroundDrawList();
    ImFont *font = g_font_bold ? g_font_bold : ImGui::GetFont(), *body = ImGui::GetFont();
    const bool ps = pc_ui_button_icons() == PC_UI_ICONS_PLAYSTATION;
    float size = std::max(17.0f, display.y * 0.025f);
    char text[96], left[24];
    snprintf(text, sizeof(text), "Add a note to your bug report? (%s)", ps ? "Triangle" : "Y");
    snprintf(left, sizeof(left), "%u s", (unsigned)((o.left + 999) / 1000));
    ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, text), l = body->CalcTextSizeA(size * 0.8f, FLT_MAX, 0, left);
    float w = t.x + size * 0.8f + l.x;
    ImVec2 at((display.x - w) * 0.5f, display.y * 0.24f);
    fg->AddRectFilled(ImVec2(at.x - size, at.y - size * 0.5f), ImVec2(at.x + w + size, at.y + t.y + size * 0.5f),
                      IM_COL32(0, 0, 0, 210), size * 0.3f);
    fg->AddRectFilled(ImVec2(at.x - size, at.y - size * 0.5f), ImVec2(at.x - size + size * 0.18f, at.y + t.y + size * 0.5f),
                      ImGui::GetColorU32(k_red));
    fg->AddText(font, size, at, IM_COL32(255, 255, 255, 255), text);
    fg->AddText(body, size * 0.8f, ImVec2(at.x + t.x + size * 0.8f, at.y + (t.y - l.y) * 0.5f), IM_COL32(165, 165, 172, 255), left);
}

// The box: small, in the middle, over everything else this frame draws.
static void note_draw(ImVec2 display)
{
    NoteBox &n = g_note;
    if (!n.open) return;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImFont *body = ImGui::GetFont(), *bold = g_font_bold ? g_font_bold : body;
    const float s = std::max(15.0f, display.y * 0.021f), pad = s;
    const float w = std::min(display.x - 2 * s, s * 36), title = s * 1.3f, line = s * 1.35f;
    const float h = pad + title + s * 0.5f + line + s * 0.6f + line * 1.6f + s * 0.4f + line + s * 0.7f + line * 1.7f + s * 0.6f +
                    line + pad * 0.6f;
    const float x0 = (display.x - w) * 0.5f, y0 = std::max(s, (display.y - h) * 0.5f);
    const ImU32 gold = ImGui::GetColorU32(k_gold), red = ImGui::GetColorU32(k_red), red_hi = ImGui::GetColorU32(k_red_hi);
    const ImU32 white = IM_COL32(240, 240, 240, 255), grey = IM_COL32(165, 165, 172, 255), dim = IM_COL32(110, 110, 118, 255);
    const bool ps = pc_ui_button_icons() == PC_UI_ICONS_PLAYSTATION;
    const char *a = ps ? "Cross" : "A", *b = ps ? "Circle" : "B", *x = ps ? "Square" : "X", *y = ps ? "Triangle" : "Y";
    UiTick now = ui_ticks();
    char buf[200];

    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), IM_COL32(14, 14, 17, 245), s * 0.45f);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), IM_COL32(255, 255, 255, 30), s * 0.45f, 0, 1.0f);
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + s * 0.22f), red, s * 0.45f, ImDrawFlags_RoundCornersTop);
    float cy = y0 + pad;
    const char *head = n.late ? "Add a note to your bug report" : "What's wrong?";
    dl->AddText(bold, title, ImVec2(x0 + pad, cy), gold, head);
    float hw = bold->CalcTextSizeA(title, FLT_MAX, 0, head).x;
    dl->AddText(body, s, ImVec2(x0 + pad + hw + s * 0.5f, cy + (title - s) * 0.7f), grey, "(optional)");
    cy += title + s * 0.5f;
    dl->AddText(body, s * 0.9f, ImVec2(x0 + pad, cy), grey,
                n.late ? "The match's report is sent. One line on what went wrong helps us find it."
                       : "The picture is taken. One line on what went wrong helps us find it.");
    cy += line + s * 0.6f;

    // the field: one line that moves left as it fills, the cursor always in sight
    const float fx0 = x0 + pad, fx1 = x0 + w - pad, fh = line * 1.6f, fy0 = cy, inner = s * 0.6f;
    dl->AddRectFilled(ImVec2(fx0, fy0), ImVec2(fx1, fy0 + fh), IM_COL32(6, 6, 8, 255), s * 0.25f);
    dl->AddRect(ImVec2(fx0, fy0), ImVec2(fx1, fy0 + fh), red_hi, s * 0.25f, 0, 1.5f);
    const float ty = fy0 + (fh - s) * 0.5f, room = fx1 - fx0 - 2 * inner;
    float caret = body->CalcTextSizeA(s, FLT_MAX, 0, n.text, n.text + n.pos).x;
    float cw = n.text[n.pos] ? body->CalcTextSizeA(s, FLT_MAX, 0, n.text + n.pos, n.text + n.pos + 1).x : s * 0.5f;
    if (caret + cw - n.scroll > room) n.scroll = caret + cw - room;
    if (caret - n.scroll < 0) n.scroll = caret;
    dl->PushClipRect(ImVec2(fx0 + 2, fy0 + 2), ImVec2(fx1 - 2, fy0 + fh - 2), true);
    const float tx = fx0 + inner - n.scroll;
    if (n.text[0]) {
        if (n.pad_used && n.text[n.pos])        // the letter up and down change
            dl->AddRectFilled(ImVec2(tx + caret - 1, ty - 2), ImVec2(tx + caret + cw + 1, ty + s + 2), IM_COL32(120, 30, 40, 255), 2);
        dl->AddText(body, s, ImVec2(tx, ty), white, n.text);
    } else {
        dl->AddText(body, s, ImVec2(fx0 + inner, ty), dim, "e.g. the floor turned black in the Hunts Point fight");
    }
    if ((now / 530) % 2 == 0)
        dl->AddRectFilled(ImVec2(tx + caret, ty - 1), ImVec2(tx + caret + 2, ty + s + 1), gold);
    dl->PopClipRect();
    cy += fh + s * 0.4f;
    UiTick left = n.last + NOTE_TIMEOUT_MS > now ? n.last + NOTE_TIMEOUT_MS - now : 0;
    snprintf(buf, sizeof(buf), "Sends by itself in %u s", (unsigned)((left + 999) / 1000));
    dl->AddText(body, s * 0.85f, ImVec2(fx0, cy), dim, buf);
    snprintf(buf, sizeof(buf), "%d / %d", (int)strlen(n.text), BUG_REPORT_NOTE_MAX);
    float bw = body->CalcTextSizeA(s * 0.85f, FLT_MAX, 0, buf).x;
    dl->AddText(body, s * 0.85f, ImVec2(fx1 - bw, cy), dim, buf);
    cy += line + s * 0.7f;

    // the buttons: Send (red) and Send without text
    auto io_mouse_in = [](float ax, float ay, float bx, float by) {
        ImVec2 m = ImGui::GetIO().MousePos;
        return m.x >= ax && m.x < bx && m.y >= ay && m.y < by;
    };
    auto button = [&](float bx0, float bx1, const char *label, const char *keys, bool main, ImVec4 &rect) {
        const float by1 = cy + line * 1.7f;
        bool over = io_mouse_in(bx0, cy, bx1, by1);
        ImU32 fill = main ? (over ? red_hi : red) : (over ? IM_COL32(52, 52, 60, 255) : IM_COL32(34, 34, 40, 255));
        dl->AddRectFilled(ImVec2(bx0, cy), ImVec2(bx1, by1), fill, s * 0.3f);
        ImVec2 ls = bold->CalcTextSizeA(s, FLT_MAX, 0, label), ks = body->CalcTextSizeA(s * 0.78f, FLT_MAX, 0, keys);
        float mid = (bx0 + bx1) * 0.5f, top = cy + (by1 - cy - ls.y - ks.y) * 0.5f;
        dl->AddText(bold, s, ImVec2(mid - ls.x * 0.5f, top), white, label);
        dl->AddText(body, s * 0.78f, ImVec2(mid - ks.x * 0.5f, top + ls.y), main ? IM_COL32(255, 220, 220, 230) : grey, keys);
        rect = ImVec4(bx0, cy, bx1, by1);
    };
    const float gap = s * 0.6f, half = (fx1 - fx0 - gap) * 0.5f;
    snprintf(buf, sizeof(buf), "Enter or %s", a);
    button(fx0, fx0 + half, "Send", buf, true, n.send);
    char keys2[64];
    snprintf(keys2, sizeof(keys2), "Esc or %s", b);
    button(fx0 + half + gap, fx1, n.late ? "No note" : "Send without text", keys2, false, n.skip);
    cy += line * 1.7f + s * 0.6f;
    snprintf(buf, sizeof(buf), "Pad: up/down pick a letter, left/right move, %s deletes, %s adds a space.", x, y);
    dl->AddText(body, s * 0.8f, ImVec2(fx0, cy), dim, buf);
}
#else
static bool note_offer_update() { return false; }
static void note_offer_draw(ImVec2) {}
extern "C" void pc_ui_report_shot(const char *path) { (void)path; }
extern "C" int pc_ui_report_ask(const char *path) { (void)path; return 0; }
#endif

// The main menu's own BACK handler sends it to the title screen, as B does; on the main menu VIEW opens
// EXIT instead, so the title's pad reads (sub_0027E075, src/recomp_manual.c) lose the BACK bit there.
extern "C" int pc_ui_menu_eats_back(void) { return g_menu_eats_back.load(std::memory_order_relaxed); }
extern "C" void pc_ui_menu_back_pressed(void) { g_exit_view_latch.store(true); }

extern "C" int pc_ui_overlay_open(void) { return g_open.load() || g_note_shown.load() ? 1 : 0; }

extern "C" void pc_ui_test_overlay_key(void) { g_toggle = true; }

extern "C" void pc_ui_overlay_describe(char *out, size_t size)
{
    if (!out || !size) return;
    ui_lock();
    const char *screen = screen_name();
    if (!g_open.load()) snprintf(out, size, "%s", "");
    else if (!screen_up()) snprintf(out, size, "%s", "settings");
    else snprintf(out, size, "%s%s", screen, g_settings_over ? "+settings" : "");
    ui_unlock();
}

extern "C" void pc_ui_apply_settings(void)
{
    ui_lock();
    std::string key = get_text("ui", "overlay_key");
    int vk = xbox_InputMap_KeyFromName(key.c_str());
    g_overlay_vk = vk > 0 ? vk : VK_F1;
    std::string song_key = get_text("audio", "next_song_key");
    int song_vk = song_key.empty() ? 0 : xbox_InputMap_KeyFromName(song_key.c_str());
    g_next_song_vk = song_vk > 0 && song_vk != g_overlay_vk ? song_vk : 0;
    std::string prev_key = get_text("audio", "prev_song_key");
    int prev_vk = prev_key.empty() ? 0 : xbox_InputMap_KeyFromName(prev_key.c_str());
    g_prev_song_vk = prev_vk > 0 && prev_vk != g_overlay_vk && prev_vk != g_next_song_vk.load() ? prev_vk : 0;
    std::string rec_key = get_text("recording", "key");
    int rec_vk = rec_key.empty() ? 0 : xbox_InputMap_KeyFromName(rec_key.c_str());
    g_rec_vk = rec_vk > 0 && rec_vk != g_overlay_vk && rec_vk != 0x78 /* F9 */ ? rec_vk : 0;
    recording_slow_motion_apply_settings();
    parse_chords();
    if (g_ready) ui_apply_scale(g_window);
    ui_unlock();
}

#if defined(_WIN32) || DEFJAM_ONLINE_POSIX
// A newer build published while the game runs: say so in the menus. The launcher checks only at its
// start, and players stay in the game for hours, so hotfixes went unseen. Checked a minute after start
// and every five minutes; shown for fifteen seconds when found and again every ten minutes, never over a
// fight. The online pages keep a badge up meanwhile (online_screen.cpp).
static bool update_notice(char *out, size_t size)
{
    static UiTick next_check, until, again;
    static int shown_build;
    UiTick now = ui_ticks();
    if (!next_check) next_check = now + 60000;
    if (now >= next_check) {
        next_check = now + 5 * 60000;
        UpdaterState st = updater_state();
        if (st != UPDATER_AVAILABLE && st != UPDATER_DOWNLOADING && st != UPDATER_INSTALLING && st != UPDATER_INSTALLED)
            updater_check();
    }
    if (updater_state() == UPDATER_AVAILABLE && !netplay_in_fight()) {
        int build = 0;
        char version[64], notes[8];
        updater_info(&build, version, sizeof(version), notes, sizeof(notes));
        if (build > updater_local_build() && (build != shown_build || now >= again)) {
            shown_build = build;
            until = now + 15000;
            again = now + 10 * 60000;
        }
    }
    if (!until || now >= until) return false;
    snprintf(out, size, updater_is_beta() ? "Beta build %d is ready for you: close the game and the launcher installs it."
                                          : "Build %d is out: close the game and the launcher installs it.", shown_build);
    return true;
}
#endif

#if defined(_WIN32)
// The kind of a window message for the fight chat's routing (rts_chat_route).
static int fight_chat_msg_kind(UINT msg)
{
    switch (msg) {
    case WM_KEYDOWN: return RTS_MSG_KEYDOWN;
    case WM_SYSKEYDOWN: return RTS_MSG_SYSKEYDOWN;
    case WM_KEYUP: case WM_SYSKEYUP: return RTS_MSG_KEYUP;
    case WM_CHAR: return RTS_MSG_CHAR;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
    case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK: case WM_XBUTTONDBLCLK:
        return RTS_MSG_MOUSEDOWN;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: case WM_XBUTTONUP: return RTS_MSG_MOUSEUP;
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_SETFOCUS: case WM_KILLFOCUS:
        return RTS_MSG_MOUSEMOVE;     // the overlay keeps track; the game sees them as before
    default: return RTS_MSG_OTHER;
    }
}

extern "C" int pc_ui_window_message(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    // F9's "What's wrong?" box takes the typing; another F9 and the overlay key wait until it is closed.
    bool note = g_note_shown.load();
    if (note && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && ((int)wp == VK_F9 || (int)wp == g_overlay_vk))
        return 1;
    // [audio] next_song_key (next_song.h): a new press, unless something is typed in (a chat, a name, a key
    // being bound). The key goes on to the game and the overlay as before: the game has no use for it.
    if (!note && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30)) && g_next_song_vk.load() &&
        (int)wp == g_next_song_vk.load() && (int)wp != g_overlay_vk) {
        ui_lock();
        bool typing = ui_capturing() || g_fc_typing.load() || (g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) next_song_request("key");
    }
    if (!note && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30)) && g_prev_song_vk.load() &&
        (int)wp == g_prev_song_vk.load() && (int)wp != g_overlay_vk) {
        ui_lock();
        bool typing = ui_capturing() || g_fc_typing.load() || (g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) next_song_back_request("key");
    }
    // The note offer after an online match: the Y key, unless a text field (room chat) has the keys.
    if (!note && g_offer_visible.load() && msg == WM_KEYDOWN && (int)wp == 'Y' && !(lp & (1 << 30))) {
        ui_lock();
        bool typing = ui_capturing() || (g_open.load() && g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) {
            g_offer_key = true;
            return 1;
        }
    }
    if (!note && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30)) && recorder_mark_vk() &&
        (int)wp == recorder_mark_vk() && (int)wp != g_overlay_vk) {
        ui_lock();
        bool capturing = ui_capturing();
        ui_unlock();
        if (!capturing) {
            recorder_mark("key");
            return 1;
        }
    }
    // [recording] key (build 99): recording mode, unless something is typed in; the game does not see it
    if (!note && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30)) && g_rec_vk.load() &&
        (int)wp == g_rec_vk.load()) {
        ui_lock();
        bool typing = ui_capturing() || g_fc_typing.load() || (g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) {
            recording_mode_toggle((unsigned long long)ui_ticks());
            return 1;
        }
    }
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30)) && (int)wp == g_overlay_vk) {
        ui_lock();
        bool capturing = ui_capturing();
        ui_unlock();
        if (!capturing) {
            g_toggle = true;
            return 1;
        }
    }
    // EXIT on the main menu (online_screen.h): ESC or a click on its chip opens the prompt. The key or
    // click is kept from the game: the menu must not see it.
    if (!note && !g_open.load() &&
        ((msg == WM_KEYDOWN && (int)wp == VK_ESCAPE && !(lp & (1 << 30))) || msg == WM_LBUTTONDOWN)) {
        ui_lock();
        bool want = !ui_capturing() && online_screen::exit_wanted() &&
                    (msg == WM_KEYDOWN || online_screen::exit_chip_at((float)(short)LOWORD(lp), (float)(short)HIWORD(lp)));
        ui_unlock();
        if (want) {
            g_exit_req = true;
            return 1;
        }
    }
    // MILESTONES (build 79): a click on its chip opens the page; the click is kept from the game
    if (!note && !g_open.load() && msg == WM_LBUTTONDOWN) {
        ui_lock();
        bool want = !ui_capturing() && online_screen::milestones_wanted() &&
                    online_screen::milestones_chip_at((float)(short)LOWORD(lp), (float)(short)HIWORD(lp));
        ui_unlock();
        if (want) {
            g_ms_req = true;
            return 1;
        }
    }
    // The fight chat with the online screens shut (build 86.1; before, only the pad's button, polled, opened it): the
    // Run the Streets dock or a spectator's bar sees the keys and clicks; ENTER, a click on the chat and, while it
    // is typed in, every press stay the chat's (rts_chat_route). Releases always reach the game.
    if (!note && !g_open.load() && g_fc_keys.load() != RTS_CHAT_NONE) {
        int kind = fight_chat_msg_kind(msg), route = 0;
        if (kind == RTS_MSG_OTHER) return 0;
        ui_lock();
        if (g_ready) {
            bool in_chat = kind == RTS_MSG_MOUSEDOWN &&
                           online_screen::fight_chat_at((float)(short)LOWORD(lp), (float)(short)HIWORD(lp));
            route = rts_chat_route(g_fc_keys.load(), g_fc_typing.load() ? 1 : 0, kind, (int)wp, in_chat ? 1 : 0);
            if (kind == RTS_MSG_MOUSEDOWN)
                fprintf(stderr, "[UI] fight chat: click at %d,%d%s\n", (int)(short)LOWORD(lp), (int)(short)HIWORD(lp),
                        in_chat ? " on the chat (kept from the game)" : "");
            if (route & RTS_ROUTE_UI) {
                // a click carries its own position: the overlay may have had no WM_MOUSEMOVE over the fight (or a
                // WM_MOUSELEAVE after it), and the dock's hit test reads io.MousePos
                if (kind == RTS_MSG_MOUSEDOWN || kind == RTS_MSG_MOUSEUP)
                    ImGui::GetIO().AddMousePosEvent((float)(short)LOWORD(lp), (float)(short)HIWORD(lp));
                ImGui_ImplWin32_WndProcHandler(window, msg, wp, lp);
            }
        }
        ui_unlock();
        if ((route & RTS_ROUTE_STOP) && !(lp & (1 << 30))) netplay_spectate_stop();
        return (route & RTS_ROUTE_KEEP) ? 1 : 0;
    }
    if (!g_open.load() && !note) return 0;
    ui_lock();
    int handled = 0;
    if (g_ready) {
        if (ui_capture_message(window, msg, wp, lp)) handled = 1;
        else ImGui_ImplWin32_WndProcHandler(window, msg, wp, lp);
    }
    ui_unlock();
    return handled;
}

extern "C" void pc_ui_overlay(void *device, void *context, void *window_rtv, unsigned width, unsigned height, void *)
{
    static bool configured;
    if (!configured) {
        configured = true;
        pc_ui_apply_settings();
    }
    button_glyphs_frame(height);
    ui_lock();
    bool toggled = g_toggle.exchange(false);
    pad_mark_poll();
    report_pad_poll();
    next_song_pad_poll();
    if (!ui_capturing() && !g_chords.empty() && pad_toggle_pressed()) toggled = true;
    if (toggled && !g_note.open) overlay_key();
    release_input_when_idle();
    content_update_frame(g_online ? 1 : 0);      // build 86: the content check in any menu; UPDATE NOW taken
    if (online_screen::take_open_request()) {      // ONLINE chosen in the game's main menu
        set_open(true);
        g_online = true;
    }
    {   // EXIT on the main menu: the pad's VIEW (a new press), ESC or the chip (pc_ui_window_message)
        bool view = false;
        for (int slot = 0; slot < 4; slot++) {
            InputRaw raw;
            if (xbox_HostInputRawPad(slot, &raw) && raw.src[INPUT_SRC_BACK] >= 16384) view = true;
        }
        bool ptt = recomp_settings_get("online", "voice_pad", 0) == 1;     // VIEW is push-to-talk
        // a press the overlay's own sample missed still counts once (taken every frame, so one that
        // came while the prompt or the overlay was open is dropped, not kept for later)
        bool latched = g_exit_view_latch.exchange(false);
        bool view_press = ((view && !g_exit_view_down) || latched) && !ptt;
        g_exit_view_down = view;
        // build 79: on the user-ID screen and in the Story crib VIEW opens MILESTONES (the game reads
        // VIEW there as BACK, like B, so it loses that bit there too)
        bool ms_here = online_screen::milestones_wanted();
        g_menu_eats_back = (online_screen::exit_wanted() || ms_here) && !ptt ? 1 : 0;
        bool req = g_exit_req.exchange(false);
        bool ms_req = g_ms_req.exchange(false);
        // build 85: a pick of a fighter with skins on the game's own select screen opens the skin window
        if (!g_open.load() && !g_note.open && !toggled && online_screen::take_skin_window_request()) {
            set_open(true);
            g_skin = true;
        } else if (!g_open.load() && !g_note.open && !toggled && online_screen::take_content_prompt_request()) {
            // build 90: ONLINE chosen with the community content off: "Online needs FFNY Online's community content.
            // Restart with it now?" (the UPDATE NOW window; YES restarts with the content on for that run only)
            set_open(true);
            g_cupd = true;
            online_screen::update_prompt_begin_online("online entry");
        } else if (!g_open.load() && !g_note.open && !toggled && content_update_offer_due(online_screen::exit_wanted())) {
            // build 86: new community content: once per news on the main menu, and after each fight
            set_open(true);
            g_cupd = true;
            online_screen::update_prompt_begin("main menu");
        } else if (!g_open.load() && !g_note.open && !toggled && online_screen::take_towers_request()) {
            // Towers: back on a menu after a floor's fight: the climb (or the run's end) holds the game's input
            set_open(true);
            g_towers = true;
        } else if (!g_open.load() && !g_note.open && !toggled && online_screen::take_community_window_request()) {
            set_open(true);
            g_community = true;
        } else if (!g_open.load() && !g_note.open && !toggled && online_screen::exit_wanted() &&
            (req || view_press || online_screen::take_exit_test_request())) {
            set_open(true);
            g_exit = true;
            online_screen::exit_prompt_begin();
        } else if (!g_open.load() && !g_note.open && !toggled && ms_here &&
                   (ms_req || view_press || online_screen::take_milestones_test_request())) {
            set_open(true);
            g_ms = true;
            online_screen::milestones_begin();
        }
    }
    // Closed, the overlay still draws the versus screen while a room's match loads (it takes no
    // input), and the ONLINE entry's art on the main menu.
    bool versus = !g_open.load() && online_screen::versus_wanted();
    bool decor = !g_open.load() && !versus && online_screen::decor_wanted();
    // The spectator overlay (spectate_ui.inc) first: the chat and the name tags ask it for their places
    bool spechud = !g_open.load() && !versus && !decor && online_screen::spectate_wanted();
    // Room chat over a room's match (the online screens closed): its lines, and a spectator's text bar.
    // While the bar is open the game gets no input on this PC, as with the overlay; only a spectator's
    // PC ever opens it, so a fighter's keys always stay the fight's (online_screen.h).
    bool fightchat = !g_open.load() && !versus && !decor && online_screen::fight_chat_wanted();
    // A hill fight watched live (build 70): the spectator HUD over it, drawing only.
    bool hillhud = !g_open.load() && !versus && !decor && online_screen::hill_hud_wanted();
    // ... and over this PC's own hill fight's results, the room menu's strip (build 73), drawing only
    bool hillres = !g_open.load() && !versus && !decor && !hillhud && online_screen::hill_results_wanted();
    // Build 76: the PERFECT banner and an online fight's name tags (fight_hud_ui.inc), drawing only
    bool fighthud = !g_open.load() && !versus && !decor && online_screen::fight_hud_wanted();
    // Build 79: the MILESTONES chip on the user-ID screen and in the Story crib, drawing only
    bool mschip = !g_open.load() && !versus && !decor && online_screen::milestones_wanted();
    // Build 76: the input delay line over an online fight (delay_hud_ui.inc), drawing only
    bool delayhud = !g_open.load() && !versus && !decor && !hillhud && online_screen::delay_hud_wanted();
    // Leaving an online fight for the room (leave_fight_ui.inc), drawing only; in recording mode too: it needs an answer
    bool leavehud = !g_open.load() && !versus && !decor && online_screen::leave_hud_wanted();
    // Run the Streets: chat bubbles and speaker icons over the fighters (rts_social_ui.inc), drawing only
    bool rtsworld = !g_open.load() && !versus && !decor && online_screen::rts_world_wanted();
    // Towers: the next floor's card over the load (towers_ui.inc), drawing only; over the main menu's decor too
    bool towerscard = !g_open.load() && !versus && online_screen::towers_card_wanted();
    if (towerscard) decor = false;
    // Build 99: recording mode (recording_mode.h) leaves out everything drawn over the fight, this PC only
    bool rec = recording_mode_on() != 0;
    if (rec) fightchat = hillhud = hillres = fighthud = delayhud = rtsworld = false;
    if (rec) spechud = false;
    // A watcher who hid the overlay sees only the game's picture; the delay line's place is the overlay's hints'
    bool spechide = spechud && online_screen::spectate_hidden();
    if (spechide) fighthud = leavehud = false;
    if (spechud) delayhud = false;
    static bool fc_held;
    auto fight_chat_hold = [&](bool typing) {
        if (typing && !fc_held) {
            fc_held = true;
            g_hold_input = false;
            xbox_HostInputSetUiActive(1);
            fprintf(stderr, "[UI] fight chat: typing, game input held\n");
        } else if (!typing && fc_held) {
            fc_held = false;
            g_hold_input = true;        // released in release_input_when_idle, once everything is let go
            fprintf(stderr, "[UI] fight chat: bar closed\n");
        }
    };
    fight_chat_hold(fightchat && online_screen::fight_chat_typing());
    // build 86.1: the window's keys and clicks reach the fight chat too (pc_ui_window_message)
    g_fc_keys = fightchat ? online_screen::fight_chat_keys() : RTS_CHAT_NONE;
    g_fc_typing = fightchat && online_screen::fight_chat_typing();
    char notice[160];
    // F9's notice shows over everything, the online screens and the settings included (pressed in
    // the online menu, it was hidden there); the netplay notices are for the fight only.
    // Recording mode: only F9's notice and its own note ("Recording mode on: F10", 2 s) while the overlay is shut.
    bool toast = bug_report_toast(notice, sizeof(notice)) ||
                 recording_mode_toast(notice, (int)sizeof(notice), (unsigned long long)ui_ticks()) != 0;
    if (!toast && !(rec && !g_open.load()) && !spechide) toast =
                 (!g_open.load() && netplay_toast(notice, sizeof(notice))) ||  // online: a wait, a desync
                 next_song_toast(notice, (int)sizeof(notice), (unsigned long long)ui_ticks()) ||  // "Now playing: ..."
                 (!g_open.load() && online_screen::milestone_toast(notice, sizeof(notice))) ||  // a milestone reached
                 update_notice(notice, sizeof(notice)) ||                       // a newer build is out
                 // build 86: new community content, in any menu (the online screens say it themselves)
                 content_update_toast(notice, sizeof(notice), !g_open.load() && !netplay_in_fight() && !netplay_active()) ||
                 // build 87: content to come at the next release window ("New content at 17:00 ..."), on the main
                 // menu (the online pages have its badge): the answer often comes during the intro, where a notice
                 // of 12 s would be over before anyone reads it
                 content_release_toast(notice, sizeof(notice), !g_open.load() && online_screen::exit_wanted());
    // F9's picture is taken this frame: without the notice F9 itself put up ("taking a picture"), which
    // would cover the screen being reported. With nothing else drawn, the game's frame stays the picture.
    bool report = g_report_pending.exchange(false);
    if (report) toast = false;
    // The offer after an online match (it may ask for the box, which then opens below).
    bool offer = !report && note_offer_update();
    g_offer_visible = offer;
    // F9's box opens once its picture is taken: never in this frame, whose picture report_shot may read.
    if (g_note.pending && !report) note_open();
    if (g_note.open) toast = false;     // F9's "taking a picture" would sit over the box
    char talk[160];
    bool talking = voice_overlay(talk, sizeof(talk)) != 0;               // voice chat: who talks
    if (rtsworld || rec || spechide) talking = false;      // Run the Streets: the speaker icons over the fighters say it (and the dock is there)
    if (!g_open.load() && !decor && !versus && !toast && !talking && !g_note.open && !fightchat && !hillhud && !hillres && !fighthud && !spechud && !delayhud && !leavehud && !mschip && !offer && !rtsworld && !towerscard) { ui_unlock(); return; }

    ID3D11Device *dev = (ID3D11Device *)device;
    ID3D11DeviceContext *ctx = (ID3D11DeviceContext *)context;
    if (!g_ready) {
        if (!g_window) { ui_unlock(); return; }
        ui_context_begin(g_window);
        ImGui_ImplWin32_Init(g_window);
        ImGui_ImplDX11_Init(dev, ctx);
        g_device = dev;
        g_ready = true;
        fprintf(stderr, "[UI] overlay ready (Dear ImGui %s)\n", IMGUI_VERSION);
        fflush(stderr);
    }

    {
        float h = height / 960.0f;
        g_extra_scale = h < 1.0f ? 1.0f : h > 2.4f ? 2.4f : h;
    }
    ui_apply_scale(g_window);
    online_screen::prepare(dev);
    if ((!decor && !versus) || g_note.open || g_note.swallow) ui_feed_gamepad();
    if (g_note.open) note_test_feed(ImGui::GetIO());
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImGuiIO &io = ImGui::GetIO();
    bool close_request = false;
    if (g_note.open || g_note.swallow) note_input(io);      // first: the screens under it read no input
    // Build 112 (#227): the settings panel over a screen: the screen is drawn and runs behind it, with no input
    bool under = g_settings_over && g_open.load() && !versus && !decor && screen_up();
    bool settings_close = false;
    {
    std::unique_ptr<InputHidden> hidden;
    if (under) {
        hidden.reset(new InputHidden(io));
        screen_under_begin(io.DisplaySize);
    }
    if (versus || decor) {
        // the versus card and the room's decor draw names with looks: an exception skips that frame's
        // picture instead of ending the game (online_screen::draw and the fight chat guard themselves)
        try {
            if (versus) online_screen::draw_versus(ImGui::GetForegroundDrawList(), io.DisplaySize);
            else online_screen::draw_decor(ImGui::GetForegroundDrawList(), io.DisplaySize);
        } catch (const std::exception &e) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[SOCIAL] caught: %s (%s)\n", e.what(), versus ? "versus" : "decor");
        } catch (...) {
            static int logged_other;
            if (logged_other++ < 20) fprintf(stderr, "[SOCIAL] caught: unknown exception (%s)\n", versus ? "versus" : "decor");
        }
    } else if (g_online) {
        if (!online_screen::draw(io.DisplaySize)) close_request = true;
    } else if (g_ms) {
        if (g_note.open ? false : !online_screen::draw_milestones(io.DisplaySize)) close_request = true;
    } else if (g_skin) {
        if (!g_note.open && online_screen::draw_skin_window(io.DisplaySize)) close_request = true;
    } else if (g_cupd) {
        // 0 open, 1 LATER, 2 UPDATE NOW (taken: the game closes), 3 the main menu went away
        int answer = g_note.open ? 0 : online_screen::draw_update_prompt(io.DisplaySize, true);
        if (answer) {
            online_screen::update_prompt_done(answer);      // (the UPDATE NOW popup's snooze; not the online prompt's)
            close_request = true;
        }
    } else if (g_community) {
        if (!g_note.open && online_screen::draw_community_window(io.DisplaySize)) close_request = true;
    } else if (g_towers) {
        if (!g_note.open && online_screen::draw_towers_window(io.DisplaySize)) close_request = true;
    } else if (g_exit) {
        int answer = g_note.open ? 0 : online_screen::draw_exit_prompt(io.DisplaySize);
        if (answer == 2 && g_window) {
            // the window's own close: the log line, the pads stopped, exit code 0 (d3d11_translator.c)
            run_end_quit();
            PostMessageW(g_window, WM_CLOSE, 0, 0);
        } else if (answer) {
            close_request = true;
        }
    }
    if (under) screen_under_end();
    }   // the input is back for the panel
    if (g_open.load() && !versus && !decor && (under || !screen_up())) {
    // Dim the game (or the screen under the panel) and put the settings in a panel in the middle.
    if (g_just_opened) {
        g_just_opened = false;
        ImGui::SetNextWindowFocus();
    }
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 150));
    float pw = io.DisplaySize.x * 0.82f, ph = io.DisplaySize.y * 0.86f;
    if (pw < 560) pw = io.DisplaySize.x;
    if (ph < 420) ph = io.DisplaySize.y;
    {
        ImGui::SetNextWindowBgAlpha(0.96f);
        UiResult r = ui_draw(UI_OVERLAY, (io.DisplaySize.x - pw) / 2, (io.DisplaySize.y - ph) / 2, pw, ph);
        bool leave = r.leave;
        // Escape or the pad's cancel button closes the overlay, unless a popup or a capture is open.
        if (!ui_capturing() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
            (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)))
            leave = true;
        // over a screen: back to that screen (its own close, a match starting, still shuts everything)
        if (leave && under) settings_close = true;
        else if (leave) close_request = true;
    }
    }
    if (fighthud) {
        try {
            online_screen::draw_fight_hud(ImGui::GetForegroundDrawList(), io.DisplaySize);
        } catch (...) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[SOCIAL] caught: an exception (fight HUD)\n");
        }
    }
    if (mschip) online_screen::draw_milestones_chip(ImGui::GetForegroundDrawList(), io.DisplaySize);
    if (delayhud) {
        try {
            online_screen::draw_delay_hud(ImGui::GetForegroundDrawList(), io.DisplaySize);
        } catch (...) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[UI] caught: an exception (delay line)\n");
        }
    }
    if (leavehud) {
        try {
            online_screen::draw_leave_hud(ImGui::GetForegroundDrawList(), io.DisplaySize);
        } catch (...) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[UI] caught: an exception (leaving a fight)\n");
        }
    }
    if (spechud) {
        try {
            online_screen::draw_spectate(ImGui::GetForegroundDrawList(), io.DisplaySize, toast);
        } catch (...) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[SPECTATE] caught: an exception (spectator overlay)\n");
        }
    }
    if (hillhud) {
        try {
            online_screen::draw_hill_hud(ImGui::GetForegroundDrawList(), io.DisplaySize);
        } catch (...) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[SOCIAL] caught: an exception (hill HUD)\n");
        }
    }
    if (hillres) {
        try {
            online_screen::draw_hill_results(ImGui::GetForegroundDrawList(), io.DisplaySize);
        } catch (...) {
            static int logged;
            if (logged++ < 20) fprintf(stderr, "[SOCIAL] caught: an exception (hill results strip)\n");
        }
    }
    if (rtsworld) online_screen::draw_rts_world(ImGui::GetForegroundDrawList(), io.DisplaySize);
    if (towerscard) online_screen::draw_towers_card(ImGui::GetForegroundDrawList(), io.DisplaySize);
    if (fightchat) fight_chat_hold(online_screen::draw_fight_chat(ImGui::GetForegroundDrawList(), io.DisplaySize));
    if (talking) {  // small, bottom left, over everything
        ImDrawList *fg = ImGui::GetForegroundDrawList();
        ImFont *font = g_font_bold ? g_font_bold : ImGui::GetFont();
        float size = std::max(15.0f, io.DisplaySize.y * 0.022f);
        ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, talk);
        ImVec2 at(size, io.DisplaySize.y - t.y - size * 1.2f);
        fg->AddRectFilled(ImVec2(at.x - size * 0.5f, at.y - size * 0.3f), ImVec2(at.x + t.x + size * 0.5f, at.y + t.y + size * 0.3f),
                          IM_COL32(0, 0, 0, 170), size * 0.3f);
        fg->AddText(font, size, at, IM_COL32(120, 220, 120, 255), talk);
    }
    if (offer) note_offer_draw(io.DisplaySize);
    note_draw(io.DisplaySize);      // over the screens; the toast is off while it is up
    if (toast) {    // last, so no screen drawn this frame covers it
        ImDrawList *fg = ImGui::GetForegroundDrawList();
        ImFont *font = g_font_bold ? g_font_bold : ImGui::GetFont();
        float size = std::max(18.0f, io.DisplaySize.y * 0.028f);
        ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, notice);
        ImVec2 at((io.DisplaySize.x - t.x) * 0.5f, io.DisplaySize.y * 0.16f);
        fg->AddRectFilled(ImVec2(at.x - size, at.y - size * 0.5f), ImVec2(at.x + t.x + size, at.y + t.y + size * 0.5f),
                          IM_COL32(0, 0, 0, 200), size * 0.3f);
        // each line centred: a notice may have two (build 110, the fight resume's "START: stop waiting")
        for (const char *line = notice; ; at.y += size) {
            const char *end = strchr(line, '\n');
            if (!end) end = line + strlen(line);
            float w = font->CalcTextSizeA(size, FLT_MAX, 0, line, end).x;
            fg->AddText(font, size, ImVec2((io.DisplaySize.x - w) * 0.5f, at.y), IM_COL32(255, 168, 26, 255), line, end);
            if (!*end) break;
            line = end + 1;
        }
    }

    ImGui::Render();
    ID3D11RenderTargetView *old_rtv = nullptr;
    ID3D11DepthStencilView *old_dsv = nullptr;
    ctx->OMGetRenderTargets(1, &old_rtv, &old_dsv);
    ID3D11RenderTargetView *rtv = (ID3D11RenderTargetView *)window_rtv;
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    overlay_shot(dev, ctx, rtv);
    if (report) report_shot(dev, ctx, rtv);
    ctx->OMSetRenderTargets(1, &old_rtv, old_dsv);       // the title's own target, as it was
    if (old_rtv) old_rtv->Release();
    if (old_dsv) old_dsv->Release();
    (void)width;
    if (close_request) {
        bool for_match = g_online && online_screen::closed_for_match();
        set_open(false);
        // Closed by a match starting, not by a press: the fight's own input is not to be held
        // (MATCH FOUND can run out while the match is loading and the player already holds a move).
        if (for_match) {
            g_hold_input = false;
            xbox_HostInputSetUiActive(0);
            fprintf(stderr, "[UI] closed for the match: game input back at once\n");
        }
    } else if (settings_close) {
        settings_over(false);
    }
    ui_unlock();
}
#endif

#if !defined(_WIN32)
// ---- off Windows: SDL events, and the overlay through the Vulkan present --------------------------------------------

static ImGuiKey imgui_key(SDL_Scancode sc)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return (ImGuiKey)(ImGuiKey_A + (sc - SDL_SCANCODE_A));
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return (ImGuiKey)(ImGuiKey_1 + (sc - SDL_SCANCODE_1));
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return (ImGuiKey)(ImGuiKey_F1 + (sc - SDL_SCANCODE_F1));
    switch (sc) {
    case SDL_SCANCODE_0: return ImGuiKey_0;
    case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
    case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
    case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
    case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
    case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
    case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
    case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
    case SDL_SCANCODE_HOME: return ImGuiKey_Home;
    case SDL_SCANCODE_END: return ImGuiKey_End;
    case SDL_SCANCODE_INSERT: return ImGuiKey_Insert;
    case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
    case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
    case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
    case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
    case SDL_SCANCODE_ESCAPE: return ImGuiKey_Escape;
    case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDL_SCANCODE_MINUS: return ImGuiKey_Minus;
    case SDL_SCANCODE_EQUALS: return ImGuiKey_Equal;
    case SDL_SCANCODE_PERIOD: return ImGuiKey_Period;
    case SDL_SCANCODE_COMMA: return ImGuiKey_Comma;
    case SDL_SCANCODE_SLASH: return ImGuiKey_Slash;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_LALT: return ImGuiKey_LeftAlt;
    case SDL_SCANCODE_RALT: return ImGuiKey_RightAlt;
    case SDL_SCANCODE_LGUI: return ImGuiKey_LeftSuper;
    case SDL_SCANCODE_RGUI: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

static float g_extra_scale_set = 1.0f;
static unsigned long long g_last_frame_ns;

void ui_set_extra_scale(float scale) { g_extra_scale = scale; (void)g_extra_scale_set; }

bool ui_sdl_event(const SDL_Event *e, float scale_x, float scale_y)
{
    ImGuiIO &io = ImGui::GetIO();
    switch (e->type) {
    case SDL_EVENT_MOUSE_MOTION:
        io.AddMousePosEvent(e->motion.x * scale_x, e->motion.y * scale_y);
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        int b = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 :
                e->button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
        io.AddMousePosEvent(e->button.x * scale_x, e->button.y * scale_y);
        if (b >= 0) io.AddMouseButtonEvent(b, e->type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        io.AddMouseWheelEvent(e->wheel.x, e->wheel.y);
        return true;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        return true;
    case SDL_EVENT_TEXT_INPUT:
        io.AddInputCharactersUTF8(e->text.text);
        return true;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        SDL_Keymod mod = e->key.mod;
        io.AddKeyEvent(ImGuiMod_Ctrl, (mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (mod & SDL_KMOD_ALT) != 0);
        io.AddKeyEvent(ImGuiMod_Super, (mod & SDL_KMOD_GUI) != 0);
        ImGuiKey k = imgui_key(e->key.scancode);
        if (k != ImGuiKey_None) io.AddKeyEvent(k, e->type == SDL_EVENT_KEY_DOWN);
        return true;
    }
    default:
        return false;
    }
}

void ui_sdl_frame(float width, float height, float framebuffer_scale)
{
    ImGuiIO &io = ImGui::GetIO();
    unsigned long long now = SDL_GetTicksNS();
    io.DisplaySize = ImVec2(width, height);
    io.DisplayFramebufferScale = ImVec2(framebuffer_scale, framebuffer_scale);
    io.DeltaTime = g_last_frame_ns ? (float)((now - g_last_frame_ns) / 1e9) : 1.0f / 60.0f;
    if (io.DeltaTime < 0.0001f) io.DeltaTime = 0.0001f;
    if (io.DeltaTime > 0.25f) io.DeltaTime = 0.25f;
    g_last_frame_ns = now;
}

// ---- the overlay, drawn by the toolkit's Vulkan present --------------------------------------------------------------

#include "d3d8_vk.h"

namespace {

uint32_t g_vk_generation;
std::atomic<unsigned> g_frame_w(0), g_frame_h(0);       // what the overlay was last drawn into, in pixels

// What the frame draws besides the open overlay (FFNY Online's screens, as pc_ui_overlay decides on Windows;
// F9's note box and the after-match offer are Windows only so far).
struct VkWants {
    bool versus, decor, fightchat, hillhud, hillres, fighthud, mschip, delayhud, leavehud, spechud, rtsworld, towerscard, toast, talking;
    char notice[160], talk[160];
};
VkWants g_vw;

#if DEFJAM_ONLINE_POSIX
// The main menu's requests (ONLINE, EXIT, MILESTONES, the content prompt, Towers, the community and skin
// windows), in pc_ui_overlay's order.
void vk_online_requests(bool toggled)
{
    content_update_frame(g_online ? 1 : 0);
    if (online_screen::take_open_request()) {
        set_open(true);
        g_online = true;
    }
    bool view = false;
    for (int slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (xbox_HostInputRawPad(slot, &raw) && raw.src[INPUT_SRC_BACK] >= 16384) view = true;
    }
    bool ptt = recomp_settings_get("online", "voice_pad", 0) == 1;
    bool latched = g_exit_view_latch.exchange(false);
    bool view_press = ((view && !g_exit_view_down) || latched) && !ptt;
    g_exit_view_down = view;
    bool ms_here = online_screen::milestones_wanted();
    g_menu_eats_back = (online_screen::exit_wanted() || ms_here) && !ptt ? 1 : 0;
    bool req = g_exit_req.exchange(false);
    bool ms_req = g_ms_req.exchange(false);
    if (g_open.load() || toggled) return;
    if (online_screen::take_skin_window_request()) {
        set_open(true);
        g_skin = true;
    } else if (online_screen::take_content_prompt_request()) {
        set_open(true);
        g_cupd = true;
        online_screen::update_prompt_begin_online("online entry");
    } else if (content_update_offer_due(online_screen::exit_wanted())) {
        set_open(true);
        g_cupd = true;
        online_screen::update_prompt_begin("main menu");
    } else if (online_screen::take_towers_request()) {
        set_open(true);
        g_towers = true;
    } else if (online_screen::take_community_window_request()) {
        set_open(true);
        g_community = true;
    } else if (online_screen::exit_wanted() && (req || view_press || online_screen::take_exit_test_request())) {
        set_open(true);
        g_exit = true;
        online_screen::exit_prompt_begin();
    } else if (ms_here && (ms_req || view_press || online_screen::take_milestones_test_request())) {
        set_open(true);
        g_ms = true;
        online_screen::milestones_begin();
    }
}

// The closed overlay's drawing (versus card, the main menu's ONLINE door, the HUDs over a fight) and the notices.
void vk_online_wants()
{
    VkWants &w = g_vw;
    bool open = g_open.load();
    w.versus = !open && online_screen::versus_wanted();
    w.decor = !open && !w.versus && online_screen::decor_wanted();
    w.spechud = !open && !w.versus && !w.decor && online_screen::spectate_wanted();     // first: the chat asks it for its place
    w.fightchat = !open && !w.versus && !w.decor && online_screen::fight_chat_wanted();
    w.hillhud = !open && !w.versus && !w.decor && online_screen::hill_hud_wanted();
    w.hillres = !open && !w.versus && !w.decor && !w.hillhud && online_screen::hill_results_wanted();
    w.fighthud = !open && !w.versus && !w.decor && online_screen::fight_hud_wanted();
    w.mschip = !open && !w.versus && !w.decor && online_screen::milestones_wanted();
    w.delayhud = !open && !w.versus && !w.decor && !w.hillhud && online_screen::delay_hud_wanted();
    w.leavehud = !open && !w.versus && !w.decor && online_screen::leave_hud_wanted();    // in recording mode too: it needs an answer
    w.rtsworld = !open && !w.versus && !w.decor && online_screen::rts_world_wanted();
    w.towerscard = !open && !w.versus && online_screen::towers_card_wanted();
    if (w.towerscard) w.decor = false;
    bool rec = recording_mode_on() != 0;
    if (rec) w.fightchat = w.hillhud = w.hillres = w.fighthud = w.delayhud = w.rtsworld = w.spechud = false;
    bool spechide = w.spechud && online_screen::spectate_hidden();
    if (spechide) w.fighthud = w.leavehud = false;
    if (w.spechud) w.delayhud = false;
    w.toast = bug_report_toast(w.notice, sizeof(w.notice)) ||
              recording_mode_toast(w.notice, (int)sizeof(w.notice), (unsigned long long)ui_ticks()) != 0;
    if (!w.toast && !(rec && !open) && !spechide) w.toast =
              (!open && netplay_toast(w.notice, sizeof(w.notice))) ||
              next_song_toast(w.notice, (int)sizeof(w.notice), (unsigned long long)ui_ticks()) ||
              (!open && online_screen::milestone_toast(w.notice, sizeof(w.notice))) ||
              update_notice(w.notice, sizeof(w.notice)) ||
              content_update_toast(w.notice, sizeof(w.notice), !open && !netplay_in_fight() && !netplay_active()) ||
              content_release_toast(w.notice, sizeof(w.notice), !open && online_screen::exit_wanted());
    w.talking = voice_overlay(w.talk, sizeof(w.talk)) != 0;
    if (w.rtsworld || rec || spechide) w.talking = false;
}

bool vk_online_any()
{
    const VkWants &w = g_vw;
    return w.versus || w.decor || w.fightchat || w.hillhud || w.hillres || w.fighthud || w.mschip || w.delayhud || w.leavehud || w.spechud ||
           w.rtsworld || w.towerscard || w.toast || w.talking;
}

// Draws one guarded piece over the fight (as pc_ui_overlay: a throw skips that piece of this frame's picture).
template <typename F> void vk_guarded(const char *what, F f)
{
    try {
        f();
    } catch (...) {
        static int logged;
        if (logged++ < 20) fprintf(stderr, "[SOCIAL] caught: an exception (%s)\n", what);
    }
}

// The open overlay's online windows; true when the one shown asks to close.
bool vk_online_windows(ImGuiIO &io)
{
    if (g_online) return !online_screen::draw(io.DisplaySize);
    if (g_ms) return !online_screen::draw_milestones(io.DisplaySize);
    if (g_skin) return online_screen::draw_skin_window(io.DisplaySize);
    if (g_cupd) {
        int answer = online_screen::draw_update_prompt(io.DisplaySize, true);
        if (answer) online_screen::update_prompt_done(answer);
        return answer != 0;
    }
    if (g_community) return online_screen::draw_community_window(io.DisplaySize);
    if (g_towers) return online_screen::draw_towers_window(io.DisplaySize);
    if (g_exit) {
        int answer = online_screen::draw_exit_prompt(io.DisplaySize);
        if (answer == 2) {          // the window's own close, as the Windows build's WM_CLOSE
            SDL_Event q;
            SDL_zero(q);
            q.type = SDL_EVENT_QUIT;
            run_end_quit();
            SDL_PushEvent(&q);
        }
        return answer != 0;
    }
    return false;
}

void vk_online_draw(ImGuiIO &io)
{
    const VkWants &w = g_vw;
    ImDrawList *fg = ImGui::GetForegroundDrawList();
    if (w.versus || w.decor)
        vk_guarded(w.versus ? "versus" : "decor", [&] {
            if (w.versus) online_screen::draw_versus(fg, io.DisplaySize);
            else online_screen::draw_decor(fg, io.DisplaySize);
        });
    if (w.fighthud) vk_guarded("fight HUD", [&] { online_screen::draw_fight_hud(fg, io.DisplaySize); });
    if (w.mschip) online_screen::draw_milestones_chip(fg, io.DisplaySize);
    if (w.delayhud) vk_guarded("delay line", [&] { online_screen::draw_delay_hud(fg, io.DisplaySize); });
    if (w.leavehud) vk_guarded("leaving a fight", [&] { online_screen::draw_leave_hud(fg, io.DisplaySize); });
    if (w.spechud) vk_guarded("spectator overlay", [&] { online_screen::draw_spectate(fg, io.DisplaySize, w.toast); });
    if (w.hillhud) vk_guarded("hill HUD", [&] { online_screen::draw_hill_hud(fg, io.DisplaySize); });
    if (w.hillres) vk_guarded("hill results strip", [&] { online_screen::draw_hill_results(fg, io.DisplaySize); });
    if (w.rtsworld) online_screen::draw_rts_world(fg, io.DisplaySize);
    if (w.towerscard) online_screen::draw_towers_card(fg, io.DisplaySize);
    if (w.fightchat) online_screen::draw_fight_chat(fg, io.DisplaySize);
    ImFont *font = g_font_bold ? g_font_bold : ImGui::GetFont();
    if (w.talking) {
        float size = std::max(15.0f, io.DisplaySize.y * 0.022f);
        ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, w.talk);
        ImVec2 at(size, io.DisplaySize.y - t.y - size * 1.2f);
        fg->AddRectFilled(ImVec2(at.x - size * 0.5f, at.y - size * 0.3f), ImVec2(at.x + t.x + size * 0.5f, at.y + t.y + size * 0.3f),
                          IM_COL32(0, 0, 0, 170), size * 0.3f);
        fg->AddText(font, size, at, IM_COL32(120, 220, 120, 255), w.talk);
    }
    if (w.toast) {
        float size = std::max(18.0f, io.DisplaySize.y * 0.028f);
        ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0, w.notice);
        ImVec2 at((io.DisplaySize.x - t.x) * 0.5f, io.DisplaySize.y * 0.16f);
        fg->AddRectFilled(ImVec2(at.x - size, at.y - size * 0.5f), ImVec2(at.x + t.x + size, at.y + t.y + size * 0.5f),
                          IM_COL32(0, 0, 0, 200), size * 0.3f);
        for (const char *line = w.notice; ; at.y += size) {
            const char *end = strchr(line, '\n');
            if (!end) end = line + strlen(line);
            float tw = font->CalcTextSizeA(size, FLT_MAX, 0, line, end).x;
            fg->AddText(font, size, ImVec2((io.DisplaySize.x - tw) * 0.5f, at.y), IM_COL32(255, 168, 26, 255), line, end);
            if (!*end) break;
            line = end + 1;
        }
    }
}
#endif

// Asked once a frame whether to draw: this is where the hotkey and the pad chord are looked for.
int overlay_active(void *)
{
    static bool configured;
    if (!configured) {
        configured = true;
        pc_ui_apply_settings();
    }
    button_glyphs_frame(g_frame_h.load());      // the last picture's height (0 before the first)
    ui_lock();
    bool toggled = g_toggle.exchange(false);
    pad_mark_poll();
    report_pad_poll();
    next_song_pad_poll();
    if (!ui_capturing() && !g_chords.empty() && pad_toggle_pressed()) toggled = true;
    if (toggled) overlay_key();
    release_input_when_idle();
#if DEFJAM_ONLINE_POSIX
    vk_online_requests(toggled);
    vk_online_wants();
    bool any = vk_online_any();
#else
    bool any = false;
#endif
    bool open = g_open.load();
    ui_unlock();
    return open || any ? 1 : 0;
}

void overlay_init_backend(const D3D8VkOverlayFrame *f)
{
    ImGui_ImplVulkan_InitInfo info = {};
    info.ApiVersion = VK_API_VERSION_1_1;
    info.Instance = (VkInstance)f->instance;
    info.PhysicalDevice = (VkPhysicalDevice)f->physical_device;
    info.Device = (VkDevice)f->device;
    info.QueueFamily = f->queue_family;
    info.Queue = (VkQueue)f->queue;
#if DEFJAM_ONLINE_POSIX
    // FFNY Online's screens make a texture of each picture they show (portraits, venues, avatars: online_screen.cpp),
    // one descriptor each; the minimum (8, the font atlas) ran out at the first versus card and the next draw
    // bound a null set (a SIGSEGV in the driver).
    info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE + 2048;
#else
    info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
#endif
    info.MinImageCount = 2;
    info.ImageCount = f->image_count < 2 ? 2 : f->image_count;
    info.PipelineInfoMain.RenderPass = (VkRenderPass)f->render_pass;
    ImGui_ImplVulkan_Init(&info);
    g_vk_generation = f->generation;
}

void overlay_draw(const D3D8VkOverlayFrame *f, void *)
{
    ui_lock();
#if DEFJAM_ONLINE_POSIX
    if (!g_open.load() && !vk_online_any()) { ui_unlock(); return; }
#else
    if (!g_open.load()) { ui_unlock(); return; }
#endif
    if (g_ready && f->generation != g_vk_generation) {
        // The window's image has another format: the pipelines were built for the old pass.
        ImGui_ImplVulkan_Shutdown();
        overlay_init_backend(f);
    }
    if (!g_ready) {
        ui_context_begin(nullptr);
        g_last_frame_ns = 0;
        overlay_init_backend(f);
        g_ready = true;
        fprintf(stderr, "[UI] overlay ready (Dear ImGui %s, Vulkan)\n", IMGUI_VERSION);
        fflush(stderr);
    }

    g_frame_w = f->width;
    g_frame_h = f->height;
    {
        float h = f->height / 960.0f;
        ui_set_extra_scale(h < 1.0f ? 1.0f : h > 2.4f ? 2.4f : h);
    }
    ui_apply_scale(nullptr);
#if DEFJAM_ONLINE_POSIX
    online_screen::prepare((void *)f);         // the art and fonts (Dear ImGui textures here)
    if (!g_vw.decor && !g_vw.versus) ui_feed_gamepad();
#else
    ui_feed_gamepad();
#endif
    ImGui_ImplVulkan_NewFrame();
    ui_sdl_frame((float)f->width, (float)f->height, 1.0f);
    ImGui::NewFrame();

    ImGuiIO &io = ImGui::GetIO();
    bool close_request = false;
#if DEFJAM_ONLINE_POSIX
    bool settings_close = false;
#endif
#if DEFJAM_ONLINE_POSIX
    bool online_window = g_online || g_ms || g_skin || g_cupd || g_community || g_towers || g_exit;
    // The settings panel over a screen (F1, build 112): the screen runs on behind it, with no input.
    bool under = g_settings_over && g_open.load() && online_window;
    if (g_open.load() && online_window) {
        std::unique_ptr<InputHidden> hidden;
        if (under) {
            hidden.reset(new InputHidden(io));
            screen_under_begin(io.DisplaySize);
        }
        close_request = vk_online_windows(io);
        if (under) screen_under_end();
    }
    if (g_open.load() && (under || !online_window)) {
#else
    {
#endif
    // Dim the game and put the settings in a panel in the middle (as the Direct3D overlay does).
    if (g_just_opened) {
        g_just_opened = false;
        ImGui::SetNextWindowFocus();
    }
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 150));
    bool leave = false;
    float pw = io.DisplaySize.x * 0.82f, ph = io.DisplaySize.y * 0.86f;
    if (pw < 560) pw = io.DisplaySize.x;
    if (ph < 420) ph = io.DisplaySize.y;
    {
        ImGui::SetNextWindowBgAlpha(0.96f);
        UiResult r = ui_draw(UI_OVERLAY, (io.DisplaySize.x - pw) / 2, (io.DisplaySize.y - ph) / 2, pw, ph);
        leave = r.leave;
    }
    // Escape or the pad's cancel button closes the overlay, unless a popup or a capture is open.
    if (!ui_capturing() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
        (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)))
        leave = true;
#if DEFJAM_ONLINE_POSIX
    if (leave && under) settings_close = true;      // back to the screen
    else
#endif
    if (leave) close_request = true;
    }
#if DEFJAM_ONLINE_POSIX
    vk_online_draw(io);
#endif

    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)f->command_buffer);
    if (close_request) {
#if DEFJAM_ONLINE_POSIX
        bool for_match = g_online && online_screen::closed_for_match();
        set_open(false);
        if (for_match) {        // closed by a match starting: the fight's own input is not held
            g_hold_input = false;
            xbox_HostInputSetUiActive(0);
            fprintf(stderr, "[UI] closed for the match: game input back at once\n");
        }
#else
        set_open(false);
#endif
    }
#if DEFJAM_ONLINE_POSIX
    else if (settings_close) settings_over(false);
#endif
    ui_unlock();
}

} // namespace

// Offer an SDL event to the overlay, on the thread that reads the window's events. Returns non-zero
// when the overlay used it (its key, a key being captured for a binding) and it should go no further.
extern "C" int pc_ui_sdl_event(const void *event, float window_width, float window_height)
{
    const SDL_Event *e = (const SDL_Event *)event;
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && g_next_song_vk.load() &&
        host_posix_vk_from_scancode(e->key.scancode) == g_next_song_vk.load()) {
        ui_lock();
        bool typing = ui_capturing() || (g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) next_song_request("key");
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && g_prev_song_vk.load() &&
        host_posix_vk_from_scancode(e->key.scancode) == g_prev_song_vk.load()) {
        ui_lock();
        bool typing = ui_capturing() || (g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) next_song_back_request("key");
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && g_rec_vk.load() &&
        host_posix_vk_from_scancode(e->key.scancode) == g_rec_vk.load()) {
        ui_lock();
        bool typing = ui_capturing() || (g_ready && ImGui::GetIO().WantTextInput);
        ui_unlock();
        if (!typing) {
            recording_mode_toggle((unsigned long long)ui_ticks());
            return 1;
        }
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && recorder_mark_vk() &&
        host_posix_vk_from_scancode(e->key.scancode) == recorder_mark_vk() &&
        host_posix_vk_from_scancode(e->key.scancode) != g_overlay_vk) {
        ui_lock();
        bool capturing = ui_capturing();
        ui_unlock();
        if (!capturing) {
            recorder_mark("key");
            return 1;
        }
    }
    if (k_online_built && e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.scancode == SDL_SCANCODE_F9) {
        ui_lock();
        bool capturing = ui_capturing();
        ui_unlock();
        if (!capturing) {
            report_now();
            return 1;
        }
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat &&
        host_posix_vk_from_scancode(e->key.scancode) == g_overlay_vk) {
        ui_lock();
        bool capturing = ui_capturing();
        ui_unlock();
        if (!capturing) {
            g_toggle = true;
            return 1;
        }
    }
#if DEFJAM_ONLINE_POSIX
    if (!g_open.load()) {
        // As pc_ui_window_message: ESC or a click on their chips opens EXIT and MILESTONES on the main menu, kept from
        // the game; and a watcher's keys go to the spectator overlay too (H hides it).
        bool esc = e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && e->key.scancode == SDL_SCANCODE_ESCAPE;
        bool click = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT;
        float fw = (float)g_frame_w.load(), fh = (float)g_frame_h.load();
        float x = click && window_width > 0 ? e->button.x * fw / window_width : 0;
        float y = click && window_height > 0 ? e->button.y * fh / window_height : 0;
        int used = 0;
        ui_lock();
        if (!ui_capturing() && (esc || click)) {
            if (online_screen::exit_wanted() && (esc || online_screen::exit_chip_at(x, y))) {
                g_exit_req = true;
                used = 1;
            } else if (click && online_screen::milestones_wanted() && online_screen::milestones_chip_at(x, y)) {
                g_ms_req = true;
                used = 1;
            }
        }
        if (!used && g_ready && g_vw.spechud && (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP)) ui_sdl_event(e, 1, 1);
        ui_unlock();
        return used;
    }
#endif
    if (!g_open.load()) return 0;
    ui_lock();
    int handled = 0;
    if (g_ready) {
        if (ui_capture_sdl_event(e)) {
            handled = 1;
        } else {
            // The pointer is in the window's points; the overlay is drawn in the pixels of the
            // image it was last drawn into, which need not be the window's own pixel size.
            float fw = (float)g_frame_w.load(), fh = (float)g_frame_h.load();
            float sx = window_width > 0 && fw > 0 ? fw / window_width : 1.0f;
            float sy = window_height > 0 && fh > 0 ? fh / window_height : 1.0f;
            ui_sdl_event(e, sx, sy);
        }
    }
    ui_unlock();
    return handled;
}

// Hand the overlay to the Vulkan present step. Call before the graphics device is made.
extern "C" void pc_ui_register_overlay(void)
{
    D3D8VkOverlay overlay = { overlay_active, overlay_draw, nullptr };
    d3d8_vk_set_overlay(&overlay);
}
#endif
