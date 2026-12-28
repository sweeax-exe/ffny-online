/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The online screens inside the game: the ONLINE entry of the main menu (slot 6, filled by
 * scripts/apt-patch.py) and the screens it opens (hub, room list, room, fighter choice, venue
 * vote), drawn by the port in the game's look with the art scripts/online-art.py takes from the
 * player's own dump (<data>/online-art). See docs/research/frontend-menu-integration.md. */
#ifndef DEFJAM_ONLINE_SCREEN_H
#define DEFJAM_ONLINE_SCREEN_H

#ifdef __cplusplus
extern "C" {
#endif

/* From the FuncCall hook (via automatch_on_funccall): screens, Online.Focus(n), Online.Open(). */
void online_menu_on_funccall(const char *text);

/* Tests: the online screens' page, cursors and room as JSON (the control channel's "state", test_control.c). */
int online_test_state_json(char *out, int size);

#ifdef __cplusplus
}

#include "imgui.h"

namespace online_screen {

/* Load fonts and textures; call with the overlay's device before ImGui::NewFrame. */
void prepare(void *d3d11_device);

/* The main menu is up: the ONLINE poster and, while slot 6 has the cursor, its door. */
bool decor_wanted();
void draw_decor(ImDrawList *dl, ImVec2 display);

/* EXIT on the main menu: a glass chip drawn with the decor (the grid has no free cell). The overlay
 * opens the prompt on the pad's VIEW, ESC or a click on the chip, only while exit_wanted() (the main
 * menu, no fight, no session, no room). exit_chip_at takes window pixels. RECOMP_TEST_OPEN_EXIT=1
 * (tests) opens it once at the first main menu. draw_exit_prompt: 0 still open, 1 NO, 2 YES. */
bool exit_wanted();
/* Build 85, skins (skins_ui.inc, fighter_skins.h): the game's own select screen picked a fighter with skins
 * (offline): take_skin_window_request() is true once, then the overlay holds the game's input and draws
 * draw_skin_window until it returns true (a look taken, or B: the fighter's own look). */
bool take_skin_window_request();
bool draw_skin_window(ImVec2 display);
/* Community fighters beyond the places (community_ui.inc, fighter_banks.h): the select grid's MORE cell asks for
 * the paged list; the overlay holds the game's input and draws it until it returns true (a fighter taken or B). */
bool take_community_window_request();
bool draw_community_window(ImVec2 display);
/* Towers (towers_ui.inc, towers.h): back on a menu after a floor's fight, take_towers_request() is true once; the
 * overlay then holds the game's input and draws draw_towers_window (the climb to the next floor, or the run's end)
 * until it returns true. towers_card_wanted() once a frame with the overlay closed: the next floor's card over the
 * load, drawn by draw_towers_card (no input). */
bool take_towers_request();
bool draw_towers_window(ImVec2 display);
bool towers_card_wanted();
void draw_towers_card(ImDrawList *dl, ImVec2 display);
bool exit_chip_at(float x, float y);
bool take_exit_test_request();
void exit_prompt_begin();
int draw_exit_prompt(ImVec2 display);
/* Build 86, UPDATE NOW (content_update.c): "NEW COMMUNITY CONTENT IS OUT" with UPDATE NOW and LATER, the overlay's
 * popup on the main menu (main_menu: closes when the menu goes away) and inside the online screens (the hub's Y,
 * a room refused for other packs). draw_update_prompt: 0 still open, 1 LATER, 2 UPDATE NOW taken, 3 the menu went. */
void update_prompt_begin(const char *where);
int draw_update_prompt(ImVec2 display, bool main_menu);
/* Build 90, community content in offline play: with it off, ONLINE (the hub, Run the Streets) opens this prompt
 * instead ("Online needs FFNY Online's community content. Restart with it now?", YES / NO) through the same window:
 * take_open_request() holds the screens back and take_content_prompt_request() (once) says it is due; YES is the
 * restart with the content on for that session only (content_update_request_online). The answers are those of
 * draw_update_prompt; update_prompt_done(answer) closes it (and tells the UPDATE NOW popup's snooze only when it was
 * that popup). */
bool take_content_prompt_request();
void update_prompt_begin_online(const char *where);
void update_prompt_done(int answer);

/* MILESTONES (build 79, milestones_ui.inc): on the Battle user-ID screen and in the Story crib, a chip
 * (VIEW MILESTONES) that the pad's VIEW or a click opens into the profile's milestone progress. The
 * overlay holds the game's input while the page is open, as for EXIT. milestones_chip_at takes window
 * pixels. draw_milestones returns false when the player closes it. RECOMP_TEST_OPEN_MILESTONES=1 (tests)
 * opens it once where it is offered. milestone_toast: the notice after a match that reached one. */
bool milestones_wanted();
bool milestones_chip_at(float x, float y);
void draw_milestones_chip(ImDrawList *dl, ImVec2 display);
void milestones_begin();
bool draw_milestones(ImVec2 display);
bool take_milestones_test_request();
bool milestone_toast(char *out, int size);

/* The player chose ONLINE (once per choice); false, with the content prompt due, when the community content is off. */
bool take_open_request();

/* The online screens; returns false when the player leaves them (back to the main menu). */
bool draw(ImVec2 display);

/* The last false from draw() was a match starting, not a press: nothing to keep from the game. */
bool closed_for_match();

/* A room's match loads: the versus screen (the fighters, the venue, the mode) is up, drawn over the
 * game with the online screens closed and no input taken; draw it with draw_versus this frame. */
bool versus_wanted();
void draw_versus(ImDrawList *dl, ImVec2 display);

/* RECOMP_TEST_ONLINE_GALLERY: the name of the page the gallery shows, for the overlay's captures;
 * nullptr otherwise. */
const char *shot_label();

/* Room chat over a room's match (the online screens closed): the last lines for a few seconds, and a
 * spectator's text bar (ENTER). Fighters never type during their match: their keys stay the fight's.
 * fight_chat_wanted() once a frame; draw_fight_chat returns true while the bar takes the keyboard
 * (then the game gets no input on this PC: a spectator's only). */
/* Build 70: the spectator HUD over a hill fight this PC watches live (netplay_hill_watch): call
 * hill_hud_wanted() once a frame; draw_hill_hud draws it (no input). */
/* Build 76: the input delay line over an online fight ([online] delay_display, delay_hud_ui.inc):
 * delay_hud_wanted() once a frame; draw_delay_hud draws it (no input). */
bool delay_hud_wanted();
void draw_delay_hud(ImDrawList *dl, ImVec2 display);
bool hill_hud_wanted();
void draw_hill_hud(ImDrawList *dl, ImVec2 display);
/* The spectator overlay over a watched fight (spectate_ui.inc), a spectator's PC only: spectate_wanted() once a frame,
 * before fight_chat_wanted; draw_spectate draws it and reads its own keys (hide, leave), so it is called while it is
 * hidden too. spectate_hidden: the watcher switched it off; nothing else is to be drawn over the fight then. `toast`:
 * a notice is up this frame. */
bool spectate_wanted();
bool spectate_hidden();
void draw_spectate(ImDrawList *dl, ImVec2 display, bool toast);
/* Build 73: over this PC's own hill fight's results, what START does there (the room menu; held, leave the
 * room): hill_results_wanted() once a frame; draw_hill_results draws it (no input). */
bool hill_results_wanted();
void draw_hill_results(ImDrawList *dl, ImVec2 display);
/* Leaving an online fight for the room (netplay_leave_hud, leave_fight_ui.inc): the hold's bar and the other's notice. */
bool leave_hud_wanted();
void draw_leave_hud(ImDrawList *dl, ImVec2 display);
/* Build 76: the PERFECT banner (a round won without losing health, offline too) and, in an online fight,
 * the players' names on the HUD (fight_hud_ui.inc): fight_hud_wanted() once a frame; draw_fight_hud draws
 * them (no input). */
bool fight_hud_wanted();
void draw_fight_hud(ImDrawList *dl, ImVec2 display);
bool fight_chat_wanted();
bool draw_fight_chat(ImDrawList *dl, ImVec2 display);
bool fight_chat_typing();
/* Build 86.1: whose the keyboard and mouse are with the online screens shut (pc_ui_window_message, rts_chat_route):
 * RTS_CHAT_DOCK in a Run the Streets fight (its dock), RTS_CHAT_BAR for a spectator's bar, else RTS_CHAT_NONE. Read
 * once a frame. fight_chat_at: a click at (x, y) window pixels lands on the dock's chip or window (as last drawn). */
int fight_chat_keys();
bool fight_chat_at(float x, float y);
/* Run the Streets (rts_social_ui.inc): the chat bubbles and speaker icons over the fighters. rts_world_wanted() once a
 * frame (with the overlay closed); draw_rts_world draws them, under the fight chat. Drawing only, no input. */
bool rts_world_wanted();
void draw_rts_world(ImDrawList *dl, ImVec2 display);

/* Tests (RECOMP_TEST_QUICK_CHAT): the pad presses the quick-chat test makes, merged into the overlay's
 * own pad input (bit 0 the wheel's button, L3, or R3 when test_pad_r3; bit 1 A; the left stick -1..1). */
bool test_pad(int *buttons, float *lx, float *ly);
bool test_pad_r3();

}
#endif

#endif
