/* The launcher and the in-game overlay: one settings screen (pc_ui.cpp), two ways to reach it. */

#ifndef DEFJAM_PC_UI_H
#define DEFJAM_PC_UI_H

#include <stddef.h>
#if defined(_WIN32)
#include <windows.h>
#endif
#include "recomp_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- settings and the decision to show the launcher (pc_ui_settings.c) ------ */

/* Fill `out` with the [launcher], [debug] and [ui] settings. Returns the count. */
size_t pc_ui_settings(RecompSetting *out, size_t max);

/* Whether to show the launcher before the game starts. It is shown on every
 * launch unless the player turned "skip" on, with these exceptions, in order:
 * a scripted or test run (RECOMP_SETTINGS=none, a pad script, RECOMP_NO_LAUNCHER)
 * never shows it; `--no-launcher` on the command line skips it; `--launcher`, or
 * Shift held at start, shows it even when it is skipped. */
int pc_launcher_wanted(int skip_setting, int force_flag, int no_flag, int shift_held,
                       int test_run);

/* F9's picture report (d3d11_translator.c) saved the game's frame to `path`: replace it with the
 * window's picture, the overlay included, when this frame's overlay is drawn (Windows; elsewhere
 * nothing happens and the game's frame is sent). */
void pc_ui_report_shot(const char *path);

/* ui.button_icons: which button symbols the online screens and the game's own (button_glyphs.h) draw. */
enum { PC_UI_ICONS_AUTO = 0, PC_UI_ICONS_XBOX = 1, PC_UI_ICONS_PLAYSTATION = 2 };

/* Whether a pad's name (xbox_HostInputSlotInfo, from SDL) is a PlayStation pad's. */
int pc_ui_pad_is_playstation(const char *name);

/* The set to draw (PC_UI_ICONS_XBOX or _PLAYSTATION) for the setting and what drives player 1:
 * slot_what/slot_name as xbox_HostInputSlotInfo(0) gives them, sdl_playstation 1 when SDL says
 * that pad is a PS3/PS4/PS5 pad (0 not, -1 unknown). Auto: PlayStation only for a PlayStation pad;
 * the keyboard alone, or nothing, is Xbox. */
int pc_ui_button_icons_pick(int setting, int slot_what, const char *slot_name, int sdl_playstation);

/* The set to draw now (pc_ui.cpp): the setting, and for auto player 1's pad, looked at twice a second. */
int pc_ui_button_icons(void);

#if defined(_WIN32)
/* ---- the in-game overlay (pc_ui.cpp) ------------------------------------------ */

/* The window the overlay draws into and takes input from. */
void pc_ui_set_window(HWND window);

/* The present step's overlay hook (toolkit d3d8_present_set_overlay). */
void pc_ui_overlay(void *device, void *context, void *window_rtv, unsigned width, unsigned height,
                   void *user);

/* Offer a window message to the overlay, on the window's thread. Returns non-zero
 * when the overlay used it (the overlay key, a key being captured for a binding)
 * and the message should go no further. */
int pc_ui_window_message(HWND window, UINT msg, WPARAM wp, LPARAM lp);

int pc_ui_overlay_open(void);

/* Tests (test_control.c, build 112): press the overlay key as F1 does; and what the overlay shows, as a word:
 * "" shut, "settings" the panel alone, a screen's name ("online", "exit", "milestones", ...), or that name with
 * "+settings" while the panel is over it. */
void pc_ui_test_overlay_key(void);
void pc_ui_overlay_describe(char *out, size_t size);

/* Read the overlay's hotkeys and size again after a setting changed. */
void pc_ui_apply_settings(void);

/* ---- the launcher (pc_launcher.cpp) ----------------------------------------------- */

/* Show the launcher and run it until the player plays or quits. Returns 1 to go
 * on and start the game, 0 to quit. */
int pc_launcher_run(void);

/* While the game runs in its own process (game: its process handle), the launcher's process stays
 * in the background with an icon in the notification area: it looks for a new build every five
 * minutes and says so in a Windows notification. Returns 1 when the game has closed and an update
 * is waiting (the launcher should open again to offer it), 0 otherwise. */
int pc_launcher_watch(HANDLE game);

#else
/* ---- off Windows: SDL's window, the toolkit's Vulkan present (pc_ui.cpp, pc_launcher_sdl.cpp) ---- */

/* Offer an SDL event (an SDL_Event) to the overlay, on the thread that reads the window's events.
 * The window's size in points turns the pointer's position into the pixels the overlay is drawn
 * in. Returns non-zero when the overlay used it (its key, a key being captured for a binding) and
 * it should go no further. */
int pc_ui_sdl_event(const void *event, float window_width, float window_height);

int  pc_ui_overlay_open(void);
void pc_ui_apply_settings(void);

/* Hand the overlay to the toolkit's Vulkan present step (d3d8_vk_set_overlay). */
void pc_ui_register_overlay(void);

/* Show the launcher and run it until the player plays or quits. Returns 1 to go on and start the
 * game, 0 to quit. The window is SDL's, so this hands the work to the thread that owns the window
 * (host_posix_call_on_main) and waits. Returns 1 when there is no window to show it in. */
int pc_launcher_run(void);
#endif

#ifdef __cplusplus
}
#endif

#endif
