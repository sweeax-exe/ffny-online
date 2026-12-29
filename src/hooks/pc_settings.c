/*
 * The port's player-facing settings and start-up paths.
 *
 * Until M6 the program only ran correctly from scripts/run.ps1: it needed four
 * environment variables, the repository root as its working directory and
 * DEFJAM_DATA for the saves. This file makes the executable start by itself,
 * and gives a player one file to edit instead of environment variables.
 *
 *   settings.ini   in the data folder (beside `extracted` and `save`), or
 *                  beside the executable when there is no data folder.
 *                  RECOMP_SETTINGS=<path> names another file;
 *                  RECOMP_SETTINGS=none uses the defaults and writes nothing,
 *                  which is what the test harness does so a player's choices
 *                  never change a regression run.
 *
 * Precedence is the settings library's: default, then the file, then the
 * setting's environment variable. Every RECOMP_* variable still works.
 */

#define _CRT_SECURE_NO_WARNINGS
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "recomp_settings.h"
#include "d3d8_present.h"
#include "nv2a_pgraph_d3d11.h"
#if !defined(_WIN32)
#include "d3d8_vk.h"
#endif
#include "pc_settings.h"
#include "voice.h"
#include "pc_input.h"
#include "graphics_mod.h"
#include "custom_music.h"
#include "pc_ui.h"
#include "netplay.h"
#include "created_fighter.h"
#include "pc_launcher_saves.h"
#include "pc_debug.h"
#include "discord_presence.h"
#include "pc_language.h"
#include "pc_content.h"
#include "content_update_logic.h"
#include "patches/widescreen.h"
#include "patches/picture.h"
#include "patches/cheats.h"
#include "run_end.h"
#include "beta_files.h"
#include "wine_info.h"

/* Picture shape: the console's 4:3, stretched, or widescreen (docs/widescreen); the widescreen
 * choices are indices 2.. and are read once at start-up (src/patches/widescreen.c). */
static const char *const k_aspect[] = { "4:3", "stretch", "widescreen (auto)", "16:9", "16:10",
                                        "21:9 (experimental)", "32:9 (experimental)", NULL };
static const char *const k_filter[] = { "smooth", "sharp", "smooth (high quality)", NULL };
static const char *const k_msaa[] = { "off", "2x", "4x", "8x", NULL };
static const char *const k_aa[] = { "off", "on", NULL };
static const char *const k_anisotropy[] = { "off", "2x", "4x", "8x", "16x", NULL };
static const char *const k_voice[] = { "off", "push_to_talk", "open", NULL };
static const char *const k_graphics_preset[] = { "performance", "quality", NULL };
static const char *const k_music_mode[] = { "auto", "mine", "mix", "original", NULL };
static const char *const k_music_sort[] = { "custom", "name", "artist", "added", NULL };   /* musiclib::Sort */
static const char *const k_voice_pad[] = { "off", "back", "left_stick", "right_stick", "dpad_up", "dpad_down", "auto", NULL };
static const char *const k_ws_hud[] = { "auto", "edges", "centered", NULL };
static const char *const k_ws_cutscenes[] = { "authored", "fill", NULL };
static const char *const k_ws_fill[] = { "blur", "black", NULL };
static const char *const k_crowd_near[] = { "fade", "hide", NULL };
static const char *const k_ow_camera[] = { "stock", "follow", "behind", NULL };
static const char *const k_ow_camera_distance[] = { "near", "normal", "far", NULL };   /* build 95 */
static const char *const k_rts_round_mode[] = { "knockouts", "points", NULL };          /* build 95 */
static const char *const k_run_end[] = { "ask", "on", "off", NULL };     /* build 110 (run_end.h) */
static const char *const k_quick_max_ping[] = { "off", "100", "150", "200", NULL };      /* build 97 (netlobby_max_ping_ms) */
static const char *const k_rollback_choice[] = { "on", "off", NULL };                  /* build 110 (netplay.c, rollback_choice_off) */

/* A four-fighter match holds about 2 GiB of replacements. At 512 MiB the cache evicted and
 * re-decoded dozens of textures every two seconds in a fight on the Steam Deck. */
#define TEXTURE_CACHE_MB 2048
static RecompSetting g_display_settings[] = {
    { "textures", "enabled", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Use texture packs from the data folder's mods directory." },
    { "textures", "packs", RECOMP_SETTING_STRING, 0, 0, 0, NULL, "RECOMP_TEXTURE_PACKS", RECOMP_SETTING_RESTART,
      "Pack folder names separated by semicolons. Later packs take precedence.", "faithful-hd" },
    { "textures", "cache_mb", RECOMP_SETTING_INT, TEXTURE_CACHE_MB, 32, 4096, NULL, "RECOMP_TEXTURE_CACHE_MB", RECOMP_SETTING_RESTART,
      "Memory budget for replacement textures in MiB, including their retained upload data." },
    { "textures", "dump", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Capture source textures for making a pack, in hd-work/runtime under the data folder." },
    { "textures", "dump_limit", RECOMP_SETTING_INT, 2000, 0, 65536, NULL, "RECOMP_TEXTURE_DUMP_LIMIT", RECOMP_SETTING_RESTART,
      "Maximum new source images captured in one run." },
    /* build 91 (owner): players never pick a server. The hub connects to the relay with the lowest ping and every
     * room, quick match and ranked search is one pool across the relays. This is a hidden test/debug override
     * (never shown in the launcher or the game; a [online] server of builds before 91 is not read any more). */
    { "online", "server_debug", RECOMP_SETTING_STRING, 0, 0, 0, NULL, "RECOMP_NETPLAY_SERVER", 0,
      "Tests and debugging only: auto (the server with the lowest ping, the default), or a server's own address as "
      "host or host:port (port 27777 if left out).", "auto" },
    { "online", "name", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Your name, shown to the other player.", "Player" },
    { "online", "faction_seen", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Faction War (build 108): the season (yyyy-mm) whose side picker the hub last opened by itself; at a new season it "
      "opens once more.", "" },
    /* build 110: the room settings' CUSTOM venue checklist (netplay_room_venues.h); RECOMP_ROOM_VENUES for tests */
    { "online", "room_venues", RECOMP_SETTING_STRING, 0, 0, 0, NULL, "RECOMP_ROOM_VENUES", 0,
      "The venues you ticked in a room's VENUES checklist (Custom), as venue numbers separated by commas; empty: none "
      "ticked yet. Set in the room settings.", "" },
    { "online", "room_venues_on", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_ROOM_VENUES_ON", 0,
      "Your next room starts on that Custom list (the last room you opened used it); else on every venue." },
    /* build 111: CREATE A ROOM's SERVER row (netservers_room_* in netplay_servers_rules.h); RECOMP_ROOM_SERVER for tests */
    { "online", "room_server", RECOMP_SETTING_STRING, 0, 0, 0, NULL, "RECOMP_ROOM_SERVER", 0,
      "Where the rooms you create open: auto (the server with the lowest ping, measured when the room opens) or a "
      "server's id (eu, na, sg, ...). Set with SERVER in CREATE A ROOM; quick and ranked matches always pick by ping.",
      "auto" },
    /* build 95: up to the fighter numbers (1000 and up, fighter_banks.h): 0..255 saved 1008 as 255, which READY sent
     * and every PC of the match crashed on (builds 93/94, community/crash-hoodiebatman.md) */
    { "online", "fighter", RECOMP_SETTING_INT, 55, 0, 2147483647, NULL, NULL, 0,
      "The fighter you pick in online rooms (its Battle-mode ID, or a community fighter's number from 1000); chosen "
      "in the room." },
    { "online", "fighter_skin", RECOMP_SETTING_INT, 0, 0, 255, NULL, NULL, 0,
      "The community skin of that fighter you play online (0 its own look, 1.. its skins in the catalogue's order; "
      "build 85); chosen in the room's CHOOSE A LOOK window." },
    { "online", "fighter_mode", RECOMP_SETTING_INT, 0, 0, 1, NULL, NULL, 0,
      "What a Quick Match searches (build 115): 0 STANDARD, the game's fighters and your created ones; 1 COMMUNITY, "
      "community fighters and skins only. You meet players who chose the same. Switch it with LB on QUICK MATCH." },
    { "online", "standard_fighter", RECOMP_SETTING_INT, -1, -1, 255, NULL, NULL, 0,
      "Kept by the game: the last fighter you picked that fits STANDARD, so switching modes does not lose it "
      "(build 115). -1: none." },
    { "online", "community_fighter", RECOMP_SETTING_INT, -1, -1, 2147483647, NULL, NULL, 0,
      "Kept by the game: the last fighter you picked that fits COMMUNITY (build 115). -1: none." },
    { "online", "community_skin", RECOMP_SETTING_INT, 0, 0, 255, NULL, NULL, 0,
      "Kept by the game: the skin of that COMMUNITY pick (0 none; build 115)." },
    { "online", "fighter_tab", RECOMP_SETTING_INT, 0, 0, 2, NULL, NULL, 0,
      "The tab CHOOSE FIGHTER opens on: 0 FFNY (the game's fighters), 1 Community, 2 Created (your Story-mode "
      "fighters); the last one you chose (build 90). LT/RT switch tabs." },
    { "online", "created", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Which of your Story-mode fighters you play online when you pick a created fighter: its save, as "
      "user ID folder/name; chosen in the room. Empty: the newest.", "" },
    { "online", "created_names", RECOMP_SETTING_STRING, 0, 0, 0, NULL, "RECOMP_CP_NAMES", 0,
      "The names your Story-mode fighters use online (up to 16 characters; the save keeps its user ID), per save "
      "as save=name separated by ';' (% ; = written as %25 %3B %3D); set on the fighter card in the room.", "" },
    { "online", "voice", RECOMP_SETTING_ENUM, 1, 0, 0, k_voice, NULL, 0,
      "Voice chat with the players in your online room, in the room and in the fight: off, push_to_talk (hold the "
      "key below) or open (sends while you speak; use a headset)." },
    { "online", "voice_key", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "The push-to-talk key: a letter or digit, F1-F12, Tab, CapsLock, LAlt, Mouse4 or Mouse5.", "T" },
    { "online", "voice_pad", RECOMP_SETTING_ENUM, VOICE_PAD_AUTO, 0, 0, k_voice_pad, NULL, 0,
      "Push to talk on the controller as well: off, back, left_stick or right_stick (a click), dpad_up, dpad_down or "
      "auto (right_stick on a Steam Deck in Gaming Mode and where no keyboard is connected, else off). The game sees the "
      "press too; it does nothing with the right stick's click." },
    { "online", "voice_volume", RECOMP_SETTING_INT, 100, 0, 200, NULL, NULL, 0,
      "Volume of the other players' voices in percent; 0 mutes them." },
    { "online", "voice_mic_volume", RECOMP_SETTING_INT, 100, 0, 400, NULL, NULL, 0,
      "How loud your own voice goes out, in percent (after the automatic level, if that is on)." },
    { "online", "voice_auto_level", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, NULL, 0,
      "Bring your voice to a common loudness automatically (quiet headset microphones up to 6x)." },
    { "online", "discord_status", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_DISCORD_PRESENCE", 0,
      "Show \"Playing FFNY Online\" in your Discord profile while the Discord app runs on this PC: where you are "
      "(launcher, menus, Story, Battle, the online lobby or a room), and in an online match the mode, the venue, your "
      "fighter and the other players' names. Everyone who can see your Discord profile sees it." },
    { "online", "run_end_reports", RECOMP_SETTING_ENUM, 0, 0, 0, k_run_end, NULL, 0,
      "Help us find crashes: when the launcher starts, signed in, it tells the FFNY Online server how the last run of the "
      "game ended (closed, crashed and where in the program, or ended from outside, and whether it stood still), with "
      "the build, the compiler version, the time and your account. No logs. Kept for 30 days. ask: the launcher asks, "
      "nothing is kept or sent before a yes; on; off." },
    { "online", "run_end_asked", RECOMP_SETTING_INT, 0, 0, 2, NULL, NULL, 0,
      "How often the launcher's question about run_end_reports was open without an answer (two: it counts as no)." },
    { "online", "hill_watch", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_HILL_WATCH", 0,
      "Watch fights while waiting: in King of the Hill and FFA rotation rooms the current fight runs live on your "
      "screen while you wait for your turn (START goes back to the hill screen for that fight). Off: the hill screen "
      "shows who fights and the result." },
    { "online", "perfect_banner", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_PERFECT_BANNER", 0,
      "Show PERFECT on the screen when a round is won without losing any health, against the CPU and online. "
      "A picture over the game only: the fight itself is not changed." },
    { "online", "name_tags", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_NAME_TAGS", 0,
      "In an online fight show each player's online name over the fighter's name on the HUD (your own in "
      "orange), so you can tell who is who. Offline nothing is shown." },
    { "online", "delay_display", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_DELAY_DISPLAY", 0,
      "Show the input delay of an online fight in a small line at the bottom of the screen: \"Rollback - 3 frames\" "
      "or, when the match plays without rollback, the path's ping and the frames. Before READY a room shows its "
      "estimate. A picture over the game only." },
    { "online", "crossplay_android", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, 0,
      "Let quick match, rooms and King of the Hill pair you with players of the community Android port "
      "(by contatg) in builds that FFNY Online has tested for cross-play. Off: you only meet PC players. "
      "Ranked never mixes platforms. Takes effect the next time you go online." },
    { "online", "quick_max_ping", RECOMP_SETTING_ENUM, 0, 0, 0, k_quick_max_ping, NULL, 0,
      "Quick Match only meets players whose ping to you is under this (off, 100, 150 or 200 ms). Off: Quick Match "
      "starts with close players and widens the search the longer it waits. Your limit never widens, so with it on "
      "the wait can be longer. Rooms and Ranked are not affected." },
    { "online", "quick_far", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, 0,
      "Quick Match may pair you with players far away (a ping over 300 ms between you) after a long wait. Such "
      "fights play with a large input delay and can stutter. Off: Quick Match never goes over 300 ms. Rooms and "
      "Ranked are not affected." },
    { "online", "p2p_direct", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_P2P_DIRECT", 0,
      "Direct connection (P2P) in 1v1 online fights, used only when the other player has it on too: the fight's "
      "inputs also go straight between the two PCs, which can be faster than through the server. The other player's "
      "game then gets your IP address (and you theirs), which someone could use to attack your connection (DDoS). "
      "Off by default. If the direct path fails, the fight goes on through the server. Applies from the next match." },
    { "online", "original_fighters", RECOMP_SETTING_INT, 0, 0, 536870911, NULL, NULL, 0,
      "Kept by the game: one bit per match type where you chose \"Original fighters only\". Since build 115 only "
      "Ranked's counts (bit 28: ranked matches without skins); Quick Match uses fighter_mode." },
    { "online", "rollback_choice", RECOMP_SETTING_ENUM, 0, 0, 0, k_rollback_choice, NULL, 0,
      "Rollback in online fights: on (the default) or off. Off: always use input delay: steadier, a bit slower to "
      "respond. A fight plays with input delay when either player has it off, in every mode (ranked, Faction War and "
      "tournament sets too). Applies from the next match." },
    { "online", "rollback", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Beta: rollback netcode in online fights, used only when every player in the match has it on. Your presses "
      "count at once and the game corrects itself when the other player's arrive late. It can still crash." },
    { "online", "rollback_mac", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Macs only, beta: rollback in online fights on this Mac. Off (the default): fights with this Mac play with input "
      "delay for everybody. Other systems do not read it." },
    { "online", "rollback_server", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Kept by the game: whether the online server allowed rollback the last time this PC was connected. The "
      "rollback setting takes effect only when it did (its sound memory is set up at start)." },
    { "online", "rollback_known", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Kept by the game: whether an online server has told this PC about rollback yet. Until then rollback is ready "
      "from the first online fight." },
    { "online", "rollback_modes", RECOMP_SETTING_INT, 0, 0, 255, NULL, NULL, RECOMP_SETTING_RESTART,
      "Kept by the game: the online modes in which the server made rollback mandatory the last time this PC was "
      "connected (0: none). While it is not 0, rollback's sound memory is set up at start whatever the rollback "
      "setting says." },
    { "online", "rollback_follows_server", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Use the rollback setting only when the server allowed rollback last time (off: the setting alone decides)." },
    { "online", "input_delay", RECOMP_SETTING_INT, 3, 1, 8, NULL, NULL, 0,
      "Steps (1/60 s each) between a press and its effect in an online fight. More hides more ping; the host's value is used." },
    { "online", "time_sync", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_NETPLAY_TIME_SYNC", RECOMP_SETTING_RESTART,
      "Rollback matches: the PC that runs ahead of the other one waits a frame now and then, so both correct equally "
      "little. Off: no waiting. Only this PC." },
    { "online", "stick_class", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_ROLLBACK_STICK_CLASS", RECOMP_SETTING_RESTART,
      "Rollback matches: small stick movements of the other player that change nothing in the fight cause no correction. "
      "Off: every movement does. Only this PC." },
    /* the quick-chat wheel's eight lines (social_ui.inc), clockwise from the top; keys 1-8 send them too.
     * Up to 200 bytes each (the relay's limit for a chat line); empty: the default again. */
    { "online", "quick_chat_1", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Quick chat, line 1 (the wheel's top; key 1). Changed in the online menu: Voice Chat, Quick Chat.", "GG" },
    { "online", "quick_chat_2", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 2 (key 2).", "Run it back?" },
    { "online", "quick_chat_3", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 3 (key 3).", "One more" },
    { "online", "quick_chat_4", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 4 (key 4).", "Nice!" },
    { "online", "quick_chat_5", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 5 (key 5).", "Good luck" },
    { "online", "quick_chat_6", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 6 (key 6).", "Lag, sorry" },
    { "online", "quick_chat_7", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 7 (key 7).", "Brb" },
    { "online", "quick_chat_8", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0, "Quick chat, line 8 (key 8).", "Let's go!" },
    { "display", "fullscreen", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, 0,
      "Borderless full screen. Alt+Enter or F11 switches while playing." },
    { "display", "window_width", RECOMP_SETTING_INT, 1920, 320, 16384, NULL, NULL, 0,
      "Window size when not full screen. Resizing the window updates these." },
    { "display", "window_height", RECOMP_SETTING_INT, 1080, 240, 16384, NULL, NULL, 0, NULL },
    { "display", "aspect", RECOMP_SETTING_ENUM, 2, 0, 0, k_aspect, "RECOMP_ASPECT", 0,
      "4:3 keeps the console's picture shape with black bars; stretch fills the window; the widescreen shapes "
      "(beta) widen the 3D view and keep menus, HUD and movies in shape, and start with the game." },
    { "display", "widescreen_hud", RECOMP_SETTING_ENUM, 0, 0, 0, k_ws_hud, NULL, RECOMP_SETTING_RESTART,
      "Where the fight HUD goes in widescreen: the screen edges, or a centred 16:9 box (auto: edges up to 16:9)." },
    { "display", "widescreen_cutscenes", RECOMP_SETTING_ENUM, 0, 0, 0, k_ws_cutscenes, NULL, RECOMP_SETTING_RESTART,
      "Story cutscenes in widescreen: authored keeps the game's own 16:9 framing, fill always fills the screen." },
    { "display", "widescreen_side_fill", RECOMP_SETTING_ENUM, 0, 0, 0, k_ws_fill, NULL, RECOMP_SETTING_RESTART,
      "Beside 4:3 pictures (movies, menu backgrounds) in widescreen: a soft blurred extension, or black." },
    { "display", "widescreen_fov_cap", RECOMP_SETTING_INT, 150, 90, 170, NULL, NULL, RECOMP_SETTING_RESTART,
      "Widest horizontal field of view widescreen may use, in degrees (only very wide screens reach it)." },
    { "display", "render_scale", RECOMP_SETTING_INT, 2, 1, 4, NULL, "RECOMP_RENDER_SCALE",
      RECOMP_SETTING_RESTART,
      "Internal render height: 1x = 480p, 2x = 960p, 3x = 1440p, 4x = 1920p. "
      "1080p output: 2x balances speed and clarity; 3x is sharper. 1440p output: 3x. "
      "Width follows Picture shape; window size is separate. Higher scales cost GPU time. "
      "Applies on Play/next launch." },
    { "display", "filter", RECOMP_SETTING_ENUM, 0, 0, 0, k_filter, NULL, 0,
      "How the picture is scaled to the window. smooth (high quality) also averages a picture rendered "
      "larger than the window instead of skipping pixels (render scale above the window's size)." },
    /* Upstream v1.1.1's picture options (Def Jam Recompiled), off by default as there. */
    { "display", "msaa", RECOMP_SETTING_ENUM, 0, 0, 0, k_msaa, "RECOMP_MSAA", RECOMP_SETTING_RESTART,
      "Multisample anti-aliasing: smooths the jagged edges of fighters and the arena, as the console's "
      "own anti-aliasing did. Costs GPU time and memory; lowered to what the graphics card supports." },
    { "display", "texture_mips", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_TEXTURE_MIPS", 0,
      "Use the smaller texture levels the game ships, as the console does, so distant floors and "
      "crowds do not shimmer." },
    { "display", "anti_aliasing", RECOMP_SETTING_ENUM, 1, 0, 0, k_aa, NULL, 0,
      "Average every rendered pixel into the window and soften remaining jagged edges." },
    { "display", "sharpen", RECOMP_SETTING_INT, 30, 0, 100, NULL, NULL, 0,
      "Sharpen the picture, more where it is soft and less on strong edges. 0 turns it off." },
    { "display", "anisotropy", RECOMP_SETTING_ENUM, 4, 0, 0, k_anisotropy, NULL, 0,
      "Texture filtering for surfaces seen at a slant, such as floors: higher keeps more detail." },
    { "display", "vsync", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_PRESENT_VSYNC", 0,
      "Pace frames on the display for even motion. Used when the refresh rate is a multiple of 60 (60, 120, 180, 240 Hz); other displays use the game's own 60 fps timer. "
      "Off shows every frame at once, which can show a tear line." },
    { "display", "frame_clock_lock", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_FRAME_CLOCK_LOCK",
      RECOMP_SETTING_RESTART,
      "Keep the game's 60 Hz clock between two drawn frames, so fights move evenly instead of running two "
      "steps in one frame and none in the next (upstream issue #140). Off: the game's own timing." },
    { "display", "low_latency", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_LOW_LATENCY", RECOMP_SETTING_RESTART,
      "Show a button press as early as possible in fights: the game reads the controller right before each "
      "frame instead of one to two frames ahead. Off: the game's original order. Online opponents are not "
      "affected either way." },
    { "display", "gamma", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_GAMMA",
      RECOMP_SETTING_RESTART,
      "Apply the game's own brightness curve, as the console does." },
    { "display", "brightness", RECOMP_SETTING_INT, 100, 50, 200, NULL, "RECOMP_BRIGHTNESS", 0,
      "Brightness of the picture's mid-tones; black and white stay as they are. 100 is the console's picture, "
      "higher is brighter." },
    { "display", "vignette", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_VIGNETTE", 0,
      "The darkened screen edges that venues and scenes draw. Off removes them." },
    { "display", "vignette_strength", RECOMP_SETTING_INT, 100, 0, 100, NULL, "RECOMP_VIGNETTE_STRENGTH", 0,
      "How dark the vignette is, in percent of the game's own (100)." },
    { "display", "color_tint", RECOMP_SETTING_INT, 100, 0, 100, NULL, "RECOMP_COLOR_TINT", 0,
      "Strength of the colour tint venues and scenes put over the picture, in percent of the game's own "
      "(100); 0 shows the picture untinted." },
    { "display", "scratches", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_SCRATCHES", 0,
      "The film scratches some scenes draw over the picture. Off removes them." },
    { "display", "crowd_near", RECOMP_SETTING_ENUM, 0, 0, 0, k_crowd_near, "RECOMP_CROWD_NEAR", 0,
      "Spectators close to the camera: fade (the game's own, they stay faintly see-through) or hide (not drawn "
      "until the camera moves away). Only the picture changes; online matches are unaffected." },
    { "gameplay", "toughness_fix", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_TOUGHNESS_FIX", 0,
      "Fix of a bug in the original game: a fighter's first Toughness milestone (10 wins of matches with more "
      "than two fighters, +1 Toughness) could never be reached, because the count was reset after every "
      "match. On, the wins count. Off is the original game." },
    { "gameplay", "offline_countdown", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_OFFLINE_COUNTDOWN", 0,
      "The 3 - 2 - 1 - FIGHT! start countdown in offline fights too, with the fighters held until FIGHT. "
      "Online matches always have it. Off (the default): offline fights start at once, as in the original "
      "game." },
    /* Build 99 (src/hooks/recording_mode.h): the fight's slow motion, offline only. */
    { "gameplay", "slow_motion", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_SLOW_MOTION", 0,
      "The game's slow motion in offline fights (big hits, Blazin moves, the knockout). Off, offline fights "
      "stay at full speed. Online matches always have it, whatever this says: it slows the fight itself, so "
      "every PC must do the same. Applies from the next fight." },
    { "recording", "key", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "The key that turns recording mode on and off: the fight's HUD and the overlay's own drawings over the "
      "fight (name tags, banners, chat, ping, notices) are hidden on this PC only. One key name, as in "
      "[keyboard]. Empty for none.", "F10" },
    { "recording", "pad", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Controller buttons that turn recording mode on and off, as in [ui] overlay_pad (buttons joined with + "
      "are held for half a second). Empty (the default) for none.", "" },
    /* Open-world phase 1 (src/hooks/openworld.c): Big Arena, offline only until the room option (milestone 2). */
    { "openworld", "big_arena", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_OW_BIGARENA", 0,
      "Big Arena (preview): offline free-for-all fights where a knocked-out fighter comes back after a few seconds "
      "and the first to the score limit wins; the last fighter who hit someone gets the knockout. Made for the big "
      "empty maps of FFNY Studio's Big Arena template. Offline only; Story and Team fights stay as they are." },
    { "openworld", "score_limit", RECOMP_SETTING_INT, 5, 1, 50, NULL, "RECOMP_OW_SCORE_LIMIT", 0,
      "Big Arena: knockouts needed to win." },
    { "openworld", "respawn_seconds", RECOMP_SETTING_INT, 3, 1, 15, NULL, "RECOMP_OW_RESPAWN_SECONDS", 0,
      "Big Arena: seconds before a knocked-out fighter comes back (then 2 seconds without damage)." },
    { "openworld", "time_limit", RECOMP_SETTING_INT, 300, 0, 3600, NULL, "RECOMP_OW_TIME_LIMIT", 0,
      "Big Arena: seconds of fighting before the leader wins (0: no time limit)." },
    /* build 87: Run the Streets' VS CPU round rules (the page's TIME LIMIT and KO TARGET; online rooms have their own) */
    { "openworld", "rts_time_limit", RECOMP_SETTING_INT, 10, 0, 15, NULL, "RECOMP_RTS_TIME_LIMIT", 0,
      "Run the Streets VS CPU: minutes before the leader wins: 5, 10 or 15 (0: no time limit, the KO target ends it). "
      "Set on the Run the Streets page." },
    { "openworld", "rts_ko_target", RECOMP_SETTING_INT, 10, 5, 20, NULL, "RECOMP_RTS_KO_TARGET", 0,
      "Run the Streets VS CPU: knockouts to win: 5, 10 or 20. Set on the Run the Streets page." },
    { "openworld", "rts_round_mode", RECOMP_SETTING_ENUM, 0, 0, 0, k_rts_round_mode, "RECOMP_RTS_ROUND_MODE", 0,
      "Run the Streets VS CPU: knockouts (first to the KO target) or points (nobody is out: a knockout is a point and "
      "the fighter is back up at once; the most points when the time is up wins). Set on the Run the Streets page." },
    { "openworld", "blazin", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_OW_BLAZIN", 0,
      "Big Arena: BLAZIN' moves. Off for now: a BLAZIN' on a map built with FFNY Studio crashes the game after the "
      "fight (being fixed)." },
    { "openworld", "nameplates", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_OW_NAMEPLATES", 0,
      "Run the Streets: the players' names over the fighters' heads (CPUs as CPU), fading out beyond 30 m." },
    { "openworld", "nameplate_self", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, "RECOMP_OW_NAMEPLATE_SELF", 0,
      "Run the Streets: your own name over your fighter too." },
    { "openworld", "minimap", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_OW_MINIMAP", 0,
      "Run the Streets: the minimap in the top right (the streets' walls, every fighter, up is where the camera looks)." },
    { "openworld", "minimap_range", RECOMP_SETTING_INT, 70, 30, 150, NULL, "RECOMP_OW_MINIMAP_RANGE", 0,
      "Run the Streets: how far the minimap reaches, in metres from your fighter to its edge." },
    { "openworld", "combat_pings", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_OW_COMBAT_PINGS", 0,
      "Run the Streets: a fighter who hits, is hit or grabs shows as a red dot on the minimap for about 3 seconds "
      "(on the rim as an arrow when far away), so you can see where the fighting is." },
    { "openworld", "minimap_team", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_OW_MINIMAP_TEAM", 0,
      "Run the Streets: the minimap always shows the players of your crew (blue) and of your team (green); everyone "
      "else only while they fight (the red combat pings). Off: every fighter is always on the minimap." },
    { "openworld", "fov", RECOMP_SETTING_INT, 0, 0, 100, NULL, "RECOMP_OW_FOV", 0,
      "Run the Streets: the camera's field of view, in degrees across the picture (50 to 90 is usual; 0: the game's "
      "own, about 43 at 16:9). Wider shows more of the street. Only your PC sees it; the fight is the same everywhere." },
    { "openworld", "camera_distance", RECOMP_SETTING_ENUM, 1, 0, 0, k_ow_camera_distance, "RECOMP_OW_CAMERA_DISTANCE", 0,
      "Run the Streets: how far the camera stays from your fighter (near, normal, far). Only your PC sees it." },
    { "openworld", "free_roam", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_OW_FREE_ROAM", 0,
      "Run the Streets / Big Arena: out of combat your fighter walks freely and faces where it goes; a fight button "
      "next to someone, a hit, or White/Black (or a right-stick flick) to lock on brings the fight stance back. "
      "Online always on." },
    { "openworld", "roam_seconds", RECOMP_SETTING_INT, 3, 1, 15, NULL, "RECOMP_OW_ROAM_SECONDS", 0,
      "Free roam: seconds without a fight button or a hit before your fighter walks freely again (online 3)." },
    { "openworld", "roam_speed", RECOMP_SETTING_INT, 100, 50, 200, NULL, "RECOMP_OW_ROAM_SPEED", 0,
      "Free roam: walking speed in percent of the game's (online 100)." },
    { "openworld", "camera", RECOMP_SETTING_ENUM, 1, 0, 0, k_ow_camera, "RECOMP_OW_CAMERA", 0,
      "Big Arena camera: follow (your fighter, from above and behind; the stick works as always), behind (over the "
      "shoulder, turns with your fighter) or stock (the game's own fight camera, which loses fighters far apart). "
      "Only your PC sees it; the fight is the same on every PC." },
    { "music", "mode", RECOMP_SETTING_ENUM, 0, 0, 0, k_music_mode, "RECOMP_MUSIC_MODE", 0,
      "Your own songs (the music folder in the data folder, or add them in the launcher's Music): mine (only "
      "yours), mix (yours between the game's own tracks), original (the game's soundtrack only) or auto (mix "
      "when there are songs). Only your PC hears it; online matches are unaffected." },
    { "music", "shuffle", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_MUSIC_SHUFFLE", 0,
      "Play your songs in a random order; off plays them in the list's order (sort)." },
    { "music", "sort", RECOMP_SETTING_ENUM, 0, 0, 0, k_music_sort, "RECOMP_MUSIC_SORT", 0,
      "The order of your songs in the Music lists (the launcher's and the game's MY MUSIC), and the order they "
      "play in with shuffle off: custom (your own order, music/order.txt; move songs up and down), name, artist "
      "(from the file's tags, else its name) or added (newest first)." },
    { "music", "new_song_per_match", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_MUSIC_NEW_SONG_PER_MATCH", 0,
      "Each new fight (a rematch, the next match, the next fight of a rotation) starts the next of your songs; "
      "off keeps the song playing on from where it was." },
    { "audio", "next_song_key", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "The key that skips to the next song, in the menus and in fights (offline and online; only your PC hears "
      "it): a letter or digit, F1-F12, Tab, CapsLock, LAlt, Mouse4 or Mouse5. Empty for none.", "M" },
    { "audio", "next_song_pad", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Controller buttons that skip to the next song, pressed together (it acts when the last one goes down), "
      "e.g. back+right_shoulder; alternatives separated by commas, button names as in [gamepad]. The game sees "
      "the presses too. Empty (the default) for none.", "" },
    { "audio", "prev_song_key", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "The key for the previous song, as on a music player: the first press plays the song from its start, a "
      "second one within 3 seconds (or a press in a song's first 3 seconds) the song that played before it. "
      "A letter or digit, F1-F12, Tab, CapsLock, LAlt, Mouse4 or Mouse5. Empty for none.", "N" },
    { "audio", "prev_song_pad", RECOMP_SETTING_STRING, 0, 0, 0, NULL, NULL, 0,
      "Controller buttons for the previous song, pressed together, as for the next song. Empty (the default) "
      "for none.", "" },
    { "graphics", "occluder_fade", RECOMP_SETTING_BOOL, 1, 0, 0, NULL, "RECOMP_OCCLUDER_FADE", 0,
      "Fade houses, roofs and ceilings of new (Studio-made) venues to see-through when they stand between the camera and "
      "the fighters. Visual only." },
    { "graphics", "enabled", RECOMP_SETTING_BOOL, 0, 0, 0, NULL, NULL, RECOMP_SETTING_RESTART,
      "Enhanced graphics (community): the ReShade / DLSS pack with presets by Marleymarletto, installed by the "
      "launcher next to the game (Launcher > Graphics). Heavy on the GPU: for NVIDIA RTX cards." },
    { "graphics", "preset", RECOMP_SETTING_ENUM, 0, 0, 0, k_graphics_preset, NULL, RECOMP_SETTING_RESTART,
      "The Enhanced graphics preset: performance (50% resolution, lighter, RTX 30/40) or quality (RTX 5070-class, "
      "1080p)." },
};
#define DISPLAY_SETTING_COUNT (sizeof(g_display_settings) / sizeof(g_display_settings[0]))

/* The display table followed by the input tables (pc_input.c): one array, one
 * registration, one file. */
/* + [language]/[content] (7) and [cheats] (5). */
static RecompSetting g_settings[DISPLAY_SETTING_COUNT + 64 + 16 + 16 + 7 + 8];
static size_t g_setting_count;

static char g_path[MAX_PATH * 4];   /* empty: do not load or save */
static char g_log_name[MAX_PATH * 2];   /* the log this program opened for itself, if it did */
static void (*g_fullscreen_notify)(int fullscreen);
static void (*g_window_size_notify)(int width, int height);

static void settings_log(const char *message)
{
    fprintf(stderr, "[SETTINGS] %s\n", message);
}

#if defined(_WIN32)

static int file_exists(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static void strip_last(char *path)
{
    char *slash = strrchr(path, '\\');
    if (slash) *slash = 0;
}

/* Find the folder that holds `game\default.xbe` and make it current: here,
 * else beside the executable, else up to four levels above it (the build tree
 * is build\<preset>\ under the repository root). */
static int find_game_root(void)
{
    char dir[MAX_PATH], probe[MAX_PATH + 32];
    int up;

    if (file_exists("game\\default.xbe"))
        return 1;
    if (!GetModuleFileNameA(NULL, dir, sizeof(dir)))
        return 0;
    strip_last(dir);
    for (up = 0; up <= 4 && strchr(dir, '\\'); up++) {
        snprintf(probe, sizeof(probe), "%s\\game\\default.xbe", dir);
        if (file_exists(probe))
            return SetCurrentDirectoryA(dir) != 0;
        strip_last(dir);
    }
    return 0;
}

/* The data folder: DEFJAM_DATA, or the parent of the dump when the dump is a
 * folder named `extracted` (the layout docs/build-and-play.md sets up). Sets
 * DEFJAM_DATA when it was derived, so the save path in main.c follows. */
static int find_data_root(char *root, size_t size)
{
    const char *env = getenv("DEFJAM_DATA");
    char real[MAX_PATH];
    HANDLE h;
    DWORD n;
    const char *p;
    char *name;

    if (env && *env) {
        snprintf(root, size, "%s", env);
        return 1;
    }
    /* `game` is usually a junction; ask where it really is. */
    h = CreateFileA("game", 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    n = GetFinalPathNameByHandleA(h, real, sizeof(real), FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (!n || n >= sizeof(real))
        return 0;
    p = strncmp(real, "\\\\?\\", 4) == 0 ? real + 4 : real;
    snprintf(root, size, "%s", p);
    name = strrchr(root, '\\');
    if (!name || _stricmp(name + 1, "extracted") != 0)
        return 0;
    *name = 0;
    _putenv_s("DEFJAM_DATA", root);
    return 1;
}

/* Started by a double click there is nothing to print to: keep a log, as
 * scripts/run.ps1 does. A caller that redirected the output keeps its own. */
static void open_log_if_needed(void)
{
    HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    char name[MAX_PATH];
    time_t now = time(NULL);
    struct tm *t = localtime(&now);

    if (out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN)
        return;
    CreateDirectoryA("logs", NULL);
    strftime(name, sizeof(name), "logs\\run-%Y%m%d-%H%M%S.log", t);
    freopen(name, "w", stdout);
    strcat(name, ".err");
    freopen(name, "w", stderr);
    snprintf(g_log_name, sizeof g_log_name, "%s", name);
    /* Buffered, as main.c sets the streams it was given. */
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    setvbuf(stderr, NULL, _IOFBF, 1 << 16);
}

static int program_dir(char *out, size_t size)
{
    if (!GetModuleFileNameA(NULL, out, (DWORD)size))
        return 0;
    strip_last(out);
    return 1;
}

#else

#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void strip_last(char *path)
{
    char *slash = strrchr(path, '/');
    if (slash) *slash = 0;
}

/* The running program's own path, symbolic links resolved. */
static int program_path(char *out, size_t size)
{
    char raw[PATH_MAX], real[PATH_MAX];
#if defined(__APPLE__)
    uint32_t n = sizeof(raw);
    if (_NSGetExecutablePath(raw, &n))
        return 0;
#else
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
    if (n <= 0)
        return 0;
    raw[n] = 0;
#endif
    if (!realpath(raw, real))
        return 0;
    snprintf(out, size, "%s", real);
    return 1;
}

/* As on Windows: here, else beside the program, else up to four levels above
 * it (the build tree is build/<preset>/ under the repository root). */
static int find_game_root(void)
{
    char dir[PATH_MAX], probe[PATH_MAX + 32];
    int up;

    if (file_exists("game/default.xbe"))
        return 1;
    if (!program_path(dir, sizeof(dir)))
        return 0;
    strip_last(dir);
    for (up = 0; up <= 4 && dir[0]; up++) {
        snprintf(probe, sizeof(probe), "%s/game/default.xbe", dir);
        if (file_exists(probe))
            return chdir(dir) == 0;
        strip_last(dir);
    }
    return 0;
}

/* DEFJAM_DATA, or the parent of the dump when `game` is a symbolic link to a
 * folder named `extracted`. */
static int find_data_root(char *root, size_t size)
{
    const char *env = getenv("DEFJAM_DATA");
    char real[PATH_MAX];
    char *name;

    if (env && *env) {
        snprintf(root, size, "%s", env);
        return 1;
    }
    if (!realpath("game", real))
        return 0;
    snprintf(root, size, "%s", real);
    name = strrchr(root, '/');
    if (!name || strcasecmp(name + 1, "extracted") != 0)
        return 0;
    *name = 0;
    setenv("DEFJAM_DATA", root, 1);
    return 1;
}

/* Started from a file manager there is no terminal: keep a log then. */
static void open_log_if_needed(void)
{
    char name[PATH_MAX];
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    struct stat st;

    /* A terminal, a pipe or a file the caller chose all keep the output;
     * only /dev/null, which is what a launcher hands a program, loses it. */
    if (fstat(STDERR_FILENO, &st) == 0
            && !(S_ISCHR(st.st_mode) && !isatty(STDERR_FILENO)))
        return;
    mkdir("logs", 0755);
    strftime(name, sizeof(name), "logs/run-%Y%m%d-%H%M%S.log", t);
    freopen(name, "w", stdout);
    strcat(name, ".err");
    freopen(name, "w", stderr);
    snprintf(g_log_name, sizeof g_log_name, "%s", name);
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    setvbuf(stderr, NULL, _IOFBF, 1 << 16);
}

static int program_dir(char *out, size_t size)
{
    if (!program_path(out, size))
        return 0;
    strip_last(out);
    return 1;
}

#endif

/* What scripts/run.ps1 and the harness have always set: the vertical-blank
 * interrupt, the push-buffer executor, its Direct3D 11 output and the USB
 * model. Each is "on if set", so a diagnostic run that needs one off sets
 * RECOMP_NO_DEFAULTS=1 and names the ones it wants. */
static void supply_runtime_defaults(void)
{
    static const char *const names[] = {
        "RECOMP_VBLANK", "RECOMP_PB_EXEC", "RECOMP_PB_D3D11", "RECOMP_USB" };
    size_t i;
    if (getenv("RECOMP_NO_DEFAULTS"))
        return;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!getenv(names[i]))
            _putenv_s(names[i], "1");
    /* The 64 MiB contiguous window, where this title keeps textures and vertex
     * data, is a bump allocator that never frees unless reclaim is on. A long
     * session ran it dry (576 "[CONTIG] arena exhausted" lines across a match
     * load, then UI corruption until restart; issue #26). RECOMP_NO_HEAP_RECLAIM=1
     * restores the old behaviour for comparison. */
    if (!getenv("RECOMP_HEAP_RECLAIM") && !getenv("RECOMP_NO_HEAP_RECLAIM"))
        _putenv_s("RECOMP_HEAP_RECLAIM", "1");
}

int pc_display(const char *key, int fallback)
{
    return recomp_settings_get("display", key, fallback);
}

#if defined(_WIN32)
void pgraph_d3d11_set_anisotropy(int max_anisotropy);   /* toolkit nv2a_pgraph_d3d11.h */
#endif

void pc_settings_apply_display(void)
{
    if (ws_aspect() > 0.0f)       /* widescreen: the canvas's shape, with bars if the window differs */
        d3d8_present_set_aspect(1, (unsigned)(ws_aspect() * 10000.0f + 0.5f), 10000);
    else
        d3d8_present_set_aspect(pc_display("aspect", 0) != 1, 4, 3);   /* only "stretch" fills the window */
    {
        int filter = pc_display("filter", 0);        /* smooth, sharp, smooth (high quality) */
        d3d8_present_set_filter_mode(filter == 1 ? 0 : filter == 2 ? 2 : 1);
    }
    d3d8_set_texture_anisotropy(1u << pc_display("anisotropy", 0));
    d3d8_set_msaa(1u << pc_display("msaa", 0));     /* read when the device starts */
    pgraph_d3d11_set_guest_mips(pc_display("texture_mips", 0));
    {
        /* One line whenever the picture options change, so a log says what was on. */
        static int logged = -1;
        int filter = pc_display("filter", 0), aniso = pc_display("anisotropy", 0);
        int msaa = pc_display("msaa", 0), mips = pc_display("texture_mips", 0) != 0;
        int now = ((filter * 8 + aniso) * 8 + msaa) * 2 + mips;
        if (now != logged) {
            logged = now;
            fprintf(stderr, "[DISPLAY] filter %s, texture levels %s, anisotropy %ux, MSAA %ux asked%s\n",
                    filter == 1 ? "sharp" : filter == 2 ? "smooth (high quality)" : "smooth",
                    mips ? "on" : "off", 1u << aniso, 1u << msaa,
                    msaa ? " (from the next start if changed while running)" : "");
        }
    }
    d3d8_present_set_vsync(pc_display("vsync", 1));
    picture_apply_settings();
    cheats_apply_settings();      /* [cheats]: settings.ini or RECOMP_CHEAT_*; refused online */
#if defined(_WIN32)
    /* Direct3D 11 only for now; the Vulkan renderer keeps its plain scale. */
    d3d8_present_set_post(pc_display("anti_aliasing", 1), pc_display("sharpen", 30));
    pgraph_d3d11_set_anisotropy(1 << pc_display("anisotropy", 4));   /* off, 2x .. 16x */
#endif
}

static void setting_changed(const RecompSetting *s, void *user)
{
    (void)user;
    pc_settings_apply_display();
    pc_input_apply();
    pc_ui_apply_settings();
    if (!strcmp(s->section, "display") && !strcmp(s->key, "fullscreen") && g_fullscreen_notify)
        g_fullscreen_notify(s->value);
    if (!strcmp(s->section, "display") && (!strcmp(s->key, "window_width") || !strcmp(s->key, "window_height")) &&
        g_window_size_notify)
        g_window_size_notify(pc_display("window_width", 1280), pc_display("window_height", 960));
}

void pc_settings_on_fullscreen(void (*notify)(int fullscreen))
{
    g_fullscreen_notify = notify;
}

void pc_settings_on_window_size(void (*notify)(int width, int height))
{
    g_window_size_notify = notify;
}

const char *pc_settings_path(void) { return g_path; }

void pc_settings_save(void)
{
    if (g_path[0] && recomp_settings_save(g_path))
        fprintf(stderr, "[SETTINGS] could not write %s\n", g_path);
}

/* created_fighter.h: the created fighter picked for online play, by its save */
void cp_pick_setting_get(char *out, int size)
{
    if (size <= 0) return;
    out[0] = 0;
    recomp_settings_get_text("online", "created", out, (size_t)size, "");
}

void cp_pick_setting_set(const char *key)
{
    if (recomp_settings_set_text("online", "created", key) > 0) pc_settings_save();
}

/* created_fighter.h: the online names of the created fighters, by save */
void cp_names_setting_get(char *out, int size)
{
    if (size <= 0) return;
    out[0] = 0;
    recomp_settings_get_text("online", "created_names", out, (size_t)size, "");
}

void cp_names_setting_set(const char *text)
{
    if (recomp_settings_set_text("online", "created_names", text) > 0) pc_settings_save();
}

void pc_display_set(const char *key, int value)
{
    if (recomp_settings_set("display", key, value) > 0 && g_path[0]) {
        if (recomp_settings_save(g_path))
            fprintf(stderr, "[SETTINGS] could not write %s\n", g_path);
    }
}

/* The launcher shows on every launch unless the player turned it off (docs/launcher in
 * pc_ui.h has the exact rule). It edits the settings, so the input layer is started again
 * afterwards and anything read once at start-up is read after it. */
#if !defined(_WIN32)
int host_posix_have_video(void);       /* src/host_posix.c */
int host_posix_shift_held(void);

static const char *const *g_argv;
static int g_argc;

void pc_settings_set_args(int argc, char **argv)
{
    g_argc = argc;
    g_argv = (const char *const *)argv;
}

static int has_arg(const char *flag)
{
    int i;
    for (i = 1; i < g_argc; i++)
        if (g_argv[i] && !strcmp(g_argv[i], flag))
            return 1;
    return 0;
}
#endif

/* The test fight (fight_check.h): its switch, read before anything else reads the environment. */
int pc_settings_fight_check_asked(void)
{
#if defined(_WIN32)
    const char *cmd = GetCommandLineA();
    return cmd && strstr(cmd, "--fight-check") != NULL;
#else
    return has_arg("--fight-check");
#endif
}

#if defined(_WIN32)
/* One FFNY Online at a time in a Windows session (owner, 2026-11-02): a second start -- the
 * launcher again, the desktop shortcut, the exe itself, another install -- shows the running one
 * and exits. The first process holds a named mutex for its whole life; the game process the
 * launcher starts (--launcher-child) runs under its launcher's. Test runs start several copies
 * (the two-copy online tests): a copy may run beside another only when it is a test run whose
 * every server address is this machine, so it can never reach the live servers.
 * The mutex is one per data folder (build 83): its name carries a hash of the data folder's full
 * path, so a copy with another data root (a developer's or an agent's test install) never blocks
 * the player's launcher, and two starts of the same install still meet. */
static HANDLE g_single_instance;

/* "Local\FFNY-Online-running-<16 hex>": FNV-1a 64 of the data folder (else the program's folder),
 * full path, lower case, without a trailing separator. */
static void instance_mutex_name(const char *root, WCHAR *out, size_t size)
{
    char folder[MAX_PATH * 4], full[MAX_PATH * 4];
    unsigned long long h = 1469598103934665603ULL;
    size_t i, n;
    if (root && *root) snprintf(folder, sizeof folder, "%s", root);
    else if (!GetModuleFileNameA(NULL, folder, sizeof folder)) folder[0] = 0;
    else { char *slash = strrchr(folder, '\\'); if (slash) *slash = 0; }
    if (!GetFullPathNameA(folder, sizeof full, full, NULL)) snprintf(full, sizeof full, "%s", folder);
    n = strlen(full);
    while (n > 3 && (full[n - 1] == '\\' || full[n - 1] == '/')) full[--n] = 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)full[i];
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h = (h ^ c) * 1099511628211ULL;
    }
    swprintf(out, size, L"Local\\FFNY-Online-running-%016llx", h);
    out[size - 1] = 0;
}

static int local_address(const char *v)
{
    return v && (!strncmp(v, "127.", 4) || !_strnicmp(v, "localhost", 9));
}

static int may_run_beside_another(void)
{
    static const char *const vars[] = { "RECOMP_NETPLAY_SERVER_EU", "RECOMP_NETPLAY_SERVER_NA",
                                        "RECOMP_NETPLAY_SERVER_SG", "RECOMP_NETPLAY_SERVER_SA", "RECOMP_NETPLAY_SERVER_MIA",
                                        "RECOMP_NETPLAY_SERVER_DFW", "RECOMP_NETPLAY_SERVER_LAX", "RECOMP_NETPLAY_SERVER_MEX",
                                        "RECOMP_NETPLAY_SERVER_BOG", "RECOMP_NETPLAY_SERVER_WAW", "RECOMP_ACCOUNT_SERVER" };
    const char *settings = getenv("RECOMP_SETTINGS"), *one = getenv("RECOMP_NETPLAY_SERVER");
    int i, test_run = (settings && !_stricmp(settings, "none")) ||
                      (getenv("RECOMP_PAD_SCRIPT") && !getenv("RECOMP_PAD_HOST"));
    if (!test_run) return 0;
    for (i = 0; i < (int)(sizeof(vars) / sizeof(vars[0])); i++)
        if (!local_address(getenv(vars[i]))) return 0;
    return !one || local_address(one);
}

/* The running copy's window: the game's, else the launcher's. */
static BOOL CALLBACK find_running(HWND w, LPARAM out)
{
    DWORD pid = 0;
    WCHAR path[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    HANDLE proc;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() || !IsWindowVisible(w) || GetWindow(w, GW_OWNER) || !GetWindowTextLengthW(w))
        return TRUE;
    proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return TRUE;
    if (QueryFullProcessImageNameW(proc, 0, path, &n)) {
        const WCHAR *name = wcsrchr(path, L'\\');
        if (name && !_wcsicmp(name + 1, L"defjam_recomp.exe")) {
            WCHAR cls[64];
            *(HWND *)out = w;
            CloseHandle(proc);
            /* the launcher's window (the game has its own): keep looking for the game */
            return GetClassNameW(w, cls, 64) && !wcscmp(cls, L"DefJamRecompLauncher");
        }
    }
    CloseHandle(proc);
    return TRUE;
}

/* Build 86: a whole-word flag on this process's command line (CU_FLAG, "--content-update"). */
static int has_cmd_flag(const wchar_t *flag)
{
    const WCHAR *cmd = GetCommandLineW(), *p = cmd ? wcsstr(cmd, flag) : NULL;
    size_t n = wcslen(flag);
    while (p) {
        if ((p == cmd || p[-1] == L' ' || p[-1] == L'\t') && (!p[n] || p[n] == L' ' || p[n] == L'\t')) return 1;
        p = wcsstr(p + n, flag);
    }
    return 0;
}

/* Build 86: the launcher UPDATE NOW starts comes up while the game that started it is still closing: it waits for
 * that copy's lock (up to 20 s) instead of showing it and exiting. 1 when the lock is this process's. */
static int one_instance_wait(const WCHAR *name)
{
    ULONGLONG until = GetTickCount64() + 20000;
    for (;;) {
        g_single_instance = CreateMutexW(NULL, FALSE, name);
        if (!g_single_instance || GetLastError() != ERROR_ALREADY_EXISTS) return 1;
        if (GetTickCount64() >= until) return 0;
        CloseHandle(g_single_instance);
        g_single_instance = NULL;
        Sleep(200);
    }
}

static void one_instance_only(const char *root)
{
    const char *cmd = GetCommandLineA();
    HWND running = NULL;
    WCHAR name[96];
    if (cmd && strstr(cmd, "--launcher-child")) return;     /* the launcher holds it for us */
    if (may_run_beside_another()) return;
    instance_mutex_name(root, name, sizeof name / sizeof name[0]);
    if (has_cmd_flag(CU_FLAG)) {
        if (one_instance_wait(name)) return;
        fprintf(stderr, "[UI] UPDATE NOW: the closing copy still runs after 20 s\n");
    } else {
        g_single_instance = CreateMutexW(NULL, FALSE, name);
    }
    if (!g_single_instance || GetLastError() != ERROR_ALREADY_EXISTS) return;
    fprintf(stderr, "[UI] FFNY Online is already running: showing it, this copy exits\n");
    fflush(stderr);
    EnumWindows(find_running, (LPARAM)&running);
    if (running) {
        if (IsIconic(running)) ShowWindow(running, SW_RESTORE);
        SetForegroundWindow(running);
    } else {
        MessageBoxW(NULL, L"FFNY Online is already running.", L"FFNY Online", MB_OK | MB_ICONINFORMATION);
    }
    ExitProcess(0);
}

static WCHAR *g_start_env;                  /* the environment as the process got it */
static WCHAR g_start_dir[MAX_PATH * 2];     /* and its working directory */

void pc_settings_capture_start(void)
{
    LPWCH env = GetEnvironmentStringsW();
    if (env) {
        size_t n = 0;
        while (env[n] || env[n + 1]) n++;
        n += 2;
        g_start_env = (WCHAR *)malloc(n * sizeof(WCHAR));
        if (g_start_env) memcpy(g_start_env, env, n * sizeof(WCHAR));
        FreeEnvironmentStringsW(env);
    }
    if (!GetCurrentDirectoryW(MAX_PATH * 2, g_start_dir)) g_start_dir[0] = 0;
}

/* Build 86, UPDATE NOW: starts "<exe> <this command line, launcher switches out> --launcher --content-update" with
 * the environment and directory this process was started with (content_update_logic.h). The one-copy lock is
 * let go first: the new launcher waits for this process to end (one_instance_wait). 1 when it started. */
int pc_settings_start_content_update(void)
{
    static WCHAR exe[32768];
    const WCHAR *line = GetCommandLineW();
    size_t n = wcslen(line) + 64;
    WCHAR *cmd;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    int ok;
    if (!GetModuleFileNameW(NULL, exe, 32768)) return 0;
    cmd = (WCHAR *)malloc(n * sizeof(WCHAR));
    if (!cmd || !cu_launcher_command(line, cmd, n)) { free(cmd); return 0; }
    if (g_single_instance) { CloseHandle(g_single_instance); g_single_instance = NULL; }
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, g_start_env ? CREATE_UNICODE_ENVIRONMENT : 0, g_start_env,
                        g_start_dir[0] ? g_start_dir : NULL, &si, &pi) != 0;
    free(cmd);
    if (!ok) {
        fprintf(stderr, "[UI] UPDATE NOW: the launcher could not be started (error %lu)\n", (unsigned long)GetLastError());
        return 0;
    }
    fprintf(stderr, "[UI] UPDATE NOW: the launcher starts in update mode (%lu)\n", (unsigned long)pi.dwProcessId);
    fflush(stderr);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

/* After the launcher, the game runs in a fresh process, started exactly as with the launcher
 * skipped (the same command line plus --no-launcher, the environment and directory this one was
 * started with), and this process waits for it and exits with its code. The launcher's
 * Direct3D 11, fonts, artwork, input, update check and sign-in leave threads and allocations
 * behind; some of them land in the guest's low 4 GB the moment start-up releases it for the
 * memory layout, and on some PCs the game then did not start at all. Players found that ticking
 * "Skip the launcher" made it work (2026-10-21). Waiting keeps DefJamLauncher's play.lock held
 * for the game's whole life, as before. Returns only when the process could not be started (the
 * game then starts here, as it used to). */
void cloud_saves_after_game(void);     /* pc_launcher_cloud.cpp: the saves go up when they changed */

static void start_game_process(int reopen_launcher)
{
    static WCHAR exe[32768];
    const WCHAR *line = GetCommandLineW();
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    size_t n;
    WCHAR *cmd;
    if (!GetModuleFileNameW(NULL, exe, 32768)) return;
    n = wcslen(line) + 32;
    cmd = (WCHAR *)malloc(n * sizeof(WCHAR));
    if (!cmd) return;
    swprintf(cmd, n, L"%ls --no-launcher --launcher-child", line);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    pc_input_stop();                /* the controllers go to the game's process */
    netplay_stop();                 /* and so does any online session (one player, one session) */
    int with_mod = graphics_mod_before_start();     /* the community pack's proxy, for this process only */
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, g_start_env ? CREATE_UNICODE_ENVIRONMENT : 0,
                        g_start_env, g_start_dir[0] ? g_start_dir : NULL, &si, &pi)) {
        if (with_mod) graphics_mod_start_failed();
        fprintf(stderr, "[UI] could not start the game in its own process (error %lu); starting it here\n",
                (unsigned long)GetLastError());
        fflush(stderr);
        free(cmd);
        return;
    }
    free(cmd);
    fprintf(stderr, "[UI] the game runs in its own process (%lu); this one waits for it\n",
            (unsigned long)pi.dwProcessId);
    fflush(stderr);
    CloseHandle(pi.hThread);
    if (with_mod) graphics_mod_started(pi.hProcess, pi.dwProcessId);
    if (!reopen_launcher) {         /* started with the launcher skipped: only here for the proxy */
        WaitForSingleObject(pi.hProcess, INFINITE);
        graphics_mod_settled();
        GetExitCodeProcess(pi.hProcess, &code);
        run_end_exit_code(code);
        /* build 91: no launcher opens after the game, so its saves go up from here (pc_launcher_cloud.h) */
        if (!cu_after_child_exit(code)) cloud_saves_after_game();
        /* build 86: the game closed for UPDATE NOW: the launcher, in update mode, gets the content */
        if (cu_after_child_exit(code) && pc_settings_start_content_update()) ExitProcess(0);
        ExitProcess(code);
    }
    /* In the background meanwhile (tray icon, update checks); when the game closes the launcher
     * opens again, offering an update found in the meantime. */
    int update = pc_launcher_watch(pi.hProcess);
    graphics_mod_settled();         /* the proxy is parked before the launcher opens again */
    /* the reopened launcher takes the one-copy lock itself */
    if (g_single_instance) { CloseHandle(g_single_instance); g_single_instance = NULL; }
    /* build 86: the game closed for UPDATE NOW (content_update.c): the launcher opens in update mode (it presses
     * PLAY once the new content is in); otherwise as it was started, without the update mode */
    GetExitCodeProcess(pi.hProcess, &code);
    run_end_exit_code(code);        /* what the launcher opened next sends (run_end.h) */
    int for_update = cu_after_child_exit(code);
    n = wcslen(line) + 64;
    cmd = (WCHAR *)malloc(n * sizeof(WCHAR));
    if (cmd && !(for_update ? cu_launcher_command(line, cmd, n) : cu_reopen_command(line, cmd, n))) {
        free(cmd);
        cmd = NULL;
    }
    if (cmd) {
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        PROCESS_INFORMATION again;
        if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, g_start_env ? CREATE_UNICODE_ENVIRONMENT : 0,
                           g_start_env, g_start_dir[0] ? g_start_dir : NULL, &si, &again)) {
            fprintf(stderr, "[UI] the game closed%s: the launcher opens again%s\n",
                    update ? " with an update waiting" : "", for_update ? " for UPDATE NOW" : "");
            fflush(stderr);
            CloseHandle(again.hThread);
            CloseHandle(again.hProcess);
        }
        free(cmd);
    }
    ExitProcess(for_update ? 0 : code);
}
#endif

void test_control_start(void);  /* src/hooks/test_control.c */
extern int pc_mods_needs_recovery(void);

static void run_launcher_if_wanted(void)
{
    test_control_start();       /* tests only (RECOMP_CONTROL_PORT): the live control channel */
    netplay_autostart();        /* tests only: already connecting while the launcher shows */
#if defined(_WIN32)
    const char *settings = getenv("RECOMP_SETTINGS");
    const char *cmd = GetCommandLineA();
    int test_run = (settings && !_stricmp(settings, "none")) ||
                   (getenv("RECOMP_PAD_SCRIPT") && !getenv("RECOMP_PAD_HOST"));
    int force = cmd && strstr(cmd, "--launcher") != NULL;
    int no = cmd && strstr(cmd, "--no-launcher") != NULL;
    int shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;

    if (!pc_launcher_wanted(pc_mods_needs_recovery() ? 0 : recomp_settings_get("launcher", "skip", 0), force && !no, no, shift, test_run)) {
        /* The launcher skipped, by setting or by the switch: the proxy only reaches a process started for it. */
        if (!strstr(cmd ? cmd : "", "--launcher-child") && !test_run && graphics_mod_wanted()) {
            start_game_process(0);
            pc_input_restart();     /* it could not be started: the game starts here */
        }
        return;
    }
    discord_presence_launcher();
    run_end_send();     /* how the run before ended */
    if (!pc_launcher_run()) {
        fprintf(stderr, "[UI] the launcher was closed; not starting the game\n");
        fflush(stderr);
        discord_presence_end();
        ExitProcess(0);
    }
    beta_files_stop();
    if (!getenv("RECOMP_LAUNCHER_SAME_PROCESS")) {
        discord_presence_end();     /* the game's process shows its own */
        start_game_process(1);
    }
    pc_input_restart();
#else
    const char *settings = getenv("RECOMP_SETTINGS");
    int test_run = (settings && !strcasecmp(settings, "none")) ||
                   (getenv("RECOMP_PAD_SCRIPT") && !getenv("RECOMP_PAD_HOST")) ||
                   getenv("RECOMP_HEADLESS") != NULL;
    int force = has_arg("--launcher");
    int no = has_arg("--no-launcher");

    /* Nothing to show it in without a display; the game itself then runs off screen. */
    if (!host_posix_have_video())
        return;
    if (!pc_launcher_wanted(pc_mods_needs_recovery() ? 0 : recomp_settings_get("launcher", "skip", 0), force && !no, no,
                            host_posix_shift_held(), test_run))
        return;
    discord_presence_launcher();
    run_end_send();     /* how the run before ended */
    if (!pc_launcher_run()) {
        fprintf(stderr, "[UI] the launcher was closed; not starting the game\n");
        fflush(stderr);
        discord_presence_end();
        pc_input_stop();
        fflush(stdout);
        _Exit(0);
    }
    beta_files_stop();
    pc_input_restart();
#endif
}

/* debug-env.txt in the data folder: one RECOMP_NAME=value per line ('#' starts a comment), for a
 * player to try a runtime switch that has no setting, such as RECOMP_SKIP_RT_SAMPLE=1, when we ask
 * them to. Only RECOMP_ names, and never over a value the environment already has. */
static void load_debug_env(const char *root)
{
    char path[MAX_PATH * 2], line[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s" HOST_SEP "debug-env.txt", root);
    f = fopen(path, "r");
    if (!f) {   /* a file made in Explorer with the extensions hidden is debug-env.txt.txt */
        snprintf(path, sizeof(path), "%s" HOST_SEP "debug-env.txt.txt", root);
        f = fopen(path, "r");
    }
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq, *end = line + strlen(line);
        while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = 0;
        if (strncmp(line, "RECOMP_", 7) || !(eq = strchr(line, '=')) || eq - line > 64) continue;
        *eq = 0;
        if (getenv(line)) continue;
#if defined(_WIN32)
        _putenv_s(line, eq + 1);
#else
        setenv(line, eq + 1, 0);
#endif
        fprintf(stderr, "[SETTINGS] debug-env.txt: %s=%s\n", line, eq + 1);
    }
    fclose(f);
}

/* Players started defjam_recomp.exe from <install>\build-cache\... (where setup compiles it) instead
 * of the launcher: no data folder is found from there, so the game runs as build 0, never updates
 * and cannot play online. Seen by the exe's own path; RECOMP_TEST_OUTSIDE_LAUNCHER=1 for tests. */
static int g_outside_launcher;
int pc_settings_started_outside_launcher(void) { return g_outside_launcher; }

static void check_started_outside_launcher(int have_root)
{
#if defined(_WIN32)
    if (!have_root) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
        if (n && n < MAX_PATH) {
            _strlwr(exe);
            g_outside_launcher = strstr(exe, "\\build-cache\\") != NULL;
        }
    }
#else
    (void)have_root;
#endif
    if (getenv("RECOMP_TEST_OUTSIDE_LAUNCHER")) g_outside_launcher = 1;
    if (g_outside_launcher)
        fprintf(stderr, "[SETTINGS] started from the setup's build folder, not with the launcher: no data folder, "
                        "build 0, no updates\n");
}

int pc_settings_init(void)
{
    char root[MAX_PATH * 2];
    const char *env = getenv("RECOMP_SETTINGS");
    int have_game = find_game_root();
    int have_root, read;

    if (have_game)
        open_log_if_needed();
    if (!have_game) {
        host_fatal(
            "The game files were not found.\n\n"
            "Create a folder, junction or symbolic link named 'game' beside this program\n"
            "(or in the repository root) that holds your own extracted dump, with\n"
            "default.xbe in it. See docs/build-and-play.md.");
        return 0;
    }
    supply_runtime_defaults();
    have_root = find_data_root(root, sizeof(root));
    if (have_root) load_debug_env(root);
    /* Batches that sample a surface the game rendered into draw stale memory on the D3D11 path:
     * black on some PCs, a white full-screen layer over the fight (and no health bars) on others
     * (docs/research/hd-white-textures.md B4). Left out by default since build 17, which is what the
     * black PCs showed; RECOMP_SKIP_RT_SAMPLE=0 in debug-env.txt brings them back. */
    if (!getenv("RECOMP_SKIP_RT_SAMPLE"))
#if defined(_WIN32)
        _putenv_s("RECOMP_SKIP_RT_SAMPLE", "1");
#else
        setenv("RECOMP_SKIP_RT_SAMPLE", "1", 0);
#endif
    /* The 64 MiB contiguous window, where the game keeps textures and vertex data, is a bump
     * allocator that never frees unless reclaim is on. A few matches into a session it ran dry
     * ("[CONTIG] arena exhausted", 636 times in a player's log of 2026-10-21) and the game drew
     * with the buffers it did not get: the announcer word sheet or glow strips full-screen over
     * the fight, from a won match on, until a restart. Upstream found and fixed the same in
     * v0.9.1 (vyanhursky/DefJamFFNY-recomp issue #26) by this default; rollback's audio arena
     * (12 MiB of the same window) makes it matter more. RECOMP_NO_HEAP_RECLAIM=1 keeps the old
     * behaviour for comparison. */
    if (!getenv("RECOMP_HEAP_RECLAIM") && !getenv("RECOMP_NO_HEAP_RECLAIM"))
#if defined(_WIN32)
        _putenv_s("RECOMP_HEAP_RECLAIM", "1");
#else
        setenv("RECOMP_HEAP_RECLAIM", "1", 0);
#endif

    if (env && !_stricmp(env, "none")) {
        g_path[0] = 0;
    } else if (env && *env) {
        snprintf(g_path, sizeof(g_path), "%s", env);
    } else if (have_root) {
        snprintf(g_path, sizeof(g_path), "%s" HOST_SEP "settings.ini", root);
    } else if (program_dir(g_path, MAX_PATH)) {
        strcat(g_path, HOST_SEP "settings.ini");
    }

    memcpy(g_settings, g_display_settings, sizeof(g_display_settings));
    g_setting_count = DISPLAY_SETTING_COUNT +
        pc_input_settings(g_settings + DISPLAY_SETTING_COUNT, 64);
    g_setting_count += pc_ui_settings(g_settings + g_setting_count, 16);
    g_setting_count += pc_debug_settings(g_settings + g_setting_count, 16);
    g_setting_count += pc_language_settings(g_settings + g_setting_count, 7);
    /* [cheats] was registered by the app only (pc_settings_catalog.c), so in the game every cheat read its
     * default and the cheats did nothing (build 82). tests/unit/test_settings_registered.py */
    g_setting_count += cheats_settings(g_settings + g_setting_count, 8);
    recomp_settings_register(g_settings, g_setting_count);
    recomp_settings_set_log(settings_log);
    read = g_path[0] ? recomp_settings_load(g_path) : 0;
    /* Build 91: the server choice is gone ([online] server of older builds is not read; server_debug is the hidden
     * test override), so the migration of build 30's saved address went with it. */
    /* "Skip the launcher at start" left the players' menus (2026-10-22): players who had ticked it
     * kept asking how to get the launcher back. A player's own settings.ini that still has it is
     * set back once; a settings file a test names (RECOMP_SETTINGS) keeps it. */
    if (!env && g_path[0] && recomp_settings_get("launcher", "skip", 0) &&
        recomp_settings_reset_to_default("launcher", "skip") > 0) {
        recomp_settings_save(g_path);
        fprintf(stderr, "[SETTINGS] the launcher shows again at start (the skip setting is gone)\n");
    }
    /* Build 37: the Guide button no longer opens the overlay by default (it opened mid-fight, a
     * player's report 2026-10-30). Only the old default itself moves; a player's own choice stays. */
    if (!env && g_path[0]) {
        char pad[96];
        recomp_settings_get_text("ui", "overlay_pad", pad, sizeof(pad), "");
        if (!strcmp(pad, "guide, left_stick_click+right_stick_click") &&
            recomp_settings_reset_to_default("ui", "overlay_pad") > 0)
            recomp_settings_save(g_path);
    }
    if (!g_path[0])
        fprintf(stderr, "[SETTINGS] defaults only (RECOMP_SETTINGS=none)\n");
    else if (read < 0)
        fprintf(stderr, "[SETTINGS] could not read %s; using defaults\n", g_path);
    else {
        fprintf(stderr, "[SETTINGS] %s (%d value(s) read)\n", g_path, read);
        /* Write it out on first run, and after an upgrade adds a setting, so
         * there is always a complete, commented file to edit. */
        if (read < (int)g_setting_count && recomp_settings_save(g_path))
            fprintf(stderr, "[SETTINGS] could not write %s\n", g_path);
    }
    if (have_root)
        fprintf(stderr, "[SETTINGS] data folder %s\n", root);
    else
        fprintf(stderr, "[SETTINGS] no data folder found; saves use the runtime's default location\n");
    {
        wine_info wine;
        if (wine_info_read(&wine))
            fprintf(stderr, "[SYSTEM] under Wine %s on %s %s\n", wine.version, wine.host[0] ? wine.host : "(unknown)",
                    wine.release);
#if defined(__linux__)
        fprintf(stderr, "[SYSTEM] the Linux build\n");
#elif defined(__APPLE__)
        fprintf(stderr, "[SYSTEM] the Mac build\n");
#endif
    }
    check_started_outside_launcher(have_root);
#if defined(_WIN32)
    one_instance_only(have_root ? root : NULL);     /* before the controllers and the launcher */
#endif

    pc_input_start();
    run_launcher_if_wanted();
    /* The game starts here: its save area is in use (the launcher's Saves page will not restore or
     * import into it meanwhile), and the saves are backed up once a day (save-backups/). */
    if (have_root) saves_game_starts();
    graphics_mod_log_header();        /* [GRAPHICS]: the community pack on or off, for crash and F9 reports */
    pc_content_log_header();          /* build 83 [CONTENT]: the last sync, the installed packs (crash and F9 reports) */
    custom_music_game_starts(have_root ? root : NULL);    /* the player's own songs, when there are any */
    /* What the picture runs with, for bug reports: input delay and frame pacing questions start here. */
    fprintf(stderr, "[SETTINGS] display: %s %dx%d, render scale %d, vsync %s, anti-aliasing %s, anisotropy %d, "
            "sharpen %d, aspect %d, HD textures %s; voice %d\n",
            pc_display("fullscreen", 0) ? "full screen" : "window",
            pc_display("window_width", 1280), pc_display("window_height", 960), pc_display("render_scale", 2),
            pc_display("vsync", 1) ? "on" : "off", pc_display("anti_aliasing", 1) ? "on" : "off",
            pc_display("anisotropy", 0), pc_display("sharpen", 30), pc_display("aspect", 0),
            recomp_settings_get("textures", "enabled", 0) ? "on" : "off", recomp_settings_get("online", "voice", 1));
    {
        extern int pc_mods_game_lock(void);
        if (!pc_mods_game_lock()) {
            host_fatal("Mods are being installed or need recovery.\n\nOpen the launcher Mods page and wait for recovery before playing.");
            return 0;
        }
    }

    /* Settings read once at start-up by code that looks at the environment (after the launcher,
     * which may have changed them). */
    if (!getenv("RECOMP_GAMMA") && !pc_display("gamma", 1))
        _putenv_s("RECOMP_GAMMA", "0");

    {
        char value[MAX_PATH*2], packs[RECOMP_SETTING_TEXT_MAX];
        if (!getenv("RECOMP_TEXTURE_PACKS")) {
            recomp_settings_get_text("textures","packs",packs,sizeof packs,"faithful-hd");
            _putenv_s("RECOMP_TEXTURE_PACKS",recomp_settings_get("textures","enabled",0) ? packs : "");
        }
        if (!getenv("RECOMP_TEXTURE_CACHE_MB")) {
            snprintf(value,sizeof value,"%d",recomp_settings_get("textures","cache_mb",TEXTURE_CACHE_MB));
            _putenv_s("RECOMP_TEXTURE_CACHE_MB",value);
        }
        if (!getenv("RECOMP_TEXTURE_DUMP_LIMIT")) {
            snprintf(value,sizeof value,"%d",recomp_settings_get("textures","dump_limit",2000));
            _putenv_s("RECOMP_TEXTURE_DUMP_LIMIT",value);
        }
        if (!getenv("RECOMP_TEXTURE_DUMP_DIR") && have_root && recomp_settings_get("textures","dump",0)) {
            snprintf(value,sizeof value,"%s/hd-work/runtime",root);
            _putenv_s("RECOMP_TEXTURE_DUMP_DIR",value);
        }
    }

    /* The play-test recorder ([debug] record): after the launcher, which can turn it on,
     * and before the audio starts, whose capture it points into the session. */
#if defined(_WIN32)
    pc_debug_start(g_log_name[0] ? g_log_name : NULL,
                   GetCommandLineA() && strstr(GetCommandLineA(), "--record") != NULL);
#else
    pc_debug_start(g_log_name[0] ? g_log_name : NULL, has_arg("--record"));
#endif
    /* [language] pack: rebuild the pack's files from the dump if needed and serve them in place of
     * the originals. After the launcher, which chooses it, and before the XBE is loaded. */
    /* FFNY Online's synced community packs (pc_content.c): beneath the player's own texture packs. */
    pc_content_start(have_root ? root : NULL);
    pc_language_start(have_root ? root : NULL, "game");
    { extern void eightway_stages_start(void); eightway_stages_start(); }   /* ffny 8-way stages */

    /* [debug] unlock_all: src/patches/dev_unlock.c reads the variable once the game runs. */
    if (!getenv("RECOMP_UNLOCK_ALL") && recomp_settings_get("debug", "unlock_all", 0))
        _putenv_s("RECOMP_UNLOCK_ALL", "1");

    d3d8_present_enable_scaling(1);
    ws_init(pc_display("window_width", 1280), pc_display("window_height", 960), pc_display("fullscreen", 0));
#if defined(_WIN32)
    d3d8_present_set_overlay(pc_ui_overlay, NULL);
#else
    pc_ui_register_overlay();
    /* Compiled shaders and the driver's pipeline cache are kept in
     * <data>/cache/vulkan, so a shader met in an earlier run is not compiled
     * again at its first draw. */
    if (have_root) {
        char cache[PATH_MAX];
        snprintf(cache, sizeof(cache), "%s/cache/vulkan", root);
        d3d8_vk_set_cache_dir(cache);
    }
#endif
    d3d8_present_set_render_scale((unsigned)pc_display("render_scale", 2));
    pc_settings_apply_display();
    recomp_settings_on_change(setting_changed, NULL);
    discord_presence_game();    /* Discord status ([online] discord_status, discord_presence.c) */
    netplay_autostart();        /* tests only: RECOMP_NETPLAY (src/hooks/netplay.c) */
    fflush(stderr);
    return 1;
}
