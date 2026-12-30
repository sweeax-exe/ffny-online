/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Online play through a relay server. See netplay.h, docs/netplay.md and the wire
 * format in docs/netplay-protocol.md.
 *
 * Threads. A network thread owns the socket: it talks to the relay, keeps the
 * session alive, streams this PC's controller and stores what arrives. The game
 * thread calls the hooks below from the title's own functions; a fight step waits
 * there until every other player's input for that step has arrived. One critical
 * section covers the shared state.
 *
 * Two ways in. netplay_host/netplay_join make a two-player room by code; both
 * players then pick the match in the menus. netplay_lobby enters the hub: rooms,
 * quick match and the venue vote run on the server, and its START names the
 * match, which automatch.c sets up on every PC from the main menu.
 *
 * Lockstep. Fight step s uses, for every player, the pad-table entry (all 32
 * bytes: buttons, a second word, both sticks) that the player's PC captured
 * `delay` steps earlier. All PCs therefore feed the same entries to the same
 * steps, whatever their frame timing, and the first `delay` steps of a match get
 * an empty entry on all. The title polls the pad once per pass and may run
 * several steps a pass; the last word of an entry (always 0 from the poller) is
 * set to a marker when an entry is injected, so a reader can tell a fresh poll
 * from what it injected itself. A player is a position 0..players-1, the game's
 * player number; in a hub room positions follow the room slots in order. */
#define _CRT_SECURE_NO_WARNINGS
/* ffny 8-way */
#include "eightway.h"
#include "net_compat.h"     /* <winsock2.h> and <ws2tcpip.h> on Windows; BSD sockets elsewhere */
#if defined(_WIN32)
#pragma comment(lib, "ws2_32.lib")
#endif
#include "frame_start.h"
#include "host.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#include "recomp/gen/recomp_types.h"
#include "guest_window.h"
#include "netplay.h"
#include "netplay_delay_rules.h"
#include "netplay_feel_rules.h"
#include "netplay_intro_rules.h"
#include "netplay_feed.h"
#include "netplay_leave_rules.h"
#include "netplay_lineup_rules.h"
#include "fighter_modes.h"
#include "recomp_settings.h"
#include "pc_settings.h"
#include "updater.h"
#include "online_platform.h"
#include "automatch.h"
#include "online_data.h"
#include "account.h"
#include "social.h"
#include "rollback.h"
#include "openworld.h"
#include "test_observations.h"
#include "netplay_servers.h"
#include "netplay_lobby97_rules.h"
#include "netplay_check.h"
#include "netplay_p2p.h"
#include "anticheat.h"
#include "created_fighter.h"
#include "pc_input.h"
#include "pc_content.h"
#include "pc_mods.h"
#include "content_update.h"
#include "content_release.h"
#include "fight_hud.h"
#include "hud_stats.h"
#include "fighter_skins.h"
#include "fighter_moves.h"
#include "fighter_banks.h"
#include "start_countdown.h"
#include "detmath/detmath.h"
#include "towers.h"
#include "towers_online.h"
#include "illegal_tech.h"
#include "wine_info.h"

#define G_MATCH_PHASE   0x003B8F30u     /* test_telemetry.c G_PHASE */
#define G_MATCH_WINNER  0x003B8F40u     /* test_telemetry.c G_WINNER: the winner's fighter slot */
#define G_MATCH_TWIN   0x003B8F3Cu     /* the winner slot the decision writes first (phase 2 copies it to G_MATCH_WINNER) */
#define G_MATCH_FLAGS  0x003B9054u     /* bit 0x08: the match is over (sticky until the next match) */
#define G_RESULTS      0x003BE130u     /* the result history: 16-byte records, u16 code at +0xE */
#define G_RESULT_COUNT 0x003BE624u
#define RESULTS_MAX    ((G_RESULT_COUNT - G_RESULTS) / 0x10u)
#define G_CROWD_RECORDS 0x003494E0u     /* count of the crowd's "audience public" records */

/* Build 86: "Original fighters only", remembered per match type (netplay.h; since build 115 Ranked alone uses it):
 * one bit of [online] original_fighters per type (0..23 as they are, King of the Hill 24 and 25, FFA rotation 26,
 * Ranked 28). */
static int original_bit(int mode)
{
    if (mode == NETPLAY_ORIGINAL_RANKED) return 28;
    if (mode >= 0x40 && mode <= 0x42) return 24 + (mode - 0x40);
    return mode >= 0 && mode < 24 ? mode : -1;
}

int netplay_original(int mode)
{
    const char *t = getenv("RECOMP_TEST_QUICK_ORIGINAL");
    int bit = original_bit(mode);
    if (t && (t[0] == '0' || t[0] == '1') && !t[1]) return t[0] == '1';
    return bit >= 0 && ((unsigned)recomp_settings_get("online", "original_fighters", 0) >> bit & 1u) ? 1 : 0;
}

void netplay_set_original(int mode, int on)
{
    int bit = original_bit(mode);
    unsigned v = (unsigned)recomp_settings_get("online", "original_fighters", 0);
    if (bit < 0) return;
    v = on ? v | 1u << bit : v & ~(1u << bit);
    if (recomp_settings_set("online", "original_fighters", (int)v) > 0) pc_settings_save();
}

/* Build 115: STANDARD or COMMUNITY, one choice for every Quick Match type (netplay.h). */
static int g_fighter_mode_set;      /* chosen in this run: beats the test variable too */

int netplay_fighter_mode(void)
{
    const char *t = g_fighter_mode_set ? NULL : getenv("RECOMP_TEST_QUICK_MODE");
    if (t && !strcmp(t, "community")) return FMODE_COMMUNITY;
    if (t && !strcmp(t, "standard")) return FMODE_STANDARD;
    return recomp_settings_get("online", "fighter_mode", 0) == 1 ? FMODE_COMMUNITY : FMODE_STANDARD;
}

void netplay_set_fighter_mode(int kind)
{
    g_fighter_mode_set = 1;
    if (recomp_settings_set("online", "fighter_mode", kind == FMODE_COMMUNITY ? 1 : 0) > 0) pc_settings_save();
}

/* 1 when this PC still has the community pick (a skin of the game's own fighter, or the fighter itself). */
static int pick_have(int fighter, int skin)
{
    if (fighter >= FB_FIRST_LOGICAL && !netplay_lobby_unlimited()) return 0;     /* a relay without fighter numbers */
    if (fighter < 98 && skin > 0 && !new_fighter_is_place(fighter)) return fighter_skin_get(fighter, skin, NULL);
    return netplay_fighter_loadable(fighter);
}

static void picks_read(FighterPicks *p)
{
    p->fighter = online_fighter_id(recomp_settings_get("online", "fighter", 55));
    p->skin = recomp_settings_get("online", "fighter_skin", 0);
    p->standard = recomp_settings_get("online", "standard_fighter", -1);
    p->community = recomp_settings_get("online", "community_fighter", -1);
    p->community_skin = recomp_settings_get("online", "community_skin", 0);
}

int netplay_pick_for(int kind, int *fighter, int *skin)
{
    FighterPicks p;
    int how, f, s;
    if (content_release_community_off(NULL, 0)) kind = FMODE_STANDARD;      /* build 118: in every room */
    picks_read(&p);
    how = fmode_pick(&p, kind, pick_have, &f, &s);
    if (fighter) *fighter = f;
    if (skin) *skin = s;
    return how;
}

void netplay_remember_pick(int kind, int fighter, int skin)
{
    FighterPicks p;
    picks_read(&p);
    fmode_remember(&p, kind, fighter, skin);
    recomp_settings_set("online", "fighter", p.fighter);
    recomp_settings_set("online", "fighter_skin", p.skin);      /* build 85: READY's skin */
    recomp_settings_set("online", "standard_fighter", p.standard);
    recomp_settings_set("online", "community_fighter", p.community);
    recomp_settings_set("online", "community_skin", p.community_skin);
}

#if !defined(_WIN32) && !DEFJAM_ONLINE_POSIX   /* online play off: the build switch DEFJAM_ONLINE_POSIX (CMakeLists.txt) */

int netplay_host(const char *s, const char *n, int d) { (void)s; (void)n; (void)d; return -1; }
int netplay_join(const char *s, const char *n, const char *r) { (void)s; (void)n; (void)r; return -1; }
void netplay_stop(void) {}
enum NetplayState netplay_state(void) { return NETPLAY_OFF; }
void netplay_status(char *t, int size) { if (size > 0) snprintf(t, (size_t)size, "Online play is not on this computer yet."); }
void netplay_room(char *c, int size) { if (size > 0) c[0] = 0; }
void netplay_autostart(void) {}
int netplay_active(void) { return 0; }
int netplay_catching_up(void) { return 0; }
int netplay_step_would_wait(void) { return 0; }
int netplay_in_fight(void) { return 0; }
void netplay_note_front_end(void) {}
int netplay_fight_step(uint32_t *s) { (void)s; return 0; }
unsigned netplay_test_step(void) { return 0; }
int netplay_on_results(void) { return 0; }
int netplay_match_locked(void) { return 0; }
int netplay_voice_room(void) { return 0; }
void netplay_send_voice(const uint8_t *p, int n) { (void)p; (void)n; }
int netplay_room_name(int s, char *o, int n) { (void)s; if (n > 0) o[0] = 0; return 0; }
unsigned netplay_room_account(int s) { (void)s; return 0; }
int netplay_created_record(int p, uint8_t *o) { (void)p; (void)o; return 0; }
int netplay_slot_created(int s, char *n, int ns, const char **st) { (void)s; if (ns > 0) n[0] = 0; if (st) *st = ""; return 0; }
int netplay_created_available(void) { return 0; }
int netplay_created_pick(int i) { (void)i; return 0; }
int netplay_lobby(const char *s, const char *n) { (void)s; (void)n; return -1; }
void netplay_lobby_list(int m) { (void)m; }
void netplay_lobby_who(void) {}
int netplay_lobby_players(NetPlayer *o, int m, int *a, int *b) { (void)o; (void)m; if (a) *a = -1; if (b) *b = 0; return -1; }
int netplay_lobby_rooms(NetRoomInfo *o, int m, unsigned *v) { (void)o; (void)m; if (v) *v = 0; return 0; }
void netplay_lobby_create(const NetRoomSettings *s) { (void)s; }
void netplay_lobby_join(const char *c) { (void)c; }
void netplay_lobby_quick(int m, int x) { (void)m; (void)x; }
void netplay_lobby_spectate(const char *c) { (void)c; }
int netplay_spectating(void) { return 0; }
int netplay_watch_waits(void) { return 0; }
int netplay_listen_only(void) { return 0; }
int netplay_hill_watch(NetHillWatch *o) { memset(o, 0, sizeof(*o)); return 0; }
int netplay_watch_info(NetWatchInfo *o) { memset(o, 0, sizeof(*o)); return 0; }
int netplay_hill_menu(NetHillMenu *o) { memset(o, 0, sizeof(*o)); o->auto_ms = o->pick = -1; return 0; }
int netplay_hill_watch_quiet(void) { return 0; }
int netplay_leave_hud(NetLeaveHud *o) { memset(o, 0, sizeof(*o)); return 0; }
int netplay_last_match_key(char *out, int size) { if (size > 0) out[0] = 0; return 0; }
void netplay_lobby_settings(const NetRoomSettings *s) { (void)s; }
void netplay_lobby_ready(int r, int f) { (void)r; (void)f; }
void netplay_lobby_ready_skin(int r, int f, int k) { (void)r; (void)f; (void)k; }
int netplay_lobby_skins(void) { return 0; }
int netplay_lobby_unlimited(void) { return 0; }
void netplay_lobby_vote(int c) { (void)c; }
void netplay_lobby_leave(void) {}
void netplay_lobby_kick(int s) { (void)s; }
void netplay_note_input(void) {}
int netplay_afk_left(void) { return 0; }
int netplay_quick_max_ping(void) { return 0; }
int netplay_quick_search_s(void) { return -1; }
int netplay_quick_far(void) { return 0; }
int netplay_quick_cap_ms(void) { return 0; }
void netplay_lobby_yield(void) {}
void netplay_lobby_crew_join(unsigned b) { (void)b; }
int netplay_lobby_crew(NetCrew *o) { memset(o, 0, sizeof(*o)); return 0; }
void netplay_lobby_tset_join(unsigned m) { (void)m; }
int netplay_lobby_tset(NetTSet *o) { memset(o, 0, sizeof(*o)); return 0; }
void netplay_lobby_tset_pick(int v) { (void)v; }
unsigned netplay_lobby_tset_refusal(char *w, int n) { if (w && n > 0) w[0] = 0; return 0; }
int netplay_lobby_tset_joining(void) { return 0; }
void netplay_lobby_room(NetRoom *o) { memset(o, 0, sizeof(*o)); }
void netplay_lobby_ranked(int f) { (void)f; }
void netplay_lobby_ranked_ex(int f, unsigned m, int p) { (void)f; (void)m; (void)p; }
void netplay_lobby_ranked_again(const char *c) { (void)c; }
void netplay_lobby_ranked_moved(int ok) { (void)ok; }
void netplay_lobby_accept(int y) { (void)y; }
int netplay_lobby_accepted(void) { return -1; }
int netplay_lobby_queue_ext(NetQueueExt *o) { (void)o; return 0; }
int netplay_lobby_rankinfo(NetRankInfo *o) { (void)o; return 0; }
int netplay_lobby_rank_opponent(const char *r, char *o, int n) { (void)r; if (n > 0) o[0] = 0; return 0; }
int netplay_lobby_draft(NetDraft *o) { memset(o, 0, sizeof(*o)); return 0; }
void netplay_lobby_draft_act(int s, int a, int i) { (void)s; (void)a; (void)i; }
int netplay_lobby_queue(int *w, int *s, char *t, int n) { (void)w; (void)s; if (t && n > 0) t[0] = 0; return NETQUEUE_NONE; }
int netplay_in_lobby(void) { return 0; }
int netplay_lobby_address(char *o, int n) { (void)o; (void)n; return 0; }
int netplay_rtt(void) { return -1; }
void netplay_build_fingerprint(uint8_t o[8]) { memset(o, 0, 8); }
int netplay_who_rooms(const uint8_t *b, int l, NetPlayer *p, int c) { (void)b; (void)l; (void)p; (void)c; return 0; }
void netplay_data_print_reset(void) {}
void netplay_data_print_start(void) {}
int netplay_room_ping(int s) { (void)s; return -1; }
int netplay_room_results_wait(unsigned *s) { if (s) *s = 0; return 0; }
int netplay_maintenance(char *t, int n) { if (t && n > 0) t[0] = 0; return -1; }
int netplay_room_rollback(int s) { (void)s; return -1; }
int netplay_room_rollback_mandatory(void) { return 0; }
int netplay_lobby_caps(void) { return 0; }
int netplay_team_cpu(void) { return 0; }
int netplay_modes(void) { return 0; }
int netplay_community_ready(void) { return 0; }
int netplay_quick_kind(int mode) { return NETPLAY_IS_RTS(mode) ? FMODE_ALL : FMODE_STANDARD; }
uint32_t netplay_client_caps(void) { return 0; }
int netplay_online_twice(void) { return 0; }
int netplay_room_chat(NetChatLine *o, int m, unsigned *s) { (void)o; (void)m; if (s) *s = 0; return 0; }
int netplay_room_chat_can_write(char *w, int n) { if (w && n > 0) w[0] = 0; return -1; }
int netplay_room_chat_send(const char *t) { (void)t; return 0; }
void netplay_sync_point(void) {}
void netplay_lineup_agree(struct AutoMatch *m) { (void)m; }
int netplay_fighter_loadable(int f) { return f >= 0 && f != 0xFF; }
void netplay_on_main_menu(void) {}
int netplay_match_abandoned(void) { return 0; }
void netplay_on_match_start(void) { start_countdown_match_start(); fight_hud_match_start(); }
void netplay_on_pad_pass(void) {}
void netplay_on_step(void) { start_countdown_step(0); fight_hud_step(); }
void netplay_fighters_intro(void (*tick)(void)) { tick(); }
void netplay_on_update(void) { towers_on_update(); }     /* Towers: the results' Rematch prompt (towers.c) */
extern void sub_00137010(void);
void netplay_sound_command(void) { sub_00137010(); }
void *netplay_sound_handler(uint32_t va) { (void)va; return NULL; }
void netplay_on_pad_read(uint32_t a) { start_countdown_hold(a, start_countdown_offline_step(), 0); }
void netplay_on_stick_angle(uint32_t a) { (void)a; }
int netplay_countdown_active(void) { return start_countdown_active(0); }
int netplay_local_slot(void) { return -1; }
int netplay_8way_fight(void) { return 0; }
int netplay_8way(void) { return 0; }
void netplay_lobby_seat(int s) { (void)s; }
int netplay_rts_match(void) { return 0; }
int netplay_rts_rules(void) { return 0; }
int netplay_rts_room(void) { return 0; }
void netplay_lobby_tower_choice(int c) { (void)c; }
int netplay_fighter_of_room_slot(int s) { (void)s; return -1; }
int netplay_relay_rts(void) { return 0; }
int netplay_illegal_tech_enforced(void) { return 0; }
int netplay_relay_rts_points(void) { return 0; }
int netplay_delay_info(NetDelayInfo *o) { if (o) memset(o, 0, sizeof(*o)); return 0; }
void netplay_on_seed(uint32_t e, int w, uint32_t x) { (void)e; (void)w; (void)x; }
void netplay_on_result(uint32_t w, uint32_t l, uint32_t c) { (void)w; (void)l; (void)c; }
void netplay_on_crash(void) {}
int netplay_toast(char *t, int n) { (void)t; (void)n; return 0; }
int netplay_versus(NetVersus *o) { (void)o; return 0; }
int netplay_match_info(NetVersus *o) { (void)o; return 0; }
int netplay_rematch_request(void) { return 0; }
int netplay_fights_skipped(void) { return 0; }
void netplay_spectator_funccall(const char *t) { (void)t; }
void netplay_results_funccall(const char *t) { (void)t; }
int netplay_debug_json(char *o, int n) { return snprintf(o, (size_t)n, "{}"); }
int netplay_rollback_brief(char *o, int n) { return snprintf(o, (size_t)n, "offline"); }
extern void sub_00081170(void);
void netplay_crowd_update(void) { sub_00081170(); }
int netplay_rerunning(void) { return 0; }
int netplay_files_json(char *json, int size, int n) { (void)n; return snprintf(json, (size_t)size, "[]"); }
volatile LONG g_netplay_step_wait;
extern BOOL (*g_xbox_game_file_redirect)(const char *relative, char *host_path, DWORD size);
/* As the Windows build's below: a language mod's rebuilt copy, then the override folder's, then the dump's. */
FILE *netplay_open_fight_file(const char *name, int *overridden)
{
    const char *data = getenv("DEFJAM_DATA");
    char path[MAX_PATH];
    FILE *f = NULL;
    *overridden = 0;
    if (g_xbox_game_file_redirect && g_xbox_game_file_redirect(name, path, MAX_PATH) && (f = fopen(path, "rb")) != NULL)
        *overridden = 1;
    if (!f && data && *data) {
        snprintf(path, sizeof(path), "%s/override/%s", data, name);
        if ((f = fopen(path, "rb")) != NULL) *overridden = 1;
    }
    if (!f) {
        snprintf(path, sizeof(path), "game/%s", name);
        f = fopen(path, "rb");
    }
    return f;
}

#else

#include "input_host.h"
#include "voice.h"
#include "voice_mute.h"

#ifndef DEFJAM_VERSION
#define DEFJAM_VERSION "dev"
#endif

#define DEFAULT_PORT  27777
/* the project's relays, their host names and fallback addresses: the table in netplay_servers_rules.c (build 91) */
#define PROTO         1
#define T_HELLO       0x01
#define T_WELCOME     0x02
#define T_PEER        0x03
#define T_DATA        0x04
#define T_PING        0x05
#define T_PONG        0x06
#define T_BYE         0x07
#define T_ERROR       0x08
/* the lobby extension */
#define T_LIST        0x10
#define T_ROOMS       0x11
#define T_CREATE      0x12
#define T_JOIN        0x13
#define T_QUICK       0x14
#define T_SETTINGS    0x15
#define T_READY       0x16
#define T_VOTE        0x17
#define T_LEAVE       0x18
#define T_ROOM        0x19
#define T_START       0x1A
#define T_OVER        0x1B
#define T_WHO         0x1C      /* who is online (relays since build 13) */
#define T_PLAYERS     0x1D
#define T_RANKED      0x1E      /* the ranked queue (relays since build 15) */
#define T_QUEUE       0x1F
#define TICKET_LEN    16        /* RANKED: the account service's one-time ticket */
#define T_ACCEPT      0x2C      /* ranked phase 2a: answer a found set */
#define T_DRAFT       0x2D      /* ranked phase 2b: a Draft set's pick and ban */
#define T_DRAFTACT    0x2E
#define T_RANKINFO    0x2F      /* ranked phase 2a: the set room's ranks and score */
/* King of the Hill (docs/research/king-of-the-hill.md section 8) */
#define T_CAPS        0x20      /* both ways: what this client / the relay supports */
#define T_HILL        0x21      /* the room's line, king and countdowns */
#define T_RESULT      0x22      /* a fighter's outcome: START seed, the winner's room slot (0xFF a draw) */
#define T_WATCH       0x23      /* START's body, for a fight this PC only watches */
#define T_WATCHLATE   0x36      /* the same, for a match that already ran when this PC came (CAPS bit 11) */
#define T_YIELD       0x26      /* give up my spot in the line (relays since build 36, CAPS bit 2) */
#define T_NOTICE      0x27      /* relay -> game: a countdown before a relay restart (build 37 on) */
#define T_RESUME      0x3D      /* relay -> game (build 110): the fight resume's notice (server relay/resume.go) */
#define T_FIGHTER     0x28      /* created fighters (build 38): this client's record, u16 length + record */
#define T_RECORD      0x29      /* a room member's record (slot, u16 length, record); slot 0xFE: the relay's copy of ours */
#define T_RECGET      0x2A      /* the record of the member in a slot, again */
#define T_SPECTATE    0x2B      /* watch a room (spectator mode, relays with CAPS bit 4) */
#define T_PC          0x30      /* one session per PC (build 46): this PC's fingerprint; the relay acks or ERROR 11 */
/* Room chat (social stage 2b, relays answering CAPS bit 7). IDENT carries the account service's
 * one-time ticket (the same kind as RANKED's): the relay redeems it and from then on puts the
 * account's id and name on this session's lines; the game never names itself in a line. */
#define T_IDENT       0x31      /* -> token 8, ticket 16; <- u8 status (IDENT_*), u16 minutes muted */
#define T_CHAT        0x32      /* -> token 8, u16 id, u8 n, text; <- u8 slot, u32 account, u8 flags, u16 id, name, text */
/* Crew battles (social stage 3, relays answering CAPS bit 8): CREWJOIN enters a battle's room once the
 * relay knows this account (IDENT); CREW is the battle (lineups, states, score) after every ROOM/HILL. */
#define T_CREWJOIN    0x34      /* -> token 8, u32 battle */
#define T_CREW        0x35      /* <- u32 battle, u8 format, state, winner, u16 secs, u8 watchers, 2 x side */
#define CREW_RETRY_MS 2000
/* Tournament sets (relays answering CAPS bit 12, with an account service): TJOIN enters this account's
 * tournament match room once the relay knows the account (IDENT); TSET is the set after every ROOM of
 * the room (or alone, state 5, a refusal); TPICK is the loser's stage. The relay decides every step. */
#define T_TJOIN       0x37      /* -> token 8, u32 match (0: my ready match) */
#define T_TSET        0x38      /* <- u32 match, u8 best_of, flags, state, game, wins[2], first, order, picker, u16 secs,
                                 *    u8 venue, locks[2], winner, n, choices[n], g, g x {venue, winner, f0, f1, how},
                                 *    str8 round, str8 why */
#define T_TPICK       0x39      /* -> token 8, u8 venue */
#define T_TOWER       0x3F      /* <- Team Tower Online: the climb (towers_online.c reads it), after every ROOM of a tower room */
#define T_SEAT        0x4A      /* -> token 8, u8 seat: 8-way rooms, my seat (relay eightway.go) */
#define T_TCHOICE     0x40      /* -> token 8, u8 choice (0 hello, 1 resume, 2 new climb), u8 the Towers rules version */
#define TOWER_TRAILER 0x54      /* START: after the numbers trailer, the floor (u8 rules, tower, u16 floor, floors, cpu 1, cpu 2) */
#define TOWER_RESULT  0xF7      /* RESULT: after the winner, u32 steps, u8 the team's health %, the CPUs' */
/* Illegal tech, stage 2 (illegal_tech.c; server relay/illegaltech.go): a set room's START to a game that announced
 * EXT_IT_ENFORCE carries this trailer after the numbers trailer (every trailer before it then there, counts maybe 0):
 * u8 IT_TRAILER, u8 flags (IT_FLAG_ENFORCE: the relay's switch is on for this game). One body for both players, so
 * both PCs of the match enforce or neither does; a START without it (an older relay, a room that is no set, a player
 * whose game did not announce it) is not enforced. A voided game's RESULT is WINNER_VOID followed by u8 IT_RESULT and
 * u8 the room slots (bit per slot) whose illegal tech voided it. */
#define IT_TRAILER    0x49
#define IT_FLAG_ENFORCE 1u
#define IT_RESULT     0x49
#define WINNER_VOID   0xFEu
#define T_FEEDGET     0x4B      /* late watching (netplay_late_watch.h; relay feed.go): a watcher asks for a running fight's steps */
#define T_FEED        0x4C
#define T_LEAVEFIGHT  0x4F      /* leaving a fight for the room (netplay_leave_fight.h; relay leavefight.go) */
#define T_LEAVESTATE  0x4E
#define TSET_RETRY_MS 2000      /* TJOIN again while no answer came (the relay asks the account service) */
#define TSET_TRIES    15
#define IDENT_OK      0
#define IDENT_REFUSED 1
#define IDENT_NO_SERVICE 2
#define IDENT_MUTED   3
#define IDENT_WAIT    4
#define CHAT_SPECTATOR 1
#define CHAT_SYSTEM   2
#define CHAT_YOURS    4
#define CHAT_HISTORY  8         /* the room's earlier line, sent once on joining or watching (stage 2c) */
#define CHAT_TRIES    5         /* a line every CHAT_RETRY_MS until its echo comes */
#define CHAT_RETRY_MS 700
#define CHAT_QUEUE    4
#define PC_TRIES      5         /* PC every RETRY_MS until the relay answers; none after these: an older relay */
#define SLOT_SPECTATOR 0xFD     /* ROOM `you` of a spectator */
#define RECORD_SELF   0xFE
#define CAPS_KOTH     1u
#define CAPS_ROLLBACK 2u        /* the relay lets matches roll back (its switch; off: lockstep only) */
#define CAPS_CREATED  8u        /* created fighters (client: can play them; relay: its switch is on) */
#define CAPS_SPECTATE 16u       /* spectator mode (docs/research/spectator-mode.md) */
#define CAPS_STATS_ERR 32u      /* client (build 46): shows ERROR 12, a created fighter's stats refused */
#define CAPS_SPEC_REMATCH 64u   /* client (build 47): a spectator takes the players' P_REMATCH (rematches watched) */
#define CAPS_SPEC_LATE 2048u    /* client: a spectator that comes while the match runs watches its next fight (T_WATCHLATE) */
#define CAPS_CHAT     128u      /* room chat, both ways (T_IDENT, T_CHAT); only a client announcing it gets T_CHAT */
#define CAPS_CREW     256u      /* crew battles, both ways (T_CREWJOIN, T_CREW); only a client announcing it gets T_CREW */
#define CAPS_TSET     4096u     /* tournament sets, both ways (T_TJOIN, T_TSET, T_TPICK); only with an account service */
#define CAPS_FFAROT   8192u     /* FFA rotation rooms (build 66), both ways: RESULT carries the finishing order there */
#define CAPS_RANDOM_VENUE 16384u /* RANDOM in the venue vote (build 67), both ways: VOTE 0xFE, ROOM voted 0xFE */
#define CAPS_CPULEVEL 32768u    /* the room's CPU level (build 67), both ways: a byte after CREATE's / SETTINGS'
                                 * Settings, after ROOM's spectators, after START's created fighters */
#define CAPS_HILL_WATCH 131072u /* live watching in hill rooms (build 70), both ways: a waiting player runs the
                                 * fight from the fighters' DATA (docs/research/king-of-the-hill.md 9.2) */
#define CAPS_HILL_READYUP 262144u /* the room screen between hill fights (build 76), both ways: this client never
                                 * readies itself on its results, they go to the room screen; the relay's call
                                 * after a fight lasts KothAfterFight (50 s) from its end (hill_readyup_left) */
#define CAPS_HILL_CREATED 524288u /* created fighters in King of the Hill and FFA rotation rooms (build 76), both
                                 * ways: the relay plays READY 99 there (not in crew battles) and names the
                                 * records in START and WATCH as in other rooms; the grid offers them there */
/* 1 << 31 (build 109, server relay/quick_cap.go), both ways: the Quick Match ping ceiling. This client applies it
 * (unless its player allows far opponents) and, once the relay answers the bit, sends ACTIVE's flags byte; its
 * ROOMLIST requests get the ceiling and each seat's byte. The answer's bit lives in N.relay_quickcap (relay_caps is
 * signed and keeps bits 0-30). */
#define CAPS_QUICKCAP 2147483648u
#define CAPS_ROOMRULES 65536u   /* room rules (build 68), both ways: FIGHTER RULES and MAX PING after CREATE's /
                                 * SETTINGS' CPU level, this PC's ping after JOIN / QUICK, the rules and the
                                 * blocked fighters after ROOM's CPU level; ERROR 13: the ping is over MAX PING */
#define CAPS_RB_MODES 512u      /* rollback everywhere (build 52), both ways: the answer carries a u32 of the
                                 * NETPLAY_RB_* modes in which rollback is mandatory (0: the setting decides) */
#define CAPS_RB_PING  1024u     /* the rollback ping limit (build 54), both ways, with CAPS_RB_MODES: the answer
                                 * carries a u32 after the mode mask, the path ping in ms over which a match
                                 * plays in lockstep (0: the relay sets none, RB_PATH_DEFAULT_MS) */
#define CAPS_RB_FRAMES 1048576u /* the hybrid rollback delay (build 78), both ways, with CAPS_RB_PING: the answer
                                 * carries R0 in bits 16-23 of the ping limit's u32, the frames rollback covers at
                                 * short paths (the relay's rollback-frames switch; 0: none set, NETDELAY_R0_DEFAULT) */
#define CAPS_XPLAY_ANDROID 2097152u /* 1 << 21 (build 80), client to relay only: this PC player opted in to meet
                                 * players of the community Android port where the relay allows it (setting
                                 * [online] crossplay_android, default off; docs/research/crossplay-optin.md) */
#define CAPS_XPLAY_OPT (recomp_settings_get("online", "crossplay_android", 0) ? CAPS_XPLAY_ANDROID : 0u) /* sent only while on */
#define CAPS_SKINS    4194304u  /* 1 << 22 (build 85), both ways: READY's third byte is the player's skin of a stock fighter,
                                 * and START (WATCH, WATCHLATE) ends with the players' skins (src/hooks/fighter_skins.c) */
#define CAPS_SKINSWIDE 536870912u /* 1 << 29 (build 94), both ways, only with CAPS_SKINS: the skin is a u16 LE (READY: after ready and
                                 * fighter, the number's u32 after it; START's skins trailer: count with its top bit set, then
                                 * (slot, u16) each) so a fighter can have up to FIGHTER_SKINS_PER (255) skins. A match plays a skin above
                                 * FIGHTER_SKINS_WIRE_OLD (15) only when every player announced the bit (the relay drops it for all else) */
#define CAPS_ORIGINAL 8388608u  /* 1 << 23 (build 86), both ways: QUICK ends with the search's choice (1 original fighters
                                 * only, 0 all fighters) after the ping; RANKED's flags carry NETRANK_FLAG_ORIGINAL */
#define CAPS_UNLIMITED 33554432u /* 1 << 25 (build 86), both ways: community fighters beyond the places (fighter_banks.h).
                                 * READY ends with the fighter number (u32: 1000 and up, the byte its template), ROOM
                                 * with the players' numbers, START (WATCH, WATCHLATE) after the skins with the match's
                                 * numbers; the relay keeps one only where every member announced this bit and has the
                                 * room's content print (server docs/unlimited-fighters-online.md) */
#define CAPS_RTS_POINTS 1073741824u /* 1 << 30 (build 95), both ways: a Run the Streets room's rounds byte may carry the
                                     * Points round mode (OW_RTS_POINTS); the relay keeps it (NETPLAY_CAP_RTS_POINTS) */
#define CAPS_RELAYS   268435456u /* 1 << 28 (build 91), both ways: the pings to the relays beyond the first three
                                 * (South America...): QUICK's and the long RANKED's pings get a trailer (a count, then
                                 * u16 each, netservers_put_more_pings), and ROOMLIST's listed pings too (server
                                 * relay/relays.go). Sent only to a relay that answered the bit */
#define CAPS_PINGSUM  67108864u /* 1 << 26 (build 90), both ways: QUICK ends with this PC's pings to the three relays
                                 * (u16 each, after the search's choice), and ROOMLIST lists each quick room's (server
                                 * relay/ping_sum.go): two players meeting across relays play on the one with the
                                 * smaller sum of their pings (netservers_sum_move) */
static void netplay_spectate_stop_clear(void);
/* build 86: a community fighter number (1000 and up; not the select grid's MORE cell) */
static int is_number(int fighter) { return fighter >= FB_FIRST_LOGICAL && fighter != FB_MORE_ID; }
/* Build 86: a community fighter beyond the places (fighter_banks.h, 1000 and up) on the wire: READY's byte is its
 * template (the stock fighter it was made from: what a relay plays that cannot keep the number), the number follows
 * the skin byte. Without the community fighter on this PC: Doc. */
static int unl_template(int number)
{
    const FighterBanksEntry *e = fighter_banks_find(number);
    return e && e->template_fe_id >= 0 && e->template_fe_id < 0xFF ? e->template_fe_id : 55;
}

/* Build 95 (netplay_lineup_rules.h): the rows this PC has. A new fighter's place is one of the packs' (online_new_fighters);
 * the bank rows 124..127 are never a fighter of their own online (on_start_as plays Doc for them first). */
static int lineup_stock(int id) { return online_fighter_has_row(id); }
static int lineup_place(int id) { return new_fighter_is_place(id) && fighter_banks_index(id) < 0; }
static int lineup_have(int id)
{
    const OnlineFighter *nf;
    int n, i;
    {   /* tests: RECOMP_TEST_LINEUP_LACK=<id>[,<id>...]: this copy has no row for these (a PC whose bank file failed) */
        const char *lack = getenv("RECOMP_TEST_LINEUP_LACK");
        char want[16];
        snprintf(want, sizeof(want), ",%d,", id);
        if (lack && *lack) {
            char list[256];
            snprintf(list, sizeof(list), ",%s,", lack);
            if (strstr(list, want)) return 0;
        }
    }
    if (is_number(id)) return fighter_banks_find(id) != NULL;
    n = online_new_fighters(&nf);
    for (i = 0; i < n; i++) if (nf[i].id == id) return 1;
    return 0;
}

int netplay_fighter_loadable(int fighter)
{
    return netlineup_kind(fighter, lineup_stock, lineup_place, lineup_have) == NETLINEUP_STOCK ||
           netlineup_kind(fighter, lineup_stock, lineup_place, lineup_have) == NETLINEUP_HERE;
}

#define CAPS_DIRECT   NETP2P_CAP /* 1 << 27 (build 90), both ways: this game can take a direct connection (P2P) to the other
                                 * player of a 1v1 match; the relay: its switch (p2p-allowed) is on. Announced always: the
                                 * consent is per match, T_P2P is sent only while [online] p2p_direct is on (netplay_p2p.h) */
/* build 86: CAPS_UNLIMITED unless a test plays an older game (RECOMP_TEST_NO_UNLIMITED) */
#define CAPS_UNLIMITED_OPT (getenv("RECOMP_TEST_NO_UNLIMITED") ? 0u : CAPS_UNLIMITED)
/* build 96: CAPS_SKINSWIDE unless a test plays a game without it (RECOMP_TEST_NO_SKINSWIDE) */
#define CAPS_SKINSWIDE_OPT (getenv("RECOMP_TEST_NO_SKINSWIDE") ? 0u : CAPS_SKINSWIDE)

/* The CAPS word this client announces in T_CAPS (its put32 there lists the same bits; F0: RINGS carries it, so a
 * relay lists the rings this game can join) */
uint32_t netplay_client_caps(void)
{
    return CAPS_KOTH | NETPLAY_CAP_RTS | CAPS_ORIGINAL | CAPS_CREATED | CAPS_SPECTATE | CAPS_STATS_ERR | CAPS_SPEC_REMATCH | CAPS_CHAT |
           CAPS_CREW | CAPS_RB_MODES | CAPS_RB_PING | CAPS_RB_FRAMES | CAPS_SPEC_LATE | CAPS_CPULEVEL | CAPS_ROOMRULES | CAPS_UNLIMITED_OPT |
           CAPS_PINGSUM | CAPS_DIRECT | CAPS_RELAYS | CAPS_TSET | CAPS_FFAROT | CAPS_RANDOM_VENUE | CAPS_HILL_WATCH | CAPS_HILL_READYUP |
           CAPS_SKINS | CAPS_SKINSWIDE_OPT | CAPS_RTS_POINTS | CAPS_QUICKCAP | CAPS_XPLAY_OPT | CAPS_HILL_CREATED;
}
#define CP_WAIT_MS   10000     /* START: how long to wait for a created fighter's missing record */
#define CAPS_TRIES    5         /* CAPS every RETRY_MS; no answer after these: an older relay */
/* Build 110: every CAPS bit is taken (109 used the last), so new features go in an extension word after the caps
 * word (server relay/resume.go). An older relay drops that longer CAPS as malformed: the first CAPS_EXT_TRIES go
 * with it, the rest without, so an older relay still answers within the tries. */
#define EXT_RESUME    1u        /* the fight resume, both ways */
#define EXT_TEAM_CPU  2u        /* build 113: Team rooms for two or three players with CPU partners (relay team_cpu.go) */
#define EXT_IT_ENFORCE 4u       /* illegal tech, stage 2 (build 113), both ways: this game reads START's IT_TRAILER and
                                 * sends a voided game's RESULT as WINNER_VOID with IT_RESULT */
#define EXT_MODES     8u        /* build 115: COMMUNITY rooms and searches, both ways (relay fighter_modes.go) */
#define EXT_8WAY      16u       /* 8-way rooms (5 to 8 fighters), both ways (relay eightway.go) */
#define T_VIEWERS     0x4D      /* how many watch the room, and whether this PC is one of its viewers (netplay_late_watch.h) */
#define EXT_HILL_FEED 128u      /* late watching in hill rooms, both ways: a WATCH to a player who joins during a fight */
#define EXT_VIEW      64u       /* viewers, both ways: watchers past the spectators' places, from the relay's log */
#define EXT_FEED      32u       /* late watching, both ways: the relay's log of a running fight (netplay_late_watch.h) */
#define EXT_LEAVE     256u     /* leaving a fight for the room, both ways (netplay_leave_fight.h) */
#define CAPS_EXT_TRIES 2
#define WINNER_DRAW   0xFFu
#define SET_MENU_MS   4000u     /* a ranked set's game: the results' Rematch menu goes back to the room by itself */
#define SET_LEAVE_MS  15000u    /* ... and when it has not reached the menus this long after that, it is forced */
#define HILL_RESULTS_MS 15000u  /* King of the Hill, FFA rotation: with the next fight agreed, the results of the
                                 * last one leave by themselves this long after it was decided (hill_results_tick) */
#define HILL_SUMMARY_MS 20000u  /* ... or this long while the summary and the rewards (not saved yet) still show */
#define HILL_CAP_MS() (N.hill_menu ? HILL_RESULTS_MS : HILL_SUMMARY_MS)
#define HILL_AUTOREADY_MS 8000u /* build 73: called on its results, a fighter readies itself this long after the call */
#define HILL_AUTOREADY_MARGIN_MS 4000u  /* ... and at the latest this long before the ready time runs out */
#define HILL_ROOM_PICK_MS 25000u /* build 76: called on its results, a player gets at least this long on the room
                                  * screen to pick a fighter and READY (the results leave for it in time) */
#define HILL_HOLD_LEAVE_MS 1200u        /* START held this long on the results or a watched fight: leave the room */
#define LEFT_ROOM_MS  3000u     /* after LEAVE: a ROOM of the room left is a stale one this long (on_room) */
#define RESULT_TRIES  75        /* RESULT every RETRY_MS until a HILL shows the fight over (30 s) */

/* DATA payloads between the game copies (opaque to the relay) */
#define P_GAMEHELLO   1     /* host -> guest: u32 session seed, u8 input delay, u8 lockstep version */
#define P_GAMEACK     2     /* guest -> host */
#define P_LIVEPAD     3     /* u32 sequence, 18 bytes XBOX_GAMEPAD */
#define P_STEPS       4     /* u32 match, u32 last step, u8 count, count x 32 bytes */
#define P_HASH        5     /* u32 match, u32 step, u32 hash; since build 23 also the HASH_PARTS words; since
                               * build 35 the raw fields, pre-fight generators, crowd, the shared generator, time
                               * scale and match generator apart (netplay_check.h); the first 37 bytes unchanged */
#define P_RTT         6     /* hub: u32 START seed, u16 this PC's ping to the relay in ms, u8 rollback,
                               * since build 23 u32 the game files' fingerprint */
#define LOCKSTEP_VERSION 5     /* 3: builds 19-20, rollback on; 4: build 21, rollback off again, reclaim on;
                               * 5: deterministic math (src/detmath): the same fight bits on every platform */

#define MAXP          NETPLAY_MAX_PLAYERS   /* fighters in a match: positions 0..7 */
#define REMOTE_HASHES (16 * 3)              /* the other players' checksums not compared yet */
#define MAXP4         NETPLAY_FOUR_PLAYERS  /* ... in every mode but 8-way */
#define ROOMSLOTS     NETPLAY_ROOM_SLOTS    /* members of a room: relay slots 0..9 */
#define PAD_TABLE     0x003B8F48u
#define ACTORS        eightway_actors()
#define STRIDE        0x12E8u
#define ENTRY         32
#define MARK          0x594C504Eu   /* "NPLY" in the entry's last word */
#define RING          512           /* steps of input kept per player */
#define REDUNDANT     8             /* steps repeated in every STEPS packet */
#define HASH_EVERY    60
#define P_REMATCH     8             /* u32 START seed, u32 match number: Rematch chosen; 0xFFFFFFFF: back to the room */
#define REMATCH_NO    0xFFFFFFFFu
/* P_REMATCH byte 9 (builds before 55 send 9 bytes, 55-80 only bit 0): bit 0 this PC fell back (chain_ask);
 * build 81: bit 2 this PC answers a resent choice, bit 1 this is a resent choice (the fight's first-step
 * wait), bit 3 the answer: that rematch runs here already. Older builds read bit 0 only. */
#define REMATCH_F_RESEND  2u
#define REMATCH_F_ACKS    4u
#define REMATCH_F_RUNNING 8u
#define REMATCH_RESEND_MS 500       /* a rematch's first step: this PC's choice again, this often */
/* A rematch's first step and a player of build 81+ that has not said the rematch runs there (it answers a
 * resent choice at once, also while it loads): it is still on the last fight's results, or gone. The fight
 * waited START_LIMIT_MS (90 s) for it: F9 13ca19 (build 79), 53 s on a frozen picture until that player
 * went back to the room, its own choice repeated all along (this PC's had not reached it). */
#define REMATCH_START_LIMIT_MS 10000
#define P_PINGINFO    9             /* in a room, every PINGINFO_MS: u16 this PC's ping to the relay (builds from 30);
                                     * since build 46 u8 rollback (bit 0: rolls back in the next match, bit 1: the
                                     * setting is on but this session runs without it) */
#define PINGINFO_MS   2000
/* A player gone mid-fight while two or more stay (Free for All, Team, 3-Way; build 62): u32 START seed,
 * u32 match, u8 the gone player's position, u32 the sender's last step of its entries (every step
 * before is there too), u8 count, count x 32 bytes: its entries up to that step. Every PC that stays
 * sends it; the gone player's port is at rest from the step after the highest of them, on every PC. */
#define P_GONE        10
#define GONE_WINDOW   32            /* entries a P_GONE carries (more than two delays) */
#define GONE_RESEND_MS 100
#define GONE_REPEAT_MS 3000         /* P_GONE goes on this long after the step is agreed (for a PC that lost one) */
#define HASH_PARTS    NETCHECK_PARTS    /* the checksum in parts: fighters 1-4, the AI generators, the rest */
#define STALL_LIMIT_MS 10000        /* mid-fight: a player has gone */
#define START_LIMIT_MS 90000        /* the first steps: another PC may still be loading the venue */
#define DECIDED_LIMIT_MS 1000       /* after the KO: a PC that went on ahead is not a lost player */
#define DESYNC_WAIT_MS 3000         /* out of sync: the other PC's own fight may have ended (it sends no more) */
#define LOBBY_DELAY   3             /* hub matches: until the delay is agreed (P_RTT) */
#define DELAY_MIN     2
#define DELAY_MAX     10
#define RTT_WAIT_MS   5000          /* at the sync point: how long to wait for every player's ping */
#define RETRY_MS      400           /* lobby requests are repeated until the server answers */
#define RETRIES       8
#define RB_AHEAD      8             /* rollback: steps a PC runs on predicted entries before it waits */
#define RB_LESS       4             /* hub matches where every PC rolls back: the delay is this much shorter */
#define MULTI_MARGIN  1             /* lockstep matches of three or four players: this much longer (build 46) */
/* The per-match fallback to lockstep (build 52, rollback everywhere). At the sync point, from the pings
 * every PC has alike: a path between two players over this many ms (the delay's own reading of the pings)
 * is beyond what rollback covers. Its delay is DELAY_MAX either way, and DELAY_MAX + RB_AHEAD steps are
 * 300 ms: past that every update would run RB_AHEAD steps again and still wait for the other's entries.
 * Build 54: the relay sets the limit (CAPS_RB_PING, its rollback-max-ping switch), at most this; without
 * one (an older relay, or no switch) RB_PATH_DEFAULT_MS. On the ranked launch night (build 53) matches
 * at 100-200 ms rolled back with this 300 and desynced or crashed; the two-copy rollback runs were
 * clean up to 110+10 ms of test lag (rollback-plan-2026-11.md, eleventh round), so 120 is the default.
 * Every PC sends its limit in P_RTT (bytes 15-16) and the match uses the lowest (rb_path_limit), so
 * the PCs decide alike even when their relay answers differ; with a player on an older build (no bytes
 * 15-16) it stays RB_PATH_MAX_MS, as that PC decides by itself. */
#define RB_PATH_MAX_MS 300
#define RB_PATH_DEFAULT_MS 120
/* During a fight (rb_budget_tick): when the rollback work of this PC (the saves of normal updates, the
 * loads and the steps run again) takes this share of the wall time in RB_BUDGET_WINDOWS windows of
 * RB_BUDGET_WINDOW_MS in a row, this PC cannot keep up: it stops predicting and plays the rest of the
 * room's match (rematches included) on the real entries. RECOMP_ROLLBACK_BUDGET=<percent> (tests). */
#define RB_BUDGET_PERCENT  50
#define RB_BUDGET_WINDOW_MS 5000
#define RB_BUDGET_WINDOWS   2
/* Build 55: the same fallback when a fight rolls back too often, whatever it costs: RB_BUDGET_WINDOWS windows
 * in a row in which the steps run again per normal update reach this (RECOMP_ROLLBACK_HEAVY=<x> for tests,
 * 0: off). Every load is a chance to put memory back only in part, and on players' PCs the re-runs were far
 * above the test runs' level: F9 ba0793 (build 54, 101-117 ms) ran 1.3-1.8 steps again per step over whole
 * matches (8028 in 6102 steps, 8961 in 5299, 10297 in 5834), e7d57d 1.6 (11501 in 7106), with 4 to 9 steps
 * deep; the CPU budget never saw it (3 ms a rollback, under 10% of the time). Whole matches that high mean
 * windows well over 2. The local two-copy runs at 100+10 ms of test lag (the 120 ms limit's edge) reach
 * single windows of 1.5-1.7 and never two in a row (rollback-plan-2026-11.md, thirteenth round), so 2.0 in
 * two windows in a row (the PC plays every step three times for 10 s) is a connection whose entries come
 * late all the time, which the delay, not rollback, has to cover. */
/* Off (0) since build 59: the fallback keeps the delay rollback chose (2-3 steps), far too little for lockstep
 * at this ping: the rest of the fight ran at 20-27 fps (owner's ranked game, 2026-11-05). Until a fallback can
 * raise the delay on every PC, rewinds are the lesser evil. */
#define RB_HEAVY_RERUN      0.0

static CRITICAL_SECTION g_cs;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static struct {
    volatile LONG state;            /* enum NetplayState */
    volatile LONG stop;
    HANDLE thread;
    SOCKET sock;
    struct sockaddr_storage server;
    int server_len;
    char server_text[128];
    int creating;                   /* code rooms: 1 host, 0 guest */
    int lobby;                      /* 1: the hub */
    char room[7];
    char name[25], peer_name[25];
    uint8_t build[8];
    uint32_t content;               /* build 94: the content print in build[], sent in HELLO (one reading of the packs) */
    uint8_t token[8];
    int have_token;
    int slot;                       /* this client's slot in its room */
    char status[192];
    /* session */
    uint32_t session;
    int delay;
    int acked;
    int players, pos;               /* players in the match, this PC's position */
    int fighters;                   /* in the fight, with the CPU ones */
    int pos_of_slot[ROOMSLOTS];     /* room slot -> position, -1 none */
    /* King of the Hill */
    int relay_caps;                 /* the relay's CAPS answer, -1 not yet */
    int relay_quickcap;             /* build 109: that answer has CAPS_QUICKCAP (bit 31, left out of relay_caps) */
    int relay_ext;                  /* build 110: the extension word of that answer (EXT_RESUME), 0 none */
    int caps_tries;
    ULONGLONG caps_sent;
    int pc_tries, pc_done;          /* one session per PC (T_PC): sent, and answered or given up */
    int online_twice;               /* the relay refused this session: this PC is already online there (ERROR 11) */
    ULONGLONG pc_sent;
    /* room chat (T_IDENT, T_CHAT): the room's last lines, the account check and the lines being sent */
    NetChatLine chat[NETPLAY_CHAT_LINES];
    int chat_n;
    unsigned chat_seq;
    char chat_room[7];              /* the room the lines are from */
    unsigned slot_acct[ROOMSLOTS];  /* the account behind a room slot, from its chat lines (voice mutes, voice_mute.h) */
    char slot_acct_name[ROOMSLOTS][33];
    int chat_ident;                 /* -1 not asked, -2 fetching a ticket, -3 IDENT being sent, else IDENT_* */
    int chat_mute_min;
    uint8_t chat_ticket[TICKET_LEN];
    int chat_ident_tries;
    ULONGLONG chat_ident_sent;
    char chat_out[CHAT_QUEUE][201];
    int chat_out_n;
    uint16_t chat_id;               /* the id of chat_out[0] */
    int chat_tries;
    ULONGLONG chat_sent;
    unsigned chat_gen;              /* a new session: an IDENT ticket fetched for the last one is dropped */
    int chat_unsigned;              /* the IDENT went without a ticket (not signed in then): again once signed in */
    /* created fighters (created_fighter.c): every room member's record as the relay sent it, this
     * client's own upload, and the records the last START named */
    uint8_t cp_rec[ROOMSLOTS][CP_REC_LEN];
    int cp_have[ROOMSLOTS];
    uint8_t cp_mine[CP_REC_LEN];
    int cp_mine_state;              /* 0 not read, 1 have one, -1 none */
    uint32_t cp_acked;              /* CRC the relay keeps for us, 0 none */
    uint8_t cp_prev[CP_REC_LEN];    /* the record the relay kept before the player picked another */
    uint32_t cp_prev_crc;           /* its CRC, 0 none: a START may still name it */
    ULONGLONG cp_sent;
    int cp_tries;
    uint32_t cp_start_crc[ROOMSLOTS];   /* by room slot: the record START named, 0 none */
    volatile LONG cp_waiting;       /* START waits for records (cp_wait_m) */
    volatile LONG cp_refused;       /* the relay refused a RECGET of that wait (ERROR 9: not in a room) */
    ULONGLONG cp_wait_since, cp_get_sent;
    AutoMatch cp_wait_m;
    int koth_match;                 /* this START is a King of the Hill fight (or an FFA rotation one) */
    int rot_match;                  /* this START is an FFA rotation fight: up to four, the winner stays */
    int rts_match;                  /* this START is a Run the Streets fight (NETPLAY_MODE_RTS room) */
    int rts_rules;                  /* build 87: its round rules, START's rounds byte (never the game's own rules) */
    int tower_match;                /* this START is a Team Tower Online floor (its tower trailer; towers.c plays it) */
    int it_enforce;                 /* stage 2: this START's IT_TRAILER said the match is enforced (illegal_tech.c) */
    int it_res_on;                  /* the RESULT to repeat is a void by illegal tech: IT_RESULT and it_res_slots */
    uint8_t it_res_slots;           /* ... the offenders' room slots, bit per slot */
    int it_told;                    /* the players were told of this match's void */
    int tower_res_on;               /* the RESULT to repeat carries the tower trailer: */
    uint32_t tower_res_steps;       /* ... the step the floor was decided at */
    uint8_t tower_res_health[2];    /* ... the team's and the CPUs' health % (255 unknown) */
    char tower_hello[8];            /* the tower room this PC said hello in (TCHOICE 0) */
    /* 8-way (NETPLAY_IS_8WAY): the players' positions are the START's order as in every mode; which fighter each plays is
     * the START's seats (eight_layout). Everywhere else position and fighter slot are the same number. */
    int eight;                      /* this START's fight has 5..8 fighters */
    int slot_of[MAXP];              /* a position's fighter slot */
    int pos_in[MAXP];               /* a fighter slot's position, -1 the computer */
    int side_of[MAXP];              /* a fighter slot's side in a team fight, else -1 */
    uint8_t port_poll[ENTRY];       /* a player of slots 4..7: this update's poll, from the port its pad is on */
    int rot_out[MAXP];              /* FFA rotation: when each position was put out (1, 2, ...), 0 still in */
    int rot_outs;
    uint8_t koth_order[MAXP];       /* FFA rotation: the RESULT's finishing order (room slots, best first) */
    int koth_order_n;
    int koth_fights;                /* HILL `fights` when it started: a change means it is over */
    int koth_winner;                /* the RESULT to repeat: the winner's slot, WINNER_DRAW; -1 none */
    int koth_tries;
    ULONGLONG koth_sent;
    int koth_fought, koth_done;     /* the fight was seen fighting; its RESULT was made */
    int koth_ready_for;             /* HILL `fights` + 1 of the call this PC readied for by itself */
    int koth_own_fighter;           /* the fighter of this PC's last own hill fight (-1 none): a watch may follow it */
    /* build 73 (an FFA rotation player could not leave or change fighter between fights): the call that came on
     * this PC's results readies it by itself at koth_auto_at (0: none), not at once, so the room screen can come
     * first; that call's HILL `fights` and the end of its ready time */
    ULONGLONG koth_auto_at, koth_call_end;
    int koth_auto_fights;
    int koth_pick;                  /* the fighter this PC picked in a hill room (-1 none) until the room has it */
    ULONGLONG koth_pick_sent;
    int koth_pick_tries;
    /* START on this PC's own hill results: to the room screen (hill_room_req, since hill_room_at), or, with its
     * next fight set already, the room screen after that one (hill_room_next); held: leave the room. While
     * watching, START (the watched fight's seed in hill_start_seed) held as long leaves the room too. */
    int hill_room_req, hill_room_next, hill_start_long, hill_start_was;
    ULONGLONG hill_room_at, hill_start_since;
    uint32_t hill_start_seed;
    volatile LONG start_deferred;   /* a START taken while the last fight's results still show */
    AutoMatch deferred_m;
    int koth_results;               /* this game still shows the results of a hill fight it fought (until the menu) */
    volatile LONG on_results;       /* this game is on its match's summary and results (each player's own) */
    int koth_quit;                  /* Rematch on those results already took this PC back to the hill (or the set's room) */
    ULONGLONG set_menu;             /* a ranked set's game: on the results' Rematch menu since (0: not there) */
    ULONGLONG set_leave;            /* a ranked set's game: left those results for the room at (0: not on the way) */
    int test_leave_due;             /* tests (RECOMP_TEST_RANKED_LEAVE): leave the room at the next update */
    int decided_alone;              /* this match was decided in lockstep, then the other PC went on ahead */
    ULONGLONG deferred_toast;       /* the last "... is waiting for you" notice */
    ULONGLONG hill_decided_at;      /* King of the Hill, FFA rotation: this PC's last fight was decided at (0: none) */
    ULONGLONG hill_force_at;        /* ... the last step forced off its results (0: none yet) */
    int hill_summary, hill_menu;    /* ... its summary came; its Rematch menu came (1), No was chosen there (2) */
    int peer_results[MAXP];         /* each position said (P_RTT) it was still on the last fight's results */
    int peer_on_results[MAXP];      /* ... and says so in its latest P_RTT */
    /* controllers */
    XBOX_GAMEPAD remote_pad[MAXP];
    uint32_t remote_seq[MAXP], local_seq;
    DWORD remote_packet[MAXP];
    XBOX_GAMEPAD last_sent;
    ULONGLONG last_pad_sent;
    /* link */
    ULONGLONG last_rx, last_ping, hello_sent, started;
    uint32_t ping_nonce;
    int rtt_ms;
    int rtt_recent[5], rtt_next;    /* the last pings, for a jitter margin */
    int rtt_hist[NETDELAY_USUAL_N], rtt_hist_next;  /* build 122: more of them (-1: none), for this PC's usual ping */
    /* lockstep (step numbers count from 1 at each match start) */
    volatile LONG lockstep;         /* connected and not abandoned */
    uint32_t match, match_count, step;
    uint8_t latest_local[ENTRY];
    uint32_t local_last;            /* build 76: the last step this PC's own entry is committed for (0: none yet) */
    uint8_t in[MAXP][RING][ENTRY];
    uint32_t in_tag[MAXP][RING];    /* step + 1 (0 = empty) */
    uint32_t in_match[MAXP][RING];
    HANDLE arrived;
    /* this PC's checksums and the others', the last 16 each (netplay_check.h; builds before 23 send
     * no parts, builds before 34 no fields) */
    NetCheck local_hash[16], remote_hash[REMOTE_HASHES];
    int desync;
    uint32_t desync_step;
    struct { uint32_t which, count; } seeds[32];
    /* the hub */
    NetRoom roomv;
    NetRoomInfo rooms[32];
    NetPlayer who[40];              /* the last PLAYERS */
    int who_count, who_online, who_rooms;
    int queue_state, queue_waited, queue_searching;     /* the ranked queue (NETQUEUE_*) */
    char queue_text[160];
    NetQueueExt queue_ext;          /* the long QUEUE's part (counts, the found set, a move) */
    int queue_accepted;             /* the answer to the found set shown: 1, 0, -1 none */
    char queue_match[7];            /* the found set it answers */
    int rk_fighter, rk_primary;     /* the search, for the MOVE's second RANKED */
    unsigned rk_modes;
    char rk_code[7];                /* a MOVE's reservation code ("" none) */
    NetRankInfo rank;               /* the last RANKINFO, of the room rank_room */
    char rank_opp_name[25], rank_opp_room[7];   /* the set's opponent while it was in that room */
    char rank_room[7];
    NetDraft draft;                 /* the last DRAFT, of the room draft_room (netplay_draft_rules.h) */
    char draft_room[7];
    int set_match, set_game;        /* this START is a ranked set's game (its RESULT goes out); RANKINFO's game then */
    int room_count;
    unsigned rooms_version;
    int slot_rtt[ROOMSLOTS];        /* each room member's reported ping (P_PINGINFO), -1 none */
    int slot_rb[ROOMSLOTS];         /* ... and its rollback byte (build 46), -1 none */
    ULONGLONG last_pinginfo;
    uint8_t pend[300];              /* the request waiting for an answer */
    int pend_len, pend_tries;
    ULONGLONG pend_sent;
    int match_live;                 /* START received, OVER not yet sent */
    int match_seen;                 /* the game has started that match */
    int over_pending;
    int start_this_play;            /* a START arrived since the room entered phase 2 */
    int peer_rtt[MAXP];             /* each position's ping as it reported it for this START, -1 not yet */
    int delay_fixed;                /* the match's delay is agreed */
    ULONGLONG last_rtt_sent;
    ULONGLONG last_recover;
    ULONGLONG start_tick;           /* when this PC took the room's START: load times are measured from it */
    int load_done, load_hinted;     /* this START's match is loaded; the long-load notice was shown */
    uint32_t start_seed;
    int start_cpu;                  /* START's CPU level (NETPLAY_CPU_*, build 67): the CPU fighters' difficulty */
    int start_slots[MAXP];
    /* the room match for its result report (account.c): set at START, sent once */
    AutoMatch report_m;
    char report_names[MAXP][25];
    char report_key[32];
    int report_ring;                /* F0: the ring type (RING_*) of the room START came in, RING_NONE: not a ring */
    int reported, fighting_seen, last_late;
    uint32_t eight_left;                /* 8-way: who left this fight so far (positions); its result names them */
    int streak_counted;             /* build 98: this match's decision went into the room streaks (hud_stats.c) */
    int start_reported;             /* this match's "start" went to the account service */
    int seed_bypass;                /* crowd_reset seeds a generator with its own words */
    uint32_t rematch_want[MAXP];    /* the match number each player chose Rematch after, REMATCH_NO: went back */
    volatile LONG rematch_held;     /* this PC chose Rematch and waits for the others (its call was held) */
    volatile LONG rematch_go;       /* ... and they all have now: the game thread starts the rematch */
    /* Build 81: a choice lost on the way left the other PC on its results, waiting for this one, while this
     * one waited at the rematch's first step (rematch_wait_tick). rematch_acks: that player's choices say it
     * answers a resent one (REMATCH_F_ACKS); rematch_ack: the match number it said runs there (its answer,
     * REMATCH_F_RUNNING); rematch_resent / rematch_answered: when this PC last sent either. */
    int rematch_acks[MAXP];
    uint32_t rematch_ack[MAXP];
    ULONGLONG rematch_resent, rematch_answered[MAXP];
    /* players gone mid-fight while two or more stay (P_GONE): the others go on in lockstep, the gone
     * player's port at rest from an agreed step on; cleared at every START */
    uint32_t gone_mask;             /* positions gone */
    uint32_t gone_from[MAXP];       /* the first step its port rests on every PC (0: not agreed yet) */
    uint32_t gone_have[MAXP];       /* this PC's last step of its entries when it went (P_GONE) */
    uint32_t gone_peer[MAXP][MAXP]; /* ... and each other player's, from their P_GONE */
    uint32_t gone_heard[MAXP];      /* the positions whose P_GONE about it arrived */
    uint32_t gone_fill_match[MAXP], gone_fill_next[MAXP];   /* its rest entries are in the ring up to here */
    ULONGLONG gone_sent, gone_until;    /* the last P_GONE; sent until (0: a step not agreed yet) */
    /* rollback (rollback.h): a fighting step runs on a prediction of each entry that has not
     * arrived (that player's last one); when the real one differs, the game goes back to the
     * save state taken before that step and runs the steps again. */
    uint8_t used[MAXP][RING][ENTRY];    /* each other player's entry as its step ran */
    uint32_t used_tag[MAXP][RING];      /* step + 1 */
    uint8_t used_pred[MAXP][RING];      /* 1: a prediction */
    uint8_t used_mixed[MAXP][RING];     /* 1: the step read two different predictions (netplay_on_pad_read) */
    uint8_t used_exact[MAXP][RING];     /* 1: the step read the stick's exact angle (netplay_on_stick_angle) */
    uint32_t read_step[MAXP];           /* the step of the fighter's last pad read: its raw sticks are that entry's */
    uint8_t step_runs[RING];            /* tests (RECOMP_NETPLAY_FINALLOG): times the step started, its pad reads */
    uint8_t step_reads[RING];
    uint32_t step_upd[RING];            /* tests (FINALLOG): the update counter as the step started */
    uint32_t final_step;                /* every step up to this one ran on the real entries */
    uint32_t updates;                   /* game updates since the match's reference copy */
    uint32_t hash_at[RING], hash_tag[RING], hash_sent;
    uint32_t hash_parts[RING][HASH_PARTS];
    uint32_t hash_fields[RING][NETCHECK_SLOTS][NETCHECK_FIELDS];    /* the raw words the hash covers */
    uint32_t hash_gens[RING][NETCHECK_GENS], hash_crowd[RING];      /* steps a checksum goes out for */
    uint32_t hash_weapons[RING];        /* tests (FINALLOG): the weapon table and the manager's slots as the step starts */
    uint32_t hash_split[RING][3];       /* the shared generator, the time scale word, the match generator */
    int rb_on, rb_ref_due, resim, predicting;
    int rb_fought;                      /* the phase word said "fighting" in this match */
    uint32_t rb_decided_step;           /* the step at which this PC saw the match decided (0: not yet) */
    int peer_rb[MAXP];                  /* each position rolls back (its P_RTT says so) */
    int peer_rb_cp[MAXP];               /* ... also when a created fighter plays (P_RTT byte 14, build 45) */
    int peer_rb_must[MAXP];             /* ... the server makes it mandatory for the match's mode there (byte 14 bit 1, build 52) */
    int peer_rb_off[MAXP];              /* ... its player set Rollback: Off (byte 14 bit 2, build 110; byte 7 is 0 then) */
    /* rollback everywhere (build 52): the relay's CAPS answer carried the mode mask (CAPS_RB_MODES), and
     * the modes in which rollback is mandatory (0: none, the players' setting decides) */
    int rb_modes_known;
    unsigned rb_modes;
    int rb_max_ping;                    /* the relay's rollback ping limit (CAPS_RB_PING; 0: none set) */
    int peer_usual[MAXP];               /* each position's usual ping (P_RTT bytes 23-24, build 122; -1: older) */
    int peer_rb_max[MAXP];              /* each position's ping limit for this match (P_RTT bytes 15-16, build 54; 0: older) */
    int rb_frames;                      /* the relay's R0 for the hybrid delay (CAPS_RB_FRAMES; 0: none set) */
    int peer_rb_r0[MAXP];               /* each position's R0 for this match (P_RTT byte 17, build 78; 0: older or the
                                         * build-76 formula) */
    /* build 95 (netplay_lineup_rules.h): START's fighter byte by position (a number's template), the positions
     * whose fighter this PC has no row for (its mask, P_RTT byte 18) and each player's mask */
    int start_template[MAXP];
    unsigned lineup_mine;
    unsigned peer_lineup[MAXP];
    /* build 115, the CPU fighters of this START (fighter_modes.h): both draws by position, this PC's community print and
     * whether its ROOM says COMMUNITY, what each player said in P_RTT, and the decision (-1 open; the sync point's) */
    int cpu_stock[MAXP], cpu_com[MAXP], cpu_wanted, cpu_use;
    unsigned cpu_print, cpu_said[MAXP];
    unsigned char cpu_heard[MAXP];
    /* the per-match fallback for a PC that cannot keep up (rb_budget_tick): this PC stops predicting and
     * rolls back no more until the next START; the window's start, the ms of rollback work in it, and
     * how many windows in a row went over */
    int rb_slow_off;
    ULONGLONG rbb_start;
    double rbb_ms;
    unsigned rbb_over, rbb_updates, rbb_depth, rbb_count;
    unsigned rbb_heavy;                 /* windows in a row with RB_HEAVY_RERUN steps or more run again per update */
    double rbb_adv_sum;                 /* build 78: the frame advantage summed over the window's updates */
    unsigned rbb_adv_n;
    /* Build 55: a fallback in a fight (too slow, or too many rollbacks) keeps the rest of the START's rematch
     * chain in lockstep on every PC. chain_ask: this PC fell back, its rematch choices say so (P_REMATCH byte
     * 9); rematch_flags: each player's byte 9 with bit 7 set when its choice carried one (an older build
     * sends 9 bytes); chain_lock: the chain plays lockstep (decided alike from the choices every PC has) */
    int chain_ask, chain_lock;
    uint8_t rematch_flags[MAXP];
    int rb_match;                       /* hub: this match rolls back (every peer_rb set at the sync point) */
    struct {
        int valid;
        uint32_t step, update;          /* the step about to run, the update about to start */
        long long test_step;
        uint32_t crowd_gen[6];
        int crowd_gen_on;
        uint32_t seeds[32][2];
        uint8_t ow[OW_STATE_BYTES];     /* Big Arena's scores and respawns (openworld.c) */
        uint8_t tw[TOWERS_ONLINE_STATE_BYTES];  /* Team Tower Online: the floor's counters and AI ramp (towers.c) */
        uint8_t it[ILLEGAL_TECH_STATE_BYTES];   /* the illegal-tech detector's combos and detections (illegal_tech.c) */
    } snap[ROLLBACK_SLOTS];
    unsigned rb_count, rb_steps, rb_deepest, rb_failed;
    double rb_ms_max, rb_ms_total;
    /* the same for this match alone (rb_* above run on for the whole session), the step of its first
     * prediction (0: none yet) and whether its summary line went out */
    struct { unsigned count, steps, deepest, slow; double ms_max, ms_total; uint32_t first_pred; int on, told; unsigned num;
             /* where a rollback's time goes: the load, the saves and the created fighters' pose passes of the
              * re-runs; the pose passes of normal steps; passes that left the device holding a texture/palette */
             double ms_load, ms_save, ms_pose, ms_pose_step; unsigned poses, poses_step, pose_binds;
             double ms_saves, ms_save_max; unsigned saves;     /* build 121: the save of every normal update */
             /* build 78 (rollback-high-ping-study.md section 4): rollbacks by depth (1..9, [10] deeper), what the
              * first wrong step's prediction got wrong (held word, poll-edge word, sticks, the rest; mixed: two
              * different predictions in one step), the snap (the fighters' largest jump in X/Z between the
              * predicted state and the corrected one, world units), and the frame advantage (this PC's step
              * minus the other's, less the path in frames; window averages over RB_BUDGET_WINDOW_MS) */
             unsigned depth[11], mis_held, mis_edge, mis_stick, mis_other, mis_mixed, snaps;
             double snap_sum, snap_max, adv_sum, adv_min, adv_max; unsigned adv_n, adv_windows;
             /* build 117 (netplay_feel_rules.h): wrong guesses that could not change the step, exact angles read on
              * a guess, clock ticks given back, how far this PC was ahead by both PCs' counts */
             unsigned same, exact, given, ahead_n; double ahead_sum, ahead_min, ahead_max; } rbm;
    unsigned rb_matches;                /* rollback matches this session (rbm.num) */
    char toast[160];                /* a notice for the fight (netplay_toast), until toast_until */
    ULONGLONG toast_until;
    char notice[96];                /* the relay's maintenance NOTICE text, counted down to notice_at */
    ULONGLONG notice_at, notice_shown;
    ULONGLONG maint_until, maint_heard;    /* the same countdown for the online screens' banner (netplay_maintenance) */
    /* the versus screen (netplay_versus): shown since vs_start (0: not shown), the fight under way
     * since vs_end (0: not yet); the king's position and streak as of the START */
    ULONGLONG vs_start, vs_end;
    int vs_king, vs_streak;
    /* spectator mode (docs/research/spectator-mode.md): this START came as a WATCH, so this PC has
     * no position (pos -1) and only runs the players' entries; the delay each player announced in
     * its P_RTT (0 none yet); since when the room plays (a lost WATCH is asked for again only at
     * first); the results gone through by itself (A on player 1's port) since spec_results */
    int watching;
    int peer_delay[MAXP];
    ULONGLONG playing_since;
    ULONGLONG spec_results;
    int spec_start_down;
    /* build 47: on the watched match's Rematch menu since spec_menu (it stops there and waits for
     * the players' choice), going back to the room from it (spec_leave), the players' rematch to
     * start (spec_rematch); leaving the fight for the room (spec_quit: START, or the feed stopped) */
    ULONGLONG spec_menu;
    int spec_leave, spec_rematch, spec_quit;
    /* a WATCHLATE: the match ran already when this PC came; its START is held (spec_late_m) until the
     * players' next fight of it starts (spec_late_tick). seed_base: that fight's number less one, added to
     * every seeding's count (netplay_on_seed), as the players' fights before it counted theirs */
    int spec_late;
    AutoMatch spec_late_m;
    /* netplay_late_watch.h: this fight was under way when this PC came and it is not live yet; the updates of the
     * catching up run now; back in the room, ask for the WATCHLATE again */
    int spec_catch, catching, spec_rearm, spec_from_late;
    int viewer; uint32_t view_delay;    /* this PC is a viewer of its room (T_VIEWERS), steps behind the players */
    int view_count;                     /* how many watch the room, 0: those ROOM names */
    /* build 70, a hill room's waiting player: the watched match is a hill fight run here (hill_watch); it is
     * being left for the hill screen (hill_leave: this PC is called, the fight is over, START, the next
     * fight came), since hill_leave_at; the fight whose WATCH is not run again (START took this PC back
     * to the hill screen); the summary forced off at (hill_quit_at) */
    int hill_watch, hill_leave, hill_called;
    ULONGLONG hill_leave_at, hill_quit_at;
    const char *hill_leave_why;
    uint32_t hill_skip_seed;
    uint32_t seed_base;
    /* a player's fight that went out of sync and whose other players stopped sending: left for the
     * room the way the pause menu's Quit leaves it (desync_quit_tick, between two updates) */
    int desync_quit;
    /* crew battles (T_CREWJOIN, T_CREW): the battle to enter, and the last CREW of this PC's room */
    unsigned crew_want;
    int crew_tries;
    ULONGLONG crew_sent;
    NetCrew crew;
    char crew_room[7];
    /* tournament sets (T_TJOIN, T_TSET, T_TPICK): the match to enter (tset_wanting), the last TSET of this
     * PC's room, and the last refusal's sentence */
    unsigned tset_want;
    int tset_wanting, tset_tries;
    ULONGLONG tset_sent;
    NetTSet tset;
    char tset_room[7];
    char tset_why[65];
    unsigned tset_why_seq;
    /* the room this PC just left (LEAVE): a ROOM of it that was already on its way (the answer to the
     * match end's OVER, another member's change) must not bring it back (on_room, LEFT_ROOM_MS) */
    char left_room[7];
    ULONGLONG left_at;
} N;

/* The fighter slot a position plays, and the position in a fighter slot (8-way: -1 for the computer). */
static int fslot(int pos) { return N.eight && pos >= 0 && pos < MAXP ? N.slot_of[pos] : pos; }
static int fpos(int slot) { return !N.eight ? slot : slot >= 0 && slot < MAXP ? N.pos_in[slot] : -1; }
static int cpu_slot(int slot) { return N.eight ? fpos(slot) < 0 : slot >= N.players; }
/* A mask of positions as one of fighter slots. */
static uint32_t fslots(uint32_t positions)
{
    uint32_t m = 0;
    int i;
    if (!N.eight) return positions;
    for (i = 0; i < N.players && i < MAXP; i++) if (positions >> i & 1) m |= 1u << N.slot_of[i];
    return m;
}
/* The pad row fighter slot reads: the game's four, or the 8-way block's. */
static uint32_t pad_row(uint32_t slot) { return slot < 4u ? PAD_TABLE + slot * 0x20u : eightway_pad_row(slot); }
/* The controller port this PC's pads are on: its fighter's, or for fighter slots 4..7 (no port of their own) the first
 * of its side, which always is another player's too: each side's players have its lowest slots. */
static int local_port(void)
{
    int slot = fslot(N.pos);
    return slot < 4 ? slot : N.side_of[slot] == 1 ? 2 : 0;
}
/* The port whose presses skip the intros: the first player's that is not this PC's. */
static int intro_port(void)
{
    int p, mine = N.pos < 0 ? -1 : local_port();
    if (!N.eight) return N.pos == 0 ? 1 : 0;
    for (p = 0; p < 4; p++) if (p != mine && fpos(p) >= 0) return p;
    return mine == 0 ? 1 : 0;
}

/* This PC is in its room as a spectator (the relay's ROOM says `you` 0xFD). */
#define SPECTATOR_HERE() (N.roomv.in_room && N.roomv.you == SLOT_SPECTATOR)
/* Build 70: a hill room's waiting player watching a fight live, the game in it or on its way there or back. */
#define HILL_WATCHING() (N.lobby && N.watching && N.hill_watch && N.match_live)
/* a crew battle's room (a hill by crews): its own rules, none of the room menu below (build 73) */
#define CREW_HERE() (N.crew.battle && !memcmp(N.crew_room, N.roomv.code, 7))
/* King of the Hill or FFA rotation (not a crew battle): the room menu from the results and the watched fight */
#define HILL_MENU_ROOM() (N.lobby && N.roomv.in_room && NETPLAY_IS_HILL(N.roomv.settings.mode) && !CREW_HERE())
/* Build 76: ... with a relay that has the room screen between fights (CAPS_HILL_READYUP): no auto-ready */
#define READYUP_HERE() (HILL_MENU_ROOM() && N.relay_caps > 0 && ((unsigned)N.relay_caps & CAPS_HILL_READYUP) != 0)

/* Rollback (rollback.h) is on with RECOMP_ROLLBACK=on (off by default since build 21); off, every step waits for every entry. */
static int rollback_wanted(void) { return rollback_enabled(); }
/* Whether this match rolls back. A hub match does only when every player has it on, decided with the
 * delay at the sync point from the same P_RTT flags, so every PC reaches the same answer; in build 26
 * a PC with it on rolled back alone, with the full lockstep delay the other PC needed. Code rooms
 * (RECOMP_NETPLAY=host/join, tests only) exchange no flags: the local setting. */
static int match_rolls_back(void) { return N.lobby ? N.rb_match : rollback_wanted(); }

/* Rollback everywhere (build 52). The class of this PC's room for the relay's mode mask: a ranked set,
 * a crew battle (a King of the Hill room by crews), a hill fight, Team, a 3- or 4-way, else 1v1 (One on
 * One and the special 1v1 match types). Callers hold g_cs or run where the room does not change. */
static unsigned room_rb_class(void)
{
    const OnlineMode *m;
    int mode = N.roomv.settings.mode;
    if (!N.roomv.in_room) return 0;
    if (N.rank.valid && N.rank.has_set && !memcmp(N.rank_room, N.roomv.code, 6) && !NETPLAY_IS_HILL(mode))
        return NETPLAY_RB_RANKED;
    if (NETPLAY_IS_FFAROT(mode)) return NETPLAY_RB_KOTH;    /* one fight per START, as on the hill */
    if (NETPLAY_IS_8WAY(mode)) return NETPLAY_RB_8WAY;
    if (NETPLAY_IS_RTS(mode)) return NETPLAY_RB_FFA;
    if (NETPLAY_IS_TOWER(mode)) return NETPLAY_RB_TEAM;     /* a Team Tower Online floor: a Team match with two CPUs */
    if (NETPLAY_IS_KOTH(mode))
        return N.crew.battle && !memcmp(N.crew_room, N.roomv.code, 7) ? NETPLAY_RB_CREW : NETPLAY_RB_KOTH;
    if (mode == ONLINE_MODE_TEAM) return NETPLAY_RB_TEAM;
    m = online_mode(mode);
    return m && m->fighters >= 3 ? NETPLAY_RB_FFA : NETPLAY_RB_1V1;
}

/* The relay sends a mask that is not 0: it, not the player's setting, decides in every mode. */
static int rb_server_decides(void) { return N.rb_modes_known && N.rb_modes != 0; }
static int relay_allows_rb(void) { return N.relay_caps > 0 && (N.relay_caps & CAPS_ROLLBACK); }

/* The relay makes rollback mandatory for the mode of this PC's room. */
static int rb_mandatory_here(void)
{
    return relay_allows_rb() && rb_server_decides() && (N.rb_modes & room_rb_class()) != 0;
}

int netplay_room_rollback_mandatory(void)
{
    int on;
    EnterCriticalSection(&g_cs);
    on = N.lobby && rb_mandatory_here();
    LeaveCriticalSection(&g_cs);
    return on;
}

/* Build 110: the player's Rollback: On / Off ([online] rollback_choice, on by default; RECOMP_ROLLBACK_PREF=off or on
 * for tests). Off: this PC says "no rollback" in P_RTT (byte 7 0, as every build since 17 reads it; byte 14 bit 2 says
 * why), so every PC of the match, older builds too, plays that fight in lockstep with input delay, in every mode. */
static int rollback_choice_off(void)
{
    const char *t = getenv("RECOMP_ROLLBACK_PREF");
    if (t && *t) return !strcmp(t, "off") || !strcmp(t, "0");
    return recomp_settings_get("online", "rollback_choice", 0) == 1;
}

/* Whether this PC rolls back the room's next match, as far as it decides (P_RTT byte 7): this session
 * can (the audio arena), the relay allows it, and the relay makes it mandatory for the room's mode, or,
 * with no mask from the relay, the player opted in (the setting). In a mode the mask leaves out every
 * match plays in lockstep: that is the server's per-mode kill switch. */
static int this_pc_rolls_back(void)
{
    if (rollback_choice_off()) return 0;    /* build 110: the player's choice, whatever the server allows */
    if (!rollback_wanted() || !relay_allows_rb()) return 0;
    return rb_server_decides() ? rb_mandatory_here() : rollback_opted_in();
}
int netplay_rerunning(void) { return N.resim; }

/* Build 76: the input delay line's numbers. In an online fight (lockstep or rollback): what the match plays
 * with. In a room before the START: what agreed_delay would make of the members' reported pings and
 * rollback bytes (an estimate: the START's own pings decide). 0: nothing to say (offline, watching, a
 * room with a ping not reported yet). Reads only; no game memory. */
static int own_rb_limit(void);
static int own_rb_r0(void);
static int room_rollback_flags(void);
int netplay_delay_info(NetDelayInfo *o)
{
    int ok = 0;
    if (!o) return 0;
    memset(o, 0, sizeof(*o));
    EnterCriticalSection(&g_cs);
    if (N.lockstep && !N.watching && N.pos >= 0 && N.step > 0 && N.delay > 0) {
        int a, b;
        netdelay_top2(N.peer_rtt, N.players < MAXP ? N.players : MAXP, &a, &b);
        o->in_fight = 1;
        o->rollback = N.rb_on && !N.rb_slow_off && !N.desync;
        o->frames = N.delay;
        o->path_ms = netdelay_path_ms(a, b);
        ok = 1;
    } else if (N.lobby && N.roomv.in_room && !N.match_live && N.roomv.you != SLOT_SPECTATOR &&
               N.roomv.player_count >= 2) {
        int pings[NETPLAY_ROOM_SLOTS], n = 0, i, rb = 1, a, b, known = 1;
        for (i = 0; i < N.roomv.player_count && i < NETPLAY_ROOM_SLOTS; i++) {
            int slot = N.roomv.players[i].slot, flags, ping;
            if (slot < 0 || slot >= ROOMSLOTS) continue;
            ping = slot == N.roomv.you ? N.rtt_ms : N.slot_rtt[slot];
            flags = slot == N.roomv.you ? room_rollback_flags() : N.slot_rb[slot];
            if (ping < 0) known = 0;
            if (flags < 0 || !(flags & 1)) rb = 0;
            pings[n++] = ping;
        }
        if (known && n >= 2) {
            netdelay_top2(pings, n, &a, &b);
            o->path_ms = netdelay_path_ms(a, b);
            if (o->path_ms > own_rb_limit()) rb = 0;
            if (NETPLAY_IS_HILL(N.roomv.settings.mode) && !rb_mandatory_here()) rb = 0;   /* as every_player_rolls_back */
            o->rollback = rb;
            o->frames = netdelay_steps_r0(a, b, rb, !rb && n >= 3 ? MULTI_MARGIN : 0, rb ? own_rb_r0() : 0);
            o->estimate = 1;
            ok = 1;
        }
    }
    LeaveCriticalSection(&g_cs);
    return ok;
}
int netplay_local_slot(void) { return N.lockstep && !N.watching ? fslot(N.pos) : -1; }
int netplay_8way_fight(void) { return N.lobby && N.match_live && N.eight; }
int netplay_rts_match(void) { return N.rts_match; }
int netplay_rts_rules(void) { return N.rts_rules; }
int netplay_rts_room(void) { return N.roomv.in_room && NETPLAY_IS_RTS(N.roomv.settings.mode); }
/* Run the Streets' social layer (rts_social.c): the fighter (START position) of a room slot in the running match, for
 * the chat bubbles and proximity voice; -1 none (a spectator, not in this match, no match). Read only, any thread. */
int netplay_fighter_of_room_slot(int slot)
{
    int pos;
    if (slot < 0 || slot >= ROOMSLOTS || !N.lobby || !N.match_live) return -1;
    pos = N.pos_of_slot[slot];
    return pos >= 0 && pos < MAXP && pos < N.players ? fslot(pos) : -1;
}
int netplay_relay_rts(void) { return N.relay_caps > 0 && (N.relay_caps & NETPLAY_CAP_RTS) != 0; }
/* Stage 2 (illegal_tech.c, at the match's set-up): this online match's START said it is enforced. */
int netplay_illegal_tech_enforced(void) { return N.lobby && N.match_live && N.it_enforce; }
int netplay_relay_rts_points(void)
{
    return netplay_relay_rts() && ((uint32_t)N.relay_caps & CAPS_RTS_POINTS) != 0;
}

static BOOL CALLBACK init_once(PINIT_ONCE o, PVOID p, PVOID *c)
{
    WSADATA wsa;
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_cs);
    WSAStartup(MAKEWORD(2, 2), &wsa);
    N.sock = INVALID_SOCKET;
    N.arrived = CreateEventW(NULL, FALSE, FALSE, NULL);
    N.who_online = -1;              /* no PLAYERS yet */
    N.queue_state = NETQUEUE_NONE;
    N.queue_accepted = -1;
    N.relay_caps = -1;
    N.chat_ident = -1;
    N.koth_winner = -1;
    N.koth_pick = -1;
    return TRUE;
}

/* What a player is shown for the relay: its region ("the US East server"), never our host and port;
 * a custom address stays as typed. The real address stays in N.server_text, logs and reports. */
static const char *server_shown(const char *address, char *buf, size_t size, int *ours)
{
    int k = netservers_display(address, buf, (int)size);
    if (ours) *ours = k;
    return buf;
}

static void set_status(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    EnterCriticalSection(&g_cs);
    vsnprintf(N.status, sizeof(N.status), format, args);
    LeaveCriticalSection(&g_cs);
    va_end(args);
    fprintf(stderr, "[NETPLAY] %s\n", N.status);
    fflush(stderr);
}

/* A short notice the overlay shows over the fight: a wait, a desync, a player gone. */
static void toast(unsigned ms, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    EnterCriticalSection(&g_cs);
    vsnprintf(N.toast, sizeof(N.toast), format, args);
    N.toast_until = GetTickCount64() + ms;
    LeaveCriticalSection(&g_cs);
    va_end(args);
    fprintf(stderr, "[NETPLAY] notice: %s\n", N.toast);
}

static const char *player_name(int pos);
static int room_rollback_flags(void);
static void put32(uint8_t *p, uint32_t v);
static void chat_reset(void);
static void chat_on_ident(int status, int minutes);
static void chat_on_line(const uint8_t *p, int n);
static void chat_tick(ULONGLONG now);
static void rematch_declined(void);
static void send_data(const uint8_t *payload, int len);

/* Off before the results are left, not once back in the menus (build 54): with rollback still on (the
 * per-update check never passed, the other PC's last entries never came) the frees stay held and the
 * sound engine's memory stays in its arena through the load Game.Quit() starts, and that load froze
 * the game for good: launch night's No after a set's game, and set W34VFS's automatic leave, F9 dead on
 * both PCs. RECOMP_TEST_ROLLBACK_STAYS_ON=2 skips this (the freeze, for tests). */
static void rollback_off_leaving(const char *why)
{
    const char *e;
    if (!N.rb_on || N.resim) return;
    e = getenv("RECOMP_TEST_ROLLBACK_STAYS_ON");
    if (e && atoi(e) == 2) return;
    fprintf(stderr, "[ROLLBACK] off: %s with rollback still on (step %u, final %u)\n", why, N.step, N.final_step);
    N.rb_on = N.predicting = 0;
    rollback_reset();
}

/* The results screen's Rematch (Game.Rematch()) starts the next match on this PC alone: with one
 * player choosing Rematch and the other No, one game loaded a fight the other never joined and stood
 * on "FIGHT!" for 90 seconds (five F9 reports, 2026-10-23/24). Online it goes through only once every
 * player has chosen it after the same match; until then the call is held, the others are told, and
 * whoever chose first chooses again once they accept. Returns 1 when the call is to be held. */
/* A fight whose end ran on this PC alone ("the match is decided and player N went on ahead", a wait
 * of over DECIDED_LIMIT_MS after the KO) left lockstep off, so the rematch every player chose then
 * started as a local fight on each PC: netplay_on_match_start skipped it, no steps or checksums went
 * out, and each PC fought its own copy (build 48 candidate tests cc-v26 and spec-rematch, with both
 * PCs waiting on each other for over a second at step 990). The rematch is a match of the room, so it
 * runs in lockstep again, as a spectator's watched rematch already does (spec_tick). */
/* At a rematch's start, once every player's choice is in (build 55): a PC that fell back to lockstep in a
 * fight of this START (rb_budget_tick: too slow, or too many rollbacks) said so with its choice, and the
 * rematch, like every later one of the START, plays lockstep on every PC. Each PC decides from the same
 * choices (all of them arrived, or the rematch would not start), so they agree; the delay stays the
 * START's (the spectators' too), as in the in-fight fallback. A player whose choice carried no flags (an
 * older build) keeps the old rule: only the PC that fell back stops rolling back. Before, the next
 * rematch rolled back again on the same PCs and the same ping (F9 ba0793 and e7d57d, build 54: five and
 * eight rematches in a row at 101-117 ms, thousands of rollbacks each). */
static void chain_decide(void)
{
    int i, ask = N.chain_ask, older = 0, who = -1;
    if (N.chain_lock || !N.rb_match) return;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (i == N.pos) continue;
        if (!(N.rematch_flags[i] & 0x80u)) older = 1;
        if (N.rematch_flags[i] & 1u) { ask = 1; if (who < 0) who = i; }
    }
    LeaveCriticalSection(&g_cs);
    if (!ask) return;
    if (older) {
        fprintf(stderr, "[NETPLAY] rematch: a fallback asked for lockstep, but a player's build is older: only the PC "
                "that fell back stays in lockstep\n");
        return;
    }
    N.chain_lock = 1;
    N.rb_match = 0;
    fprintf(stderr, "[NETPLAY] rematch: %s fell back to lockstep in this START: this rematch and the next ones play "
            "in lockstep (delay %d)\n", who < 0 ? "this PC" : "a player", N.delay);
    toast(9000, "Rematches from here run without rollback: %s.",
          who < 0 ? "this PC fell back to lockstep" : "a player's PC fell back to lockstep");
}

static void rematch_rearm(void)
{
    if (!N.lobby || !N.match_live || N.watching || N.lockstep) return;
    if (N.state != NETPLAY_CONNECTED) return;
    fprintf(stderr, "[NETPLAY] rematch: the last fight ended on this PC alone; the rematch runs in lockstep again\n");
    InterlockedExchange(&N.lockstep, 1);
}

/* This PC's Rematch choice after match `after` (P_REMATCH), with byte 9's flags. */
static void rematch_send(uint32_t after, uint8_t flags)
{
    uint8_t p[10];
    /* RECOMP_TEST_REMATCH_DROP=<n> (tests): this PC's first n choices (not resent) get lost; 100 or more: every
     * choice, resent ones and answers too (a PC whose choices never arrive) */
    static int drop = -1;
    if (drop < 0) drop = getenv("RECOMP_TEST_REMATCH_DROP") ? atoi(getenv("RECOMP_TEST_REMATCH_DROP")) : 0;
    if (drop >= 100) {
        static int told;
        if (!told++) fprintf(stderr, "[NETPLAY] tests: none of this PC's Rematch choices are sent (RECOMP_TEST_REMATCH_DROP)\n");
        return;
    }
    if (!flags && drop > 0) {
        drop--;
        fprintf(stderr, "[NETPLAY] tests: this PC's Rematch choice after match %u is not sent (RECOMP_TEST_REMATCH_DROP)\n", after);
        return;
    }
    p[0] = P_REMATCH;
    put32(p + 1, N.start_seed);
    put32(p + 5, after);
    p[9] = (uint8_t)((N.chain_ask ? 1u : 0u) | REMATCH_F_ACKS | flags);
    send_data(p, 10);
}

int netplay_rematch_request(void)
{
    int i, all = 1, gone = -1;
    uint32_t after;
    if (!N.lobby) return 0;
    if (N.watching && N.spec_rematch) {     /* spectator mode: the players' rematch, which this PC watches */
        N.spec_rematch = 0;
        return 0;
    }
    /* King of the Hill: one fight per START, the winner stays on and the hill calls the next pair.
     * Holding Rematch with a notice kept kings on the results pressing it again and again while the
     * next challenger waited, loaded (13, 14 and 61 s in build 33's reports): Rematch now does what
     * No does there, on this game thread inside the front end's call, as the results screen's own
     * No path runs it (MemCard.QuerySave(battle/rewardun.swf), then Game.Quit()). Also after a
     * deferred next fight was called off (match_live is 0 then, koth_results still 1). */
    /* Build 54: a ranked set's game too. Its set plays one game per START (the relay counts the START's
     * RESULT, the loser picks the next venue in the room), so a rematch from the results screen played
     * games the relay never counted while the account service did (launch night: a set shown 2-0 on
     * the relay was 2-1 the other way on the service, and "Rematch?" asked mid-set). Rematch goes back
     * to the room as No does; netplay_rematch_tick chooses it by itself after SET_MENU_MS. */
    if (N.koth_results || (N.match_live && (N.koth_match || N.set_match)) || N.watching) {
        unsigned saved;
        const char *who = N.set_match && !N.koth_match ? "ranked set" : "King of the Hill";
        if (N.koth_quit) return 1;      /* already on the way back */
        N.koth_quit = 1;
        N.set_menu = 0;
        fprintf(stderr, "[NETPLAY] %s: Rematch on the results goes back to the %s (as No)\n", who,
                N.set_match && !N.koth_match ? "room for the set's next game" : "hill");
        if (N.set_match && !N.koth_match) {
            rematch_declined();     /* the other PC hears it at once */
            N.set_leave = GetTickCount64();
        }
        rollback_off_leaving("Rematch on the results leaves them");
        saved = defjam_fe_call("MemCard.QuerySave( battle/rewardun.swf )");
        fprintf(stderr, "[NETPLAY] %s: MemCard.QuerySave -> %08X; Game.Quit()\n", who, saved);
        defjam_fe_call("Game.Quit()");
        return 1;
    }
    if (!N.match_live || !N.start_seed) return 0;
    EnterCriticalSection(&g_cs);
    after = N.match_count;
    N.rematch_want[N.pos] = after;
    InterlockedExchange(&N.rematch_go, 0);
    for (i = 0; i < N.players; i++) {
        if (i == N.pos) continue;
        if (N.rematch_want[i] == REMATCH_NO) gone = i;
        if (N.rematch_want[i] != after) all = 0;
    }
    LeaveCriticalSection(&g_cs);
    rematch_send(after, 0);     /* byte 9 bit 0 (build 55): this PC fell back in a fight of this START (chain_decide) */
    if (gone >= 0) {
        toast(8000, "%s went back to the room: choose No to join them.", player_name(gone));
        return 1;
    }
    if (all) {
        InterlockedExchange(&N.rematch_held, 0);
        fprintf(stderr, "[NETPLAY] rematch: every player chose it\n");
        chain_decide();
        rematch_rearm();
        return 0;
    }
    /* Held. Before build 45 the player had to choose Rematch once more after the others accepted,
     * while the last one to choose started at once: a first chooser who then chose No (or never
     * pressed again) left the other in a fight alone, frozen until START_LIMIT_MS gave up on it (F9
     * report 40f4d1, 2026-11-02). Now this PC starts by itself once every player has chosen it
     * (netplay_rematch_tick). */
    InterlockedExchange(&N.rematch_held, (LONG)(after + 1u));
    for (i = 0; i < N.players; i++)
        if (i != N.pos && N.rematch_want[i] != after) break;
    fprintf(stderr, "[NETPLAY] rematch: waiting for player %d to choose it\n", i + 1);
    toast(8000, "Waiting for %s to choose Rematch...", player_name(i));
    return 1;
}

/* The results' No: the tip screen that leads back to the room comes up (Game.GetHeroFighterNumber,
 * then Game.GetTips and Game.Quit). Said at once, not when the room is reached a few seconds and a
 * press later: a player who chose Rematch first hears it before it starts, and one whose rematch
 * already started stops waiting for this PC (the fight's wait below). */
static volatile LONG g_cp_dirty;     /* a profile was saved: the created fighter may have changed (cp_tick_refresh) */

void netplay_results_funccall(const char *text)
{
    if (!strcmp(text, "Game.Quit()")) rollback_off_leaving("Game.Quit()");
    if (!strncmp(text, "MemCard.Save(", 13) && strncmp(text, "MemCard.Save( battle/rewardun", 29)) InterlockedExchange(&g_cp_dirty, 1);
    /* where a hill fight's results are (hill_results_tick); also while a WATCH waits for the menus (a deferred
     * watch: the results are still this PC's own; build 71, the lingering copy of 20261110-061821-online never
     * had its summary noted, so its next fight's START never took it off them and the king gave up) */
    if (N.koth_results && N.lobby && (!N.watching || N.start_deferred)) {
        if (!strncmp(text, "Game.GetMatchSummary(", 21)) N.hill_summary = 1;
        else if (!strncmp(text, "MemCard.Save( battle/rewardun", 29)) N.hill_menu = 1;
        else if (!strncmp(text, "Game.GetHeroFighterNumber(", 26)) N.hill_menu = 2;
    }
    if (!strncmp(text, "Game.GetMatchSummary(", 21) && N.lobby && N.match_live && !N.watching && !N.on_results) {
        InterlockedExchange(&N.on_results, 1);
        fprintf(stderr, "[NETPLAY] the match's summary: the other players' controllers stay off this PC's menus\n");
    }
    if (N.set_match && !N.koth_match && N.lobby && N.match_live && !N.watching && !N.set_menu && !N.koth_quit &&
        !strncmp(text, "MemCard.Save( battle/rewardun", 29)) {
        /* a ranked set's game: the Rematch menu comes next; either choice, or none, goes back to the room */
        N.set_menu = GetTickCount64();
        fprintf(stderr, "[NETPLAY] ranked set: on the results' Rematch menu; back to the room for the next game\n");
        if (N.tower_match) toast(SET_MENU_MS, "Team Tower: the next floor starts from the room.");
        else
            toast(SET_MENU_MS, "%s set: the next game starts from the room.",
                  N.tset.match && !memcmp(N.tset_room, N.roomv.code, 6) ? "Tournament" : "Ranked");
    }
    if (strncmp(text, "Game.GetHeroFighterNumber(", 26) || !N.lobby || !N.match_live || N.watching ||
        MEM32(G_MATCH_PHASE) < 3u)
        return;
    InterlockedExchange(&N.rematch_held, 0);
    InterlockedExchange(&N.rematch_go, 0);
    N.set_menu = 0;             /* a ranked set's game: No chosen, on the way to the room */
    if (N.set_match && !N.koth_match && !N.set_leave) N.set_leave = GetTickCount64();
    if (N.rematch_want[N.pos] != REMATCH_NO) {
        fprintf(stderr, "[NETPLAY] rematch: this PC chose No on the results\n");
        rematch_declined();
    }
}

/* The hang watch's block (hang_watch.c): what this PC thinks it is doing. No locks: the game thread may hold them. */
void netplay_hang_dump(void)
{
    ULONGLONG now = GetTickCount64();
    fprintf(stderr, "  netplay: lobby %d state %d match_live %d lockstep %ld match_seen %d watching %d phase %u step %u final %u\n",
            N.lobby, (int)N.state, N.match_live, (long)N.lockstep, N.match_seen, N.watching, MEM32(G_MATCH_PHASE), N.step, N.final_step);
    fprintf(stderr, "  netplay: set_match %d koth %d on_results %ld koth_quit %d set_menu %llu ms ago, set_leave %llu ms ago, rematch mine %08X\n",
            N.set_match, N.koth_match, (long)N.on_results, N.koth_quit, N.set_menu ? now - N.set_menu : 0ULL,
            N.set_leave ? now - N.set_leave : 0ULL, N.rematch_want[N.pos]);
    fprintf(stderr, "  netplay: rollback on %d predicting %d resim %d fought %d, last late player %d\n",
            N.rb_on, N.predicting, N.resim, N.rb_fought, N.last_late);
}

/* King of the Hill, FFA rotation: the next fight was agreed while this game still shows the last one's
 * results (a deferred START), and it is set up only once the game is back in the menus. A player who
 * stayed there held every other fighter of the room on a frozen "FIGHT!" (F9 b6b79d, build 66: 75.5 s
 * in a three-player FFA rotation, the relay had called the fight 2 s after the last one). From
 * HILL_RESULTS_MS after the decision (HILL_SUMMARY_MS while the summary and the rewards still show: a
 * player going through them at the test's pace reaches the rewards' save by then; at 15 s the three-copy
 * test's pressing copies were taken off before it, and the fight's rewards were never saved) the results
 * leave by themselves: on the Rematch menu as Rematch does there (the hill's No path, netplay_rematch_request), elsewhere on them (the summary, the rewards,
 * the tips after No) with Game.Quit(), as the ranked set's forced way back does; again every 5 s while
 * the game is not back. Never while a screen loads. Only this PC's own results: the fight itself waits
 * for every fighter as before (lockstep), so no fight starts while a fighter is still in the last one. */
static void hill_results_tick(void)
{
    ULONGLONG now;
    uint32_t sm;
    if (!N.start_deferred || !N.koth_results || !N.lobby || N.watching || !N.hill_decided_at || !N.hill_summary)
        return;
    now = GetTickCount64();
    if (now - N.hill_decided_at < HILL_CAP_MS() || (N.hill_force_at && now - N.hill_force_at < 5000))
        return;
    sm = MEM32(0x002FB148u + 0x17u * 4u);
    if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) return;     /* a screen loads: later */
    N.hill_force_at = now;
    if (N.hill_menu == 1 && !N.koth_quit) {
        fprintf(stderr, "[NETPLAY] hill: still on the results' Rematch menu %.1f s after the fight was decided, "
                "the next fight agreed: leaving them\n", (now - N.hill_decided_at) / 1000.0);
        defjam_menu_call("Game.Rematch()");     /* netplay_rematch_request: the hill's No path */
    } else {
        fprintf(stderr, "[NETPLAY] hill: still on the results (%s) %.1f s after the fight was decided, the next "
                "fight agreed: Game.Quit() forced\n", N.hill_menu == 2 ? "the tips after No" : N.hill_menu ? "after Rematch" :
                "the summary or the rewards", (now - N.hill_decided_at) / 1000.0);
        rollback_off_leaving("the hill's forced way back");
        defjam_menu_call("Game.Quit()");
    }
    toast(6000, "The next fight is ready: back to it.");
}

/* Once per game update, on the game thread, between two updates: a held Rematch that every player
 * has now chosen runs here, as the menu's own call would (the same hooks, so created fighters are
 * linked again). Not while a screen loads. */
static void hill_room_tick(void);    /* build 73: START on the results and from a watched fight */
static int hill_on_own_results(void);
static int hill_readyup_left(ULONGLONG now);     /* build 76: the ms until the results leave for the room screen */
static void hill_readyup_tick(ULONGLONG now);

static void netplay_rematch_tick(void)
{
    uint32_t sm;
    if (N.test_leave_due) {
        N.test_leave_due = 0;
        fprintf(stderr, "[NETPLAY] tests: leaving the ranked set's room on the results (RECOMP_TEST_RANKED_LEAVE)\n");
        netplay_lobby_leave();
    }
    hill_results_tick();
    hill_room_tick();
    if (N.set_leave) {  /* a ranked set's game on its way to the room: it must not be able to stay there */
        if (!N.lobby || !N.match_live || N.watching) {
            N.set_leave = 0;
        } else if (GetTickCount64() - N.set_leave >= SET_LEAVE_MS) {
            sm = MEM32(0x002FB148u + 0x17u * 4u);
            N.set_leave = GetTickCount64();     /* again after as long, while it is not there */
            if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) {
                fprintf(stderr, "[NETPLAY] ranked set: not back in the menus after %u s; a screen loads (state %u), waiting\n",
                        (unsigned)(SET_LEAVE_MS / 1000u), MEM32(sm + 0x24u));
            } else {
                fprintf(stderr, "[NETPLAY] ranked set: not back in the menus after %u s (phase %u, on_results %ld, rollback %d): "
                        "Game.Quit() forced\n", (unsigned)(SET_LEAVE_MS / 1000u), MEM32(G_MATCH_PHASE), (long)N.on_results, N.rb_on);
                rollback_off_leaving("the forced way back");
                defjam_menu_call("Game.Quit()");
            }
            return;
        }
    }
    if (N.set_menu) {   /* a ranked set's game: off the Rematch menu by itself, as Rematch (= No there) would */
        if (!N.lobby || !N.match_live || N.watching || N.koth_quit) {
            N.set_menu = 0;
        } else if (GetTickCount64() - N.set_menu >= SET_MENU_MS) {
            sm = MEM32(0x002FB148u + 0x17u * 4u);
            if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) return;     /* a screen loads: later */
            fprintf(stderr, "[NETPLAY] ranked set: no choice on the Rematch menu in %u s; back to the room\n",
                    (unsigned)(SET_MENU_MS / 1000u));
            N.set_menu = 0;
            defjam_menu_call("Game.Rematch()");     /* netplay_rematch_request: the No path */
        }
        return;
    }
    if (!N.rematch_go) return;
    if (!N.lobby || !N.match_live || N.watching) {
        InterlockedExchange(&N.rematch_go, 0);
        InterlockedExchange(&N.rematch_held, 0);
        return;
    }
    sm = MEM32(0x002FB148u + 0x17u * 4u);
    if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) return;
    InterlockedExchange(&N.rematch_go, 0);
    fprintf(stderr, "[NETPLAY] rematch: every player has chosen it; it starts on this PC too\n");
    chain_decide();
    rematch_rearm();
    defjam_menu_call("Game.Rematch()");
}

/* Spectator mode: the summary of a watched match is gone through by itself (remote_slot_state taps
 * A on player 1's port). Since build 47 it stops on the Rematch menu (it comes after the reward
 * screen's save, with No chosen) and waits for the players: their rematch is watched too, and when
 * they go back to the room the taps choose No and lead there (spec_tick). */
void netplay_spectator_funccall(const char *text)
{
    if (N.hill_leave && !N.spec_results && !strncmp(text, "Game.GetMatchSummary(", 21) && !(N.watching && N.hill_watch)) {
        N.spec_results = GetTickCount64();      /* build 70: the left hill fight's summary (hill_leave_tick) */
        fprintf(stderr, "[NETPLAY] watching: the left hill fight's summary; back to the hill screen\n");
        return;
    }
    if (!N.watching || !N.match_seen) return;
    if (!N.spec_results) {
        if (strncmp(text, "Game.GetMatchSummary(", 21)) return;
        N.spec_results = GetTickCount64();
        if (N.hill_watch) {     /* build 70: no results for a watched hill fight; back to the hill screen */
            fprintf(stderr, "[NETPLAY] watching: the hill fight's summary; back to the hill screen\n");
            if (!N.hill_leave) {
                N.hill_leave = 1;
                N.hill_leave_at = N.spec_results;
                N.hill_leave_why = "the fight is over";
            }
            return;
        }
        fprintf(stderr, "[NETPLAY] watching: the match's summary; going through it to the players' choice\n");
    } else if (!N.spec_menu && !N.spec_leave && !strncmp(text, "MemCard.Save( battle/rewardun", 29)) {
        N.spec_menu = GetTickCount64();
        fprintf(stderr, "[NETPLAY] watching: on the Rematch menu; waiting for the players' choice\n");
        toast(120000, "Waiting for the players: a rematch, or back to the room. START goes back to the room.");
    }
}

/* This PC left the results for the room: whoever waits on the rematch screen hears it. */
static void rematch_declined(void)
{
    uint8_t p[10];
    if (!N.lobby || !N.start_seed || N.koth_match || N.watching) return;
    N.rematch_want[N.pos] = REMATCH_NO;
    InterlockedExchange(&N.rematch_held, 0);
    InterlockedExchange(&N.rematch_go, 0);
    p[0] = P_REMATCH;
    put32(p + 1, N.start_seed);
    put32(p + 5, REMATCH_NO);
    p[9] = 0;
    send_data(p, 10);
}

/* The relay's restart countdown for the online screens (T_NOTICE): while the relay holds new fights
 * it sends the countdown every 30 s (every 10 s in the last minute, and on at 0 until it restarts).
 * The banner stays while the notices keep coming; a switch taken back (no more notices) ends it. */
int netplay_maintenance(char *text, int size)
{
    int left = -1;
    ULONGLONG now;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    now = GetTickCount64();
    if (N.maint_heard && now - N.maint_heard < 75000 && !(now > N.maint_until + 15000 && now - N.maint_heard > 15000)) {
        left = now < N.maint_until ? (int)((N.maint_until - now + 999) / 1000) : 0;
        if (text && size > 0) snprintf(text, (size_t)size, "%s", N.notice[0] ? N.notice : "Server update");
    }
    LeaveCriticalSection(&g_cs);
    if (left < 0 && text && size > 0) text[0] = 0;
    return left;
}

int netplay_toast(char *out, int size)
{
    int on;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    on = N.toast[0] && GetTickCount64() < N.toast_until;
    if (on) snprintf(out, size, "%s", N.toast);
    else if (N.watching && !N.hill_watch && N.match_seen && N.lockstep && !N.spec_results && size > 0 &&
             (N.eight || N.players > 4)) {
        /* an 8-way fight watched: who fights, over the whole fight (its panels leave the overlay's bar no room; every
         * other watched fight has the bar, netplay_watch_info) */
        int i, n = snprintf(out, (size_t)size, "SPECTATING:");
        for (i = 0; i < N.players && i < MAXP && n > 0 && n < size; i++)
            n += snprintf(out + n, (size_t)(size - n), "%s%s", i ? " vs " : " ", N.report_names[i][0] ? N.report_names[i] : "?");
        on = 1;
    }
    LeaveCriticalSection(&g_cs);
    return on;
}

/* The versus screen (netplay.h). Called by the overlay every frame; it reads the session and the
 * step counter and writes only vs_start/vs_end, which nothing in the match reads. */
#define VS_MIN_MS   4000u           /* shown at least this long after the START, when a load is instant */
#define VS_FADE_MS  400u
#define VS_LIMIT_MS 120000u         /* a match that never got going: the screen does not stay up for ever */
/* Build 98: the room the streaks count in (its code and name; called with g_cs held) */
static void room_streak_key(char *out, int size)
{
    snprintf(out, (size_t)size, "%.6s %s", N.roomv.code[0] ? N.roomv.code : N.room, N.roomv.settings.name);
}

static int path_ping_ms(void);
static int every_player_rolls_back(void);

/* A fighter slot's side in a team fight, else -1. */
static int side_of_slot(int slot)
{
    if (N.eight) return slot >= 0 && slot < MAXP ? N.side_of[slot] : -1;
    return N.report_m.type == ONLINE_MODE_TEAM && N.report_m.count == 4 ? slot >= 2 : -1;
}

int netplay_versus(NetVersus *out)
{
    ULONGLONG now, start, end, from;
    int i, gone, under_way;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    start = N.vs_start;
    if (!N.lobby || !start) return 0;
    now = GetTickCount64();
    EnterCriticalSection(&g_cs);
    /* the match went away (abandoned, a player lost before the fight, the room's match over), or this
     * PC waits on its last fight's results (King of the Hill): no screen */
    gone = !N.match_live || N.start_deferred || N.state != NETPLAY_CONNECTED || now - start > VS_LIMIT_MS;
    /* under way: this START's fight has run the step after the input delay, which waits for every
     * other PC's first entry, so every game is past its load; or the fight went on offline */
    under_way = N.match_seen && (N.step > (uint32_t)N.delay + 1u || !N.lockstep);
    if (gone) {
        N.vs_start = N.vs_end = 0;
        LeaveCriticalSection(&g_cs);
        return 0;
    }
    if (under_way && !N.vs_end) N.vs_end = now;
    end = N.vs_end;
    from = end ? (end > start + VS_MIN_MS ? end : start + VS_MIN_MS) : 0;
    if (end && now >= from + VS_FADE_MS) {
        N.vs_start = N.vs_end = 0;
        LeaveCriticalSection(&g_cs);
        return 0;
    }
    if (out) {
        memset(out, 0, sizeof(*out));
        out->count = N.report_m.count < 2 ? 2 : N.report_m.count > MAXP ? MAXP : N.report_m.count;
        for (i = 0; i < out->count; i++) {
            out->fighter[i] = N.report_m.fighter[i];
            out->cpu[i] = cpu_slot(i) || N.report_m.pad[i] < 0;
            out->ping[i] = out->cpu[i] ? -1 : N.peer_rtt[fpos(i)];
            out->side[i] = side_of_slot(i);
            if (!out->cpu[i]) snprintf(out->name[i], sizeof(out->name[i]), "%s", N.report_names[fpos(i)]);
        }
        for (i = 0; i < out->count; i++) {     /* created fighters: the record START named */
            int slot = out->cpu[i] ? -1 : N.start_slots[fpos(i)];
            uint8_t ok[CP_REC_LEN];
            if (out->fighter[i] != CP_FIGHTER_ID || out->cpu[i] || slot < 0 || slot >= ROOMSLOTS) continue;
            if (N.cp_start_crc[slot] && N.cp_have[slot] && cp_record_crc(N.cp_rec[slot]) == N.cp_start_crc[slot] &&
                cp_record_sanitize(N.cp_rec[slot], ok)) {
                cp_record_name(ok, out->cp_name[i], sizeof(out->cp_name[i]));
                snprintf(out->cp_style[i], sizeof(out->cp_style[i]), "%s", cp_record_style(ok));
            }
        }
        out->you = fslot(N.pos);
        out->type = N.report_m.type;
        out->venue = N.report_m.venue;
        out->room_mode = N.roomv.settings.mode;
        out->king = N.koth_match ? N.vs_king : -1;
        out->streak = N.vs_streak;
        snprintf(out->room, sizeof(out->room), "%s", N.roomv.settings.name);
        room_streak_key(out->room_key, (int)sizeof(out->room_key));
        out->ms = (int)(now - start);
        out->loaded = N.match_seen;
        out->alpha = !end || now < from ? 1.0f : 1.0f - (float)(now - from) / (float)VS_FADE_MS;
        /* build 109: the pair ping and rollback or delay: the agreed values once the sync point fixed them, before
         * that the same reading of every player's P_RTT (what the sync point will decide) */
        out->path_ms = out->rollback = -1;
        if (!N.watching && N.players >= 2) {
            int known = 1;
            for (i = 0; i < N.players && i < MAXP; i++) if (N.peer_rtt[i] < 0) known = 0;
            if (N.delay_fixed || known) {
                out->path_ms = path_ping_ms();
                out->rollback = N.delay_fixed ? N.rb_match != 0 : every_player_rolls_back();
                for (i = 0; i < N.players && i < MAXP; i++) if (N.peer_rb_off[i]) out->rb_choice_off = 1;   /* build 110 */
                out->frames = N.delay_fixed ? N.delay : 0;
            }
        }
    }
    LeaveCriticalSection(&g_cs);
    return 1;
}

static const char *player_name(int pos)
{
    return pos >= 0 && pos < MAXP && N.report_names[pos][0] ? N.report_names[pos] : "the other player";
}

static const char *g_quit_why;  /* build 110: why desync_quit leaves the fight (NULL: out of sync) */
/* leaving a fight for the room (netplay_leave_fight.h) */
static void on_leave_state(const uint8_t *b, int len);
static void leave_send_tick(ULONGLONG now);
static int leave_over(int watch);
static int leave_decided(void);
static void leave_watch_over(const char *why);
static volatile LONG g_spec_room_over;  /* the watched START's match is over for the relay (its ROOM left the phase "playing") */

/* ---- build 110: the fight resume (community/fight-resume-design.md; server relay/resume.go) ----------------
 * The owner's decisions of 2026-11-22: pause with a notice, hold 20 s per drop, 2 holds and 30 s per player per
 * fight, the same rules in every online mode, network drops only. A 2-human fight whose relay said RESUME ON
 * (both games announced EXT_RESUME): a player cut off mid-fight keeps its seat up to 20 s from its last packet,
 * the relay says so every second (RESUME HELD), and both games keep waiting at the same step instead of giving
 * up at STALL_LIMIT_MS. The waiting one shows "Waiting for <name> to reconnect (N s)" (START stops the wait:
 * today's give-up, the other takes the loss), the cut one "Reconnecting... (N s)" and, with nothing from the
 * relay for RESUME_SOCK_MS, a new socket (the same token: the relay's "moved to a new address"; never a new
 * HELLO). Build 109's resend window refills the entries either PC lacks once packets flow again. Without a word
 * from the relay (a downlink-only cut: the relay hears that player) each game counts the long waits itself, by
 * the same limits. A menu leave or a quit is never held (the ROOM says the player left: lockstep off at once). */
#define RESUME_ON      0
#define RESUME_HELD    1
#define RESUME_BACK    2
#define RESUME_GONE    3
#define RESUME_NOHOLD  4
#define RESUME_MARGIN_MS 2000   /* a held player's wait lasts this much past the relay's deadline */
#define RESUME_FRESH_MS  2500   /* a HELD notice counts this long (the relay sends one every second) */
#define RESUME_NOTICE_MS 3000   /* a wait this long shows the resume's notice (and START stops it): shorter ones keep build 109's */
#define RESUME_SOCK_MS   3000   /* nothing from the relay this long in a held fight: a new socket, at most this often */
typedef struct { int state; unsigned holds; ULONGLONG at, deadline; } ResumeSlot;
static struct {
    uint32_t on_seed;           /* the START the relay said RESUME ON for (0: none) */
    unsigned hold_ms, budget_ms, max_holds;
    ResumeSlot slot[ROOMSLOTS]; /* under g_cs: the relay's last notice for each room slot */
    uint32_t count_seed;        /* this PC's own count of each player's long waits (for the START count_seed) */
    unsigned holds[MAXP];
    ULONGLONG used[MAXP];
    volatile LONG lost;         /* the relay gave this PC's seat up (ERROR 7 or RESUME GONE for it mid-fight) */
    ULONGLONG sock_at;          /* the last new socket */
    unsigned sockets;
    /* this match's facts (net_json "resume"): long waits, their length, those that went on, this PC's longest
     * time without the relay, START presses, how the last long wait ended */
    unsigned f_holds, f_resumed, f_stopped;
    ULONGLONG f_held_ms, f_cut_ms;
    char f_end[12];
} R;

/* The fight resume is on for this fight: the relay said so for this START (never for a spectator). */
static int resume_on(void)
{
    return N.lobby && !N.watching && N.start_seed && R.on_seed == N.start_seed && R.hold_ms > 0;
}

/* Under g_cs: this PC's counts start again at each START. */
static void resume_counts(void)
{
    if (R.count_seed != N.start_seed) {
        R.count_seed = N.start_seed;
        memset(R.holds, 0, sizeof(R.holds));
        memset(R.used, 0, sizeof(R.used));
    }
}

/* T_RESUME's body: u8 slot, u8 state, u16 a, u8 holds, u8 max holds, u16 b (server relay/resume.go). */
static void on_resume(const uint8_t *b, int len)
{
    static const char *const what[] = { "on", "held", "back", "gone (its hold ran out)", "not held" };
    ULONGLONG now = GetTickCount64();
    unsigned slot, state, a, holds, max, bb;
    if (len < 8) return;
    slot = b[0]; state = b[1]; a = (unsigned)b[2] | (unsigned)b[3] << 8; holds = b[4]; max = b[5];
    bb = (unsigned)b[6] | (unsigned)b[7] << 8;
    if (state > RESUME_NOHOLD) return;
    EnterCriticalSection(&g_cs);
    if (state == RESUME_ON && slot == 0xFF) {
        if (R.on_seed != N.start_seed || R.hold_ms != a)
            fprintf(stderr, "[NETPLAY] resume: on for this fight (a seat is held %u ms from the last packet, %u holds "
                    "and %u ms per player)\n", a, max, bb);
        R.on_seed = N.start_seed;
        R.hold_ms = a;
        R.max_holds = max;
        R.budget_ms = bb;
    } else if (slot < ROOMSLOTS && state != RESUME_ON) {
        ResumeSlot *r = &R.slot[slot];
        int again = state == RESUME_HELD && r->state == RESUME_HELD && now - r->at < RESUME_FRESH_MS;
        int mine = N.pos >= 0 && N.pos < MAXP && N.start_slots[N.pos] == (int)slot;
        r->state = (int)state;
        r->holds = holds;
        r->at = now;
        if (state == RESUME_HELD) r->deadline = now + a;
        if (!again)
            fprintf(stderr, "[NETPLAY] resume: slot %u%s %s (hold %u of %u, silent %.1f s%s)\n", slot,
                    mine ? " (this PC)" : "", what[state], holds, max, bb / 1000.0, state == RESUME_HELD ? ", held" : "");
        if (state == RESUME_GONE && mine && N.match_live && N.lockstep) InterlockedExchange(&R.lost, 1);
    }
    LeaveCriticalSection(&g_cs);
    SetEvent(N.arrived);
}

static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16; x *= 0x7FEB352Du;
    x ^= x >> 15; x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

/* ---- wire helpers ------------------------------------------------------------ */

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int header(uint8_t *b, uint8_t type)
{
    b[0] = 'D'; b[1] = 'J'; b[2] = 'N'; b[3] = 'P'; b[4] = PROTO; b[5] = type;
    return 6;
}

/* ---- direct connection (P2P, opt-in; netplay_p2p.h, docs/research/p2p-optin.md) ---------------
 * The relay carries every fight packet as before. When both players of a 1v1 match have [online] p2p_direct on
 * and the relay offers it (CAPS_DIRECT), each game asks the relay for the other's endpoint (T_P2P), punches through
 * with probes, and once a probe is answered sends its P_STEPS and P_LIVEPAD a second time, directly. The receiver
 * keeps whichever copy is first; nothing else changes (the delay, the checksums, spectators, voice). The direct
 * path lost: a short line, and the relay's copies, which never stopped, carry the fight. */
#define P2P_ASK_TRIES 25        /* T_P2P every RETRY_MS: 10 s for the other player's game to ask too */
#define P2P_PUNCH_MS  6000      /* probes this long without an answered one: no direct path */
#define P2P_PROBE_MS  100       /* probes while punching */
#define P2P_KEEP_MS   250       /* once up: the keepalive (it measures the round trip too) */
#define P2P_LOST_MS   1000      /* nothing on the direct path this long: down (the relay's copies carry on) */
enum { P2P_OFF, P2P_ASKING, P2P_PUNCHING, P2P_UP, P2P_DOWN, P2P_GAVE_UP };
static struct {
    volatile LONG phase;
    uint32_t seed;              /* the START it belongs to */
    int tries, peer_slot, rtt_ms, cut_ms, cut;
    ULONGLONG asked, began, last_probe, last_rx, up_at, steps_at;   /* steps_at: the first direct P_STEPS */
    struct sockaddr_in peer;
    uint8_t key[NETP2P_KEY_LEN];
    uint32_t probe_seq;
    unsigned sent, got, first_direct, first_relay, downs;
} P;
static int g_rx_direct;         /* net thread: on_data's packet came on the direct path */
static void on_data(int from, const uint8_t *p, int len);
static void send_raw(const uint8_t *b, int len);
static int net_cut(int out);
static int p2p_setting(void) { return recomp_settings_get("online", "p2p_direct", 0) != 0; }

static void p2p_end(const char *why)
{
    LONG was = P.phase;
    if (was == P2P_OFF) return;
    InterlockedExchange(&P.phase, P2P_OFF);
    if (was >= P2P_PUNCHING)
        fprintf(stderr, "[NETPLAY] direct connection closed (%s): %u packets sent direct, %u came direct; the other "
                "player's inputs came first on the direct path %u times, through the relay %u times; lost %u time(s)\n",
                why, P.sent, P.got, P.first_direct, P.first_relay, P.downs);
}

/* START (under g_cs): a 1v1 match this PC plays asks for the direct path when the player allows it. */
static void p2p_on_start(int pos, int count, int watching)
{
    const char *cut = getenv("RECOMP_TEST_P2P_CUT_MS");
    p2p_end("a new match");
    memset(&P, 0, sizeof(P));
    if (!N.lobby || watching || pos < 0 || count != 2 || N.relay_caps <= 0 || !((unsigned)N.relay_caps & CAPS_DIRECT))
        return;
    if (!p2p_setting()) {
        fprintf(stderr, "[NETPLAY] direct connection: off in this game's settings; the match goes through the server\n");
        return;
    }
    P.seed = N.start_seed;
    P.cut_ms = cut ? atoi(cut) : 0;     /* tests: the direct path cut (both ways) this long after the first direct P_STEPS */
    InterlockedExchange(&P.phase, P2P_ASKING);
    fprintf(stderr, "[NETPLAY] direct connection: allowed here; asking whether the other player allows it too\n");
}

static void p2p_send(int kind, const uint8_t *body, int n)
{
    uint8_t b[1200];
    int len = netp2p_packet(b, (int)sizeof(b), P.key, kind, body, n);
    if (len && !P.cut && N.sock != INVALID_SOCKET && !net_cut(1)) {
        sendto(N.sock, (const char *)b, len, 0, (const struct sockaddr *)&P.peer, (int)sizeof(P.peer));
        if (kind == NETP2P_DATA) P.sent++;
    }
}

/* send_data: the payloads that also go direct, while the direct path is up */
static void p2p_send_data(const uint8_t *payload, int len)
{
    if (P.phase == P2P_UP && len > 0 && netp2p_direct_payload(payload[0]) && N.match_live && N.start_seed == P.seed)
        p2p_send(NETP2P_DATA, payload, len);
}

/* The relay's T_P2P answer (net thread). */
static void p2p_on_answer(const uint8_t *b, int len)
{
    NetP2PAnswer a;
    if (P.phase != P2P_ASKING || !netp2p_answer(b, len, &a) || a.seed != P.seed) return;
    if (a.status == NETP2P_WAIT) {
        if (P.tries == 1) fprintf(stderr, "[NETPLAY] direct connection: waiting for the other player's game (its player must allow it too)\n");
        return;
    }
    if (a.status != NETP2P_OK) {
        fprintf(stderr, "[NETPLAY] direct connection: not for this match (the server's answer); through the server\n");
        InterlockedExchange(&P.phase, P2P_GAVE_UP);
        return;
    }
    memset(&P.peer, 0, sizeof(P.peer));
    P.peer.sin_family = AF_INET;
    memcpy(&P.peer.sin_addr, a.ip, 4);
    P.peer.sin_port = htons(a.port);
    memcpy(P.key, a.key, sizeof(P.key));
    P.peer_slot = a.slot;
    P.began = GetTickCount64();
    P.last_probe = P.last_rx = 0;
    InterlockedExchange(&P.phase, P2P_PUNCHING);
    /* the address itself is not logged: logs go into F9 reports */
    fprintf(stderr, "[NETPLAY] direct connection: both players allow it; reaching the other player's game directly\n");
}

/* A T_DIRECT datagram (net thread): only with this match's key. */
static void p2p_on_packet(const uint8_t *b, int len)
{
    int kind, n;
    const uint8_t *body;
    ULONGLONG now = GetTickCount64();
    if (P.phase < P2P_PUNCHING || P.phase == P2P_GAVE_UP || P.cut) return;
    if (!netp2p_parse(b, len, P.key, &kind, &body, &n)) return;
    P.last_rx = now;
    P.got++;
    if (kind == NETP2P_PROBE && n >= 8) {
        p2p_send(NETP2P_ACK, body, 8);
    } else if (kind == NETP2P_ACK && n >= 8) {
        uint32_t sent = get32(body + 4);
        P.rtt_ms = (int)((uint32_t)now - sent);
        if (P.phase == P2P_PUNCHING) {
            P.up_at = now;
            InterlockedExchange(&P.phase, P2P_UP);
            fprintf(stderr, "[NETPLAY] direct connection up after %u ms (round trip %d ms); the server still carries "
                    "a copy of every packet\n", (unsigned)(now - P.began), P.rtt_ms);
        } else if (P.phase == P2P_DOWN) {
            InterlockedExchange(&P.phase, P2P_UP);
            fprintf(stderr, "[NETPLAY] direct connection back (round trip %d ms)\n", P.rtt_ms);
        }
    } else if (kind == NETP2P_DATA && n >= 1 && netp2p_direct_payload(body[0]) && N.match_live &&
               N.start_seed == P.seed && P.peer_slot >= 0 && P.peer_slot < ROOMSLOTS) {
        int from = N.pos_of_slot[P.peer_slot];
        if (from >= 0 && from < MAXP && from != N.pos) {
            if (body[0] == P_STEPS && !P.steps_at) P.steps_at = now;
            g_rx_direct = 1;
            on_data(from, body, n);
            g_rx_direct = 0;
        }
    }
}

/* Every pass of the network thread. */
static void p2p_tick(ULONGLONG now)
{
    LONG phase = P.phase;
    if (phase == P2P_OFF) return;
    if (!N.match_live || N.start_seed != P.seed || N.state == NETPLAY_FAILED) {
        p2p_end("the match is over");
        return;
    }
    if (phase == P2P_GAVE_UP) return;
    if (phase == P2P_ASKING) {
        if (now - P.asked >= RETRY_MS) {
            P.asked = now;
            if (P.tries++ >= P2P_ASK_TRIES) {
                fprintf(stderr, "[NETPLAY] direct connection: the other player has it off (or an older game); the "
                        "match goes through the server\n");
                InterlockedExchange(&P.phase, P2P_GAVE_UP);
            } else if (N.have_token) {
                uint8_t b[NETP2P_ASK_LEN];
                send_raw(b, netp2p_ask(b, N.token, P.seed));
            }
        }
        return;
    }
    if (P.cut_ms > 0 && !P.cut && P.steps_at && now - P.steps_at >= (ULONGLONG)P.cut_ms) {
        P.cut = 1;
        fprintf(stderr, "[NETPLAY] tests: the direct path is cut here now (both ways)\n");
    }
    if (now - P.last_probe >= (phase == P2P_PUNCHING ? P2P_PROBE_MS : P2P_KEEP_MS)) {
        uint8_t body[8];
        put32(body, ++P.probe_seq);
        put32(body + 4, (uint32_t)now);
        P.last_probe = now;
        p2p_send(NETP2P_PROBE, body, 8);
    }
    if (phase == P2P_PUNCHING && now - P.began > P2P_PUNCH_MS) {
        fprintf(stderr, "[NETPLAY] direct connection: no direct path between the two PCs (a router or firewall in "
                "the way); the match goes through the server\n");
        InterlockedExchange(&P.phase, P2P_GAVE_UP);
    } else if (phase == P2P_UP && now - P.last_rx > P2P_LOST_MS) {
        P.downs++;
        InterlockedExchange(&P.phase, P2P_DOWN);
        fprintf(stderr, "[NETPLAY] direct connection lost (nothing for %u ms); the relay's copies carry the fight (so far "
                "the other player's inputs came first direct %u times, through the relay %u times)\n",
                (unsigned)(now - P.last_rx), P.first_direct, P.first_relay);
        toast(4000, "Direct connection lost: the fight goes on through the server.");
    }
}

/* Tests (build 110, dj.py scenario online --cut): RECOMP_TEST_NET_CUT=<step>:<ms>[:newport][:in|:out][,...] drops
 * every datagram in and out (in: only arriving ones, out: only leaving ones) from that fight step of the START's
 * matches for ms, as a pulled cable or a Wi-Fi drop; newport: a new socket when it ends (a router that gave a new
 * port). Up to four cuts, each once, in order. */
#define NET_CUTS 4
static struct {
    int parsed, n, cur, done[NET_CUTS];
    uint32_t step[NET_CUTS];
    unsigned ms[NET_CUTS];
    int newport[NET_CUTS], dir[NET_CUTS];       /* dir 0 both, 1 in, 2 out */
    volatile ULONGLONG start;
    volatile LONG renew;                        /* a new socket due (net_thread) */
} g_cut;

static void net_cut_parse(void)
{
    const char *v = getenv("RECOMP_TEST_NET_CUT");
    g_cut.parsed = 1;
    while (v && *v && g_cut.n < NET_CUTS) {
        unsigned step = 0, ms = 0;
        const char *end = strchr(v, ','), *p;
        size_t len = end ? (size_t)(end - v) : strlen(v);
        char one[64];
        snprintf(one, sizeof(one), "%.*s", (int)(len < sizeof(one) ? len : sizeof(one) - 1), v);
        if (sscanf(one, "%u:%u", &step, &ms) == 2 && step && ms) {
            g_cut.step[g_cut.n] = step;
            g_cut.ms[g_cut.n] = ms;
            g_cut.newport[g_cut.n] = strstr(one, ":newport") != NULL;
            p = strrchr(one, ':');
            g_cut.dir[g_cut.n] = p && !strcmp(p, ":in") ? 1 : p && !strcmp(p, ":out") ? 2 : 0;
            fprintf(stderr, "[NETPLAY] tests: the connection is cut at fight step %u for %u ms%s%s\n", step, ms,
                    g_cut.dir[g_cut.n] == 1 ? " (arriving data only)" : g_cut.dir[g_cut.n] == 2 ? " (leaving data only)" : "",
                    g_cut.newport[g_cut.n] ? ", then a new socket" : "");
            g_cut.n++;
        }
        v = end ? end + 1 : NULL;
    }
}

/* Whether the test cut drops this datagram (out: one this PC sends). Either thread. */
static int net_cut(int out)
{
    ULONGLONG now, start;
    int c;
    if (!g_cut.parsed) net_cut_parse();
    if (g_cut.cur >= g_cut.n) return 0;
    c = g_cut.cur;
    now = GetTickCount64();
    start = g_cut.start;
    if (!start) {
        if (!N.lockstep || !N.match_live || N.watching || N.step < g_cut.step[c]) return 0;
        g_cut.start = start = now;
        fprintf(stderr, "[NETPLAY] tests: the connection is cut now (step %u, %u ms)\n", N.step, g_cut.ms[c]);
    }
    if (now - start >= g_cut.ms[c]) {
        if (InterlockedCompareExchange((volatile LONG *)&g_cut.done[c], 1, 0) == 0) {
            fprintf(stderr, "[NETPLAY] tests: the cut is over (step %u, %.1f s)\n", N.step, (now - start) / 1000.0);
            if (g_cut.newport[c]) InterlockedExchange(&g_cut.renew, 1);
            g_cut.start = 0;
            g_cut.cur = c + 1;
        }
        return 0;
    }
    return g_cut.dir[c] == 0 || g_cut.dir[c] == (out ? 2 : 1);
}

/* Build 110 (the fight resume): a new UDP socket for this session, the same options; the next packet carries the
 * same token, and the relay moves the session to its new address. Never a new HELLO. Network thread only. */
static void resume_new_socket(ULONGLONG now, const char *why)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), old;
    R.sock_at = now;
    if (s == INVALID_SOCKET) {
        fprintf(stderr, "[NETPLAY] resume: no new socket (%s): error %d\n", why, WSAGetLastError());
        return;
    }
    {
        u_long nonblocking = 1;
        BOOL reset = FALSE;
        DWORD ret = 0;
        ioctlsocket(s, FIONBIO, &nonblocking);
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &reset, sizeof(reset), NULL, 0, &ret, NULL, NULL);
    }
    old = N.sock;
    N.sock = s;
    if (old != INVALID_SOCKET) closesocket(old);
    R.sockets++;
    fprintf(stderr, "[NETPLAY] resume: a new socket (%s; %u this session), the same session token\n", why, R.sockets);
}

static void send_raw(const uint8_t *b, int len)
{
    if (net_cut(1)) return;     /* tests: RECOMP_TEST_NET_CUT */
    if (N.sock != INVALID_SOCKET)
        sendto(N.sock, (const char *)b, len, 0, (const struct sockaddr *)&N.server, N.server_len);
}

static void send_hello(void)
{
    uint8_t b[64];
    int n = header(b, T_HELLO), len = (int)strlen(N.name);
    b[n++] = N.lobby ? 2 : N.creating ? 0 : 1;
    memset(b + n, 0, 6);
    if (!N.lobby && !N.creating) memcpy(b + n, N.room, 6);
    n += 6;
    memcpy(b + n, N.build, 8); n += 8;
    b[n++] = (uint8_t)len;
    memcpy(b + n, N.name, (size_t)len); n += len;
    {   /* since build 26: the build number, so the relay can turn away builds older than the published one */
        int build = updater_local_build();
        if (build > 0 || ONLINE_PLATFORM) {
            uint32_t content = N.content;   /* build 94: the print the build field holds, not a second reading */
            put32(b + n, (uint32_t)build); n += 4;
            /* build 72: the content print after the build number, only with content packs (relays
             * before it refuse the longer HELLO; a PC without such packs sends what it sent before) */
            if (content || ONLINE_PLATFORM) { put32(b + n, content); n += 4; }
#if ONLINE_PLATFORM
            /* every system but Windows says which it is; the relay's switches decide whom it meets (docs/crossplay.md) */
            b[n++] = ONLINE_PLATFORM;
#endif
        }
    }
    send_raw(b, n);
}

static void send_token_only(uint8_t type, uint32_t extra, int with_extra)
{
    uint8_t b[32];
    int n = header(b, type);
    memcpy(b + n, N.token, 8); n += 8;
    if (with_extra) { put32(b + n, extra); n += 4; }
    send_raw(b, n);
}

static void send_data(const uint8_t *payload, int len)
{
    uint8_t b[1200];
    int n = header(b, T_DATA);
    static int mute = -1;
    if (!N.have_token || len <= 0 || len > 1150) return;
    /* tests: RECOMP_TEST_CP_DROP=3 is =2, and from the first START on none of this PC's data goes out
     * (as the relay forwarded none of it in F9 f899b3) */
    if (mute < 0) mute = getenv("RECOMP_TEST_CP_DROP") && atoi(getenv("RECOMP_TEST_CP_DROP")) >= 3;
    if (mute && N.start_seed && payload[0] != P_VOICE) return;
    memcpy(b + n, N.token, 8); n += 8;
    memcpy(b + n, payload, (size_t)len); n += len;
    send_raw(b, n);
    p2p_send_data(payload, len);    /* the direct path too, while it is up (P2P) */
}

/* A hub request: header, token, then `body`. Repeated every RETRY_MS until the server answers
 * (the relay treats a repeat as the same request). A new request replaces a waiting one. */
static void request(uint8_t type, const uint8_t *body, int len)
{
    uint8_t b[sizeof(N.pend)];
    int n;
    if (!N.lobby || !N.have_token || len < 0 || len > (int)sizeof(b) - 14) return;
    if (type == T_CREATE || type == T_JOIN || type == T_SPECTATE || type == T_QUICK || type == T_CREWJOIN ||
        type == T_RANKED)
        N.left_room[0] = 0, N.viewer = N.view_count = 0;   /* into a room again (maybe the one just left): its ROOM counts */
    n = header(b, type);
    memcpy(b + n, N.token, 8); n += 8;
    if (len) memcpy(b + n, body, (size_t)len);
    n += len;
    EnterCriticalSection(&g_cs);
    memcpy(N.pend, b, (size_t)n);
    N.pend_len = n;
    N.pend_tries = 1;
    N.pend_sent = GetTickCount64();
    N.roomv.error[0] = 0;
    LeaveCriticalSection(&g_cs);
    send_raw(b, n);
}

static void answered(void)
{
    N.pend_len = 0;
}

/* ---- build 97: host kick, the Quick Match max ping, AFK in rooms (netplay_lobby97_rules.h) ---------------
 * Kept outside N (a new session keeps the last input and a quick search that moves between relays). */
static struct {
    volatile LONG64 input_at;   /* GetTickCount64 of this PC's last input (netplay_note_input, the pad) */
    ULONGLONG active_sent;      /* the last ACTIVE */
    ULONGLONG afk_until;        /* the relay's warning: it removes this PC from the room then (0: none) */
    LONG64 afk_input;           /* input_at when the warning came: newer input ends it here at once */
    ULONGLONG search_since;     /* this PC's quick match has searched since then (0: not searching) */
    char kicked_code[7];        /* the room its host removed this PC from, and when */
    ULONGLONG kicked_at;
    unsigned pad_sig;           /* the pad's buttons and stick directions, last seen */
    int pad_known;
} L97;

void netplay_note_input(void) { InterlockedExchange64(&L97.input_at, (LONG64)GetTickCount64()); }

/* [online] quick_max_ping (RECOMP_TEST_QUICK_MAX_PING=<ms>: tests) */
int netplay_quick_max_ping(void)
{
    const char *t = getenv("RECOMP_TEST_QUICK_MAX_PING");
    if (t && *t) return atoi(t) > 0 ? atoi(t) : 0;
    return netlobby_max_ping_ms(recomp_settings_get("online", "quick_max_ping", 0));
}

/* Build 109: [online] quick_far, "Allow far opponents" (RECOMP_TEST_QUICK_FAR=1: tests) */
int netplay_quick_far(void)
{
    const char *t = getenv("RECOMP_TEST_QUICK_FAR");
    if (t && *t) return *t == '1';
    return recomp_settings_get("online", "quick_far", 0) != 0;
}

/* Build 109: the Quick Match ping ceiling this player's search keeps to (ms of ping sum; 0: none: far opponents
 * allowed, or a relay without it) */
int netplay_quick_cap_ms(void)
{
    if (!N.lobby || N.relay_caps <= 0 || !N.relay_quickcap || netplay_quick_far()) return 0;
    return netservers_quick_cap_ms();
}

int netplay_quick_search_s(void)
{
    ULONGLONG since = L97.search_since;
    return since ? (int)((GetTickCount64() - since) / 1000u) : -1;
}

/* The pad as one word: buttons, the analog buttons pressed, the sticks' directions (no noise from a resting stick) */
static unsigned pad_signature(const XBOX_GAMEPAD *g)
{
    unsigned s = g->wButtons, i;
    for (i = 0; i < 8; i++) if (g->bAnalogButtons[i] > 40) s |= 1u << (16 + i);
    if (g->sThumbLX > 16000) s |= 1u << 24; else if (g->sThumbLX < -16000) s |= 1u << 25;
    if (g->sThumbLY > 16000) s |= 1u << 26; else if (g->sThumbLY < -16000) s |= 1u << 27;
    if (g->sThumbRX > 16000) s |= 1u << 28; else if (g->sThumbRX < -16000) s |= 1u << 29;
    if (g->sThumbRY > 16000) s |= 1u << 30; else if (g->sThumbRY < -16000) s |= 1u << 31;
    return s;
}

static void send_active(ULONGLONG now)
{
    uint8_t b[6 + 8 + NETLOBBY_ACTIVE_LEN + 1];      /* + the flags byte */
    ULONGLONG last = (ULONGLONG)L97.input_at;
    unsigned idle, search;
    int n;
    if (!N.lobby || !N.have_token || N.state != NETPLAY_LOBBY) return;
    if (last < N.started) last = N.started;     /* no input yet this session: idle from its start */
    idle = now > last ? (unsigned)((now - last) / 1000u) : 0u;
    search = L97.search_since && now > L97.search_since ? (unsigned)((now - L97.search_since) / 1000u) : 0u;
    n = header(b, NETLOBBY_T_ACTIVE);
    memcpy(b + n, N.token, 8); n += 8;
    n += netlobby_active_body(b + n, idle, netplay_quick_max_ping(), search);
    if (N.relay_caps > 0 && N.relay_quickcap)       /* build 109: the flags byte, to a relay that answered it */
        b[n++] = netplay_quick_far() ? NETLOBBY_ACTIVE_FAR : 0;
    send_raw(b, n);
    L97.active_sent = now;
}

/* The network thread, every pass: the pad's activity, ACTIVE every few seconds and at once on input while warned. */
static void active_tick(ULONGLONG now)
{
    XBOX_INPUT_STATE s;
    unsigned sig;
    memset(&s, 0, sizeof(s));
    xbox_HostInputGetLocalState(&s);
    sig = pad_signature(&s.Gamepad);
    if (L97.pad_known && sig != L97.pad_sig) netplay_note_input();
    L97.pad_sig = sig;
    L97.pad_known = 1;
    if (L97.afk_until && L97.input_at > L97.afk_input && now - L97.active_sent >= 250) {
        fprintf(stderr, "[NETPLAY] room: input during the AFK warning; telling the relay\n");
        L97.afk_until = 0;
        send_active(now);
        return;
    }
    if (now - L97.active_sent >= NETLOBBY_ACTIVE_EVERY_MS) send_active(now);
}

int netplay_afk_left(void)
{
    ULONGLONG until = L97.afk_until, now = GetTickCount64();
    if (!until || now >= until || L97.input_at > L97.afk_input || !N.roomv.in_room) return 0;
    return (int)((until - now + 999u) / 1000u);
}

/* ACTIVE from the relay: its AFK warning (left s), 0 over */
static void on_afk(const uint8_t *b, int len)
{
    unsigned left;
    if (len < 2) return;
    left = (unsigned)b[0] | (unsigned)b[1] << 8;
    if (left && !L97.afk_until)
        fprintf(stderr, "[NETPLAY] room: AFK warning, the relay removes this PC in %u s without activity\n", left);
    if (!left && L97.afk_until) fprintf(stderr, "[NETPLAY] room: the AFK warning is over\n");
    L97.afk_until = left ? GetTickCount64() + (ULONGLONG)left * 1000u : 0;
    L97.afk_input = L97.input_at;
}

/* The host removes the member in a room slot (KICK; the relay answers with the room's ROOM) */
void netplay_lobby_kick(int slot)
{
    uint8_t b[1];
    if (slot < 0 || slot >= ROOMSLOTS) return;
    b[0] = (uint8_t)slot;
    fprintf(stderr, "[NETPLAY] room: removing the player in slot %d (host)\n", slot);
    request(NETLOBBY_T_KICK, b, 1);
}

/* ---- the other players' controllers, as the title's other pads ---------------- */

/* The intros before a lockstep fight: the venue's (CLogic state 1) and the fighters' (state 3).
 * Every PC plays them on its own before the first step, and the title cuts them short when its
 * skip check (sub_00088B90) sees a face button on any port: this PC's pad, or another player's
 * live pad, which arrives whenever the network brings it. So one PC skipped an intro and another
 * did not, or later, and the fighters came out of the intro with different animation state (the
 * pose buffers and the blend from the intro clip into the fight stance; nothing the checksums
 * cover, every checksummed field was equal at the first step). A few steps in the poses parted,
 * then the joint positions the step reads for reach and pushes (fighter +0xDC, +0x834), then the
 * positions: by ulps when the intros ended a little apart, by whole units at step 60 when a
 * player skipped (owner's test 2026-10-28). The open "positions only" desync.
 *
 * Online every PC now skips both intros itself, from their first update: the first other player's
 * port presses A on every second update while one runs, so the skip check sees a press or a
 * release on every update, and the other players' ports read at rest otherwise until the first
 * step. Every PC then ends each intro at the first update the title takes the skip, and nothing
 * pressed on any PC makes a difference. The updates an intro takes can still differ by a few
 * between PCs, but a skipped intro leaves the same state: in tests the joints were equal from the
 * second step on.
 *   RECOMP_NETPLAY_INTROS=play (tests only): intros as before, left to the players.
 *   RECOMP_TEST_INTRO_PRESS=<player index> (tests only): on that PC the first other player's port
 *   holds A during the fighters' intro, as a press of that player arriving there and not on the
 *   other PCs (with =play: the desync on demand).
 *
 * One thing did make a difference until build 130: a press in the first update of the first fighter's
 * intro (about 1 fight in 100). netplay_fighters_intro below keeps presses out of that update. */
#define G_LOGIC_STATE   0x00376F80u     /* CLogic (0x349760) + 0x2D820: 1 venue intro, 3 fighters' intros */
static uint32_t g_intro_state = 0xFFFFFFFFu, g_intro_updates;     /* the pre-fight state, its updates */

#define G_LOGIC         0x00349760u
#define G_SCENE_CUR     (G_LOGIC + 0x2D83Cu)    /* the scene that plays, 0 or 1 */

/* A place in the title's memory: the console's 64 MB, or the window its heap lies in (0x80000000 up). */
static int title_memory(uint32_t at)
{
    return (at >= 0x00010000u && at < 0x03FF0000u) || (at >= GUEST_WINDOW_LO && at < GUEST_WINDOW_HI - 0x10000u);
}

/* The title's two pre-fight scenes: the entry (0x24 bytes) and the scene itself (0x1AC). 0: none there. */
static uint32_t scene_entry(uint32_t k)
{
    uint32_t at = MEM32(G_LOGIC + 0x2D834u);
    return title_memory(at) && k < 2u ? at + 0x24u * k : 0;
}
static uint32_t scene_data(uint32_t k)
{
    uint32_t at = MEM32(G_LOGIC + 0x2D830u);
    return title_memory(at) && k < 2u ? at + 0x1ACu * k : 0;
}

/* Both scenes at a change of the pre-fight state: a fight whose copies differ here parts a few seconds later. */
static void intro_scenes_line(uint32_t st)
{
    char line[400];
    int n = 0;
    uint32_t k;
    for (k = 0; k < 2u; k++) {
        uint32_t e = scene_entry(k), c = scene_data(k);
        if (!e || !c) return;
        n += snprintf(line + n, sizeof(line) - (size_t)n, " | %u: fighter %d+%d kind %d phase %d, flags %X, file %d/%d, "
                      "loaded %d, '%.31s'", k, (int)MEM32(e + 4u), (int)MEM32(e + 8u), (int)MEM32(e + 0xCu),
                      (int)MEM32(e + 0x14u), MEM32(c), (int)MEM32(c + 0x5Cu), (int)MEM8(c + 0x60u), (int)MEM8(c + 0x81u),
                      (const char *)XBOX_PTR(c + 0x61u));
        if (n >= (int)sizeof(line)) break;
    }
    fprintf(stderr, "[NETPLAY] pre-fight scenes at state %d: scene %d plays%s\n", (int)st, (int)MEM32(G_SCENE_CUR), line);
}

static int intro_window(void)       /* from the match start to the first step of a lockstep match */
{
    return N.lockstep && N.load_done && N.step == 0;
}

/* At the start of every game update (netplay_on_update): which pre-fight state runs, how long. */
static void intro_update(void)
{
    uint32_t st;
    if (!intro_window()) { g_intro_state = 0xFFFFFFFFu; return; }
    st = MEM32(G_LOGIC_STATE);
    if (N.watching && N.players >= 4) {
        /* a watcher of a fight of four: until build 83 its own pad read on the fourth fighter's port until the
         * first step, so a face button pressed now cut that fighter's intro short on this PC alone; since
         * build 84 it is on no port (assign_input) and a press here is harmless (tests read the line) */
        static uint32_t told;
        XBOX_INPUT_STATE ls;
        int k, down = 0;
        memset(&ls, 0, sizeof(ls));
        if (xbox_HostInputGetLocalState(&ls) == ERROR_SUCCESS)
            for (k = 0; k < 8; k++) if (ls.Gamepad.bAnalogButtons[k] > 30) down = 1;
        if (down && told != N.match) {
            told = N.match;
            fprintf(stderr, "[NETPLAY] watching: this PC's pad pressed during the intros (pre-fight state %d), on no "
                    "fighter's port\n", (int)st);
        }
    }
    if (st != g_intro_state) {
        fprintf(stderr, "[NETPLAY] pre-fight state %d after %u updates of state %d\n", (int)st, g_intro_updates,
                (int)g_intro_state);
        intro_scenes_line(st);
        g_intro_state = st;
        g_intro_updates = 0;
    }
    else g_intro_updates++;
}

/* The history of controller port `port` in the title's pad manager: +0x84 the buttons down in this update, +0x88 in the
 * last one (sub_000DCDD0). A port without a pad has a shared empty one (sub_000DCBA0). */
static uint32_t pad_history(uint32_t port)
{
    uint32_t pads = MEM32(0x002FB148u + 4u * 0x19u);
    if (!title_memory(pads)) return 0;
    return MEM32(pads + 0x64u + 4u * port) ? pads + 0x84u + 0xD4u * port : pads + 0x7F8u;
}

/* One update of the fighters' intros (sub_000898E0, `tick`). Until the scene has run once, this PC's own skip and
 * anybody's press do not count (netplay_intro_rules.h): the skip check sub_00088B90 sees every button as held since the
 * update before. The ports read as they were afterwards. The pads are polled on a timer, up to several updates ahead, so
 * leaving the press out there (intro_pad) could not promise this. Every kind of lockstep match and its watchers come
 * through here; offline play does not.
 *   RECOMP_TEST_INTRO_FIRST_TICK=<player index> (tests only): on that PC a press lands exactly in the first update of
 *   every fighter's intro.
 *   RECOMP_TEST_INTRO_HOLD=0 (tests only): presses count there, as until build 129 (with the first: the desync on demand). */
void netplay_fighters_intro(void (*tick)(void))
{
    static uint32_t held, scene, told, gave_up;
    static int hold_on = -1, test = -2;
    uint32_t cur, at, flags, k, was[4][2];
    int hold, pressed = 0;
    if (!intro_window() || MEM32(G_LOGIC_STATE) != 3u || !(at = scene_data(cur = MEM32(G_SCENE_CUR)))) { tick(); return; }
    if (hold_on < 0) hold_on = !(getenv("RECOMP_TEST_INTRO_HOLD") && !atoi(getenv("RECOMP_TEST_INTRO_HOLD")));
    if (test == -2) test = getenv("RECOMP_TEST_INTRO_FIRST_TICK") ? atoi(getenv("RECOMP_TEST_INTRO_FIRST_TICK")) : -1;
    if (cur != scene || !g_intro_updates) { held = 0; scene = cur; }
    flags = MEM32(at);
    hold = intro_hold_press(&held, flags, MEM8(at + 0x81u) != 0) && hold_on;
    if (!(flags & INTRO_SCENE_RAN) && held >= INTRO_HOLD_MAX && gave_up != N.match) {
        gave_up = N.match;
        fprintf(stderr, "[NETPLAY] fighters' intro: scene %u is loaded and does not run; the skip counts again\n", cur);
    }
    for (k = 0; k < 4u; k++) {
        uint32_t h = pad_history(k);
        was[k][0] = h ? MEM32(h + 0x84u) : 0;
        was[k][1] = h ? MEM32(h + 0x88u) : 0;
    }
    for (k = 0; k < 4u; k++) {
        uint32_t h = pad_history(k);
        if (!h) continue;
        if (test >= 0 && test == N.pos && !(flags & INTRO_SCENE_RAN) && k == (uint32_t)intro_port()) {
            MEM32(h + 0x84u) |= 0xF0u;      /* the face buttons, not down in the update before */
            MEM32(h + 0x88u) &= ~0xF0u;
        }
        if (MEM32(h + 0x84u) & ~MEM32(h + 0x88u) & 0xF0u) pressed = 1;
        if (hold) MEM32(h + 0x88u) |= MEM32(h + 0x84u);
    }
    tick();
    for (k = 0; k < 4u; k++) {
        uint32_t h = pad_history(k);
        if (h) { MEM32(h + 0x84u) = was[k][0]; MEM32(h + 0x88u) = was[k][1]; }
    }
    if (pressed && !(flags & INTRO_SCENE_RAN) && MEM8(at + 0x81u) && told != N.match) {
        told = N.match;
        fprintf(stderr, "[NETPLAY] fighters' intro: a press in the first update of scene %u %s (match %08X)\n", cur,
                hold ? "did not count" : "counted", N.match);
    }
}

/* Created fighters' intro and victory clips, the same on every PC. A stock fighter has one intro
 * clip; a created fighter (fighter.xml id 87 and up) plays one of five, and the match load picks
 * them per slot (sub_00035ED0: 0x33E9E8 + 4*slot, and the victory clip at 0x340370) from the global
 * generator 0x33DB5C, which is seeded from the wall clock at boot and drawn at host timing. So
 * every PC picked its own: the intro speech of a two-copy test was 537i2 on one and 537i4 on the
 * other, the skipped intros left the fighters in different poses, and the positions parted by
 * ulps within the first seconds (the created-fighter desync of build 38: every real match, 2 in 7
 * on one PC; stock fighters never). sub_00087AF0 reads the slot's value when the intro starts
 * (sub_00035F40) and the victory clip at the end (sub_00035F50). In a lockstep match every PC
 * writes values made from the match's number at the start of every update instead. */
#define INTRO_VARIANTS  0x0033E9E8u     /* 4 x u32, 0..4 */
#define WIN_VARIANT     0x00340370u
static void intro_variants(void)
{
    static uint32_t told;
    uint32_t want[5], i, differ = 0;
    if (!N.lockstep || N.resim) return;
    for (i = 0; i < 5; i++) want[i] = mix32(N.match ^ mix32(0x1E7A0000u + i)) % 5u;
    for (i = 0; i < 4; i++) differ |= MEM32(INTRO_VARIANTS + 4u * i) != want[i];
    differ |= MEM32(WIN_VARIANT) != want[4];
    if (!differ) return;
    if (told != N.match) {
        told = N.match;
        fprintf(stderr, "[NETPLAY] created fighters' clips: this PC picked %d %d %d %d / %d, every PC plays %u %u %u %u / %u "
                "(match %08X, step %u)\n", (int)MEM32(INTRO_VARIANTS), (int)MEM32(INTRO_VARIANTS + 4u),
                (int)MEM32(INTRO_VARIANTS + 8u), (int)MEM32(INTRO_VARIANTS + 12u), (int)MEM32(WIN_VARIANT),
                want[0], want[1], want[2], want[3], want[4], N.match, N.step);
    }
    for (i = 0; i < 4; i++) MEM32(INTRO_VARIANTS + 4u * i) = want[i];
    MEM32(WIN_VARIANT) = want[4];
}

/* What another player's port reads before the fight. */
static void intro_pad(int slot, XBOX_INPUT_STATE *state)
{
    static int play = -1, test = -2;
    static uint32_t told;
    int press;
    if (play < 0) play = getenv("RECOMP_NETPLAY_INTROS") && !strcmp(getenv("RECOMP_NETPLAY_INTROS"), "play");
    if (test == -2) test = getenv("RECOMP_TEST_INTRO_PRESS") ? atoi(getenv("RECOMP_TEST_INTRO_PRESS")) : -1;
    if (!intro_window()) return;
    if (play) {
        if (test == N.pos && slot == intro_port() && g_intro_state == 3u) {
            state->Gamepad.bAnalogButtons[0] = 255;
            state->dwPacketNumber++;
        }
        return;
    }
    press = (g_intro_state == 1u || g_intro_state == 3u) && slot == intro_port() && !(g_intro_updates & 1u);
    memset(&state->Gamepad, 0, sizeof(state->Gamepad));
    state->dwPacketNumber = 0x40000000u + (g_intro_state << 8) + (uint32_t)press;
    if (!press) return;
    state->Gamepad.bAnalogButtons[0] = 255;
    if (told != N.match) {
        told = N.match;
        fprintf(stderr, "[NETPLAY] skipping the intros on every PC (match %08X)\n", N.match);
    }
}

static DWORD remote_slot_state(int slot, XBOX_INPUT_STATE *state)
{
    if (N.watching) {
        /* Spectator mode: the players' live pads are not here (the relay sends a spectator only the
         * lockstep's entries), so their ports read at rest; through the summary and the results,
         * which this game goes through by itself, player 1's port taps A (100 ms every 500 ms). */
        /* RECOMP_TEST_SPEC_SLOW_MS=<ms> (tests only): the taps begin that much later, so the players
         * choose their rematch before this PC's reward screen saves (F9 fe1b81's order) */
        static int slow = -1;
        ULONGLONG since = N.spec_results;
        if (slow < 0) slow = getenv("RECOMP_TEST_SPEC_SLOW_MS") ? atoi(getenv("RECOMP_TEST_SPEC_SLOW_MS")) : 0;
        if (since && slow > 0) since = GetTickCount64() - since < (ULONGLONG)slow ? 0 : since + (ULONGLONG)slow;
        if (slot < 0 || cpu_slot(slot)) return ERROR_DEVICE_NOT_CONNECTED;
        memset(state, 0, sizeof(*state));
        state->dwPacketNumber = 1;
        if (since && slot == 0 && (!N.spec_menu || N.spec_leave) && !N.hill_watch) {   /* not on the Rematch menu while it waits */
            ULONGLONG t = GetTickCount64() - since;
            int down = t % 500u < 100u;
            if (down) state->Gamepad.bAnalogButtons[0] = 255;
            state->dwPacketNumber = 2u + (DWORD)(t / 500u) * 2u + (DWORD)down;
        }
        if (N.lockstep) intro_pad(slot, state);
        return ERROR_SUCCESS;
    }
    if (N.state != NETPLAY_CONNECTED || !N.lockstep || slot < 0 || cpu_slot(slot) || slot == local_port())
        return ERROR_DEVICE_NOT_CONNECTED;
    if (N.on_results) {
        /* The summary and the results menu are each player's own. With the other players' live pads
         * on their ports, every press went to every PC's menu: one player's way through the summary
         * moved the other's Rematch/No cursor or chose for them (two-copy rematch tests, 2026-11-02:
         * each copy's one cursor press undid the other's, and both went back to the room). */
        memset(state, 0, sizeof(*state));
        state->dwPacketNumber = 1;
        return ERROR_SUCCESS;
    }
    EnterCriticalSection(&g_cs);
    state->dwPacketNumber = N.remote_packet[fpos(slot)];
    state->Gamepad = N.remote_pad[fpos(slot)];
    LeaveCriticalSection(&g_cs);
    intro_pad(slot, state);
    return ERROR_SUCCESS;
}

/* A hub match in lockstep: the title reads its pause (START) straight from the controllers, not
 * from the agreed inputs, so a press paused one game of the room only (and the other PCs saw it
 * on that player's port, through the live pads, and opened the pause there as that player): the
 * games parted, or a player kept everyone waiting. A port that read as unplugged mid-fight brought
 * up "Controller Disconnected" on one PC the same way. While a hub match runs, START reaches no
 * controller and every port reads as plugged in (players' Discord reports, 2026-10-22). */
#define REST_ONLY 0x0400      /* no Xbox button: the other ports read as pads at rest, START works */
static void fight_input(void)
{
    static LONG on = -1;
    /* the match itself, not the menus before it; once the other players are gone (it goes on
     * offline) their ports stay plugged-in pads at rest: unplugged, they brought up "Controller
     * Disconnected - port 2" mid-fight, which only that port's START closes (players' reports,
     * 2026-10-23); this PC's START works again then, to pause and quit */
    LONG want = !N.lobby || !N.match_seen ? 0 : N.lockstep ? 0x0010 : N.match_live ? REST_ONLY : 0;
    if (InterlockedExchange(&on, want) != want)
        xbox_HostInputSetNetplayFight((WORD)want);
}

static void assign_input(int on)
{
    unsigned mask = 0;
    int i, local = N.pos, free_port;
    if (!on) { xbox_HostInputSetNetplay(0, 0, 0, NULL); fight_input(); return; }
    /* a spectator drives no fighter: its own pad goes on the first port no player uses. With four
     * players it sits on the fourth port until the venue has loaded (the menus and the title before it
     * still take its presses) and from then on no port at all (build 84, toolkit: local slot -1; the
     * load point calls this again). Until build 83 it stayed on the fourth port, whose reads before the
     * first step (the intros) were this PC's own presses instead of that fighter's: the watcher's picture
     * parted from the fighters' (build 71), so fights of four were not watched live and an FFA rotation
     * room's waiting players never saw a fight (Kirito, 2026-11-15). */
    for (free_port = 0; free_port < 4 && !cpu_slot(free_port); free_port++) {}
    if (local < 0) local = free_port < 4 ? free_port : N.load_done ? -1 : 3;
    else local = local_port();
    for (i = 0; i < 4; i++)         /* fighter slots 4..7 (8-way) have no port: their entries go into their rows */
        if (!cpu_slot(i) && i != local) mask |= 1u << i;
    xbox_HostInputSetNetplayMulti(1, local, mask, remote_slot_state);
    fight_input();
}

static void reset_remote_pads(void)
{
    EnterCriticalSection(&g_cs);
    memset(N.remote_pad, 0, sizeof(N.remote_pad));
    memset(N.remote_seq, 0, sizeof(N.remote_seq));
    LeaveCriticalSection(&g_cs);
}

static void become_connected(void)
{
    if (!N.lobby) {
        N.eight = 0;
        N.match_count = N.step = 0;
        memset(N.in_tag, 0, sizeof(N.in_tag));
    }
    memset(N.seeds, 0, sizeof(N.seeds));
    N.desync = 0;
    InterlockedExchange(&N.state, NETPLAY_CONNECTED);
    InterlockedExchange(&N.lockstep, 1);
    assign_input(1);
    if (N.lobby) {
        N.vs_end = 0;
        N.vs_start = GetTickCount64();      /* the versus screen, until the fight is under way */
    }
    if (N.lobby && N.watching)
        set_status("Watching a match of %d players. It starts by itself.", N.players);
    else if (N.lobby)
        set_status("Match found: %d players, you are player %d. It starts by itself.", N.players, N.pos + 1);
    else
        set_status("Connected to %s. You are player %d. Both choose Versus; player 1 picks first.",
                   N.peer_name[0] ? N.peer_name : "the other player", N.pos + 1);
}

static void lose_peer(const char *why)
{
    InterlockedExchange(&N.lockstep, 0);
    assign_input(0);
    SetEvent(N.arrived);
    if (N.creating && !N.stop) {
        InterlockedExchange(&N.state, NETPLAY_WAITING);
        N.acked = 0;
        set_status("%s Room %s is open again; waiting for a player.", why, N.room);
    } else {
        InterlockedExchange(&N.state, NETPLAY_FAILED);
        set_status("%s", why);
    }
}

/* The hub match is over for this PC: tell the server and go back to the room. */
/* The contiguous window's use (64 MiB: textures, vertex data, rollback's audio arena) at a match's
 * start and end: when it runs dry the game draws with buffers it did not get (white blocks, the
 * announcer word sheet). Reports from build 19 showed it full at a second match's start. */
extern uint32_t xbox_ContiguousLiveBytes(void);
extern uint32_t xbox_ContiguousAllocatedBytes(void);
static void log_contiguous(const char *when)
{
    fprintf(stderr, "[MEM] contiguous memory %s: %.1f MB in use, %.1f MB reached\n", when,
            xbox_ContiguousLiveBytes() / 1048576.0, xbox_ContiguousAllocatedBytes() / 1048576.0);
}

static void rematch_declined(void);

static void disarm_crash_report(void);
static void spec_play_summary(void);

/* A fighter's lockstep waits mid-fight (build 70, for the hill watchers' tests: a watcher must never hold
 * the fighters up): waits of 100 ms or more for another player's entries once the fight is under way, and
 * the longest, logged when the match ends for this PC. */
/* Build 78: also the fight's pacing (every normal fight step while the phase word says fighting): how many
 * steps waited for another player's entries (any wait, and 8 ms or more), the wait in all, the gaps between
 * two steps over 20 and 33 ms, and the steps per second. Build 121: a gap in which the game itself went on
 * without fight steps (the scene of a fighter going BLAZIN', 4.2 s each, the fight's clock stands too) is a scene and
 * no part of the pacing: it made "57 steps a second" of fights that ran at 60. And the frames, which are what
 * a player sees (frame_start.c): shown without a new step, and with two or more at once. */
static struct {
    unsigned n; ULONGLONG longest; int told;
    unsigned steps, waited, waited8, gap20, gap33;
    double wait_ms, wait_max, span_ms;
    LARGE_INTEGER last;
    unsigned gaph[64];              /* the gaps between two steps by whole ms ([63]: 63 ms or more) */
    unsigned idle, scenes;          /* game updates without a fight step since the last step; the scenes */
    double scene_ms;
    frame_counts frames0, frames;   /* the counts at the fight's first step, and since */
    unsigned late, ahead;           /* ticks let go by with input delay: a second step's entry not there; waitsync_step */
} g_fight_waits;
#define SCENE_UPDATES 30u           /* half a second of the game going on without the fight */

/* The fight's steps a second, its scenes left out. */
static unsigned fight_step_us(void)      /* the usual length of a step on this PC: the frame's start to the step's end */
{
    return g_fight_waits.frames.stepped ? (unsigned)(g_fight_waits.frames.step_us / g_fight_waits.frames.stepped) : 0;
}

static double fight_sps(void)
{
    return g_fight_waits.span_ms > 0 && g_fight_waits.steps > g_fight_waits.scenes
               ? (g_fight_waits.steps - 1 - g_fight_waits.scenes) * 1000.0 / g_fight_waits.span_ms : 0.0;
}

/* The gap (ms) under which `pct` percent of the fight's step gaps fall. */
static int fight_gap_pct(int pct)
{
    unsigned total = 0, run = 0;
    int i;
    for (i = 0; i < 64; i++) total += g_fight_waits.gaph[i];
    if (!total) return 0;
    for (i = 0; i < 64; i++) {
        run += g_fight_waits.gaph[i];
        if (run * 100u >= total * (unsigned)pct) return i + 1;
    }
    return 64;
}

/* Once per fight of this PC's own, at its decision or its end: a hill fighter's game is often taken
 * straight to its next fight (the deferred START) without end_hub_match. */
static void fight_waits_log(void)
{
    if (g_fight_waits.told || N.watching || !N.fighting_seen) return;
    g_fight_waits.told = 1;
    fprintf(stderr, "[NETPLAY] fight waits: %u of 100 ms or more mid-fight, the longest %llu ms\n", g_fight_waits.n,
            (unsigned long long)g_fight_waits.longest);
    if (g_fight_waits.late || g_fight_waits.ahead)
        fprintf(stderr, "[NETPLAY] fight pacing: %u ticks let go by, the next step's entries not there, %u after waits\n",
                g_fight_waits.late, g_fight_waits.ahead);
    if (g_fight_waits.steps > 1)
        fprintf(stderr, "[NETPLAY] fight pacing: %u steps in %.1f s (%.1f a second, delay %d, %s), %u waited (%u of 8 ms "
                "or more, %.0f ms in all, the longest %.1f ms), step gaps over 20 ms %u, over 33 ms %u, p50/p95/p99 under "
                "%d/%d/%d ms; %u scenes (%.1f s) left out; %u frames, %u without a step, %u with two or more; "
                "a step takes %.1f ms, the frames' start cut back %u times\n",
                g_fight_waits.steps, g_fight_waits.span_ms / 1000.0, fight_sps(), N.delay,
                N.rb_on ? "rollback" : "lockstep", g_fight_waits.waited, g_fight_waits.waited8, g_fight_waits.wait_ms,
                g_fight_waits.wait_max, g_fight_waits.gap20, g_fight_waits.gap33, fight_gap_pct(50), fight_gap_pct(95),
                fight_gap_pct(99), g_fight_waits.scenes, g_fight_waits.scene_ms / 1000.0, g_fight_waits.frames.all,
                g_fight_waits.frames.still, g_fight_waits.frames.jump, fight_step_us() / 1000.0, g_fight_waits.frames.cut);
}

static void end_hub_match(const char *why)
{
    log_contiguous("at the match end");
    rematch_declined();         /* whoever waits on the rematch screen goes back to the room too */
    InterlockedExchange(&N.lockstep, 0);
    assign_input(0);
    SetEvent(N.arrived);
    disarm_crash_report();
    if (N.match_seen) fight_waits_log();
    memset(&g_fight_waits, 0, sizeof(g_fight_waits));
    if (N.tower_match) {    /* Team Tower Online: the floor is over here (its RESULT was made: koth_check_result) */
        N.tower_match = 0;
        towers_online_floor(0, 0, 0, 0, 0, 0, 0);
    }
    N.match_live = N.match_seen = 0;
    N.over_pending = 1;
    if (N.watching) {
        spec_play_summary();
        if (N.hill_watch)
            fprintf(stderr, "[NETPLAY] watching: back on the hill screen (%s)\n", N.hill_leave_why ? N.hill_leave_why : "the fight ended");
        N.watching = 0;         /* a spectator's match counts for nobody: no OVER */
        N.hill_watch = N.hill_leave = N.hill_called = 0;
        N.hill_leave_why = NULL;
        N.pos = 0;
    } else {
        request(T_OVER, NULL, 0);
    }
    InterlockedExchange(&N.state, NETPLAY_LOBBY);
    set_status("%s", why);
}

/* ---- what arrives -------------------------------------------------------------- */

/* ---- spectator mode: every entry of the watched match, and the checksums ----------
 *
 * A spectator keeps every player's entries of the match it watches, not only the players' ring of
 * RING steps: its venue may load seconds after theirs, and it then runs the fight from step 1 that
 * much later. In chunks of SPEC_CHUNK steps, allocated as the fight goes on, up to SPEC_CHUNKS (30
 * minutes). The players' checksums are kept SPEC_HASHES checkpoints back (a minute), its own too:
 * a spectator can run a few steps ahead of a player's checksum (it gets the entries `delay` steps
 * early) as well as far behind. docs/research/spectator-mode.md 5. Under g_cs. */
#define SPEC_CHUNK  4096u
#define SPEC_CHUNKS 27u
#define SPEC_HASHES 64u
#define SPEC_DELAY_WAIT_MS 20000    /* the sync point: how long a spectator waits for the players' delay */
typedef struct { uint32_t match[SPEC_CHUNK]; uint8_t e[SPEC_CHUNK][ENTRY]; } SpecChunk;
static SpecChunk *g_spec[MAXP][SPEC_CHUNKS];
static NetCheck g_spec_rh[MAXP][SPEC_HASHES], g_spec_lh[SPEC_HASHES];
static unsigned g_hash_matches;     /* checksums compared and equal, this session */
static void hill_stop_watching(const char *why);
static void desync_detail(const NetCheck *mine, const NetCheck *theirs);
/* late watching (netplay_late_watch.h) */
static void feed_reset(void);
static void feed_tick(ULONGLONG now);
static void on_feed(const uint8_t *b, int len);
static int feed_offered(void);
static int viewer_here(void);
static int viewer_feed_ended(void);
static int viewer_buffer_steps(uint32_t s);
static void on_viewers(const uint8_t *b, int len);
static void spec_sum_put(int from, uint32_t match, uint32_t step, uint32_t hash);
static void spec_sums_due(uint32_t s);
static void spec_catch_begin(uint32_t match);
static void spec_catch_up(void);
static void spec_rearm(void);

/* The spectator's playback buffer. The players' entries reach a spectator unevenly (each player's
 * own path through the relay, a rollback player's entries as it plays), and a spectator that plays
 * each step the moment its entries are here stops whenever one is late, then goes on. So at the start
 * of the fight and after every such stop the spectator waits until it holds `spec_buffer_steps()`
 * steps beyond the one it plays (bounded, SPEC_FILL_MS), and from there plays one step a frame: an
 * entry later by less than that buffer no longer stops it. RECOMP_SPECTATE_BUFFER=<steps> (0: none,
 * as before). The counts are logged when the match ends for this PC. */
#define SPEC_FILL_MS 400
static struct { unsigned steps, stalls, stalls_after, fills, fills_short; double stall_ms, stall_ms_after, fill_ms; int fill_due; } g_spec_play;

static int spec_buffer_steps(void)
{
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("RECOMP_SPECTATE_BUFFER");
        n = e && *e ? atoi(e) : 6;
        if (n < 0) n = 0;
        if (n > 30) n = 30;
    }
    return n;
}

static void spec_play_summary(void)
{
    if (!g_spec_play.steps) return;
    fprintf(stderr, "[NETPLAY] watching: %u steps played, %u stop(s) for late entries in the fight (%.0f ms) and %u after "
            "the decision (%.0f ms), %u buffer fill(s) of %d steps (%.0f ms, %u not full)\n", g_spec_play.steps,
            g_spec_play.stalls, g_spec_play.stall_ms, g_spec_play.stalls_after, g_spec_play.stall_ms_after,
            g_spec_play.fills, spec_buffer_steps(), g_spec_play.fill_ms, g_spec_play.fills_short);
    memset(&g_spec_play, 0, sizeof(g_spec_play));
}

static void spec_reset(void)
{
    unsigned i, c;
    memset(&g_spec_play, 0, sizeof(g_spec_play));
    g_spec_play.fill_due = 1;           /* the fight's first steps: fill the buffer first */
    for (i = 0; i < MAXP; i++)
        for (c = 0; c < SPEC_CHUNKS; c++)
            if (g_spec[i][c]) memset(g_spec[i][c]->match, 0, sizeof(g_spec[i][c]->match));
    memset(g_spec_rh, 0, sizeof(g_spec_rh));
    memset(g_spec_lh, 0, sizeof(g_spec_lh));
    feed_reset();
}

static void spec_store(int from, uint32_t match, uint32_t s, const uint8_t *e)
{
    uint32_t c = s / SPEC_CHUNK;
    SpecChunk *k;
    if (from < 0 || from >= MAXP || !s || c >= SPEC_CHUNKS) return;
    if (!g_spec[from][c] && !(g_spec[from][c] = (SpecChunk *)calloc(1, sizeof(SpecChunk)))) return;
    k = g_spec[from][c];
    memcpy(k->e[s % SPEC_CHUNK], e, ENTRY);
    k->match[s % SPEC_CHUNK] = match;
}

/* Player `pos`'s entry for step s of the running match into out (NULL: only whether it is here). */
static int spec_entry(int pos, uint32_t s, uint8_t *out)
{
    uint32_t c = s / SPEC_CHUNK;
    SpecChunk *k;
    if (pos < 0 || pos >= MAXP || c >= SPEC_CHUNKS || !(k = g_spec[pos][c]) || k->match[s % SPEC_CHUNK] != N.match)
        return 0;
    if (out) memcpy(out, k->e[s % SPEC_CHUNK], ENTRY);
    return 1;
}

/* Compare this PC's checksum of checkpoint slot k with every player's, once each. */
static void spec_compare(unsigned k)
{
    const NetCheck *l = &g_spec_lh[k];
    int i;
    for (i = 0; i < MAXP; i++) {
        NetCheck *r = &g_spec_rh[i][k];
        if (!l->step || r->step != l->step || r->match != l->match) continue;
        if (r->hash != l->hash) {
            if (!N.desync) {
                N.desync = 1;
                N.desync_step = l->step;
                fprintf(stderr, "[NETPLAY] desync in match %08X at step %u (local %08X, remote %08X; this PC watches, "
                        "player %d)\n", l->match, l->step, l->hash, r->hash, i + 1);
                if (r->has_parts) desync_detail(l, r);
                if (N.hill_watch) {     /* build 70: a wrong picture is not worth watching; back to the hill */
                    InterlockedExchange(&N.lockstep, 0);
                    hill_stop_watching("out of sync");
                    toast(8000, "This picture went out of sync with the fighters' (their fight is not affected): back to the hill screen.");
                } else
                toast(8000, "This picture went out of sync with the players' (their match is not affected).");
            }
        } else if (++g_hash_matches % 10 == 0) {
            fprintf(stderr, "[NETPLAY] in step: %u checksums compared and equal (match %08X, step %u)\n",
                    g_hash_matches, l->match, l->step);
        }
        r->step = 0;    /* compared */
    }
}

static void spec_remote_hash(int from, const NetCheck *in)
{
    unsigned k;
    if (from < 0 || from >= MAXP || !in->step || in->step % HASH_EVERY) return;
    if (N.watching && feed_offered()) spec_sum_put(from, in->match, in->step, in->hash);
    k = (in->step / HASH_EVERY) % SPEC_HASHES;
    g_spec_rh[from][k] = *in;
    spec_compare(k);
}

static unsigned g_steps_rx[MAXP], g_steps_last[MAXP];
static ULONGLONG g_steps_at[MAXP];          /* when each player's latest STEPS arrived (GetTickCount64) */
#define SILENT_OWN_MS 4000                 /* nobody heard this long: this PC's own connection (give-up notice) */
static uint32_t g_steps_match[MAXP];       /* the match of each player's latest STEPS: 0 or older while it still loads */

/* ---- the resend window (build 109, community/connection-report-2026-11-22.md, fight-resume-design.md 2.3) ----
 *
 * Every STEPS packet repeats the sender's last REDUNDANT entries, and nothing older ever went again. A PC
 * that lost a burst of packets (Wi-Fi, a short cut of its downlink) lacked entries the other PC had sent
 * before its window: in rollback the other one is up to delay + RB_AHEAD steps ahead, in lockstep up to
 * the delay, and its window started 2 x delay + 1 (lockstep) to 2 x delay + 8 (rollback) steps past the
 * entry the first PC waited for. Both kept sending, both waited, and after STALL_LIMIT_MS each named the
 * other as gone: 83% of the "games disagree on who left" endings (connection report, 1.3-2% of fights).
 *
 * Now every STEPS packet ends with what this PC holds of every other player's entries: after the entries
 * the byte ACK_MARK, a count, and per player its position and the step H up to which this PC has all its
 * entries of the match. A PC whose entries a player lacks (H below its window) and whose packets kept saying
 * the same H for ACK_STUCK_MS (they arrive, so that player is there and does lack them; a PC that hears
 * nothing has no news, not a loss) sends a resend packet from H + 1 (at most RESEND_MAX entries: 10 + 32 x 32 + trailer is
 * far below MaxPayload), as often as RESEND_GAP_MS, before its normal packet. The bound above is at most
 * 2 x 11 + 1 = 23 in lockstep and 2 x 10 + 8 = 28 in rollback, so one resend closes any gap.
 *
 * Compatible both ways without a CAPS bit: the trailer is its own version mark. Every build's store_steps
 * reads `count` entries and ignores the bytes after them (since build 1, ed14dc85), and so does the
 * relay's recording (record.go) and a spectator; a PC resends only to a player whose packets carry the
 * trailer (g_peer_acks), so a match with an older build keeps the old window. */
#define ACK_MARK       0xACu
#define RESEND_MAX     32
#define ACK_STUCK_MS   250
#define ACK_FRESH_MS   1000           /* ... and the last of them came this recently */
#define RESEND_GAP_MS  50
static uint32_t g_have[MAXP], g_have_match;        /* under g_cs: each player's entries held, contiguous (have_of) */
static uint32_t g_peer_ack[MAXP], g_peer_ack_match[MAXP];  /* each player's H of this PC's entries (its trailer) */
static ULONGLONG g_peer_ack_at[MAXP];               /* when that H last changed */
static ULONGLONG g_peer_ack_seen[MAXP];             /* when a packet of that player last said it (changed or not) */
static int g_peer_acks[MAXP];                       /* that player's STEPS carry the trailer (build 109+) */
static ULONGLONG g_last_resend;
/* this match's connection facts (the "conn" of the reports, net_json): STEPS packets and the last step from
 * each player, resend packets sent and entries in them, entries that came in a resend, the give-up's numbers */
static struct {
    unsigned rx[MAXP], resends, resent, refilled, stalls;
    uint32_t last[MAXP];
    uint32_t gave_need, gave_late_pos, gave_relay_ms, gave_peer_ms;
    int gave;
} g_conn;

/* Build 117, the frame advantage (netplay_feel_rules.h): from each player's newest normal STEPS packet of this
 * match, its newest entry and the newest of this PC's entries it held then. A resend packet (its last entry is an
 * older one) does not count. Under g_cs. */
static uint32_t g_sync_last[MAXP], g_sync_ack[MAXP], g_sync_match[MAXP];
static NetSync g_sync;

static int entry_known(int i, uint32_t t);

/* Under g_cs: the step up to which this PC has every entry of player i for this match (steps up to the delay
 * have none: they are at rest). */
static uint32_t have_of(int i)
{
    uint32_t h;
    int n;
    if (i < 0 || i >= MAXP) return 0;
    if (g_have_match != N.match) { memset(g_have, 0, sizeof(g_have)); g_have_match = N.match; }
    h = g_have[i] > (uint32_t)N.delay ? g_have[i] : (uint32_t)N.delay;
    for (n = 0; n < RING / 2 && entry_known(i, h + 1); n++) h++;
    g_have[i] = h;
    return h;
}

/* ---- a player gone mid-fight while two or more stay -------------------------------------------
 *
 * One player of a four-player Free for All left mid-fight: each PC that stayed dropped out of the
 * lockstep and finished the fight offline, so every player saw the other two stand still and quit
 * within seconds (EU relay log, 2026-11-07). With two or more players left, the lockstep goes on
 * among them and the gone player's port reads at rest from a step every PC agrees on: each sends a
 * P_GONE with the last step of that player's entries it has (with every one before it) and those
 * entries; the port rests from the step after the highest. A PC runs no step past its own number
 * meanwhile, and none ran one past it before (it had no entry for it), so no PC used a real entry
 * where another uses the rest one; the entries the others still lack come in the P_GONE. With one
 * player left (One on One, King of the Hill) the match finishes offline, as before. */
static void report_left(uint32_t left);

static int gone_old_way(void)       /* RECOMP_NETPLAY_LEAVER=offline (tests): the old way, for comparison */
{
    static int v = -1;
    if (v < 0) v = getenv("RECOMP_NETPLAY_LEAVER") && !strcmp(getenv("RECOMP_NETPLAY_LEAVER"), "offline");
    return v;
}

/* Under g_cs: whether the players of `mask` can be gone while the others go on in lockstep. */
static int gone_can_go_on(uint32_t mask)
{
    int i, stay = 0;
    if (!N.lobby || N.watching || (N.koth_match && !N.rot_match) || N.players < 3 || N.pos < 0 || N.pos >= N.players ||
        (mask >> N.pos & 1) || gone_old_way())
        return 0;
    for (i = 0; i < N.players && i < MAXP; i++)
        if (!((N.gone_mask | mask) >> i & 1)) stay++;
    return stay >= 2;
}

/* Under g_cs: player i's entry for step t of this match is here and may be used. A gone player's
 * entries count only up to the step this PC said it has, until the step its port rests from is agreed
 * (then the ring holds the rest entries from that step on, gone_fill). */
static int entry_known(int i, uint32_t t)
{
    uint32_t k = t % RING;
    if (N.in_tag[i][k] != t + 1 || N.in_match[i][k] != N.match) return 0;
    if ((N.gone_mask >> i & 1) && !N.gone_from[i] && t > N.gone_have[i]) return 0;
    return 1;
}

/* Under g_cs: the last step of player i's entries this PC has, with every step before it. */
static uint32_t gone_own_have(int i)
{
    uint32_t t, end;
    if (!N.match_seen) return 0;    /* the match is not loaded here yet: none used */
    t = N.rb_on && N.final_step + 1 < N.step ? N.final_step + 1 : N.step;
    if (t < 1) t = 1;
    for (end = t + RING / 2; t < end && (t <= (uint32_t)N.delay ||
         (N.in_tag[i][t % RING] == t + 1 && N.in_match[i][t % RING] == N.match)); t++) {}
    return t - 1;
}

/* Under g_cs: the agreed rest entries of the gone players into the ring, up to step upto. */
static void gone_fill(uint32_t upto)
{
    int i;
    uint32_t t;
    if (!N.match_seen) return;
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (!(N.gone_mask >> i & 1) || !N.gone_from[i]) continue;
        if (N.gone_fill_match[i] != N.match) {
            N.gone_fill_match[i] = N.match;
            N.gone_fill_next[i] = N.gone_from[i];
        }
        for (t = N.gone_fill_next[i]; t <= upto && t < N.gone_fill_next[i] + RING / 2; t++) {
            uint32_t k = t % RING;
            memset(N.in[i][k], 0, ENTRY);
            N.in_tag[i][k] = t + 1;
            N.in_match[i][k] = N.match;
        }
        N.gone_fill_next[i] = t;
    }
}

/* Under g_cs: the players of mask are gone; returns the ones that were not before. */
static uint32_t gone_mark(uint32_t mask, const char *how)
{
    uint32_t fresh = 0;
    int i, stay = 0;
    for (i = 0; i < N.players && i < MAXP; i++)
        if ((mask >> i & 1) && !(N.gone_mask >> i & 1) && i != N.pos) fresh |= 1u << i;
    if (!fresh) return 0;
    N.gone_mask |= fresh;
    for (i = 0; i < N.players && i < MAXP; i++) if (!(N.gone_mask >> i & 1)) stay++;
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (!(fresh >> i & 1)) continue;
        N.gone_from[i] = N.gone_heard[i] = 0;
        N.gone_have[i] = gone_own_have(i);
        N.rematch_want[i] = REMATCH_NO;     /* it is not there for a rematch: the results go back to the room */
        fprintf(stderr, "[NETPLAY] player %d is gone (%s) at step %u: the %d players left go on in lockstep, its port "
                "at rest from an agreed step (entries here up to step %u)\n", i + 1, how, N.step, stay, N.gone_have[i]);
    }
    N.gone_sent = N.gone_until = 0;         /* P_GONE at once */
    return fresh;
}

/* Under g_cs: agree each gone player's rest step once every player still here has said its own. */
static void gone_decide(void)
{
    int i, r;
    for (i = 0; i < N.players && i < MAXP; i++) {
        uint32_t need = 0, last;
        if (!(N.gone_mask >> i & 1) || N.gone_from[i]) continue;
        for (r = 0; r < N.players && r < MAXP; r++)
            if (r != N.pos && !(N.gone_mask >> r & 1)) need |= 1u << r;
        if ((N.gone_heard[i] & need) != need) continue;
        /* every P_GONE heard counts, also one of a player gone since: another PC may have heard it too */
        last = N.gone_have[i];
        for (r = 0; r < N.players && r < MAXP; r++)
            if ((N.gone_heard[i] >> r & 1) && N.gone_peer[i][r] > last) last = N.gone_peer[i][r];
        N.gone_from[i] = last + 1;
        N.gone_until = GetTickCount64() + GONE_REPEAT_MS;
        fprintf(stderr, "[NETPLAY] player %d's port rests from step %u on every PC (entries up to step %u here, %u at the "
                "most; this PC at step %u)\n", i + 1, N.gone_from[i], N.gone_have[i], last, N.step);
        gone_fill(N.step + RING / 4);       /* also over an entry of it that came out of order, past the step */
    }
}

/* This PC's P_GONE for every gone player: at once, then every GONE_RESEND_MS until GONE_REPEAT_MS after
 * the last rest step was agreed. */
static void gone_send(void)
{
    uint8_t p[15 + GONE_WINDOW * ENTRY];
    ULONGLONG now = GetTickCount64();
    int i, open = 0;
    if (!N.gone_mask || N.watching || !N.lockstep || !N.lobby || !N.match_live) return;
    for (i = 0; i < N.players && i < MAXP; i++) if ((N.gone_mask >> i & 1) && !N.gone_from[i]) open = 1;
    if ((!open && N.gone_until && now > N.gone_until) || (N.gone_sent && now - N.gone_sent < GONE_RESEND_MS)) return;
    N.gone_sent = now;
    for (i = 0; i < N.players && i < MAXP; i++) {
        uint32_t have, first, t;
        int count = 0;
        if (!(N.gone_mask >> i & 1)) continue;
        EnterCriticalSection(&g_cs);
        have = N.gone_have[i];
        first = have > GONE_WINDOW ? have - GONE_WINDOW + 1 : 1;
        p[0] = P_GONE;
        put32(p + 1, N.start_seed);
        put32(p + 5, N.match);
        p[9] = (uint8_t)i;
        put32(p + 10, have);
        for (t = first; have && t <= have; t++, count++) {
            uint32_t k = t % RING;
            if (N.in_tag[i][k] == t + 1 && N.in_match[i][k] == N.match) memcpy(p + 15 + count * ENTRY, N.in[i][k], ENTRY);
            else memset(p + 15 + count * ENTRY, 0, ENTRY);  /* the steps of the input delay: at rest anyway */
        }
        p[14] = (uint8_t)count;
        LeaveCriticalSection(&g_cs);
        send_data(p, 15 + count * ENTRY);
    }
}

/* Outside g_cs, after gone_mark: tell the others, say it, and report the leaver (report_left, once). */
static void gone_announce(uint32_t fresh, int report)
{
    int i;
    gone_send();
    for (i = 0; i < MAXP; i++)
        if (fresh >> i & 1)
            toast(10000, "%s left the fight: the rest fight on. It counts as their loss if they were signed in.",
                  player_name(i));
    if (report && N.fighting_seen && MEM32(G_MATCH_PHASE) < 2u) report_left(fresh);
    SetEvent(N.arrived);
}

/* P_GONE from player `from` (the network thread). */
static void on_gone(int from, const uint8_t *p, int len)
{
    uint32_t match, have, first, t;
    int who, count, i, me = 0;
    uint32_t fresh = 0;
    if (len < 15 || !N.lobby || !N.match_live || !N.start_seed || get32(p + 1) != N.start_seed) return;
    match = get32(p + 5); who = p[9]; have = get32(p + 10); count = p[14];
    if (len < 15 + count * ENTRY || who >= N.players || who >= MAXP || from >= N.players) return;
    EnterCriticalSection(&g_cs);
    if (who == N.pos) {
        me = N.lockstep && !N.watching;
    } else if (!N.watching) {
        if (!(N.gone_mask >> who & 1)) {
            if (!N.lockstep || !gone_can_go_on(1u << who)) { LeaveCriticalSection(&g_cs); return; }
            fresh = gone_mark(1u << who, "another player lost it");
        }
        if (!(N.gone_heard[who] >> from & 1))
            fprintf(stderr, "[NETPLAY] player %d has player %d's entries up to step %u (P_GONE)\n", from + 1, who + 1, have);
        first = have - (uint32_t)count + 1;
        for (i = 0, t = first; i < count; i++, t++) {
            uint32_t k = t % RING;
            if (t == 0 || t > have || (N.gone_from[who] && t >= N.gone_from[who])) continue;
            if (N.in_tag[who][k] == t + 1 && (N.in_match[who][k] == match || N.in_match[who][k] == N.match)) continue;
            memcpy(N.in[who][k], p + 15 + i * ENTRY, ENTRY);
            N.in_tag[who][k] = t + 1;
            N.in_match[who][k] = match;
        }
        N.gone_peer[who][from] = have;
        N.gone_heard[who] |= 1u << from;
        gone_decide();
    }
    LeaveCriticalSection(&g_cs);
    if (me) {
        fprintf(stderr, "[NETPLAY] player %d says this PC is gone (its entries up to step %u; here step %u): the fight "
                "goes on offline here\n", from + 1, have, N.step);
        InterlockedExchange(&N.lockstep, 0);
        fight_input();
        set_status("The other players lost your connection; the fight goes on offline.");
        toast(10000, "The other players lost your connection: the fight goes on offline here and can count as your "
              "loss. START quits.");
    }
    if (fresh) gone_announce(fresh, 1);
    SetEvent(N.arrived);
}

static void store_steps(int from, const uint8_t *p, int len)
{
    uint32_t match, last;
    int count, i;
    if (len < 9 || from < 0 || from >= MAXP) return;
    match = get32(p); last = get32(p + 4); count = p[8];
    g_steps_rx[from]++;
    g_steps_at[from] = GetTickCount64();
    g_steps_match[from] = match;
    g_steps_last[from] = last;
    if (len < 9 + count * ENTRY) return;
    EnterCriticalSection(&g_cs);
    if (match == N.match) {
        int t = 9 + count * ENTRY, j;
        g_conn.rx[from]++;
        if (last > g_conn.last[from]) g_conn.last[from] = last;
        /* build 109: the sender's trailer, what it holds of each player's entries (the resend window above) */
        if (len >= t + 2 && p[t] == ACK_MARK) {
            g_peer_acks[from] = 1;
            for (j = 0; j < p[t + 1] && t + 2 + j * 5 + 5 <= len; j++) {
                uint32_t h = get32(p + t + 3 + j * 5);
                if (p[t + 2 + j * 5] != N.pos) continue;
                if (g_sync_match[from] != match || (int32_t)(last - g_sync_last[from]) >= 0) {
                    g_sync_match[from] = match;
                    g_sync_last[from] = last;
                    g_sync_ack[from] = h;
                }
                if (g_peer_ack_match[from] != match || g_peer_ack[from] != h) {
                    g_peer_ack[from] = h;
                    g_peer_ack_match[from] = match;
                    g_peer_ack_at[from] = GetTickCount64();
                }
                g_peer_ack_seen[from] = GetTickCount64();
            }
        }
    }
    if (N.gone_mask >> from & 1) {      /* gone: its entries come in the P_GONE of the PCs that stay */
        LeaveCriticalSection(&g_cs);
        return;
    }
    for (i = 0; i < count; i++) {
        uint32_t s = last - (uint32_t)(count - 1 - i);
        uint32_t k = s % RING;
        if (s == 0) continue;
        if (count > REDUNDANT && match == N.match && (N.in_tag[from][k] != s + 1 || N.in_match[from][k] != match))
            g_conn.refilled++;          /* build 109: an entry that came in a resend */
        if (N.in_tag[from][k] != s + 1 && P.phase >= P2P_PUNCHING) {     /* P2P: which path brought it first */
            if (g_rx_direct) P.first_direct++;
            else P.first_relay++;
        }
        memcpy(N.in[from][k], p + 9 + i * ENTRY, ENTRY);
        N.in_tag[from][k] = s + 1;
        N.in_match[from][k] = match;
        if (N.watching) spec_store(from, match, s, p + 9 + i * ENTRY);
    }
    LeaveCriticalSection(&g_cs);
    SetEvent(N.arrived);
}

/* Which part of the checksum differs: a fighter (a player's or a CPU's), the CPU fighters'
 * generators, or the rest; since build 35 (both sides) also which raw word, here and there, and
 * whether the pre-fight generators and the crowd still agree. Early desyncs (steps 60-180, both
 * fighters, every generator equal) carried no more than "fighter 1, fighter 2" before. */
static void desync_detail(const NetCheck *mine, const NetCheck *theirs)
{
    char text[700];
    int fighters = N.fighters > N.players ? N.fighters : N.players;
    netcheck_parts_text(text, (int)sizeof(text), mine, theirs, fighters, N.players);
    fprintf(stderr, "[NETPLAY] desync detail: %s\n", text);
    if (netcheck_fields_text(text, (int)sizeof(text), mine, theirs, fighters))
        fprintf(stderr, "[NETPLAY] desync fields: %s\n", text);
}

/* Compare every checksum this PC and another have for the same match and step, once each. Only
 * the hash decides; the parts and fields say where the games parted. */
static void check_hashes(void)
{
    int i, j;
    for (i = 0; i < 16; i++)
        for (j = 0; j < REMOTE_HASHES; j++) {
            if (!N.local_hash[i].step || N.local_hash[i].match != N.remote_hash[j].match ||
                N.local_hash[i].step != N.remote_hash[j].step)
                continue;
            if (N.local_hash[i].hash != N.remote_hash[j].hash) {
                if (!N.desync) {
                    N.desync = 1;
                    N.desync_step = N.local_hash[i].step;
                    fprintf(stderr, "[NETPLAY] desync in match %08X at step %u (local %08X, remote %08X)\n",
                            N.local_hash[i].match, N.local_hash[i].step, N.local_hash[i].hash, N.remote_hash[j].hash);
                    if (N.remote_hash[j].has_parts) desync_detail(&N.local_hash[i], &N.remote_hash[j]);
                    toast(8000, "The games went out of sync: this match won't count.");
                }
            } else if (++g_hash_matches % 10 == 0) {
                fprintf(stderr, "[NETPLAY] in step: %u checksums compared and equal (match %08X, step %u)\n",
                        g_hash_matches, N.local_hash[i].match, N.local_hash[i].step);
            }
            N.remote_hash[j].step = 0;  /* compared */
        }
}

/* The game files a fight reads (fighters, moves, the CPU fighters' AI, the database Battle mode
 * takes each fighter's record from, and since build 72 the animation archives: the per-core banks
 * of wres_all.viv, the Blazins, the base motions and v2ta.viv, whose root motion moves the
 * fighters), as this PC has them: the override folder's copy where there is one (a mod). Two PCs
 * whose files differ play the same inputs differently, and the setup checks only default.xbe.
 * About 80 MB, read once on a background thread from the start of the game
 * (netplay_data_print_start). */
static const char *const k_fight_files[] = {
    "fighter.xml", "gamedata.xml", "gconfig.xml", "venue.xml", "assets\\gamecore.xml", "assets\\combs.xml",
    "assets\\ai\\ai.viv", "motion\\main_all.dat", "assets\\djv2.sod",
    "motion\\wres_all.viv", "motion\\blazin.viv", "motion\\base00.viv", "assets\\v2ta.viv",
};
static volatile uint32_t g_data_print;
static SRWLOCK g_data_print_lock = SRWLOCK_INIT;   /* held while a pass hashes; resets wait for it */
static char g_data_over[160];       /* the fight files read from the override folder, for the reports */

/* The toolkit's game-file redirect (kernel.h): a language mod's rebuilt copy of a file
 * (src/hooks/pc_language.c), which the game opens before the override folder's. */
#if defined(_WIN32)
extern BOOL (*g_xbox_game_file_redirect)(const char *relative, WCHAR *host_path, DWORD size);
#else
extern BOOL (*g_xbox_game_file_redirect)(const char *relative, char *host_path, DWORD size);
#endif

/* A fight file as the game opens it: a language mod's rebuilt copy, then the override folder's, then
 * the dump's. The print hashes what this opens, and the created-fighter check (created_fighter.c, the
 * database's table sizes) reads the same bytes, so two PCs with one print clamp a record alike. */
FILE *netplay_open_fight_file(const char *name, int *overridden)
{
    const char *data = getenv("DEFJAM_DATA");
    char path[MAX_PATH];
    FILE *f = NULL;
    *overridden = 0;
    /* A language mod that rebuilds one of these files changes what the fight reads: printed as
     * the game opens it, so two PCs with different such mods are told apart (a pack that only
     * translates text archives leaves the print alone). */
    if (g_xbox_game_file_redirect) {
#if defined(_WIN32)
        WCHAR wide[MAX_PATH];
        if (g_xbox_game_file_redirect(name, wide, MAX_PATH) && (f = _wfopen(wide, L"rb")) != NULL) *overridden = 1;
#else
        if (g_xbox_game_file_redirect(name, path, MAX_PATH) && (f = fopen(path, "rb")) != NULL) *overridden = 1;
#endif
    }
    if (!f && data && *data) {
        snprintf(path, sizeof(path), "%s\\override\\%s", data, name);
        if ((f = fopen(path, "rb")) != NULL) *overridden = 1;
    }
    if (!f) {
        snprintf(path, sizeof(path), "game\\%s", name);
        f = fopen(path, "rb");
    }
    return f;
}

static uint32_t file_print(const char *name, int *overridden)
{
    static uint8_t buf[65536];
    FILE *f = netplay_open_fight_file(name, overridden);
    uint64_t lane[4] = { 0xCBF29CE484222325ull, 0x84222325CBF29CE4ull, 0x6C62272E07BB0142ull, 0x07BB01426C62272Eull };
    uint64_t total = 0, x;
    uint32_t h;
    size_t got, i;
    if (!f) return 0;
    /* FNV-1a's step on four 64-bit lanes of 8-byte words, so wres_all.viv's 64 MB take tens of
     * milliseconds rather than a byte loop's few hundred; the bytes after a chunk's last full 32 go
     * into lane 0 one at a time. Little-endian on every platform the game runs on. */
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
        size_t full = got & ~(size_t)31;
        for (i = 0; i < full; i += 32) {
            uint64_t w[4];
            memcpy(w, buf + i, sizeof(w));
            lane[0] = (lane[0] ^ w[0]) * 0x100000001B3ull;
            lane[1] = (lane[1] ^ w[1]) * 0x100000001B3ull;
            lane[2] = (lane[2] ^ w[2]) * 0x100000001B3ull;
            lane[3] = (lane[3] ^ w[3]) * 0x100000001B3ull;
        }
        for (; i < got; i++) lane[0] = (lane[0] ^ buf[i]) * 0x100000001B3ull;
        total += got;
    }
    fclose(f);
    x = total * 0x9E3779B97F4A7C15ull;
    for (i = 0; i < 4; i++) {
        x ^= lane[i] + 0x9E3779B97F4A7C15ull + (x << 6) + (x >> 2);
        x = (x ^ (x >> 31)) * 0xBF58476D1CE4E5B9ull;
    }
    h = (uint32_t)(x ^ (x >> 32));
    return h ? h : 1;
}

/* The fight files' print is made when the network thread starts, which can be in the launcher, before
 * pc_language_start serves a language mod's rebuilt files: then it missed them. pc_language_start resets
 * it (waiting for a pass still hashing, so that pass cannot publish the stale print after the reset), and
 * the background pass started with the game, or the next P_RTT, makes it again with the redirect in place. */
void netplay_data_print_reset(void)
{
    AcquireSRWLockExclusive(&g_data_print_lock);
    g_data_print = 0;
    ReleaseSRWLockExclusive(&g_data_print_lock);
    cp_game_files_reset();      /* the created-fighter check reads the redirected copies too */
}

static void make_data_print(void)
{
    char text[640], over[160];
    int n = 0, o = 0;
    unsigned i;
    uint32_t h = 2166136261u;
    ULONGLONG began = GetTickCount64();
    over[0] = 0;
    for (i = 0; i < sizeof(k_fight_files) / sizeof(k_fight_files[0]); i++) {
        int overridden;
        uint32_t f = file_print(k_fight_files[i], &overridden);
        h = mix32(h ^ f);
        if (n < (int)sizeof(text)) n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%s %08X", i ? ", " : "", k_fight_files[i], f);
        if (overridden && o < (int)sizeof(over)) o += snprintf(over + o, sizeof(over) - (size_t)o, " %s", k_fight_files[i]);
    }
    {   /* build 86: the community fighters' side file (fighter_banks.h) where there is one: which record each number
         * binds to. It follows from the database for the same composer, so this only catches a mixed install; the
         * print of a PC without one is as before. */
        int overridden = 0;
        uint32_t f = file_print(FB_SIDE_FILE, &overridden);
        if (f) {
            h = mix32(h ^ f ^ 0x46464C46u);
            if (n < (int)sizeof(text)) n += snprintf(text + n, sizeof(text) - (size_t)n, ", %s %08X", FB_SIDE_FILE, f);
            if (overridden && o < (int)sizeof(over)) o += snprintf(over + o, sizeof(over) - (size_t)o, " %s", FB_SIDE_FILE);
        }
    }
    {   /* own move lists and their animation banks (fighter_moves.h), where there are any: root motion moves the
         * fighters, so two PCs must hold the same ones; the print of a PC without any is as before. */
        static const char *const k_own[2] = { FM_SIDE_FILE, FM_BANK_FILE };
        for (i = 0; i < 2; i++) {
            int overridden = 0;
            uint32_t f = file_print(k_own[i], &overridden);
            if (!f) continue;
            h = mix32(h ^ f ^ 0x464D5631u);
            if (n < (int)sizeof(text)) n += snprintf(text + n, sizeof(text) - (size_t)n, ", %s %08X", k_own[i], f);
            if (overridden && o < (int)sizeof(over)) o += snprintf(over + o, sizeof(over) - (size_t)o, " %s", k_own[i]);
        }
    }
    {   /* own Blazins: every archive the list names (the game uses no other); a missing one counts as 0 */
        uint8_t list[FM_BLAZIN_LIMIT];
        char path[32];
        int overridden = 0, count, k;
        size_t size = 0;
        FILE *f = netplay_open_fight_file(FM_BLAZIN_FILE, &overridden);
        if (f) { size = fread(list, 1, sizeof(list), f); fclose(f); }
        count = fighter_moves_blazin_entry(list, (uint32_t)size, -1);
        for (k = 0; k < count; k++) {
            int fighter = fighter_moves_blazin_entry(list, (uint32_t)size, k);
            uint32_t p;
            if (!fighter_moves_blazin_path(k, path, (int)sizeof(path))) continue;
            p = file_print(path, &overridden);
            h = mix32(h ^ p ^ mix32((uint32_t)fighter ^ 0x46425A31u));
            if (n < (int)sizeof(text)) n += snprintf(text + n, sizeof(text) - (size_t)n, ", %s %08X", path, p);
            if (overridden && o < (int)sizeof(over)) o += snprintf(over + o, sizeof(over) - (size_t)o, " %s", path);
        }
    }
    snprintf(g_data_over, sizeof(g_data_over), "%s", o ? over + 1 : "");
    g_data_print = h ? h : 1;
    fprintf(stderr, "[NETPLAY] game files %08X (%u ms): %s%s%s\n", g_data_print,
            (unsigned)(GetTickCount64() - began), text, o ? "; from the override folder:" : "", over);
}

/* The print, made once per reset: by the background pass started with the game, or by the first
 * caller before it (a later caller waits for that pass to end; nothing is hashed twice). */
static void data_print_ready(void)
{
    if (g_data_print) return;
    AcquireSRWLockExclusive(&g_data_print_lock);
    if (!g_data_print) make_data_print();
    ReleaseSRWLockExclusive(&g_data_print_lock);
}

static DWORD WINAPI data_print_thread(LPVOID unused)
{
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    data_print_ready();
    return 0;
}

/* main.c, once the game folder and the language and song redirects are known: the print is made
 * while the game boots, so going online never waits for the reads. */
void netplay_data_print_start(void)
{
    HANDLE t = CreateThread(NULL, 0, data_print_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

/* Hub: this PC's ping for the current START, so every PC derives the same input delay. */
static void send_rtt(void)
{
    uint8_t p[25];
    int rtt, n = 25;
    if (N.pos < 0 || N.watching) return;    /* a spectator: nothing of the lockstep goes out */
    data_print_ready();     /* again after a reset at game start (netplay_data_print_reset) */
    rtt = N.peer_rtt[N.pos] < 0 ? 0 : N.peer_rtt[N.pos];
    p[0] = P_RTT;
    put32(p + 1, N.start_seed);
    p[5] = (uint8_t)rtt;
    p[6] = (uint8_t)(rtt >> 8);
    p[7] = (uint8_t)N.peer_rb[N.pos];   /* builds before 17 send 7 bytes: no rollback */
    put32(p + 8, g_data_print);         /* builds before 23 send 8 bytes */
    p[12] = N.start_deferred ? 1 : 0;   /* builds before 34 send 12: 1, still on the last fight's results */
    p[13] = (uint8_t)(N.delay_fixed ? N.delay : 0);    /* builds before 40 send 13: the agreed delay, for spectators */
    /* builds before 45 send 14: no rollback with a created fighter (bit 0); builds before 52 never set
     * bit 1: the server makes rollback mandatory for this match's mode on the sender (rollback
     * everywhere), which lifts the hill's lockstep only when every player of the fight sends it */
    p[14] = (uint8_t)(1 | (N.peer_rb_must[N.pos] ? 2 : 0) | (N.peer_rb_off[N.pos] ? 4 : 0));  /* bit 2: build 110 */
    /* builds before 54 send 15: the rollback ping limit this PC uses for the match (its relay's, or
     * RB_PATH_DEFAULT_MS); every PC takes the lowest of the players' (rb_path_limit) */
    p[15] = (uint8_t)N.peer_rb_max[N.pos];
    p[16] = (uint8_t)(N.peer_rb_max[N.pos] >> 8);
    /* builds before 78 send 17: R0 of the hybrid rollback delay this PC uses (0: the build-76 formula); every
     * PC takes the lowest of the players' (match_rb_r0) */
    p[17] = (uint8_t)N.peer_rb_r0[N.pos];
    /* builds before 95 send 18: the positions whose fighter this PC has no row for (netplay_lineup_rules.h); every PC
     * plays their template or Doc (netplay_lineup_agree) */
    p[18] = (uint8_t)N.lineup_mine;
    /* build 115, in a COMMUNITY room with CPU fighters only: the print of this PC's community draw; every player must say
     * the same, or all play the game's own fighters (netplay_lineup_agree) */
    put32(p + 19, N.cpu_wanted ? N.cpu_print : 0);      /* 0: none, as from a build that sends 19 bytes */
    /* builds before 122 send 19 or 23: this PC's usual ping; with it from every player the match's rollback is decided
     * from these (rb_path_ms) */
    p[23] = (uint8_t)N.peer_usual[N.pos];
    p[24] = (uint8_t)(N.peer_usual[N.pos] >> 8);
    if (N.peer_usual[N.pos] < 0) n = 23;
    send_data(p, n);
    N.last_rtt_sent = GetTickCount64();
}

/* The delay every PC derives from the same pings: the slowest path between two players goes
 * through the relay, about half of each one's round trip, plus a step of margin. */
/* A match with a created fighter (its START names a record). Before build 45 such a match played
 * in lockstep: a rollback at step 4 of a created-fighter match crashed in sub_0008BE60 (2026-10-28).
 * Build 45 rolls them back too (the pose pass also runs in re-runs, rollback-plan-2026-11.md, fifth
 * round); with a player on an older build (no P_RTT byte 14) the match still plays in lockstep, as
 * that PC decides. Every PC knows it from the START. */
static int match_has_created(void)
{
    int k;
    for (k = 0; k < ROOMSLOTS; k++) if (N.cp_start_crc[k]) return 1;
    return 0;
}

/* a created fighter plays, every player has rollback on, and one of them is on a build before 45 */
static int every_peer_rb_cp_missing(void)
{
    int i, missing = 0;
    for (i = 0; i < N.players; i++) {
        if (!N.peer_rb[i]) return 0;
        if (!N.peer_rb_cp[i]) missing = 1;
    }
    return missing;
}

/* every player of the match says the server makes rollback mandatory for its mode (P_RTT byte 14 bit 1) */
static int every_player_must(void)
{
    int i;
    if (N.players <= 0) return 0;
    for (i = 0; i < N.players && i < MAXP; i++) if (!N.peer_rb_must[i]) return 0;
    return 1;
}

/* The slowest path between two players, as agreed_delay reads it: half of each one's round trip to the
 * relay, the two highest, from the P_RTT pings every PC has alike. */
static int path_ping_ms(void)
{
    int a = 0, b = 0, i;
    for (i = 0; i < N.players && i < MAXP; i++) {
        int r = N.peer_rtt[i] < 0 ? 0 : N.peer_rtt[i];
        if (r > a) { b = a; a = r; } else if (r > b) b = r;
    }
    return (a + b) / 2;
}

/* Build 122: the path the rollback limit is held against: from every player's usual ping (netdelay_usual_ms); when a
 * player's build sends none, from the pings above, as that PC decides. The delay still comes from the pings above. */
static int rb_path_ms(void)
{
    int a, b, i;
    for (i = 0; i < N.players && i < MAXP; i++) if (N.peer_usual[i] < 0) return path_ping_ms();
    netdelay_top2(N.peer_usual, N.players < MAXP ? N.players : MAXP, &a, &b);
    return netdelay_path_ms(a, b);
}

/* The people of a match, whatever their order (the room's names at START): for netdelay_rb_limit_ms. Never 0. */
static uint32_t g_rb_people, g_rb_people_last;     /* this START's; those of the last match that rolled back */
static uint32_t match_people(const int *slots, int count)
{
    uint32_t sum = 0x52423232u;
    int i, j;
    for (i = 0; i < count && i < MAXP; i++)
        for (j = 0; j < N.roomv.player_count; j++)
            if (N.roomv.players[j].slot == slots[i]) {
                const char *s = N.roomv.players[j].name;
                uint32_t h = 2166136261u;
                while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
                sum += mix32(h);
            }
    return sum ? sum : 1u;
}

/* The relay's CAPS answer b (len bytes, the header's 6 first): its rollback ping limit after the mode
 * mask, when it answers CAPS_RB_PING (build 54); 0: none set or an older relay. */
static int known_rb_ping(const uint8_t *b, int len)
{
    uint32_t v;
    if (N.relay_caps <= 0 || !(N.relay_caps & CAPS_RB_MODES) || !(N.relay_caps & CAPS_RB_PING) || len < 18) return 0;
    v = get32(b + 14);
    if (N.relay_caps & CAPS_RB_FRAMES) v &= 0xFFFFu;   /* build 78: R0 rides in bits 16-23 (known_rb_frames) */
    return v > RB_PATH_MAX_MS ? RB_PATH_MAX_MS : (int)v;
}

/* The relay's CAPS answer b: R0 of the hybrid rollback delay, bits 16-23 of the ping limit's word (the answer
 * stays as long as the request), when it answers CAPS_RB_FRAMES (build 78); 0: none set or an older relay. */
static int known_rb_frames(const uint8_t *b, int len)
{
    uint32_t v;
    if (N.relay_caps <= 0 || !(N.relay_caps & CAPS_RB_MODES) || !(N.relay_caps & CAPS_RB_PING) ||
        !(N.relay_caps & CAPS_RB_FRAMES) || len < 18) return 0;
    v = get32(b + 14) >> 16 & 0xFFu;
    return v > NETDELAY_R0_MAX ? NETDELAY_R0_MAX : (int)v;
}

/* This PC's rollback ping limit for the next match: the relay's (CAPS_RB_PING), else the default. */
static int own_rb_limit(void)
{
    return N.rb_max_ping > 0 ? (N.rb_max_ping < RB_PATH_MAX_MS ? N.rb_max_ping : RB_PATH_MAX_MS) : RB_PATH_DEFAULT_MS;
}

/* The match's rollback ping limit: the lowest of the players' (P_RTT bytes 15-16), which every PC has
 * alike. A player on a build before 54 sends none and decides with RB_PATH_MAX_MS by itself: then
 * every PC uses that, so they still agree. *older (may be NULL): such a player plays. */
/* RECOMP_ROLLBACK_PREDICT=repeat (tests): a guessed entry keeps the poll-edge word (builds before 78). */
static int predict_repeat_edge(void)
{
    static int v = -1;
    if (v < 0) v = getenv("RECOMP_ROLLBACK_PREDICT") && !strcmp(getenv("RECOMP_ROLLBACK_PREDICT"), "repeat");
    return v;
}

static int rb_path_limit(int *older)
{
    int i, lim = RB_PATH_MAX_MS, old = 0;
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (N.peer_rb_max[i] <= 0) { old = 1; continue; }
        if (N.peer_rb_max[i] < lim) lim = N.peer_rb_max[i];
    }
    if (older) *older = old;
    return old ? RB_PATH_MAX_MS : lim;
}

/* Build 78, the hybrid delay of rollback matches (rollback-high-ping-study.md 3a, netdelay_steps_r0): R0, the
 * frames rollback covers at short paths. The relay's (CAPS_RB_FRAMES, its rollback-frames switch), else
 * NETDELAY_R0_DEFAULT. Tests: RECOMP_ROLLBACK_R0=<1..8> this one; RECOMP_ROLLBACK_HYBRID=0 sends 0, which makes
 * the whole match use the build-76 formula (as a player on an older build does). */
static int own_rb_r0(void)
{
    static int forced = -2;
    if (forced == -2) {
        const char *h = getenv("RECOMP_ROLLBACK_HYBRID"), *r = getenv("RECOMP_ROLLBACK_R0");
        forced = h && *h == '0' ? 0 : r && atoi(r) > 0 ? atoi(r) : -1;
        if (forced > NETDELAY_R0_MAX) forced = NETDELAY_R0_MAX;
    }
    if (forced >= 0) return forced;
    return N.rb_frames > 0 ? (N.rb_frames < NETDELAY_R0_MAX ? N.rb_frames : NETDELAY_R0_MAX) : NETDELAY_R0_DEFAULT;
}

/* The match's R0: the lowest of the players' (P_RTT byte 17), which every PC has alike; 0 (the build-76
 * formula) when any player sent none (an older build) or 0. */
static int match_rb_r0(void)
{
    int i, r0 = NETDELAY_R0_MAX;
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (N.peer_rb_r0[i] <= 0) return 0;
        if (N.peer_rb_r0[i] < r0) r0 = N.peer_rb_r0[i];
    }
    return r0;
}

static int every_player_rolls_back(void)
{
    int i;
    /* King of the Hill fights stay in lockstep for now: with rollback, players' games froze or
     * crashed after the first fight of a hill in build 27, and the loser then never left the seat
     * (2026-10-25). Both PCs of a fight know it from START, so the delay agrees too. */
    {   /* tests (rollback-plan-2026-11.md step 6): RECOMP_ROLLBACK_KOTH=1 on every copy lifts the hill's exclusion.
         * Build 52: so does the server, when every player of the fight says (P_RTT byte 14 bit 1) that it
         * makes rollback mandatory for the room's mode there; from the flags alone, so both PCs agree. */
        static int koth = -1;
        if (koth < 0) koth = getenv("RECOMP_ROLLBACK_KOTH") && *getenv("RECOMP_ROLLBACK_KOTH") == '1';
        if (N.koth_match && !koth && !every_player_must()) return 0;
    }
    /* Run the Streets (build 86) stays in lockstep: its respawns and scores are in every rollback save and the
     * depth-8 soak ran clean offline, but no long online rollback run yet. Every PC knows the room's mode from ROOM.
     * Tests: RECOMP_ROLLBACK_RTS=1 on every copy lifts it. */
    if (N.rts_match && !(getenv("RECOMP_ROLLBACK_RTS") && *getenv("RECOMP_ROLLBACK_RTS") == '1')) return 0;
    /* Team Tower Online: a floor rolls back as any Team match; its AI ramp's host state is in the checksum and in every
     * save state (towers_online_state_save). Build 111 played the floors in lockstep only, as the weapons parted between
     * the PCs; build 112 found that a spectator's size (crowd_reset) placed the weapon it holds, and puts the weapons in
     * the checksum. Tests: RECOMP_ROLLBACK_TOWER=0 on every copy keeps it in lockstep. */
    if (N.tower_match && getenv("RECOMP_ROLLBACK_TOWER") && *getenv("RECOMP_ROLLBACK_TOWER") == '0') return 0;
    for (i = 0; i < N.players; i++) if (!N.peer_rb[i]) return 0;
    if (match_has_created())
        for (i = 0; i < N.players; i++) if (!N.peer_rb_cp[i]) return 0;
    if (rb_path_ms() > rb_path_limit(NULL)) return 0;
    return 1;
}

static int agreed_delay(void)
{
    int a, b, rb = every_player_rolls_back();
    netdelay_top2(N.peer_rtt, N.players < MAXP ? N.players : MAXP, &a, &b);
    /* ms to 1/60 s steps, rounded up, + 1; less RB_LESS when every PC rolls back. Lockstep with three or
     * four players: every step waits for every player, so a packet gap of any one of them stalls all, and
     * with two or three others the gaps add up (a 3-way of good pings at delay 3 froze for every ~100 ms
     * gap of any player, 2026-11-02). One step more of margin there. From N.players and the P_RTT flags
     * alone, which every PC of the match has the same. (netplay_delay_rules.c since build 76, the same
     * numbers, so the fight's delay line says exactly this.) */
    /* Build 78: a rollback match with every player's R0 takes the hybrid delay (netdelay_steps_r0); lockstep is
     * unchanged. */
    return netdelay_steps_r0(a, b, rb, !rb && N.players >= 3 ? MULTI_MARGIN : 0, rb ? match_rb_r0() : 0);
}

static void on_data(int from, const uint8_t *p, int len)
{
    if (len < 1 || from < 0 || from >= MAXP || from == N.pos) return;
    switch (p[0]) {
    case P_GAMEHELLO:
        if (!N.lobby && !N.creating && len >= 7 && p[6] == LOCKSTEP_VERSION) {
            uint8_t ack = P_GAMEACK;
            N.session = get32(p + 1);
            N.delay = p[5] >= 1 && p[5] <= 12 ? p[5] : 3;
            send_data(&ack, 1);
            if (N.state != NETPLAY_CONNECTED) become_connected();
        }
        break;
    case P_GAMEACK:
        if (!N.lobby && N.creating && N.state == NETPLAY_SYNCING) {
            N.acked = 1;
            become_connected();
        }
        break;
    case P_LIVEPAD:
        if (len >= 5 + (int)sizeof(XBOX_GAMEPAD) && !N.watching) {
            uint32_t seq = get32(p + 1);
            EnterCriticalSection(&g_cs);
            if ((int32_t)(seq - N.remote_seq[from]) > 0) {
                static int seen, pressed;
                N.remote_seq[from] = seq;
                memcpy(&N.remote_pad[from], p + 5, sizeof(XBOX_GAMEPAD));
                N.remote_packet[from]++;
                if (!seen++)
                    fprintf(stderr, "[NETPLAY] the other player's controller is arriving (player %d)\n", from + 1);
                if (!pressed && (N.remote_pad[from].wButtons || N.remote_pad[from].bAnalogButtons[0] > 32)) {
                    pressed = 1;
                    fprintf(stderr, "[NETPLAY] first press from the other player's controller (buttons %04X)\n",
                            N.remote_pad[from].wButtons);
                }
            }
            LeaveCriticalSection(&g_cs);
        }
        break;
    case P_STEPS:
        store_steps(from, p + 1, len - 1);
        break;
    case P_GONE:
        on_gone(from, p, len);
        break;
    case P_RTT:
        if (N.lobby && N.match_live && len >= 7 && get32(p + 1) == N.start_seed) {
            int had = N.peer_rtt[from];
            N.peer_rtt[from] = p[5] | (p[6] << 8);
            N.peer_rb[from] = len >= 8 && p[7] == 1;
            N.peer_rb_cp[from] = len >= 15 && (p[14] & 1);
            N.peer_rb_must[from] = len >= 15 && (p[14] & 2);   /* build 52: the server makes it mandatory there */
            N.peer_rb_off[from] = len >= 15 && (p[14] & 4);    /* build 110: its player set Rollback: Off */
            N.peer_rb_max[from] = len >= 17 ? (p[15] | (p[16] << 8)) : 0;   /* build 54: its rollback ping limit */
            N.peer_rb_r0[from] = len >= 18 ? p[17] : 0;                     /* build 78: its R0 (hybrid delay) */
            if (len >= 19 && N.peer_lineup[from] != p[18])                  /* build 95: the fighters it lacks */
                fprintf(stderr, "[BANKS] player %d lacks the fighters of positions mask %02X\n", from + 1, p[18]);
            N.peer_lineup[from] = len >= 19 ? p[18] : 0;
            N.peer_usual[from] = len >= 25 ? (p[23] | (p[24] << 8)) : -1;   /* build 122: its usual ping */
            N.cpu_said[from] = len >= 23 ? get32(p + 19) : 0;               /* build 115: its community CPU draw */
            N.cpu_heard[from] = 1;
            if (len >= 12 && g_data_print && get32(p + 8) && get32(p + 8) != g_data_print) {
                static uint32_t warned_seed[MAXP];
                if (warned_seed[from] != N.start_seed) {
                    char who[32];
                    warned_seed[from] = N.start_seed;
                    fprintf(stderr, "[NETPLAY] player %d's game files differ from this PC's (%08X there, %08X here)\n",
                            from + 1, get32(p + 8), g_data_print);
                    if (!netplay_room_name(N.start_slots[from], who, (int)sizeof(who)))
                        snprintf(who, sizeof(who), "player %d", from + 1);
                    toast(8000, "%s's game files differ from yours (a mod?): this match may go out of sync.", who);
                }
            }
            N.peer_on_results[from] = len >= 13 && (p[12] & 1);
            if (len >= 14 && p[13] >= 1 && p[13] <= DELAY_MAX + 2 && N.peer_delay[from] != p[13]) {
                N.peer_delay[from] = p[13];         /* the delay that player's PC agreed */
                if (N.watching)
                    fprintf(stderr, "[NETPLAY] watching: player %d plays with input delay %d\n", from + 1, p[13]);
            }
            if (N.peer_on_results[from] && !N.peer_results[from]) {
                /* King of the Hill: that player's game still shows its last fight's results (the
                 * king, on the results screen); this fight starts once it leaves them. Said only to
                 * a player who is not on results too (with two in the room both are, every time). */
                N.peer_results[from] = 1;
                fprintf(stderr, "[NETPLAY] player %d is still on the last fight's results\n", from + 1);
                if (!N.start_deferred)
                    toast(8000, "%s is still on the last fight's results: the fight starts when they leave them.",
                          player_name(from));
            }
            SetEvent(N.arrived);
            if (N.delay_fixed && had < 0 && !N.watching) send_rtt();   /* it may still be waiting for ours */
        }
        break;
    case P_REMATCH:
        if (N.lobby && len >= 9 && get32(p + 1) == N.start_seed && N.start_seed && N.watching) {
            /* spectator mode (relays of build 47 send the watchers the players' choices): spec_tick */
            uint32_t after = get32(p + 5);
            EnterCriticalSection(&g_cs);
            N.rematch_want[from] = after;
            LeaveCriticalSection(&g_cs);
            fprintf(stderr, "[NETPLAY] watching: player %d %s\n", from + 1,
                    after == REMATCH_NO ? "went back to the room" : "chose Rematch");
        } else if (N.lobby && len >= 9 && get32(p + 1) == N.start_seed && N.start_seed && !SPECTATOR_HERE()) {
            uint32_t after = get32(p + 5);
            uint8_t flags = len >= 10 ? p[9] : 0;
            int mine, all = 1, i, again;
            ULONGLONG now = GetTickCount64();
            EnterCriticalSection(&g_cs);
            again = N.rematch_want[from] == after;
            N.rematch_want[from] = after;
            N.rematch_flags[from] = len >= 10 ? (uint8_t)(0x80u | (p[9] & 1u)) : 0;
            if (flags & REMATCH_F_ACKS) N.rematch_acks[from] = 1;
            if ((flags & REMATCH_F_RUNNING) && after != REMATCH_NO) N.rematch_ack[from] = after + 1u;
            mine = N.rematch_want[N.pos] == after;
            for (i = 0; i < N.players; i++) if (N.rematch_want[i] != after) all = 0;
            LeaveCriticalSection(&g_cs);
            /* build 81: resends and answers come every REMATCH_RESEND_MS; only the first is told */
            if (!again || !(flags & (REMATCH_F_RESEND | REMATCH_F_RUNNING)))
                fprintf(stderr, "[NETPLAY] rematch: player %d %s%s\n", from + 1,
                        after == REMATCH_NO ? "went back to the room" : "chose Rematch",
                        flags & REMATCH_F_RUNNING ? " (it runs there)" : flags & REMATCH_F_RESEND ? " (sent again)" : "");
            if ((flags & REMATCH_F_RUNNING) && after != REMATCH_NO && after < N.match_count) {
                /* the answer to this PC's resent choice: that rematch runs there (loading, or under way) */
                SetEvent(N.arrived);
            } else if (N.set_match && !N.koth_match) {
                /* a ranked set's game: no rematch between its games (netplay_rematch_request), so no
                 * "wants a rematch" prompt; the next game starts from the room */
                if (after == REMATCH_NO) SetEvent(N.arrived);
            } else if (after != REMATCH_NO && after < N.match_count) {
                /* that rematch runs already (the choice that started it on that PC, sent again). Build 81: a
                 * resent choice is from a PC waiting at that rematch's first step for this one: say it runs
                 * here (that PC gives up on a player that never says so). A choice not resent (an older
                 * build, or its player pressing Rematch again on its results) gets this PC's own choice
                 * again: the one that started it here may never have reached that PC. */
                if (after + 1u == N.match_count && N.rematch_want[N.pos] == after && !N.watching &&
                    now - N.rematch_answered[from] >= REMATCH_RESEND_MS / 2) {
                    N.rematch_answered[from] = now;
                    rematch_send(after, (flags & REMATCH_F_RESEND) ? REMATCH_F_RUNNING : REMATCH_F_RESEND);
                }
            } else if (after == REMATCH_NO) {
                InterlockedExchange(&N.rematch_go, 0);
                SetEvent(N.arrived);    /* a fight that waits for its first entries stops waiting (below) */
                toast(8000, "%s went back to the room: choose No to join them.", player_name(from));
            } else if (mine && all && N.rematch_held == (LONG)(after + 1u)) {
                InterlockedExchange(&N.rematch_go, 1);      /* netplay_rematch_tick starts it */
                /* build 81: no longer held, so that the same choice again (resent) cannot start it twice */
                InterlockedExchange(&N.rematch_held, 0);
                toast(6000, "%s accepted the rematch: it starts now.", player_name(from));
            } else if (mine) {
                if (!again) toast(6000, "%s accepted the rematch.", player_name(from));
            } else
                toast(8000, "%s wants a rematch! Choose Rematch to accept.", player_name(from));
            /* build 81: a resent choice for the rematch this PC starts now (every player chose it; its
             * match not set up yet): it runs here, as far as the PC waiting for it is concerned */
            if ((flags & REMATCH_F_RESEND) && after != REMATCH_NO && after == N.match_count && mine && all &&
                !(N.set_match && !N.koth_match) && now - N.rematch_answered[from] >= REMATCH_RESEND_MS / 2) {
                N.rematch_answered[from] = now;
                rematch_send(after, REMATCH_F_RUNNING);
            }
        }
        break;
    case P_HASH: {
        NetCheck in;     /* as much as the sender's build sent: 13, 37 or 157 bytes */
        if (netcheck_unpack(p, len, &in) && N.watching) {
            EnterCriticalSection(&g_cs);
            spec_remote_hash(from, &in);
            LeaveCriticalSection(&g_cs);
        } else if (netcheck_unpack(p, len, &in)) {
            EnterCriticalSection(&g_cs);
            memmove(&N.remote_hash[1], &N.remote_hash[0], sizeof(N.remote_hash[0]) * (REMOTE_HASHES - 1));
            N.remote_hash[0] = in;
            check_hashes();
            LeaveCriticalSection(&g_cs);
        }
        break;
    }
    }
}

static void report_left(uint32_t left);
static void koth_check_result(int final);

/* ---- the hub's messages -------------------------------------------------------- */

typedef struct { const uint8_t *p; int n, i, bad; } Reader;

static int rd8(Reader *r)
{
    if (r->i >= r->n) { r->bad = 1; return 0; }
    return r->p[r->i++];
}

static void rdbytes(Reader *r, void *out, int count)
{
    if (r->i + count > r->n) { r->bad = 1; memset(out, 0, (size_t)count); return; }
    memcpy(out, r->p + r->i, (size_t)count);
    r->i += count;
}

static void rdstr(Reader *r, char *out, int size)
{
    int len = rd8(r), keep = len < size - 1 ? len : size - 1;
    if (r->i + len > r->n) { r->bad = 1; out[0] = 0; return; }
    memcpy(out, r->p + r->i, (size_t)keep);
    out[keep] = 0;
    r->i += len;
}

static void rdsettings(Reader *r, NetRoomSettings *s)
{
    memset(s, 0, sizeof(*s));
    rdstr(r, s->name, sizeof(s->name));
    s->is_public = rd8(r);
    s->mode = rd8(r);
    s->max = rd8(r);
    s->rounds = rd8(r);
    s->pool_count = rd8(r);
    if (s->pool_count > 32) { r->bad = 1; s->pool_count = 0; return; }
    rdbytes(r, s->pool, s->pool_count);
}

static int relay_has(unsigned cap) { return N.relay_caps > 0 && ((unsigned)N.relay_caps & cap) != 0; }

static const char *cpu_level_name(int level)
{
    return level == NETPLAY_CPU_EASY ? "Easy" : level == NETPLAY_CPU_NORMAL ? "Normal" : "Hard";
}

/* The most players a room of `mode` takes: King of the Hill rooms ten, FFA rotation and 8-way eight, the others four. */
static int room_max(int mode)
{
    return NETPLAY_IS_KOTH(mode) ? ROOMSLOTS : NETPLAY_IS_FFAROT(mode) ? NETPLAY_FFAROT_SLOTS :
           NETPLAY_IS_8WAY(mode) ? NETPLAY_8WAY_MAX : MAXP4;
}

#define EIGHT_TRAILER 0x45      /* 'E': the 8-way trailer of CREATE, SETTINGS, ROOM and START (relay eightway.go) */
/* The fighters of an 8-way fight as the mode allows them: 5..8, in a team fight 6 or 8. */
static int eight_fighters(int mode, int n)
{
    n = n < NETPLAY_8WAY_MIN ? NETPLAY_8WAY_MAX : n > NETPLAY_8WAY_MAX ? NETPLAY_8WAY_MAX : n;
    return mode == NETPLAY_MODE_8TEAM && (n & 1) ? n + 1 : n;
}

static int put_settings(uint8_t *b, const NetRoomSettings *s)
{
    int n = 0, len = (int)strlen(s->name), pool = s->pool_count, most = room_max(s->mode);
    if (len > 24) len = 24;
    if (len == 0) { b[n++] = 4; memcpy(b + n, "Room", 4); n += 4; }
    else { b[n++] = (uint8_t)len; memcpy(b + n, s->name, (size_t)len); n += len; }
    b[n++] = s->is_public ? 1 : 0;
    b[n++] = (uint8_t)s->mode;
    int max = s->max < 2 ? 2 : s->max > most ? most : s->max;
    /* build 113: a Team room for fewer than four (CPU partners) only on a relay that takes it */
    if (s->mode == ONLINE_MODE_TEAM && !(N.relay_ext & EXT_TEAM_CPU)) max = NETPLAY_TEAM_PLAYERS;
    b[n++] = (uint8_t)max;
    b[n++] = (uint8_t)s->rounds;
    if (pool < 1) pool = 0;
    if (pool > 32) pool = 32;
    b[n++] = (uint8_t)pool;
    memcpy(b + n, s->pool, (size_t)pool); n += pool;
    /* build 67: the CPU level, only to a relay that takes it (an older one refuses a longer request) */
    if (relay_has(CAPS_CPULEVEL) || relay_has(CAPS_ROOMRULES))
        b[n++] = (uint8_t)(NETPLAY_CPU_FILL_ROOM(s->mode, max) && s->cpu_level > 0 && s->cpu_level <= NETPLAY_CPU_EASY ? s->cpu_level : 0);
    /* build 68: FIGHTER RULES and MAX PING (u16 ms, 0 off), after the CPU level, to a relay that takes them */
    if (relay_has(CAPS_ROOMRULES)) {
        int mp = s->max_ping < 50 ? 0 : s->max_ping > 1000 ? 1000 : s->max_ping;
        b[n++] = (uint8_t)(s->fighter_rules >= 0 && s->fighter_rules <= NETPLAY_RULES_MASK ? s->fighter_rules : 0);
        b[n++] = (uint8_t)mp;
        b[n++] = (uint8_t)(mp >> 8);
        /* 8-way: how many fight, whether the computer fills open seats, the seats that are always its own. Only for these
         * modes, which a relay without EXT_8WAY refuses anyway; max above is what the relay makes of them */
        if (NETPLAY_IS_8WAY(s->mode)) {
            b[n++] = EIGHT_TRAILER;
            b[n++] = (uint8_t)eight_fighters(s->mode, s->fighters);
            b[n++] = s->fill ? 1 : 0;
            b[n++] = (uint8_t)(s->cpu_seats & ((1 << eight_fighters(s->mode, s->fighters)) - 1));
        }
    }
    return n;
}

/* build 68: this PC's ping to its relay after JOIN / QUICK (the room's MAX PING), to a relay that takes it */
static int put_ping(uint8_t *b)
{
    int rtt = N.rtt_ms;
    if (!relay_has(CAPS_ROOMRULES)) return 0;
    if (rtt < 0 || rtt >= 0xFFFF) rtt = 0xFFFF;     /* not known yet: never refused for it */
    b[0] = (uint8_t)rtt;
    b[1] = (uint8_t)(rtt >> 8);
    return 2;
}

static void on_rooms(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    NetRoomInfo list[32];
    int count = rd8(&r), i;
    if (count > 32) count = 32;
    for (i = 0; i < count && !r.bad; i++) {
        rdbytes(&r, list[i].code, 6);
        list[i].code[6] = 0;
        rdstr(&r, list[i].name, sizeof(list[i].name));
        list[i].mode = rd8(&r);
        list[i].players = rd8(&r);
        list[i].max = rd8(&r);
        list[i].phase = rd8(&r);
        list[i].rules = -1;
    }
    if (r.bad) return;
    if (r.i + count <= r.n)     /* build 82 relays: each listed room's FIGHTER RULES bits after the list */
        for (i = 0; i < count; i++) list[i].rules = rd8(&r) & NETPLAY_RULES_MASK;
    EnterCriticalSection(&g_cs);
    memcpy(N.rooms, list, sizeof(list[0]) * (size_t)count);
    N.room_count = count;
    N.rooms_version++;
    if (N.pend_len && (N.pend[5] == T_LIST || N.pend[5] == T_LEAVE)) answered();
    LeaveCriticalSection(&g_cs);
}

static void on_players(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    NetPlayer list[40];
    int online, rooms, count, i;
    online = rd8(&r);
    online |= rd8(&r) << 8;
    rooms = rd8(&r);
    rooms |= rd8(&r) << 8;
    count = rd8(&r);
    if (count > 40) count = 40;
    memset(list, 0, sizeof(list));
    for (i = 0; i < count && !r.bad; i++) {
        rdstr(&r, list[i].name, sizeof(list[i].name));
        list[i].state = rd8(&r);
    }
    if (r.bad) return;
    if (r.i < r.n) netplay_who_rooms(b + r.i, r.n - r.i, list, count);     /* build 96 relays: where they are */
    EnterCriticalSection(&g_cs);
    memcpy(N.who, list, sizeof(list[0]) * (size_t)count);
    N.who_count = count;
    N.who_online = online;
    N.who_rooms = rooms;
    LeaveCriticalSection(&g_cs);
}

static void on_queue(const uint8_t *b, int len)
{
    /* by wire state: 0 checking, 1 searching, 2 refused, 3 off, 4 found, 5 accept, 6 move */
    static const char *const say[] = { "Checking your account...", "Searching for an opponent...",
        "Ranked play needs a signed-in account (sign in with Discord in the launcher).", "", "Opponent found!",
        "Opponent found: accept the set?", "The set is on another server: moving there..." };
    static const int as[] = { NETQUEUE_CHECKING, NETQUEUE_SEARCHING, NETQUEUE_REFUSED, NETQUEUE_OFF, NETQUEUE_FOUND,
                              NETQUEUE_ACCEPT, NETQUEUE_MOVE };
    NetQueueExt ext;
    int wire, state;
    if (len < 5 || b[0] > 6) return;
    wire = b[0];
    state = as[wire];
    netranked_decode_queue_ext(b + 5, len - 5, &ext);
    if (state == NETQUEUE_MOVE && (!ext.valid || !ext.code[0])) return;
    EnterCriticalSection(&g_cs);
    if (N.pend_len && N.pend[5] == T_RANKED) answered();
    /* a move under way: the old relay's last QUEUEs change nothing */
    if (N.queue_state == NETQUEUE_MOVE && state != NETQUEUE_FOUND) { LeaveCriticalSection(&g_cs); return; }
    if (N.queue_state != NETQUEUE_NONE || state == NETQUEUE_FOUND) {
        if (state != N.queue_state)
            fprintf(stderr, "[NETPLAY] ranked queue: state %d%s%s\n", wire, ext.code[0] ? ", set " : "", ext.code);
        N.queue_state = state == NETQUEUE_OFF ? NETQUEUE_NONE : state;
        N.queue_waited = b[1] | b[2] << 8;
        N.queue_searching = b[3] | b[4] << 8;
        if (ext.valid) N.queue_ext = ext;
        if (state == NETQUEUE_ACCEPT && strcmp(N.queue_match, ext.code)) {
            snprintf(N.queue_match, sizeof(N.queue_match), "%s", ext.code);
            N.queue_accepted = -1;      /* a new set: not answered yet */
        }
        if (state != NETQUEUE_ACCEPT && state != NETQUEUE_SEARCHING) N.queue_accepted = -1;
        if (state == NETQUEUE_SEARCHING) N.queue_match[0] = 0;
        snprintf(N.queue_text, sizeof(N.queue_text), "%s", say[wire]);
        if (state == NETQUEUE_REFUSED && ext.valid && ext.why[0]) {
            /* build 54: the server's own reason (a dodge lock, the Discord account's age, one account
             * per PC, a ban, ranked off...) instead of the sign-in line for every refusal */
            char why[sizeof(ext.why)];
            snprintf(why, sizeof(why), "%s", ext.why);
            why[0] = (char)toupper((unsigned char)why[0]);
            snprintf(N.queue_text, sizeof(N.queue_text), "Ranked play refused: %s.", why);
        }
        if (state == NETQUEUE_REFUSED)
            fprintf(stderr, "[NETPLAY] ranked queue: refused (%s)\n", ext.valid && ext.why[0] ? ext.why : "no reason given");
    }
    LeaveCriticalSection(&g_cs);
}

/* RANKINFO: the ranked room's ranks and its set's score, after every ROOM of the room. */
/* CREW: the crew battle of this PC's room, after every ROOM and HILL of it. */
static void on_crew(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    NetCrew c;
    int s, i, v;
    memset(&c, 0, sizeof(c));
    rdbytes(&r, &c.battle, 4);
    c.battle = get32((const uint8_t *)&c.battle);
    c.format = rd8(&r);
    c.state = rd8(&r);
    c.winner = rd8(&r);
    c.secs_left = rd8(&r); c.secs_left |= rd8(&r) << 8;
    c.watchers = rd8(&r);
    for (s = 0; s < 2 && !r.bad; s++) {
        NetCrewSide *side = &c.sides[s];
        rdstr(&r, side->tag, sizeof(side->tag));
        rdstr(&r, side->name, sizeof(side->name));
        side->score = rd8(&r);
        side->count = rd8(&r);
        if (side->count > NETPLAY_CREW_MAX) { r.bad = 1; break; }
        for (i = 0; i < side->count && !r.bad; i++) {
            NetCrewEntry *e = &side->lineup[i];
            v = rd8(&r); e->slot = v < ROOMSLOTS ? v : -1;
            e->state = rd8(&r);
            e->wins = rd8(&r);
            rdstr(&r, e->name, sizeof(e->name));
            if (e->state > NETCREW_GONE) r.bad = 1;
        }
    }
    if (r.bad || c.state > NETCREW_OVER || c.winner > 2) return;
    c.received = GetTickCount64();
    EnterCriticalSection(&g_cs);
    if (!N.roomv.in_room) { LeaveCriticalSection(&g_cs); return; }
    if (memcmp(N.crew_room, N.roomv.code, 7) || N.crew.state != c.state || N.crew.sides[0].score != c.sides[0].score ||
        N.crew.sides[1].score != c.sides[1].score || N.crew.sides[0].count != c.sides[0].count ||
        N.crew.sides[1].count != c.sides[1].count)
        fprintf(stderr, "[NETPLAY] crew battle %u: %s v %s, %d v %d, state %d, score %d-%d, lineups %d/%d, winner %d\n",
                c.battle, c.sides[0].tag, c.sides[1].tag, c.format, c.format, c.state, c.sides[0].score, c.sides[1].score,
                c.sides[0].count, c.sides[1].count, c.winner);
    N.crew = c;
    memcpy(N.crew_room, N.roomv.code, 7);
    if (N.crew_want == c.battle) N.crew_want = 0;      /* in: no more CREWJOIN */
    N.roomv.version++;
    LeaveCriticalSection(&g_cs);
}

/* TSET: the tournament set of this PC's room, after every ROOM of it; state 5 alone: a TJOIN refused. */
static void on_tset(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    NetTSet t;
    int i, n;
    memset(&t, 0, sizeof(t));
    rdbytes(&r, &t.match, 4);
    t.match = get32((const uint8_t *)&t.match);
    t.best_of = rd8(&r);
    t.flags = rd8(&r);
    t.state = rd8(&r);
    t.game = rd8(&r);
    t.wins[0] = rd8(&r);
    t.wins[1] = rd8(&r);
    t.first = rd8(&r);
    t.order = rd8(&r);
    t.picker = rd8(&r);
    t.secs = rd8(&r); t.secs |= rd8(&r) << 8;
    t.venue = rd8(&r);
    t.locks[0] = rd8(&r);
    t.locks[1] = rd8(&r);
    t.winner = rd8(&r);
    n = rd8(&r);
    if (n > NETPLAY_TSET_CHOICES) r.bad = 1;
    for (i = 0; i < n && !r.bad; i++) t.choices[t.choice_count++] = rd8(&r);
    n = rd8(&r);
    if (n > NETPLAY_TSET_GAMES) r.bad = 1;
    for (i = 0; i < n && !r.bad; i++) {
        NetTSetGame *g = &t.games[t.game_count++];
        g->venue = rd8(&r);
        g->winner = rd8(&r);
        g->fighters[0] = rd8(&r);
        g->fighters[1] = rd8(&r);
        g->how = rd8(&r);
    }
    rdstr(&r, t.round, sizeof(t.round));
    rdstr(&r, t.why, sizeof(t.why));
    if (r.bad || t.state > NETTSET_REFUSED) return;
    t.received = GetTickCount64();
    EnterCriticalSection(&g_cs);
    if (t.state == NETTSET_REFUSED) {
        /* the relay (or the account service) refused the TJOIN: said once, no more TJOIN */
        snprintf(N.tset_why, sizeof(N.tset_why), "%s", t.why[0] ? t.why : "No tournament match is ready for you.");
        N.tset_why_seq++;
        N.tset_wanting = 0;
        LeaveCriticalSection(&g_cs);
        fprintf(stderr, "[NETPLAY] tournament match %u: refused (%s)\n", t.match, t.why[0] ? t.why : "no reason given");
        return;
    }
    if (!N.roomv.in_room) { LeaveCriticalSection(&g_cs); return; }
    if (memcmp(N.tset_room, N.roomv.code, 7) || N.tset.state != t.state || N.tset.game != t.game ||
        N.tset.wins[0] != t.wins[0] || N.tset.wins[1] != t.wins[1] || N.tset.picker != t.picker ||
        N.tset.venue != t.venue || N.tset.order != t.order || strcmp(N.tset.why, t.why)) {
        char list[4 * NETPLAY_TSET_CHOICES + 1] = "";
        int at = 0;
        for (i = 0; i < t.choice_count && at < (int)sizeof(list) - 5; i++)
            at += snprintf(list + at, sizeof(list) - (size_t)at, "%s%d", i ? "," : "", t.choices[i]);
        fprintf(stderr, "[NETPLAY] tournament set %u: %s, best of %d, state %d, game %d, score %d-%d, first %d, order %d, "
                "picker %d, venue %d, locks %d/%d, winner %d, choices [%s], games %d, why \"%s\"\n",
                t.match, t.round, t.best_of, t.state, t.game, t.wins[0], t.wins[1], t.first, t.order, t.picker, t.venue,
                t.locks[0], t.locks[1], t.winner, list, t.game_count, t.why);
    }
    /* this PC's RESULT got through: the game counted (or the set ended) */
    if (N.set_match && N.koth_winner >= 0 && (t.game != N.set_game || t.state == NETTSET_OVER)) {
        fprintf(stderr, "[NETPLAY] tournament set: the result is in\n");
        N.koth_winner = -1;
    }
    N.tset = t;
    memcpy(N.tset_room, N.roomv.code, 7);
    if (N.tset_wanting && (!N.tset_want || N.tset_want == t.match)) N.tset_wanting = 0;     /* in: no more TJOIN */
    N.roomv.version++;
    LeaveCriticalSection(&g_cs);
}

static void on_rankinfo(const uint8_t *b, int len)
{
    NetRankInfo ri;
    if (!netranked_decode_rankinfo(b, len, &ri)) return;
    EnterCriticalSection(&g_cs);
    if (!N.roomv.in_room) { LeaveCriticalSection(&g_cs); return; }
    if (!N.rank.valid || memcmp(&N.rank, &ri, sizeof(ri)))
        fprintf(stderr, "[NETPLAY] ranked set: %s game %d, score %d-%d, picker %d, winner %d\n",
                netranked_mode_title(ri.mode), ri.game, ri.count > 0 ? ri.p[0].set_wins : 0,
                ri.count > 1 ? ri.p[1].set_wins : 0, ri.picker, ri.winner);
    N.rank = ri;
    memcpy(N.rank_room, N.roomv.code, 7);
    {   /* the set's opponent's name while it is in the room: the results show it when it left first */
        int i, s;
        for (s = 0; s < ri.count; s++) {
            if (ri.p[s].slot == N.roomv.you) continue;
            for (i = 0; i < N.roomv.player_count; i++)
                if (N.roomv.players[i].slot == ri.p[s].slot && N.roomv.players[i].name[0]) {
                    snprintf(N.rank_opp_name, sizeof(N.rank_opp_name), "%s", N.roomv.players[i].name);
                    memcpy(N.rank_opp_room, N.roomv.code, 7);
                }
        }
    }
    /* this PC's RESULT got through: the game counted (or the set ended) */
    if (N.set_match && N.koth_winner >= 0 && (ri.game != N.set_game || ri.winner != NETRANK_SET_RUNNING)) {
        fprintf(stderr, "[NETPLAY] ranked set: the result is in\n");
        N.koth_winner = -1;
        {   /* tests: RECOMP_TEST_RANKED_LEAVE=<n> leaves the room on the results of the set's n-th game
             * (launch night's open sets: a player gone from the results before both sent OVER) */
            const char *e = getenv("RECOMP_TEST_RANKED_LEAVE");
            if (e && atoi(e) > 0 && atoi(e) == N.set_game) N.test_leave_due = 1;
        }
    }
    N.roomv.version++;
    LeaveCriticalSection(&g_cs);
}

/* DRAFT: a Draft set's pick and ban, on every change and every second. */
static void on_draft(const uint8_t *b, int len)
{
    NetDraft d;
    if (!netdraft_decode(b, len, &d)) return;
    EnterCriticalSection(&g_cs);
    if (!N.roomv.in_room) { LeaveCriticalSection(&g_cs); return; }
    if (!N.draft.valid || N.draft.step != d.step || N.draft.turn != d.turn || N.draft.game != d.game ||
        memcmp(N.draft_room, N.roomv.code, 6))
        fprintf(stderr, "[NETPLAY] draft: game %d step %d turn %d, %d bans, venue %d, picks %d %d\n", d.game, d.step,
                d.turn, d.ban_count, d.venue, d.picks[0], d.picks[1]);
    N.draft = d;
    memcpy(N.draft_room, N.roomv.code, 7);
    N.roomv.version++;
    LeaveCriticalSection(&g_cs);
}

static void on_room(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    NetRoom v;
    int i, count, gone = 0;
    memset(&v, 0, sizeof(v));
    rdbytes(&r, v.code, 6);
    v.code[6] = 0;
    v.you = rd8(&r);
    v.host = rd8(&r);
    v.phase = rd8(&r);
    rdsettings(&r, &v.settings);
    v.candidate_count = rd8(&r);
    if (v.candidate_count > 3) return;
    rdbytes(&r, v.candidates, v.candidate_count);
    for (i = 0; i < v.candidate_count; i++) v.votes[i] = rd8(&r);
    v.ms_left = rd8(&r);
    v.ms_left |= rd8(&r) << 8;
    count = rd8(&r);
    if (count > ROOMSLOTS || (count > MAXP4 && !NETPLAY_IS_HILL(v.settings.mode) && !NETPLAY_IS_8WAY(v.settings.mode))) return;
    v.player_count = count;
    for (i = 0; i < count; i++) {
        v.players[i].slot = rd8(&r);
        rdstr(&r, v.players[i].name, sizeof(v.players[i].name));
        v.players[i].ready = rd8(&r);
        v.players[i].fighter = rd8(&r);
        v.players[i].voted = rd8(&r);
        if (v.players[i].voted == 0xFF) v.players[i].voted = -1;
    }
    if (r.bad) return;
    if (r.i < r.n) {    /* spectator mode: the spectators' names (relays answering CAPS bit 4) */
        int sc = rd8(&r);
        for (i = 0; i < sc && !r.bad; i++) {
            char name[25];
            rdstr(&r, name, sizeof(name));
            if (i < NETPLAY_MAX_SPECTATORS) snprintf(v.spectators[i], sizeof(v.spectators[i]), "%s", name);
        }
        v.watchers = sc;
        v.spectator_count = sc < NETPLAY_MAX_SPECTATORS ? sc : NETPLAY_MAX_SPECTATORS;
        if (r.bad) return;
    }
    if (r.i < r.n) {    /* build 67: the CPU level (relays answering CAPS_CPULEVEL) */
        v.settings.cpu_level = rd8(&r);
        if (r.bad || v.settings.cpu_level > NETPLAY_CPU_EASY) return;
    }
    if (r.i < r.n) {    /* build 68: the room rules and the fighters they leave out (relays answering CAPS_ROOMRULES) */
        v.settings.fighter_rules = rd8(&r);
        v.settings.max_ping = rd8(&r);
        v.settings.max_ping |= rd8(&r) << 8;
        v.blocked_count = rd8(&r);
        if (r.bad || v.settings.fighter_rules > NETPLAY_RULES_MASK || v.blocked_count > NETPLAY_MAX_BLOCKED) return;
        rdbytes(&r, v.blocked, v.blocked_count);
        if (r.bad) return;
    }
    if (r.i < r.n) {    /* build 86: the players' community fighter numbers (relays answering CAPS_UNLIMITED) */
        int nn = rd8(&r), k;
        for (k = 0; k < nn && !r.bad; k++) {
            int s = rd8(&r), j;
            uint32_t num = 0;
            for (j = 0; j < 4; j++) num |= (uint32_t)rd8(&r) << (8 * j);     /* in order: no reads in one expression */
            if (r.bad || !is_number((int)num) || num > 0x7FFFFFFFu) return;
            for (j = 0; j < count; j++) if (v.players[j].slot == s) v.players[j].fighter = (int)num;
        }
        if (r.bad) return;
    }
    if (NETPLAY_IS_8WAY(v.settings.mode)) {     /* 8-way: the fight's seats, always the last trailer */
        int s;
        if (rd8(&r) != EIGHT_TRAILER) return;
        v.settings.fighters = rd8(&r);
        v.settings.fill = rd8(&r) & 1;
        v.settings.cpu_seats = rd8(&r);
        if (r.bad || v.settings.fighters < NETPLAY_8WAY_MIN || v.settings.fighters > NETPLAY_8WAY_MAX) return;
        v.seat_count = v.settings.fighters;
        for (i = 0; i < v.seat_count; i++) {
            s = rd8(&r);
            v.seats[i] = (signed char)(v.settings.cpu_seats >> i & 1 ? NETPLAY_SEAT_CPU : s < ROOMSLOTS ? s : NETPLAY_SEAT_OPEN);
        }
        if (r.bad) return;
    }
    v.in_room = 1;
    v.received = GetTickCount64();
    EnterCriticalSection(&g_cs);
    if (N.left_room[0] && !memcmp(N.left_room, v.code, 6)) {
        if (v.received - N.left_at < LEFT_ROOM_MS) {
            /* a ROOM of the room this PC has just left, sent before the relay had its LEAVE (the
             * answer to the match end's OVER): it would bring the room and its screen back, with the
             * relay no longer counting this PC in it. Ignored, and LEAVE once more (the relay ignores
             * a LEAVE from a PC in no room), in case both were lost. */
            uint8_t lb[6 + 8];
            int ln = header(lb, T_LEAVE);
            LeaveCriticalSection(&g_cs);
            memcpy(lb + ln, N.token, 8);
            send_raw(lb, ln + 8);
            fprintf(stderr, "[NETPLAY] a ROOM of %s, the room this PC just left: ignored\n", v.code);
            return;
        }
        N.left_room[0] = 0;     /* later: the relay still has this PC there (both LEAVEs lost) */
    }
    if (!N.roomv.in_room || memcmp(N.roomv.code, v.code, 6)) {      /* another room: its pings come anew */
        for (i = 0; i < ROOMSLOTS; i++) N.slot_rtt[i] = N.slot_rb[i] = -1;
        N.last_pinginfo = 0;
        if (N.roomv.in_room && !(N.pend_len && (N.pend[5] == T_JOIN || N.pend[5] == T_QUICK || N.pend[5] == T_CREATE ||
                                                N.pend[5] == T_SPECTATE)))
            /* build 97 relays (quick_ping.go): a player within the widened ping limit waits in another quick room */
            fprintf(stderr, "[NETPLAY] quick match: the relay put this PC into room %s (from %s)\n", v.code, N.roomv.code);
        L97.afk_until = 0;
    }
    if (count >= 2) L97.search_since = 0;   /* build 97: met; a later search starts over */
    memcpy(v.error, N.roomv.error, sizeof(v.error));
    v.version = N.roomv.version + 1;
    /* the line comes in its own message (HILL, after every ROOM of such a room): keep the last */
    if (NETPLAY_IS_HILL(v.settings.mode) && N.roomv.in_room && !memcmp(N.roomv.code, v.code, 6))
        v.hill = N.roomv.hill;
    if (N.watching && N.match_live && N.roomv.in_room && N.roomv.phase == 2 && v.phase != 2) InterlockedExchange(&g_spec_room_over, 1);
    if (N.view_count > v.watchers) v.watchers = N.view_count;       /* the viewers are not named (T_VIEWERS) */
    N.roomv = v;
    N.slot = v.you;
    {   /* created fighters: a slot nobody holds any more has no record */
        int k, j;
        for (k = 0; k < ROOMSLOTS; k++) {
            int present = 0;
            for (j = 0; j < v.player_count; j++) if (v.players[j].slot == k) present = 1;
            if (!present) N.cp_have[k] = 0;
        }
    }
    memcpy(N.room, v.code, 7);
    if (N.pend_len && N.pend[5] != T_LIST && N.pend[5] != T_LEAVE) answered();
    if (v.phase != 2) N.over_pending = N.start_this_play = 0;
    if (v.phase == 2 && (N.roomv.phase != 2 || !N.playing_since)) N.playing_since = GetTickCount64();
    if (v.phase != 2) N.playing_since = 0;
    /* A player of the running match has left: the others cannot go on in lockstep. */
    if (N.match_live) {
        int k, j;
        for (k = 0; k < N.players; k++) {
            int found = 0;
            for (j = 0; j < count; j++) if (v.players[j].slot == N.start_slots[k]) found = 1;
            if (!found) gone = 1;
        }
    }
    LeaveCriticalSection(&g_cs);
    if (NETPLAY_IS_TOWER(v.settings.mode) && v.you < 2 && strncmp(N.tower_hello, v.code, 7)) {
        uint8_t hello[2] = { TOWERNET_CHOICE_HELLO, TOWER_RULES_VERSION };   /* this game's Towers rules (relay/tower.go) */
        snprintf(N.tower_hello, sizeof(N.tower_hello), "%.7s", v.code);
        fprintf(stderr, "[NETPLAY] tower room %s: hello with Towers rules %d" "\n", v.code, TOWER_RULES_VERSION);
        request(T_TCHOICE, hello, 2);
    }
    if (gone && HILL_WATCHING()) {
        /* build 70: a fighter of the watched hill fight left the room; its feed ends, back to the hill screen */
        fprintf(stderr, "[NETPLAY] watching: a fighter left the room (step %u); back to the hill screen\n", N.step);
        InterlockedExchange(&N.lockstep, 0);
        SetEvent(N.arrived);
        if (!N.hill_leave) {
            N.hill_leave = 1;
            N.hill_leave_at = GetTickCount64();
            N.hill_leave_why = "a fighter left";
        }
        return;
    }
    if (gone && N.lockstep) {
        uint32_t left = 0, fresh = 0;
        int k, j, go_on;
        EnterCriticalSection(&g_cs);
        for (k = 0; k < N.players; k++) {
            int found = 0;
            for (j = 0; j < count; j++) if (v.players[j].slot == N.start_slots[k]) found = 1;
            if (!found) left |= 1u << k;
        }
        /* two or more players stay: they go on in lockstep, the gone one's port at rest (P_GONE) */
        go_on = gone_can_go_on(left);
        if (go_on) fresh = gone_mark(left, "it left the room");
        LeaveCriticalSection(&g_cs);
        if (go_on) {
            if (fresh) gone_announce(fresh, 1);
            return;
        }
        fprintf(stderr, "[NETPLAY] a player left the match (positions 0x%X, step %u): it finishes offline\n",
                (unsigned)left, N.step);
        InterlockedExchange(&N.lockstep, 0);
        fight_input();              /* their ports stay plugged in, at rest, until the match ends */
        SetEvent(N.arrived);
        set_status("A player left the match; it finishes offline.");
        if (N.fighting_seen && MEM32(G_MATCH_PHASE) < 2u) {
            report_left(left);
            toast(10000, N.eight ? "A player left the fight. START quits." :      /* 8-way: needs two who stayed */
                  "A player left the fight: it counts as their loss if they were signed in. START quits.");
        }
    }
}

static char g_community_pool_room[6];   /* build 115: the COMMUNITY quick room whose venues this PC has set */
static int g_test_hill_pick;   /* tests: the fighter picked on the room screen (RECOMP_TEST_HILL_ROOM / _PICK) */
static ULONGLONG g_hill_room_quit_at;   /* the last try to take the game off its results for the room screen */
static int g_hill_left_deferred;        /* left the room with a next fight set: it is ended back in the menus */

/* Build 73: the fighter this PC readies with in a hill room by itself: its pick there (until the room has it,
 * hill_pick_tick), else the fighter of its last own fight. */
static int koth_ready_fighter(void)
{
    if (N.koth_pick >= 0) return N.koth_pick;
    if (N.koth_own_fighter >= 0) return N.koth_own_fighter;
    return N.report_m.fighter[N.pos >= 0 && N.pos < MAXP ? N.pos : 0];
}

/* This PC's state in the room's line (NETLINE_*, -1 not in it), and its fighter and ready flag as the room
 * has them (-1: not in the room). With g_cs held. */
static int hill_my_state(void)
{
    int i;
    if (!N.roomv.in_room || !N.roomv.hill.valid) return -1;
    for (i = 0; i < N.roomv.hill.count; i++)
        if (N.roomv.hill.line[i].slot == N.roomv.you) return N.roomv.hill.line[i].state;
    return -1;
}

static int room_my_fighter(int *ready)
{
    int i;
    if (ready) *ready = 0;
    for (i = 0; N.roomv.in_room && i < N.roomv.player_count; i++)
        if (N.roomv.players[i].slot == N.roomv.you) {
            if (ready) *ready = N.roomv.players[i].ready;
            return N.roomv.players[i].fighter;
        }
    return -1;
}

/* King of the Hill: the room's line (docs/research/king-of-the-hill.md 8.4), after every ROOM of
 * such a room and once a second while a pair is called or votes. */
static void on_hill(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    NetHill h;
    char code[7];
    int i, v, auto_ready = -1, called_off = 0;
    memset(&h, 0, sizeof(h));
    rdbytes(&r, code, 6);
    code[6] = 0;
    h.phase = rd8(&r);
    v = rd8(&r); h.king = v == 0xFF ? -1 : v;
    h.streak = rd8(&r); h.streak |= rd8(&r) << 8;
    h.ms_left = rd8(&r); h.ms_left |= rd8(&r) << 8;
    rdbytes(&r, &h.seed, 4);
    h.seed = get32((const uint8_t *)&h.seed);
    h.fights = rd8(&r); h.fights |= rd8(&r) << 8;
    v = rd8(&r); h.last_winner = v == 0xFF ? -1 : v;
    v = rd8(&r); h.last_loser = v == 0xFF ? -1 : v;
    h.last_how = rd8(&r);
    h.count = rd8(&r);
    if (r.bad || h.phase > NETHILL_FIGHTING || h.count > ROOMSLOTS) return;
    for (i = 0; i < h.count; i++) {
        h.line[i].slot = rd8(&r);
        h.line[i].state = rd8(&r);
        h.line[i].wins = rd8(&r); h.line[i].wins |= rd8(&r) << 8;
        if (h.line[i].slot >= ROOMSLOTS || h.line[i].state > NETLINE_AWAY) r.bad = 1;
    }
    if (r.bad) return;
    h.valid = 1;
    h.received = GetTickCount64();
    EnterCriticalSection(&g_cs);
    if (!N.roomv.in_room || memcmp(N.roomv.code, code, 6)) {     /* not (or no longer) this room */
        LeaveCriticalSection(&g_cs);
        return;
    }
    if (N.roomv.hill.valid && N.roomv.hill.fights != h.fights)
        fprintf(stderr, "[NETPLAY] hill: fight %d over (how %d, winner slot %d, loser slot %d), king slot %d x%d\n",
                h.fights, h.last_how, h.last_winner, h.last_loser, h.king, h.streak);
    if (N.roomv.hill.phase != h.phase || !N.roomv.hill.valid) {
        char line[96];
        int n = 0;
        for (i = 0; i < h.count && n < (int)sizeof(line) - 8; i++)
            n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%d:%d", i ? " " : "", h.line[i].slot, h.line[i].state);
        line[n] = 0;
        fprintf(stderr, "[NETPLAY] hill: phase %d, king slot %d x%d, line %s\n", h.phase, h.king, h.streak, line);
    }
    /* the watched fight stays known while it runs */
    h.watch_seed = N.roomv.hill.watch_seed;
    h.watch_venue = N.roomv.hill.watch_venue;
    h.watch_count = N.roomv.hill.watch_count;
    memcpy(h.watch_slots, N.roomv.hill.watch_slots, sizeof(h.watch_slots));
    memcpy(h.watch_fighters, N.roomv.hill.watch_fighters, sizeof(h.watch_fighters));
    if (h.phase != NETHILL_FIGHTING) h.watch_seed = 0;
    N.roomv.hill = h;
    N.roomv.version++;
    /* this PC's RESULT got through: the fight is over on the relay */
    if (N.koth_winner >= 0 && (h.fights != N.koth_fights || h.phase != NETHILL_FIGHTING || h.seed != N.start_seed)) {
        fprintf(stderr, "[NETPLAY] hill: the result is in (fights %d)\n", h.fights);
        N.koth_winner = -1;
    }
    /* Called again while still on the results of the fight this PC just fought (the winner stays
     * on; with two in the room, both): the results and the summary take longer than the ready time,
     * so the king was skipped and lost the crown before its game was back on the hill (three-copy
     * test, 2026-10-25). Whoever has just fought is there: ready at once, with the same fighter.
     * koth_results: also after a deferred fight was called off (below), while the results still show.
     * Build 73: not at once but HILL_AUTOREADY_MS later (hill_autoready_tick), still well inside the ready time:
     * readied at once, the next fight started a second after the decision and this PC's game went from its
     * results straight into it, so a player in an FFA rotation room of four never saw the room screen, its
     * CHOOSE FIGHTER and LEAVE ROOM (a player report, builds 71/72). A crew battle keeps the old way. */
    if (h.phase == NETHILL_CALLING && N.koth_results && N.koth_ready_for != h.fights + 1) {
        for (i = 0; i < h.count; i++)
            if (h.line[i].slot == N.roomv.you && h.line[i].state == NETLINE_CALLED) {
                ULONGLONG now = GetTickCount64();
                int wait = h.ms_left - (int)HILL_AUTOREADY_MARGIN_MS;
                N.koth_ready_for = h.fights + 1;
                if (CREW_HERE()) {
                    auto_ready = koth_ready_fighter();
                    continue;
                }
                N.koth_call_end = now + (ULONGLONG)(h.ms_left > 0 ? h.ms_left : 0);
                N.koth_auto_fights = h.fights;
                if (READYUP_HERE()) {   /* build 76: the room screen readies it, and only there (hill_readyup_tick) */
                    N.koth_auto_at = 0;
                    fprintf(stderr, "[NETPLAY] hill: called for the next fight on this fight's results; the fight waits "
                            "for READY on the room screen (%.1f s left)\n", (h.ms_left > 0 ? h.ms_left : 0) / 1000.0);
                    continue;
                }
                /* to the room screen asked for (START on the results): it readies itself only at the end */
                if (!N.hill_room_req && !N.hill_room_next && wait > (int)HILL_AUTOREADY_MS) wait = (int)HILL_AUTOREADY_MS;
                N.koth_auto_at = now + (ULONGLONG)(wait > 0 ? wait : 0);
                fprintf(stderr, "[NETPLAY] hill: called for the next fight on this fight's results; ready by itself in "
                        "%.1f s unless the room screen readies it first\n", (wait > 0 ? wait : 0) / 1000.0);
            }
    }
    /* The next fight was agreed while this game still showed the last one's results (a deferred
     * START), and the relay has ended it since: the opponent left (how 3) or did not come. Nothing
     * may be set up for it any more: this PC loaded a fight against a gone opponent once back from
     * the results, ran to step 8 and gave up (Farouk's F9 report 3d59ef, 2026-10-28). Over means the
     * hill's fight count moved on, or another fight runs: a HILL sent before the START (still
     * "calling", the same count) can arrive after it and must not end it. */
    if (N.start_deferred && N.koth_match &&
        (h.fights != N.koth_fights || (h.phase == NETHILL_FIGHTING && h.seed != N.start_seed)) &&
        InterlockedExchange(&N.start_deferred, 0))
        called_off = 1;
    LeaveCriticalSection(&g_cs);
    if (called_off && N.watching) {     /* a watch that waited for the menus: nothing to say */
        fprintf(stderr, "[NETPLAY] hill: the watched fight is over on the relay before this game was back from its "
                "results (fights %d); not watched\n", h.fights);
        end_hub_match("Back on the hill.");
        called_off = 0;
    }
    if (called_off) {
        fprintf(stderr, "[NETPLAY] hill: the deferred fight is over on the relay (fights %d, how %d, phase %d); not started\n",
                h.fights, h.last_how, h.phase);
        end_hub_match("The next fight was called off: back on the hill.");
        if (h.last_how == NETHOW_LEFT && N.players == 2)
            toast(8000, "The next fight was called off (%s left): back on the hill.", player_name(1 - N.pos));
        else
            toast(8000, "The next fight was called off: back on the hill.");
    }
    {   /* build 70: called for the next fight while this PC watches the last one: off to the hill screen */
        int called = 0;
        EnterCriticalSection(&g_cs);
        if (h.phase == NETHILL_CALLING && HILL_WATCHING() && !N.hill_called)
            for (i = 0; i < h.count; i++)
                if (h.line[i].slot == N.roomv.you && (h.line[i].state == NETLINE_CALLED || h.line[i].state == NETLINE_READY))
                    called = N.hill_called = 1;
        LeaveCriticalSection(&g_cs);
        if (called) {
            fprintf(stderr, "[NETPLAY] hill: called for the next fight while watching (step %u): leaving the watched fight\n", N.step);
            if (!N.hill_leave) {
                N.hill_leave = 1;
                N.hill_leave_at = GetTickCount64();
                N.hill_leave_why = "this PC is called";
            }
            toast(8000, "YOU'RE UP: back to the hill to get ready.");
        }
    }
    if (auto_ready >= 0) {      /* a crew battle's fighter: at once, as before */
        fprintf(stderr, "[NETPLAY] hill: called again straight after the fight; ready with fighter %d\n", auto_ready);
        netplay_lobby_ready(1, auto_ready);
    }
}

/* Build 73, on the network thread: the call that came on this PC's results readies it now (koth_auto_at), on
 * the results or on the room screen, unless it is ready already (A there) or no longer called. A player who
 * went to the room screen meanwhile (START on the results) gets the whole ready time but the margin; the
 * others never wait longer than the ready time (as for any called player), and with nobody pressing anything
 * the fight starts HILL_AUTOREADY_MS after the call, inside the 15-20 s results cap (hill_results_tick). */
static void hill_autoready_tick(ULONGLONG now)
{
    int state, fighter;
    if (!N.koth_auto_at || now < N.koth_auto_at) return;
    N.koth_auto_at = 0;
    EnterCriticalSection(&g_cs);
    state = HILL_MENU_ROOM() && N.roomv.hill.phase == NETHILL_CALLING && N.roomv.hill.fights == N.koth_auto_fights
            ? hill_my_state() : -1;
    fighter = koth_ready_fighter();
    LeaveCriticalSection(&g_cs);
    if (state != NETLINE_CALLED) return;
    fprintf(stderr, "[NETPLAY] hill: called again straight after the fight; ready with fighter %d (%s)\n", fighter,
            N.koth_results ? "still on its results" : N.hill_room_req ? "on the room screen it asked for" : "on the room screen");
    netplay_lobby_ready(1, fighter);
}

/* Build 73, on the network thread: a fighter picked in a hill room while the room could not take it (this PC
 * voted or fought: the relay keeps a fighter's fighter then) goes to the room again once it can, so the pick
 * counts from the next fight; three tries (a room's FIGHTER RULES may swap it for another). */
static void hill_pick_tick(ULONGLONG now)
{
    int have, ready, pick, state, locked, phase;
    if (N.koth_pick < 0) return;
    EnterCriticalSection(&g_cs);
    if (!N.lobby || !N.roomv.in_room || !NETPLAY_IS_HILL(N.roomv.settings.mode)) {
        N.koth_pick = -1;
        LeaveCriticalSection(&g_cs);
        return;
    }
    have = room_my_fighter(&ready);
    pick = N.koth_pick;
    state = hill_my_state();
    phase = N.roomv.hill.valid ? N.roomv.hill.phase : NETHILL_WAITING;
    locked = (phase == NETHILL_VOTING || phase == NETHILL_FIGHTING) && state == NETLINE_FIGHTING;
    if (have == pick || N.koth_pick_tries >= 3) N.koth_pick = -1;
    LeaveCriticalSection(&g_cs);
    if (have == pick || N.koth_pick < 0 || locked || now - N.koth_pick_sent < 1500) return;
    N.koth_pick_tries++;
    fprintf(stderr, "[NETPLAY] hill: this PC's pick, fighter %d, to the room again (it has %d): from the next fight\n",
            pick, have);
    netplay_lobby_ready(ready, pick);
}

/* Build 115, on the network thread: the relay opens a COMMUNITY quick room with the game's own venues; its host, still
 * alone there, adds this PC's community venues once (where the venue presets allow them: one-on-one modes and King of
 * the Hill, not a mode with more fighters). Once per room, and never with a second player in it: SETTINGS clears
 * every READY. */
static void community_pool_tick(void)
{
    NetRoomSettings want;
    const OnlineMode *om;
    const OnlineVenue *v;
    int ids[64], n = 0, count, i, k, added = 0;
    EnterCriticalSection(&g_cs);
    if (!N.lobby || !N.roomv.in_room || N.roomv.you != N.roomv.host || N.roomv.phase != 0 || N.roomv.player_count != 1 ||
        N.pend_len || !(N.roomv.settings.fighter_rules & NETPLAY_RULES_COMMUNITY) ||
        strncmp(N.roomv.settings.name, "Quick: ", 7) || NETPLAY_IS_FFAROT(N.roomv.settings.mode) ||
        !memcmp(g_community_pool_room, N.roomv.code, 6)) {
        LeaveCriticalSection(&g_cs);
        return;
    }
    memcpy(g_community_pool_room, N.roomv.code, 6);
    want = N.roomv.settings;
    LeaveCriticalSection(&g_cs);
    om = online_mode(want.mode);
    if (om && (om->venue || om->fighters > 2)) return;
    count = online_venues(&v);
    for (i = 0; i < count && n < 64; i++) {
        for (k = 0; k < want.pool_count && want.pool[k] != v[i].fe_id; k++) {}
        if (ONLINE_NEW_VENUE(v[i].fe_id) && k == want.pool_count) ids[n++] = v[i].fe_id;
    }
    while (n > 0 && want.pool_count < 32) {     /* more than fit: which ones is drawn anew for each room */
        k = online_random_below(n);
        want.pool[want.pool_count++] = (unsigned char)ids[k];
        ids[k] = ids[--n];
        added++;
    }
    if (!added) return;
    fprintf(stderr, "[NETPLAY] COMMUNITY room %.6s: %d community venue%s added to its vote (%d in all)\n",
            g_community_pool_room, added, added == 1 ? "" : "s", want.pool_count);
    netplay_lobby_settings(&want);
}

/* Build 70: whether this PC runs the hill fight of this WATCH (docs/research/king-of-the-hill.md 9.2): the
 * relay sends the fighters' entries to watchers that announced it (CAPS_HILL_WATCH), the player's setting
 * [online] hill_watch is on (RECOMP_HILL_WATCH=0 turns it off), and START did not take it back to the hill
 * screen from this fight. Otherwise the hill screen shows the names (build 69 and older always). */
static int hill_watch_wanted(void)
{
    const char *e = getenv("RECOMP_HILL_WATCH");
    if (e && *e) return atoi(e) != 0;
    return recomp_settings_get("online", "hill_watch", 1) != 0;
}

static int hill_watch_runs(uint32_t seed, const int *slots, int count)
{
    int i;
    /* build 73: not after START on this PC's results asked for the room screen, until its own next fight */
    if (!relay_has(CAPS_HILL_WATCH) || !hill_watch_wanted() || seed == N.hill_skip_seed || !N.roomv.in_room ||
        SPECTATOR_HERE() || N.hill_room_req)
        return 0;
    for (i = 0; i < count; i++) if (slots[i] == N.roomv.you) return 0;     /* a fighter gets START */
    /* Builds 71-83 kept the names screen for a fight of four (an FFA rotation room of five or more): this
     * PC's pad sat on the fourth fighter's port, its presses reached that fighter's intro here alone and the
     * picture went out of sync (logs/dj/20261110-061005-online, -060501-online). Since build 84 a watcher's
     * pad is on no port (assign_input), so a fight of four is watched live like the others.
     * RECOMP_HILL_WATCH_FOUR=0 (tests): the old rule. */
    if (count >= 4 && getenv("RECOMP_HILL_WATCH_FOUR") && atoi(getenv("RECOMP_HILL_WATCH_FOUR")) == 0) return 0;
    /* this PC's own fight still runs here (not decided yet); decided, on its results, the watch waits for the
     * menus (on_start_as defers it as it defers a START there) */
    if (N.match_live && !N.watching && !N.koth_results) return 0;
    return 1;
}

/* King of the Hill, FFA rotation: a fight this PC watches (START's body). Build 69 and older showed the
 * names only; since build 70 the fight runs here as a spectator's would (hill_watch_runs). */
static void on_start_as(const uint8_t *b, int len, int watching);
static void on_watch(const uint8_t *b, int len)
{
    Reader r = { b, len, 0, 0 };
    if (!NETPLAY_IS_HILL(N.roomv.settings.mode)) {     /* spectator mode: the match this PC watches */
        if (SPECTATOR_HERE()) on_start_as(b, len, 1);
        return;
    }
    uint32_t seed;
    int count, venue, i, slots[MAXP], fighters[MAXP];
    if (len < 8) return;
    seed = get32(b);
    r.i = 4;
    rd8(&r);                    /* mode: 0, One on One (FFA rotation: 2 or 3 with three or four) */
    rd8(&r);                    /* rules */
    venue = rd8(&r);
    count = rd8(&r);
    if (count < 2 || count > MAXP4 || (count != 2 && !NETPLAY_IS_FFAROT(N.roomv.settings.mode))) return;
    memset(slots, 0xFF, sizeof(slots));
    memset(fighters, 0xFF, sizeof(fighters));
    for (i = 0; i < count; i++) { slots[i] = rd8(&r); fighters[i] = rd8(&r); }
    if (r.bad) return;
    EnterCriticalSection(&g_cs);
    if (N.roomv.in_room && N.roomv.hill.watch_seed != seed) {
        int live = hill_watch_runs(seed, slots, count);
        N.roomv.hill.watch_seed = seed;
        N.roomv.hill.watch_venue = venue;
        N.roomv.hill.watch_count = count;
        memcpy(N.roomv.hill.watch_slots, slots, sizeof(slots));
        memcpy(N.roomv.hill.watch_fighters, fighters, sizeof(fighters));
        N.roomv.version++;
        fprintf(stderr, "[NETPLAY] WATCH: seed %08X, venue %d, %d fighters, slots %d and %d (%s)\n",
                seed, venue, count, slots[0], slots[1], live ? "watching live: the fight runs here" :
                "watching, not running the fight");
        LeaveCriticalSection(&g_cs);
        if (live) on_start_as(b, len, 3);      /* 3: a hill fight, watched */
        return;
    }
    LeaveCriticalSection(&g_cs);
}

/* ---- created fighters (docs/research/created-fighter-online.md) ---- */

/* RECORD: a member's record (an empty one: none), or the relay's copy of ours. */
static void on_record(const uint8_t *b, int len)
{
    int slot, n;
    if (len < 3) return;
    slot = b[0];
    n = b[1] | b[2] << 8;
    if ((n != 0 && n != CP_REC_LEN) || len != 3 + n) return;
    if (n && !cp_record_sealed(b + 3)) return;
    EnterCriticalSection(&g_cs);
    if (slot == RECORD_SELF) {
        uint32_t crc = n ? cp_record_crc(b + 3) : 0;
        if (crc != N.cp_acked)
            fprintf(stderr, "[NETPLAY] the relay %s\n", crc ? "keeps this player's created fighter" : "keeps no created fighter for this player");
        N.cp_acked = crc;
        if (!crc && N.cp_mine_state > 0) N.cp_tries = 99;     /* refused: do not repeat */
    } else if (slot < ROOMSLOTS) {
        /* tests: RECOMP_TEST_CP_DROP=1 drops the other members' records until the first START (it
         * fetches them with RECGET), =2 drops every one (the START's wait for them gives up) */
        static int drop = -1;
        if (drop < 0) drop = getenv("RECOMP_TEST_CP_DROP") ? atoi(getenv("RECOMP_TEST_CP_DROP")) : 0;
        if (n && (drop >= 2 || (drop == 1 && !N.start_seed))) {
            LeaveCriticalSection(&g_cs);
            fprintf(stderr, "[NETPLAY] tests: slot %d's record dropped (RECOMP_TEST_CP_DROP)\n", slot);
            return;
        }
        if (n) memcpy(N.cp_rec[slot], b + 3, CP_REC_LEN);
        if (N.cp_have[slot] != (n != 0) || (n && memcmp(N.cp_rec[slot], b + 3, CP_REC_LEN))) N.roomv.version++;
        N.cp_have[slot] = n != 0;
    }
    LeaveCriticalSection(&g_cs);
}

/* Whether every record the last START named is here (the own one included). */
static int cp_records_complete(int ask)
{
    int slot, complete = 1;
    for (slot = 0; slot < ROOMSLOTS; slot++) {
        if (!N.cp_start_crc[slot]) continue;
        if (slot == N.slot && N.cp_mine_state > 0 && cp_record_crc(N.cp_mine) == N.cp_start_crc[slot]) {
            memcpy(N.cp_rec[slot], N.cp_mine, CP_REC_LEN);
            N.cp_have[slot] = 1;
        } else if (slot == N.slot && N.cp_prev_crc && N.cp_prev_crc == N.cp_start_crc[slot]) {
            /* the relay started the match before the new pick reached it: every PC plays the old one */
            memcpy(N.cp_rec[slot], N.cp_prev, CP_REC_LEN);
            N.cp_have[slot] = 1;
        }
        if (!(N.cp_have[slot] && cp_record_crc(N.cp_rec[slot]) == N.cp_start_crc[slot])) {
            /* the relay's copy is not here, but this PC's own created fighters hold the same record
             * (the players share the save files): played from that, no RECGET needed. The CRC covers
             * the whole record and cp_local_find checks it, so every PC writes the same bytes. */
            uint8_t local[CP_REC_LEN];
            int index = -1;
            if (cp_local_find(N.cp_start_crc[slot], local, &index)) {
                char name[CP_NAME_MAX + 1];
                memcpy(N.cp_rec[slot], local, CP_REC_LEN);
                N.cp_have[slot] = 1;
                N.roomv.version++;
                cp_record_name(local, name, sizeof(name));
                fprintf(stderr, "[NETPLAY] slot %d plays record %08X: not here from the relay; this PC's own created "
                        "fighter %d (%s) is the same record, played from that\n", slot, N.cp_start_crc[slot], index, name);
            }
        }
        if (N.cp_have[slot] && cp_record_crc(N.cp_rec[slot]) == N.cp_start_crc[slot]) continue;
        complete = 0;
        if (ask)
            fprintf(stderr, "[NETPLAY] slot %d plays record %08X; this PC has %s%08X\n", slot, N.cp_start_crc[slot],
                    N.cp_have[slot] ? "" : "none, last ", N.cp_have[slot] ? cp_record_crc(N.cp_rec[slot]) : 0u);
        if (ask && N.have_token) {
            uint8_t gb[6 + 8 + 1];
            int k = header(gb, T_RECGET);
            memcpy(gb + k, N.token, 8); k += 8;
            gb[k++] = (uint8_t)slot;
            send_raw(gb, k);
        }
    }
    return complete;
}

int netplay_created_record(int pos, uint8_t *out)
{
    int slot, ok = 0;
    if (pos < 0 || pos >= MAXP) return 0;
    EnterCriticalSection(&g_cs);
    slot = N.start_slots[pos];
    if (slot >= 0 && slot < ROOMSLOTS && N.cp_start_crc[slot] && N.cp_have[slot] &&
        cp_record_crc(N.cp_rec[slot]) == N.cp_start_crc[slot])
        ok = cp_record_sanitize(N.cp_rec[slot], out);
    LeaveCriticalSection(&g_cs);
    return ok;
}

int netplay_slot_created(int slot, char *name, int size, const char **style)
{
    uint8_t rec[CP_REC_LEN], ok[CP_REC_LEN];
    int have = 0;
    if (size > 0) name[0] = 0;
    if (style) *style = "";
    if (slot < 0 || slot >= ROOMSLOTS) return 0;
    EnterCriticalSection(&g_cs);
    if (slot == N.slot && N.cp_mine_state > 0) { memcpy(rec, N.cp_mine, CP_REC_LEN); have = 1; }
    else if (N.cp_have[slot]) { memcpy(rec, N.cp_rec[slot], CP_REC_LEN); have = 1; }
    LeaveCriticalSection(&g_cs);
    if (!have || !cp_record_sanitize(rec, ok)) return 0;
    cp_record_name(ok, name, size);
    if (style) *style = cp_record_style(ok);
    return 1;
}

int netplay_created_available(void)
{
    /* the relay keeps the picked record, or kept the one before and the new pick is on its way */
    return N.lobby && N.relay_caps > 0 && (N.relay_caps & CAPS_CREATED) && N.cp_mine_state > 0 &&
           ((N.cp_acked && N.cp_acked == cp_record_crc(N.cp_mine)) || (N.cp_prev_crc && N.cp_tries < RETRIES));
}

/* The record this PC uploads becomes `rec` (g_cs held); the one the relay has stays valid for START until the new one is kept. */
static void cp_mine_set(const uint8_t *rec, const char *why)
{
    if (N.cp_mine_state > 0 && !memcmp(rec, N.cp_mine, CP_REC_LEN)) return;
    if (N.cp_mine_state > 0 && N.cp_acked && N.cp_acked == cp_record_crc(N.cp_mine)) {
        memcpy(N.cp_prev, N.cp_mine, CP_REC_LEN);
        N.cp_prev_crc = N.cp_acked;
    }
    memcpy(N.cp_mine, rec, CP_REC_LEN);
    if (N.cp_mine_state) N.cp_mine_state = 1;     /* not read yet (0): the session reads the pick */
    N.cp_tries = 0;
    N.cp_sent = 0;      /* the upload goes out with the next pass */
    N.roomv.version++;
    fprintf(stderr, "[NETPLAY] created fighter %s: record %08X\n", why, cp_record_crc(rec));
}

int netplay_created_pick(int index)
{
    uint8_t rec[CP_REC_LEN];
    if (!cp_local_set_pick(index) || !cp_local_record(rec)) return 0;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    cp_mine_set(rec, "picked");
    LeaveCriticalSection(&g_cs);
    return 1;
}

/* The game saved a profile (MemCard.Save): the player may have changed the created fighter (its moves, its look).
 * The list was read once per session and the upload kept the old record, so online fights used the old moves until
 * the game was restarted (Lukio, build 99). cp_tick_refresh reads the saves again once the save has been written
 * and sends the changed record, between matches only: both PCs play the record the relay holds for the START. */
static int memcard_save_busy(void);

static void cp_tick_refresh(void)
{
    uint8_t rec[CP_REC_LEN];
    int have;
    if (!g_cp_dirty || N.match_live || N.cp_waiting || memcard_save_busy()) return;
    InterlockedExchange(&g_cp_dirty, 0);
    created_fighter_reload();
    have = cp_local_record(rec);        /* outside g_cs: it reads files */
    EnterCriticalSection(&g_cs);
    if (have && N.cp_mine_state != 0) cp_mine_set(rec, "changed in the game's menus");
    LeaveCriticalSection(&g_cs);
}

static DWORD WINAPI delayed_setup(LPVOID arg)
{
    static int delay = -1;
    if (delay < 0) delay = getenv("RECOMP_TEST_START_DELAY_MS") ? atoi(getenv("RECOMP_TEST_START_DELAY_MS")) : 0;
    Sleep((DWORD)delay);
    automatch_request((AutoMatch *)arg);
    return 0;
}

/* 8-way: the START's seats make sense: 5..8 of them, even in a team fight, and each player of the START in one seat. (All
 * players on one side is a fight against the computer.) */
static int eight_seats_ok(const int *seats, int n, const int *slots, int count, int team)
{
    int i, j, found;
    if (n < NETPLAY_8WAY_MIN || n > NETPLAY_8WAY_MAX || count > n || (team && (n & 1))) return 0;
    for (j = 0; j < count; j++) {
        for (i = found = 0; i < n; i++)
            if (seats[i] == slots[j]) found++;
        if (found != 1) return 0;
    }
    for (i = found = 0; i < n; i++) found += seats[i] != 0xFF;
    return found == count;
}

/* Which fighter each player of the START plays (N.slot_of and its inverse). In every mode but 8-way the position is the
 * slot. In an 8-way Free for All too: the players have the lowest slots, the computer the rest. In a team fight side A
 * has fighter slots 0 1 4 5 and side B 2 3 6 7 (of six: 0 1 4 and 2 3 5), which keeps the game's own pairs in its first
 * four; within a side the players come first, in the order of their seats. So some port 0..3 is always a player's. */
static void eight_layout(const int *seats, int n, const int *slots, int count, int team)
{
    static const int side_slots[2][2][4] = { { { 0, 1, 4, -1 }, { 2, 3, 5, -1 } }, { { 0, 1, 4, 5 }, { 2, 3, 6, 7 } } };
    int i, j, s, at;
    N.eight = n > 0;
    for (i = 0; i < MAXP; i++) {
        N.slot_of[i] = i;
        N.pos_in[i] = i < count ? i : -1;
        N.side_of[i] = -1;
    }
    if (!n || !team) return;
    for (i = 0; i < MAXP; i++) N.pos_in[i] = -1;
    for (s = 0; s < 2; s++) {
        for (i = 0; i < n / 2; i++) N.side_of[side_slots[n == 8][s][i]] = s;
        for (i = s * (n / 2), at = 0; i < (s + 1) * (n / 2); i++)
            for (j = 0; j < count; j++)
                if (slots[j] == seats[i]) {
                    int f = side_slots[n == 8][s][at++];
                    N.slot_of[j] = f;
                    N.pos_in[f] = j;
                }
    }
}

static void on_start_as(const uint8_t *b, int len, int watching)
{
    Reader r = { b, len, 0, 0 };
    AutoMatch m;
    uint32_t seed;
    int count, i, j, slots[MAXP], fighters[MAXP], pos = -1, deferred, late = watching == 2, cpu = NETPLAY_CPU_HARD;
    int hill_watch = watching == 3, leaving = 0, ring_type = RING_NONE;
    int skin_of_slot[ROOMSLOTS], templ[MAXP], fixed = 0;
    int cpu_stock[MAXP] = { 0 }, cpu_com[MAXP] = { 0 }, cpu_wanted = 0;
    unsigned cpu_print = 0;
    int tower_floor = 0, tower_floors = 0, tower_rules = 0, tower_tower = 0, tower_opp[2] = { 55, 55 };
    int it_flags = 0;
    unsigned lineup = 0;
    int seats[MAXP], seat_n = 0;       /* 8-way: each seat's room slot, 0xFF the computer */
    memset(skin_of_slot, 0, sizeof(skin_of_slot));
    if (len < 4) return;
    if (late || hill_watch) watching = 1;   /* T_WATCHLATE: watched like a WATCH, from the players' next fight */
    seed = get32(b);
    r.i = 4;
    memset(&m, 0, sizeof(m));
    m.type = rd8(&r);
    m.rules = rd8(&r);
    m.venue = rd8(&r);
    count = rd8(&r);
    if (count < 2 || count > MAXP) return;
    for (i = 0; i < count; i++) { slots[i] = rd8(&r); fighters[i] = rd8(&r); }
    if (r.bad) return;
    for (i = 0; i < count; i++) templ[i] = fighters[i];     /* build 95: a number's template (START's byte) */
    {   /* created fighters: the records START names (absent: none) */
        uint32_t named[ROOMSLOTS];
        int trailer;
        memset(named, 0, sizeof(named));
        if (r.i < r.n) {
            int nc = rd8(&r), k;
            for (k = 0; k < nc && !r.bad; k++) {
                int s = rd8(&r), j;
                uint32_t crc = 0;
                for (j = 0; j < 4; j++) crc |= (uint32_t)rd8(&r) << (8 * j);     /* in order: no reads in one expression */
                if (s < ROOMSLOTS) named[s] = crc;
            }
            if (r.bad) return;
        }
        if (r.i < r.n) {    /* build 67: the CPU fighters' level, after the created fighters (absent: Hard) */
            cpu = rd8(&r);
            if (r.bad || cpu > NETPLAY_CPU_EASY) return;
        }
        if (r.i < r.n) {    /* build 85: the players' skins, after the CPU level (relays answering CAPS_SKINS) */
            int ns = rd8(&r), k, wide = (ns & 0x80) != 0;      /* build 94: the count's top bit: u16 skins */
            ns &= 0x7F;
            for (k = 0; k < ns && !r.bad; k++) {
                int s = rd8(&r), v = rd8(&r);
                if (wide) v |= rd8(&r) << 8;
                if (s < ROOMSLOTS && v <= FIGHTER_SKINS_PER && (wide || v <= FIGHTER_SKINS_WIRE_OLD)) skin_of_slot[s] = v;
            }
            if (r.bad) return;
        }
        if (r.i < r.n) {    /* build 86: the community fighters' numbers, after the skins (relays answering
                             * CAPS_UNLIMITED); each replaces its player's template byte */
            int nn = rd8(&r), k;
            for (k = 0; k < nn && !r.bad; k++) {
                int s = rd8(&r), j;
                uint32_t num = 0;
                for (j = 0; j < 4; j++) num |= (uint32_t)rd8(&r) << (8 * j);
                if (r.bad || num > 0x7FFFFFFFu || !is_number((int)num)) return;
                for (j = 0; j < count; j++) if (slots[j] == s) fighters[j] = (int)num;
                fprintf(stderr, "[BANKS] START: slot %d plays community fighter %u\n", s, (unsigned)num);
            }
            if (r.bad) return;
        }
        tower_floor = 0;
        trailer = r.i < r.n ? rd8(&r) : -1;
        if (trailer == IT_TRAILER) {   /* illegal tech, stage 2: a set room's enforcement (relay/illegaltech.go) */
            it_flags = rd8(&r);
            if (r.bad) it_flags = 0;
        }
        if (trailer == EIGHT_TRAILER) {     /* 8-way: how many fight and who sits where (relay/eightway.go) */
            seat_n = rd8(&r);
            for (i = 0; i < seat_n && i < MAXP; i++) seats[i] = rd8(&r);
            if (r.bad || !eight_seats_ok(seats, seat_n, slots, count, m.type == ONLINE_MODE_TEAM)) {
                fprintf(stderr, "[NETPLAY] START: 8-way seats this game cannot play (%d fighters, %d players)\n", seat_n, count);
                return;
            }
        }
        if (trailer == TOWER_TRAILER) {    /* Team Tower Online: the floor and its CPUs (relay/tower.go) */
            tower_rules = rd8(&r);
            tower_tower = rd8(&r);
            tower_floor = rd8(&r); tower_floor |= rd8(&r) << 8;
            tower_floors = rd8(&r); tower_floors |= rd8(&r) << 8;
            tower_opp[0] = rd8(&r); tower_opp[0] |= rd8(&r) << 8;
            tower_opp[1] = rd8(&r); tower_opp[1] |= rd8(&r) << 8;
            if (r.bad || !online_fighter_has_row(tower_opp[0]) || !online_fighter_has_row(tower_opp[1])) {
                fprintf(stderr, "[NETPLAY] START: a tower trailer this game cannot play (floor %d, CPUs %d + %d)\n",
                        tower_floor, tower_opp[0], tower_opp[1]);
                return;
            }
        }
        if (count > MAXP4 && !seat_n) return;       /* more than four only with their seats */
        /* the four bank rows (124..127) are each PC's per-slot rows for the numbers: never a fighter of their own
         * online (an older client's place there); Doc on every PC that has them, as the relay's own fallback */
        if (fighter_banks_ready())
            for (i = 0; i < count; i++)
                if (fighter_banks_index(fighters[i]) >= 0) {
                    fprintf(stderr, "[BANKS] START: fighter %d is a bank row here; the player plays Doc\n", fighters[i]);
                    fighters[i] = 55;
                }
        if (!(N.start_seed && seed == N.start_seed)) {
            EnterCriticalSection(&g_cs);
            memcpy(N.cp_start_crc, named, sizeof(named));
            LeaveCriticalSection(&g_cs);
        }
    }
    if (N.start_seed && seed == N.start_seed) { N.start_this_play = 1; return; }     /* a repeat */
    /* King of the Hill: the last fight of this PC is still on its results screen (also when a
     * START deferred there was called off since: its match is over, the results still show) */
    deferred = N.lobby && N.koth_results && NETPLAY_IS_HILL(N.roomv.settings.mode);
    /* Build 70: this PC's game runs a watched hill fight (or loads it, or leaves it): the new fight, its own or
     * the next one watched, is set up once the game is back in the menus, as after its own fight's results */
    if (N.lobby && NETPLAY_IS_HILL(N.roomv.settings.mode) && (HILL_WATCHING() || N.hill_leave)) {
        deferred = leaving = 1;
        if (HILL_WATCHING()) {
            spec_play_summary();
            fprintf(stderr, "[NETPLAY] hill: %s while this PC still watches the last fight: leaving it first\n",
                    watching ? "the next fight's WATCH" : "this PC's START");
        }
    }
    if (N.lobby && watching && !late && N.watching && N.match_live && feed_offered() && !N.spec_late && !N.spec_results && !N.spec_menu) {
        /* late watching: the next fight came while this PC, behind the players, still runs or loads the last: the same */
        deferred = leaving = 1;
        fprintf(stderr, "[NETPLAY] late watching: the next match's WATCH while the last fight still runs here: leaving it first\n");
    }
    /* positions follow the room slots in order */
    for (i = 1; i < count; i++)
        for (j = i; j > 0 && slots[j - 1] > slots[j]; j--) {
            int t = slots[j]; slots[j] = slots[j - 1]; slots[j - 1] = t;
            t = fighters[j]; fighters[j] = fighters[j - 1]; fighters[j - 1] = t;
            t = templ[j]; templ[j] = templ[j - 1]; templ[j - 1] = t;
        }
    /* build 95 (netplay_lineup_rules.h): a fighter no PC has a row for (255, an unknown ID) plays Doc here and on every
     * other PC; one this PC lacks (a number, a new fighter's place) goes in the mask the players agree on (P_RTT) */
    lineup = netlineup_mask(fighters, count, lineup_stock, lineup_place, lineup_have, &fixed);
    if (fixed)
        fprintf(stderr, "[NETPLAY] START: %d fighter(s) without a database row on any PC (255: none named); they play "
                "Doc (55)\n", fixed);
    if (lineup)
        fprintf(stderr, "[BANKS] START: this PC lacks the fighters of positions mask %02X; every PC plays their template "
                "or Doc\n", lineup);
    for (i = 0; i < ROOMSLOTS; i++) N.pos_of_slot[i] = -1;
    eight_layout(seats, seat_n, slots, count, m.type == ONLINE_MODE_TEAM);
    for (i = 0; i < count; i++) {
        int f = fslot(i);
        if (slots[i] < ROOMSLOTS) N.pos_of_slot[slots[i]] = i;
        if (slots[i] == N.slot) pos = i;
        N.start_slots[i] = slots[i];
        m.fighter[f] = fighters[i];
        m.pad[f] = f;
        /* build 85: the look START gives the player; every PC of the match has the same skins (the room's content
         * print), and a skin this PC does not know plays the stock look (fighter_skins_set_slot) */
        m.skin[f] = slots[i] < ROOMSLOTS ? skin_of_slot[slots[i]] : 0;
    }
    if (pos < 0 && !watching) return;
    if (watching) pos = -1;         /* spectator mode: no position, every player is remote */
    m.count = count;
    {   /* the mode's free places go to CPU fighters, the same on every PC */
        const OnlineMode *mode = online_mode(m.type);
        const OnlineFighter *roster, *added;
        int roster_count = online_fighters(&roster), added_count = online_new_fighters(&added), ids[NEW_FIGHTER_MAX], k, com;
        for (k = com = 0; k < added_count && com < NEW_FIGHTER_MAX; k++)     /* those whose row is here: part of the print */
            if (netplay_fighter_loadable(added[k].id)) ids[com++] = added[k].id;
        com = fmode_cpu_roster(ids, com, ids, NEW_FIGHTER_MAX);
        cpu_wanted = !tower_floor && !seat_n && fmode_of_rules(N.roomv.settings.fighter_rules) == FMODE_COMMUNITY;
        for (i = seat_n; i-- > 0;) {        /* 8-way: the seats without a player, by fighter slot */
            uint32_t draw = mix32(seed ^ (0xC0FFEEu + (uint32_t)i));
            int tries, id = 55;
            if (!cpu_slot(i)) continue;
            for (tries = 0; tries < roster_count; tries++) {    /* the next fighter nobody plays yet */
                id = roster[(draw + (uint32_t)tries) % (uint32_t)roster_count].id;
                for (k = 0; k < seat_n; k++)
                    if ((!cpu_slot(k) || k > i) && m.fighter[k] == id) break;
                if (k == seat_n) break;
            }
            m.pad[i] = -1;
            cpu_stock[i] = cpu_com[i] = m.fighter[i] = id;
        }
        if (seat_n) m.count = seat_n;
        for (i = count; mode && !seat_n && i < mode->fighters && i < MAXP4; i++) {
            uint32_t draw = mix32(seed ^ (0xC0FFEEu + (uint32_t)i));
            m.pad[i] = -1;
            cpu_stock[i] = roster_count ? roster[draw % (uint32_t)roster_count].id : 55;
            if (tower_floor && i >= 2 && i <= 3) cpu_stock[i] = tower_opp[i - 2];   /* Team Tower Online: the floor's CPUs */
            /* build 115: a COMMUNITY room's are community fighters at places, the same draw from that list. Which list
             * plays is agreed at the sync point (netplay_lineup_agree); until then this PC shows what it expects */
            cpu_com[i] = com ? ids[draw % (uint32_t)com] : cpu_stock[i];
            m.fighter[i] = cpu_wanted ? cpu_com[i] : cpu_stock[i];
            m.count = i + 1;
        }
        if (m.count > count && !tower_floor && !seat_n) cpu_print = fmode_cpu_print(seed, pc_content_print(), ids, com);
        if (cpu_print && cpu_wanted)
            fprintf(stderr, "[NETPLAY] START: a COMMUNITY room: its CPU fighters come from %d community fighters (print %08X)\n",
                    com, cpu_print);
    }
    {   /* F0: a fight in a ring room carries its type in the report (the relay's RINGS named the room); asked before
         * g_cs is taken (netplay_servers.c has a lock of its own) */
        NetRoom rv;
        NetRingCard ring;
        netplay_lobby_room(&rv);
        ring_type = NETPLAY_IS_KOTH(rv.settings.mode) && netservers_ring_of(netservers_connected(), rv.code, &ring)
                    ? ring.type : RING_NONE;
        if (ring_type) fprintf(stderr, "[NETPLAY] ring bout in %s: %s (%s)\n", rv.code, ring.name,
                               ring_type_id(ring.type) ? ring_type_id(ring.type) : "?");
    }
    EnterCriticalSection(&g_cs);
    memset(N.rematch_want, 0, sizeof(N.rematch_want));
    memset(N.rematch_acks, 0, sizeof(N.rematch_acks));
    memset(N.rematch_ack, 0, sizeof(N.rematch_ack));
    N.gone_mask = 0;                /* every player of this START is here */
    memset(N.gone_from, 0, sizeof(N.gone_from));
    memset(N.gone_heard, 0, sizeof(N.gone_heard));
    memset(N.gone_fill_match, 0, sizeof(N.gone_fill_match));
    InterlockedExchange(&N.on_results, 0);
    N.start_seed = seed;
    N.session = seed;
    N.players = count;
    N.fighters = m.count;
    N.start_cpu = m.count > count ? cpu : NETPLAY_CPU_HARD;
    m.cpu_level = 2 - N.start_cpu;      /* 8-way: slots 4..; the first four's are cpu_level_apply's */
    for (i = 0; i < MAXP; i++) m.side[i] = N.side_of[i];
    memset(&g_fight_waits, 0, sizeof(g_fight_waits));    /* a new fight's own waits */
    N.pos = pos;
    if (pos >= 0 && pos < MAXP) N.koth_own_fighter = fighters[pos];
    N.watching = watching;
    N.hill_watch = hill_watch;
    N.hill_called = 0;
    if (!watching) N.hill_room_req = 0;     /* build 73: its own next fight: the room screen asked for is behind */
    if (leaving && !N.hill_leave) {
        N.hill_leave = 1;
        N.hill_leave_at = GetTickCount64();
        N.hill_leave_why = "a new fight came";
    }
    N.spec_start_down = 1;          /* a START held from before does not stop the watching */
    netplay_spectate_stop_clear();
    N.delay = LOBBY_DELAY;
    N.delay_fixed = 0;
    for (i = 0; i < MAXP; i++) N.peer_rtt[i] = -1, N.peer_rb[i] = N.peer_rb_cp[i] = N.peer_rb_must[i] = 0, N.peer_results[i] = N.peer_on_results[i] = 0;
    for (i = 0; i < MAXP; i++) N.peer_delay[i] = 0, N.peer_rb_max[i] = 0, N.peer_rb_r0[i] = 0, N.peer_usual[i] = -1;
    for (i = 0; i < MAXP; i++) N.peer_rb_off[i] = 0;
    for (i = 0; i < MAXP; i++) N.peer_lineup[i] = 0, N.start_template[i] = i < count ? templ[i] : 55;
    N.lineup_mine = lineup;
    memcpy(N.cpu_stock, cpu_stock, sizeof(N.cpu_stock));
    memcpy(N.cpu_com, cpu_com, sizeof(N.cpu_com));
    N.cpu_wanted = cpu_wanted;
    N.cpu_print = cpu_print;
    N.cpu_use = -1;
    memset(N.cpu_said, 0, sizeof(N.cpu_said));
    memset(N.cpu_heard, 0, sizeof(N.cpu_heard));
    g_rb_people = match_people(slots, count);
    if (pos >= 0 && pos < MAXP)     /* the relay's answer came before START */
        N.peer_rb_max[pos] = netdelay_rb_limit_ms(own_rb_limit(), g_rb_people == g_rb_people_last);
    if (pos >= 0 && pos < MAXP) N.peer_rb_r0[pos] = own_rb_r0();        /* build 78 */
    N.rb_slow_off = 0;              /* the per-match fallback for a slow PC holds until the next START */
    N.rbb_over = 0, N.rbb_start = 0, N.rbb_heavy = 0;
    N.chain_ask = N.chain_lock = 0;
    memset(N.rematch_flags, 0, sizeof(N.rematch_flags));
    spec_reset();
    N.spec_late = 0;
    N.seed_base = 0;
    /* This PC rolls back only when the relay allows it: the relay's switch turns rollback off for
     * everyone without a new build (2026-10-26, after rollback crashes). Since build 52 the relay may
     * make it mandatory for the room's mode (this_pc_rolls_back); otherwise the player's setting
     * decides. Sent in P_RTT, so every PC of the match decides from the same flags. */
    if (pos >= 0) {
        N.peer_rb[pos] = this_pc_rolls_back();
        N.peer_rb_cp[pos] = 1;
        N.peer_rb_must[pos] = rb_mandatory_here();
        N.peer_rb_off[pos] = rollback_choice_off();     /* build 110: kept for this START (P_RTT is sent again) */
        if (!N.peer_rb[pos]) {
            const char *why = N.peer_rb_off[pos] ? "the player set Rollback: Off (input delay)"
                            : !relay_allows_rb() ? (rollback_wanted() ? "rollback is switched off on the server" : NULL)
                            : rb_server_decides() && !rb_mandatory_here() ? "the server leaves this mode in lockstep"
                            : rb_mandatory_here() && !rollback_wanted() ? "this session started without rollback (a restart turns it on)"
                            : NULL;
            if (why) fprintf(stderr, "[NETPLAY] this PC plays the match in lockstep: %s\n", why);
        } else if (N.peer_rb_must[pos]) {
            fprintf(stderr, "[NETPLAY] the server makes rollback mandatory for this mode (class %02X)\n", room_rb_class());
        }
    }
    N.rb_match = 0;                         /* decided at the sync point */
    if (pos >= 0) {   /* this PC's ping as of now, with the worst of the last few as the jitter margin */
        int k, worst = N.rtt_ms > 0 ? N.rtt_ms : 0;
        for (k = 0; k < 5; k++) if (N.rtt_recent[k] > worst) worst = N.rtt_recent[k];
        N.peer_rtt[pos] = worst > 2000 ? 2000 : worst;
        k = netdelay_usual_ms(N.rtt_hist, NETDELAY_USUAL_N);
        N.peer_usual[pos] = k < 0 || k > 2000 ? N.peer_rtt[pos] : k;
    }
    N.match_count = 0;
    N.match_live = 1;
    N.match_seen = 0;
    N.over_pending = 0;
    InterlockedExchange(&g_spec_room_over, 0);
    N.start_this_play = 1;
    N.start_tick = GetTickCount64();
    N.load_done = N.load_hinted = 0;
    p2p_on_start(pos, count, watching);     /* the direct connection, when both players allow it */
    N.report_m = m;
    for (i = 0; i < MAXP; i++) {
        N.report_names[i][0] = 0;
        if (i < count)
            for (j = 0; j < N.roomv.player_count; j++)
                if (N.roomv.players[j].slot == slots[i])
                    snprintf(N.report_names[i], sizeof(N.report_names[i]), "%s", N.roomv.players[j].name);
    }
    snprintf(N.report_key, sizeof(N.report_key), "%.6s-%08X", N.roomv.code[0] ? N.roomv.code : N.room, seed);
    {   /* build 98: the versus screen's "LAST 10" for each player, asked in the background (hud_stats.c) */
        const char *list[MAXP];
        for (i = 0; i < MAXP; i++) list[i] = i < m.count && !cpu_slot(i) && m.pad[i] >= 0 ? N.report_names[fpos(i)] : "";
        hud_stats_recent_request(list, count < MAXP4 ? count : MAXP4);
    }
    N.report_ring = ring_type;
    N.reported = N.fighting_seen = 0;
    N.eight_left = 0;
    N.streak_counted = 0;
    disarm_crash_report();
    /* King of the Hill: one fight, then RESULT and back to the hill */
    N.koth_match = NETPLAY_IS_HILL(N.roomv.settings.mode);
    /* FFA rotation: the same, with up to four; a player who leaves is out and the others fight on */
    N.rot_match = NETPLAY_IS_FFAROT(N.roomv.settings.mode);
    N.rts_match = NETPLAY_IS_RTS(N.roomv.settings.mode);
    /* Team Tower Online: a floor of the room's climb (the tower trailer); its RESULT goes to the relay as a set game's */
    N.tower_match = !watching && tower_floor > 0 && NETPLAY_IS_TOWER(N.roomv.settings.mode) && count == 2 && m.type == 1;
    /* build 87: a Run the Streets room's rounds byte is its round rules (time limit, KO target; openworld.c reads it at
     * the set-up), never the game's own match rules, which stay 0 as before */
    N.rts_rules = N.rts_match && ow_rules_rts_valid(m.rules) ? m.rules : 0;
    if (N.rts_match) m.rules = N.report_m.rules = 0;
    memset(N.rot_out, 0, sizeof(N.rot_out));
    N.rot_outs = N.koth_order_n = 0;
    /* a ranked set's game: its RESULT goes to the relay too (the set's score, the loser's venue pick) */
    N.set_match = !watching && !N.koth_match && N.rank.valid && N.rank.has_set && !memcmp(N.rank_room, N.roomv.code, 6);
    N.set_game = N.rank.game;
    /* a tournament set's game: its RESULT goes to the relay too (the score, the loser's stage pick) */
    if (!watching && !N.koth_match && N.tset.match && !memcmp(N.tset_room, N.roomv.code, 6) && N.tset.state != NETTSET_OVER) {
        N.set_match = 1;
        N.set_game = N.tset.game;
    }
    if (N.tower_match) {
        N.set_match = 1;
        N.set_game = tower_floor;
    }
    /* build 112: a ranked or tournament set game reports its illegal-tech detections (illegal_tech.c; the detector
     * itself runs in every fight alike) */
    illegal_tech_set_reported(N.set_match && !N.tower_match);
    /* build 113 (stage 2): enforced when the START's trailer says so; the relay sends it on only in a ranked or
     * tournament set's room, to both players and their spectators alike (one START body), so every PC of the match
     * ends the fight at the same detection */
    N.it_enforce = (it_flags & IT_FLAG_ENFORCE) && !N.koth_match && !N.tower_match && !N.rot_match;
    N.it_res_on = 0;
    N.it_res_slots = 0;
    N.it_told = 0;
    if (it_flags & IT_FLAG_ENFORCE)
        fprintf(stderr, "[ILLEGAL-TECH] START: the relay enforces illegal tech in this match%s\n",
                N.it_enforce ? "" : " (not a set game here: ignored)");
    N.koth_fights = N.roomv.hill.fights;
    N.koth_winner = -1;
    N.tower_res_on = 0;
    N.koth_fought = N.koth_done = 0;
    N.start_deferred = 0;
    N.vs_king = -1;                 /* the versus screen's crown: the king as the START found it */
    N.vs_streak = N.roomv.hill.streak;
    if (N.koth_match && N.roomv.hill.valid)
        for (i = 0; i < count; i++) if (slots[i] == N.roomv.hill.king) N.vs_king = i;
    LeaveCriticalSection(&g_cs);
    reset_remote_pads();
    /* Team Tower Online: the floor towers.c plays (and off for any other START) */
    towers_online_floor(N.tower_match, tower_rules, tower_tower, tower_floor, tower_floors, tower_opp[0], tower_opp[1]);
    if (late)
        fprintf(stderr, "[NETPLAY] WATCHLATE: seed %08X, type %d, rules %d, venue %d, %d players; the match runs already: "
                "this PC watches from the players' next fight\n", seed, m.type, m.rules, m.venue, count);
    else if (watching)
        fprintf(stderr, "[NETPLAY] START: seed %08X, type %d, rules %d, venue %d, %d players, this PC watches (%s)\n",
                seed, m.type, m.rules, m.venue, count, hill_watch ? "a hill fight, live" : "spectator");
    else
        fprintf(stderr, "[NETPLAY] START: seed %08X, type %d, rules %d, venue %d, %d players, this PC is player %d%s\n",
                seed, m.type, m.rules, m.venue, count, pos + 1,
                N.rot_match ? " (an FFA rotation fight)" : N.koth_match ? " (a King of the Hill fight)" : "");
    if (m.count > count)
        fprintf(stderr, "[NETPLAY] START: %d CPU fighters at level %s\n", m.count - count, cpu_level_name(N.start_cpu));
    if (N.eight) {
        char line[200];
        int at = 0;
        for (i = 0; i < m.count; i++)
            at += snprintf(line + at, sizeof(line) - (size_t)at, " %d:%s%d/f%d", i + 1, cpu_slot(i) ? "CPU" : "player ",
                           cpu_slot(i) ? 0 : fpos(i) + 1, m.fighter[i]);
        fprintf(stderr, "[NETPLAY] START: 8-way, %d fighters%s:%s\n", m.count,
                m.type == ONLINE_MODE_TEAM ? m.count == 8 ? " (4 against 4: 1 2 5 6 and 3 4 7 8)" : " (3 against 3: 1 2 5 and 3 4 6)" : "", line);
    }
    {   /* the fighters START names, by player (tests read them: the room's FIGHTER RULES, build 68) */
        char list[8 * MAXP] = "";
        int at = 0;
        for (i = 0; i < count && at < (int)sizeof(list) - 6; i++) at += snprintf(list + at, sizeof(list) - at, " %d", fighters[i]);
        fprintf(stderr, "[NETPLAY] START: fighters%s\n", list);
        for (i = 0, at = 0; i < count && at < (int)sizeof(list) - 6; i++) at += snprintf(list + at, sizeof(list) - at, " %d", m.skin[fslot(i)]);
        for (i = 0; i < count && !m.skin[fslot(i)]; i++) {}
        if (i < count) fprintf(stderr, "[SKINS] START: skins%s\n", list);
    }
    if (late) {
        /* The players fight, or sit on their results, and choose Rematch there: no new START comes
         * until they are back in the room (a player report, 2026-11-07: watching only worked from the
         * next room match). This PC keeps their entries and their choices from now on and sets the
         * match up once their next fight starts (spec_late_tick). */
        InterlockedExchange(&N.lockstep, 0);
        N.spec_late_m = m;
        N.spec_late = 1;
        set_status(feed_offered() ? "Watching: the players' match runs." : "Watching: the players' match runs; you watch from their next fight.");
        return;
    }
    if (deferred) {
        /* The king's next fight while its game still shows the last one's results: the new
         * opponent's controller would drive this PC's results menu as player 2 (it chose Rematch
         * over and over in the three-copy test), so the match is set up only once the game is back
         * in the menus (netplay_on_main_menu). The pings (P_RTT) go out meanwhile. */
        InterlockedExchange(&N.lockstep, 0);
        assign_input(0);
        N.start_deferred = 1;
        N.deferred_m = m;
        N.deferred_toast = GetTickCount64() - 4500;     /* the first notice in 1.5 s (the other's P_RTT first), then every 6 s */
        send_rtt();                 /* and the opponent, who otherwise sees only a long load (P_RTT's flag) */
        fprintf(stderr, "[NETPLAY] the %s starts once this game is back from the last %s\n",
                watching ? "watched fight" : "match", leaving ? "watched fight" : "fight's results");
        return;
    }
    become_connected();
    EnterCriticalSection(&g_cs);
    if (!cp_records_complete(1)) {
        /* a created fighter's record has not arrived: the match is set up once it has (the network
         * thread asks again), so every PC writes the same one */
        N.cp_wait_m = m;
        N.cp_wait_since = N.cp_get_sent = GetTickCount64();
        InterlockedExchange(&N.cp_refused, 0);
        InterlockedExchange(&N.cp_waiting, 1);
        LeaveCriticalSection(&g_cs);
        fprintf(stderr, "[NETPLAY] waiting for a created fighter's record\n");
        return;
    }
    LeaveCriticalSection(&g_cs);
    {   /* tests: RECOMP_TEST_START_DELAY_MS=<ms> sets the match up that much later on this copy (unequal loads) */
        static int delay = -1;
        if (delay < 0) delay = getenv("RECOMP_TEST_START_DELAY_MS") ? atoi(getenv("RECOMP_TEST_START_DELAY_MS")) : 0;
        if (delay > 0 && !watching) {
            static AutoMatch later;
            HANDLE h;
            later = m;
            fprintf(stderr, "[NETPLAY] tests: this copy sets the match up %d ms late" "\n", delay);
            h = CreateThread(NULL, 0, delayed_setup, &later, 0, NULL);
            if (h) { CloseHandle(h); return; }
        }
    }
    automatch_request(&m);
}

static void on_start(const uint8_t *b, int len) { on_start_as(b, len, 0); }

static int feed_offered(void);
static int spec_no_log(void);
/* 1: the fight under way cannot be shown here (no log of it, given up): from the next one. 2: it is being fetched.
 * 3: it loads here and is caught up with. */
int netplay_watch_waits(void)
{
    if (!N.watching || !N.spec_late) return N.watching && N.spec_catch ? 3 : 0;
    return !feed_offered() || spec_no_log() ? 1 : 2;
}

/* Spectator mode, a WATCHLATE held: whether player pos's entry for step s of that match is here. */
static int spec_has(int pos, uint32_t s, uint32_t match)
{
    uint32_t c = s / SPEC_CHUNK;
    SpecChunk *k;
    return pos >= 0 && pos < MAXP && c < SPEC_CHUNKS && (k = g_spec[pos][c]) != NULL && k->match[s % SPEC_CHUNK] == match;
}

static volatile LONG g_fights_skipped;     /* netplay_fights_skipped */
int netplay_fights_skipped(void) { return (int)g_fights_skipped; }

/* The number of the fight of this START a match id belongs to (netplay_on_match_start), 0: none. */
#define SPEC_LATE_FIGHTS 500u
static uint32_t spec_fight_of(uint32_t match)
{
    uint32_t k;
    if (!match) return 0;
    for (k = 1; k <= SPEC_LATE_FIGHTS; k++)
        if (mix32(N.session ^ (k * 0x9E3779B9u)) == match) return k;
    return 0;
}

/* Network thread: a WATCHLATE's match starts here with the players' next fight. That is the fight whose
 * first entries are all here (it began after this PC came), or the rematch every player chose on the
 * results; a fight already under way is not (its first entries are gone): the one after it. The fight
 * is set up as a room match is, numbered as the players number it (N.match_count, so N.match is
 * theirs), and its seedings count on from the fights before it (seed_base: the players seed every
 * generator once in each rematch, as this PC's set-up does). The room back in its lobby: nothing; its
 * next START brings a WATCH. */
static void spec_late_tick(void)
{
    static uint32_t told;
    uint32_t target = 0, cur = 0, after, f;
    int i, all, first = 1, n = N.players < MAXP ? N.players : MAXP;
    const char *how = NULL;
    if (!N.spec_late) { told = 0; return; }
    if (!N.lobby || !N.watching || !SPECTATOR_HERE() || N.roomv.phase != 2) {
        InterlockedExchangeAdd(&g_fights_skipped, (LONG)told);
        N.spec_late = 0;
        N.match_live = 0;
        N.watching = 0;
        N.pos = 0;
        fprintf(stderr, "[NETPLAY] watching: the players' match ended before its next fight; watching from the room's "
                "next match\n");
        set_status("Watching the room. The next match starts by itself.");
        return;
    }
    EnterCriticalSection(&g_cs);
    after = N.rematch_want[0];
    all = n > 0 && after && after != REMATCH_NO;
    for (i = 0; i < n; i++) {
        if (N.rematch_want[i] != after) all = 0;
        if ((f = spec_fight_of(g_steps_match[i])) > cur) cur = f;
    }
    if (cur)
        for (i = 0; i < n; i++)
            if (!spec_has(i, 1, mix32(N.session ^ (cur * 0x9E3779B9u)))) first = 0;
    LeaveCriticalSection(&g_cs);
    if (cur && first) { target = cur; how = "its first entries are here"; }
    else if (all && after + 1u > cur) { target = after + 1u; how = "every player chose Rematch"; }
    if (!target) {
        if (cur && told != cur && !feed_offered()) {
            told = cur;
            fprintf(stderr, "[NETPLAY] watching: the players are in fight %u of their match; watching from the next\n", cur);
        }
        return;
    }
    N.spec_late = 0;
    InterlockedExchangeAdd(&g_fights_skipped, (LONG)(target - 1u));
    EnterCriticalSection(&g_cs);
    N.match_count = target - 1u;    /* netplay_on_match_start counts this fight as the players count it */
    N.seed_base = target - 1u;
    LeaveCriticalSection(&g_cs);
    N.start_tick = GetTickCount64();
    fprintf(stderr, "[NETPLAY] watching: the players' fight %u of the match starts (%s); watching it from its first step\n",
            target, how);
    if (!all) spec_catch_begin(mix32(N.session ^ (target * 0x9E3779B9u)));     /* it may be well under way */
    become_connected();
    EnterCriticalSection(&g_cs);
    if (!cp_records_complete(1)) {
        N.cp_wait_m = N.spec_late_m;
        N.cp_wait_since = N.cp_get_sent = GetTickCount64();
        InterlockedExchange(&N.cp_refused, 0);
        InterlockedExchange(&N.cp_waiting, 1);
        LeaveCriticalSection(&g_cs);
        fprintf(stderr, "[NETPLAY] waiting for a created fighter's record\n");
        return;
    }
    LeaveCriticalSection(&g_cs);
    automatch_request(&N.spec_late_m);
}

/* Build 114: does this PC have the packs most players online have? From the relays' STATUS Same (players with exactly
 * this PC's print, itself included) over every relay that answered: 1 at least half do, 0 under a quarter with at
 * least four online, -1 not known (no such relay, or too few players to say). */
static int content_common_here(void)
{
    NetServerInfo sv[NETSERVER_COUNT];
    const char *test = getenv("RECOMP_TEST_CONTENT_COMMON");     /* tests: 1 common, 0 odd (the local relay is not probed) */
    int n = netservers_get(sv, NETSERVER_COUNT), i, online = 0, same = 0, known = 0;
    if (test && *test) return atoi(test) ? 1 : 0;
    for (i = 0; i < n; i++) {
        if (sv[i].state != NETSERVER_UP || !(sv[i].flags & NETSERVER_SAME) || sv[i].same < 0) continue;
        online += sv[i].online;
        same += sv[i].same;
        known = 1;
    }
    if (!known || online < 4) return -1;
    return same * 2 >= online ? 1 : same * 4 < online ? 0 : -1;
}

static void on_packet(const uint8_t *b, int len)
{
    if (len < 6 || memcmp(b, "DJNP", 4) || b[4] != PROTO) return;
    N.last_rx = GetTickCount64();
    switch (b[5]) {
    case T_WELCOME:
        if (len >= 6 + 8 + 1 + 6) {
            memcpy(N.token, b + 6, 8);
            N.have_token = 1;
            if (N.lobby) {
                if (N.state == NETPLAY_CONNECTING) {
                    InterlockedExchange(&N.state, NETPLAY_LOBBY);
                    { char shown[160]; set_status("In the lobby of %s.", server_shown(N.server_text, shown, sizeof shown, NULL)); }
                    pc_input_online_ports();    /* a room of four needs a controller in every port */
                    netplay_lobby_list(0xFF);
                    /* what this client supports; the network thread repeats it until the relay
                     * answers (an older relay never does: then no King of the Hill) */
                    N.caps_tries = 0;
                    N.caps_sent = 0;
                    N.relay_caps = -1;
                    N.rb_modes_known = 0, N.rb_modes = 0, N.rb_max_ping = 0, N.rb_frames = 0;
                    chat_reset();       /* room chat: a new session, a new IDENT */
                    N.pc_tries = 0;         /* this PC's fingerprint, for one session per PC (T_PC) */
                    N.pc_sent = 0;
                    N.pc_done = 0;
                    N.cp_acked = 0;         /* the relay forgot our record with the session */
                    N.cp_tries = 0;
                }
                break;
            }
            N.slot = b[14] ? 1 : 0;
            N.pos = N.slot;
            memcpy(N.room, b + 15, 6);
            N.room[6] = 0;
            if (N.state == NETPLAY_CONNECTING) {
                InterlockedExchange(&N.state, NETPLAY_WAITING);
                if (N.creating)
                    set_status("Room %s is open. Tell the other player this code; waiting for them to join.", N.room);
                else
                    set_status("In room %s; waiting for the host.", N.room);
            }
        }
        break;
    case T_PEER:
        if (len >= 8 && !N.lobby) {
            int n = b[7];
            if (n == 0) {
                if (N.state == NETPLAY_CONNECTED || N.state == NETPLAY_SYNCING)
                    lose_peer("The other player left.");
            } else if (len >= 8 + n && N.state == NETPLAY_WAITING) {
                memcpy(N.peer_name, b + 8, (size_t)(n < 24 ? n : 24));
                N.peer_name[n < 24 ? n : 24] = 0;
                InterlockedExchange(&N.state, NETPLAY_SYNCING);
                if (N.creating) {
                    LARGE_INTEGER t;
                    QueryPerformanceCounter(&t);
                    N.session = mix32((uint32_t)t.QuadPart ^ (uint32_t)GetCurrentProcessId() ^ 0x9E3779B9u);
                    N.acked = 0;
                    N.hello_sent = 0;
                }
                set_status("%s joined; agreeing on the session...", N.peer_name);
            }
        }
        break;
    case T_DATA:
        if (len >= 8 && b[7] == P_VOICE) {     /* voice chat: by relay slot, in the room and the match */
            voice_on_packet(b[6], b + 7, len - 7);
            break;
        }
        if (len >= 10 && b[7] == P_PINGINFO && N.lobby && b[6] < ROOMSLOTS) {   /* a member's ping, by relay slot */
            if (N.slot_rtt[b[6]] < 0)
                fprintf(stderr, "[NETPLAY] room: the player in slot %d reports a ping of %d ms\n", b[6], b[8] | b[9] << 8);
            N.slot_rtt[b[6]] = b[8] | b[9] << 8;
            N.slot_rb[b[6]] = len >= 11 ? b[10] : -1;     /* builds before 46 send no rollback byte */
            break;
        }
        if (len >= 7) {
            int from = N.lobby ? (b[6] < ROOMSLOTS ? N.pos_of_slot[b[6]] : -1) : (b[6] ? 1 : 0);
            /* King of the Hill: a fight this PC does not play in (it watches, or waits) is not its
             * lockstep; phase 1 does not run the watched fight */
            if (N.lobby && !N.match_live && NETPLAY_IS_HILL(N.roomv.settings.mode)) break;
            on_data(from, b + 7, len - 7);
        }
        break;
    case NETP2P_T_ASK:     /* the direct connection: the other player's endpoint (P2P) */
        if (N.lobby) p2p_on_answer(b, len);
        break;
    case T_CAPS:
        if (N.lobby && len >= 10) {
            int had = N.relay_caps;
            N.relay_caps = (int)(get32(b + 6) & 0x7FFFFFFFu);
            if (N.relay_quickcap != (int)(get32(b + 6) >> 31))
                fprintf(stderr, "[NETPLAY] the relay %s the Quick Match ping ceiling (build 109)\n",
                        get32(b + 6) >> 31 ? "applies" : "does not know");
            N.relay_quickcap = (int)(get32(b + 6) >> 31);
            {   /* build 110: the extension word after the rollback ping limit (only to a CAPS that carried one) */
                int ext = (get32(b + 6) & CAPS_RB_MODES) && (get32(b + 6) & CAPS_RB_PING) && len >= 22 ? (int)get32(b + 18) : 0;
                if (ext != N.relay_ext)
                    fprintf(stderr, "[NETPLAY] the relay's extension word: %08X%s%s%s%s%s\n", (unsigned)ext,
                            ext & EXT_RESUME ? " (the fight resume)" : "", ext & EXT_TEAM_CPU ? " (Team rooms with CPUs)" : "",
                            ext & EXT_IT_ENFORCE ? " (illegal-tech enforcement)" : "",
                            ext & EXT_MODES ? " (STANDARD and COMMUNITY)" : "", ext & EXT_8WAY ? " (8-way)" : "");
                if ((ext ^ N.relay_ext) & EXT_FEED)
                    fprintf(stderr, "[NETPLAY] the relay %s running fights for late watchers\n", ext & EXT_FEED ? "logs" : "no longer logs");
                if ((ext ^ N.relay_ext) & EXT_LEAVE)
                    fprintf(stderr, "[NETPLAY] leaving a fight for the room: %s\n", ext & EXT_LEAVE ? "on" : "off");
                N.relay_ext = ext;
            }
            if (had != N.relay_caps)
                fprintf(stderr, "[NETPLAY] the relay supports %08X%s%s%s%s%s%s\n", (unsigned)N.relay_caps,
                        N.relay_caps & CAPS_KOTH ? " (King of the Hill)" : "",
                        N.relay_caps & CAPS_ROLLBACK ? " (rollback allowed)" : "",
                        N.relay_caps & CAPS_CREATED ? " (created fighters allowed)" : "",
                        N.relay_caps & CAPS_SPECTATE ? " (spectators)" : "",
                        N.relay_caps & CAPS_CHAT ? " (room chat)" : "", N.relay_caps & CAPS_CREW ? " (crew battles)" : "");
            if (N.relay_caps & CAPS_TSET) fprintf(stderr, "[NETPLAY] the relay offers tournament sets\n");
            if (had != N.relay_caps && (N.relay_caps & CAPS_HILL_READYUP))
                fprintf(stderr, "[NETPLAY] the relay waits for READY on the room screen between hill fights\n");
            rollback_server_allows((N.relay_caps & CAPS_ROLLBACK) != 0);    /* for the next start's audio arena */
            {   /* rollback everywhere (build 52): the mode mask after the caps word; the relay sends the answer
                 * again before every START, so a change of its switch counts from the next match */
                int known = (N.relay_caps & CAPS_RB_MODES) && len >= 14;
                unsigned modes = known ? get32(b + 10) & NETPLAY_RB_ALL : 0;
                if (known != N.rb_modes_known || modes != N.rb_modes)
                    fprintf(stderr, "[NETPLAY] the relay makes rollback mandatory in: %s%s%s%s%s%s%s%s\n",
                            !known ? "nothing (an older relay; the setting decides)" : !modes ? "nothing (the setting decides)" : "",
                            modes & NETPLAY_RB_1V1 ? "1v1 " : "", modes & NETPLAY_RB_TEAM ? "team " : "",
                            modes & NETPLAY_RB_FFA ? "ffa " : "", modes & NETPLAY_RB_KOTH ? "koth " : "",
                            modes & NETPLAY_RB_CREW ? "crew " : "", modes & NETPLAY_RB_RANKED ? "ranked " : "",
                            modes & NETPLAY_RB_8WAY ? "8way" : "");
                N.rb_modes_known = known;
                N.rb_modes = modes;
                if (known) rollback_server_modes((N.relay_caps & CAPS_ROLLBACK) ? modes : 0);
            }
            {   /* the rollback ping limit (build 54): a u32 after the mask; 0 or an older relay: the default */
                int ms = known_rb_ping(b, len);
                if (ms != N.rb_max_ping)
                    fprintf(stderr, "[NETPLAY] the relay's rollback ping limit: %s%d ms\n",
                            ms > 0 ? "" : "none set, the default ", ms > 0 ? ms : RB_PATH_DEFAULT_MS);
                N.rb_max_ping = ms;
            }
            {   /* the hybrid delay's R0 (build 78): a u32 after the ping limit; 0 or an older relay: the default */
                int r0 = known_rb_frames(b, len);
                if (r0 != N.rb_frames)
                    fprintf(stderr, "[NETPLAY] the relay's rollback frames (R0 of the hybrid delay): %s%d\n",
                            r0 > 0 ? "" : "none set, the default ", r0 > 0 ? r0 : NETDELAY_R0_DEFAULT);
                N.rb_frames = r0;
            }
        }
        break;
    case T_HILL:
        if (N.lobby) on_hill(b + 6, len - 6);
        break;
    case NETLOBBY_T_ACTIVE:     /* build 97 relays: the AFK warning */
        if (N.lobby) on_afk(b + 6, len - 6);
        break;
    case T_IDENT:       /* room chat: the relay's answer to IDENT (relays answering CAPS_CHAT) */
        if (N.lobby && len >= 9) chat_on_ident(b[6], b[7] | b[8] << 8);
        break;
    case T_CHAT:        /* room chat: a line of this PC's room (only to a client that announced CAPS_CHAT) */
        if (N.lobby) chat_on_line(b + 6, len - 6);
        break;
    case T_CREW:        /* a crew battle's state (only to a client that announced CAPS_CREW) */
        if (N.lobby) on_crew(b + 6, len - 6);
        break;
    case T_TSET:        /* a tournament set's state, or a TJOIN refused (only to a client that announced CAPS_TSET) */
        if (N.lobby) on_tset(b + 6, len - 6);
        break;
    case T_TOWER:       /* Team Tower Online: the climb in this PC's tower room (towers_online.c) */
        if (N.lobby && N.roomv.in_room && NETPLAY_IS_TOWER(N.roomv.settings.mode)) towers_online_on_tower(N.roomv.code, b + 6, len - 6);
        break;
    case T_PC:          /* the relay took this PC's fingerprint (build 46 relays) */
        if (N.lobby && len >= 7 && !N.pc_done) {
            N.pc_done = 1;
            fprintf(stderr, "[NETPLAY] the relay knows this PC (one session per PC)\n");
        }
        break;
    case T_RECORD:
        if (N.lobby) on_record(b + 6, len - 6);
        break;
    case T_WATCH:
        if (N.lobby) on_watch(b + 6, len - 6);
        break;
    case T_WATCHLATE:   /* spectator mode: a match that runs already; this PC watches its next fight */
        if (N.lobby && !NETPLAY_IS_HILL(N.roomv.settings.mode) && SPECTATOR_HERE()) on_start_as(b + 6, len - 6, 2);
        break;
    case T_VIEWERS:
        if (N.lobby) on_viewers(b + 6, len - 6);
        break;
    case T_FEED:        /* late watching: the steps this PC missed */
        if (N.lobby) on_feed(b + 6, len - 6);
        break;
    case T_LEAVESTATE:  /* leaving a fight for the room (netplay_leave_fight.h) */
        if (N.lobby) on_leave_state(b + 6, len - 6);
        break;
    case T_RESUME:      /* build 110: the fight resume (on_resume) */
        if (N.lobby) on_resume(b + 6, len - 6);
        break;
    case T_NOTICE:      /* u16 seconds left, u8 length, text: the relay restarts soon (maintenance) */
        if (len >= 9 && b[8] == len - 9) {
            unsigned secs = (unsigned)b[6] | (unsigned)b[7] << 8, tl = b[8] < sizeof(N.notice) ? b[8] : sizeof(N.notice) - 1;
            EnterCriticalSection(&g_cs);
            memcpy(N.notice, b + 9, tl);
            N.notice[tl] = 0;
            N.notice_at = GetTickCount64() + (ULONGLONG)secs * 1000u;
            N.notice_shown = 0;
            N.maint_heard = GetTickCount64();
            N.maint_until = N.notice_at;
            LeaveCriticalSection(&g_cs);
            fprintf(stderr, "[NETPLAY] the relay restarts in %u s: %s\n", secs, N.notice);
        }
        break;
    case T_PONG:
        if (len >= 10 && get32(b + 6) == N.ping_nonce)
        {
            N.rtt_ms = (int)(GetTickCount64() - N.last_ping);
            N.rtt_recent[N.rtt_next] = N.rtt_ms;
            N.rtt_next = (N.rtt_next + 1) % 5;
            N.rtt_hist[N.rtt_hist_next] = N.rtt_ms;
            N.rtt_hist_next = (N.rtt_hist_next + 1) % NETDELAY_USUAL_N;
        }
        break;
    case T_ROOMS:
        if (N.lobby) on_rooms(b + 6, len - 6);
        break;
    case T_PLAYERS:
        if (N.lobby) on_players(b + 6, len - 6);
        break;
    case T_QUEUE:
        if (N.lobby) on_queue(b + 6, len - 6);
        break;
    case T_RANKINFO:
        if (N.lobby) on_rankinfo(b + 6, len - 6);
        break;
    case T_DRAFT:
        if (N.lobby) on_draft(b + 6, len - 6);
        break;
    case T_ROOM:
        if (N.lobby) on_room(b + 6, len - 6);
        break;
    case T_START:
        if (N.lobby) on_start(b + 6, len - 6);
        break;
    case T_ERROR:
        if (len >= 7) {
            static const char *const why[] = { "", "No room with that code.", "That room is full.",
                "The other player has a different version of the game.", "That name is not allowed.",
                "The server is full.", "Too many attempts; wait a minute.", "The server lost this session.",
                "Only the room's host can do that, and not while voting or playing.",
                "Not possible here: not in a room, or already in one.",
                "A new build is out: close the game and update in the launcher to play online.",
                "FFNY Online is already online on this PC.",
                "Your created fighter has stats or parts the game does not allow; it can't be used online.",
                "Your ping is over this room's MAX PING: try a closer server or another room.",
                "This client isn't supported by FFNY Online. Get the official PC version at defjam.online and join us on Discord: discord.gg/zCZKVDnKaP",
                "The other players have different community packs: both need the same ones (launcher, Content)." };
            int code = b[6];
            const char *text = code >= 1 && code <= 15 ? why[code] : "The server refused the request.";
            char ping_why[112];
            if (code == 13 && N.rtt_ms >= 0) {  /* build 68 relays: MAX PING, with this PC's ping */
                snprintf(ping_why, sizeof(ping_why), "Your ping (%d ms) is over this room's MAX PING: try a closer server or another room.", N.rtt_ms);
                text = ping_why;
            }
#if ONLINE_PLATFORM
            if (code == 14)     /* this system is closed on the relay, or the relay does not know it yet */
                text = "FFNY Online isn't open for " ONLINE_PLATFORM_NAME " right now. News: discord.gg/zCZKVDnKaP";
#endif
            if (code == 8 && N.pend_len && N.pend[5] == T_TPICK) text = "That stage can't be picked now.";
            {   /* build 86: a relay's own sentence for a refusal (Run the Streets: closed test, sign in, the check),
                 * after the code; "not allowed" alone keeps the client's own text */
                static char said[200];
                int k, n = 0;
                int tl = len > 8 ? (int)b[7] : 0;      /* ERROR: code, then the text with its length byte */
                if (tl > len - 8) tl = len - 8;
                if (code == 8 && tl > 0 && !(tl == 11 && !memcmp(b + 8, "not allowed", 11))) {
                    for (k = 8; k < 8 + tl && n < (int)sizeof(said) - 1; k++)
                        if (b[k] >= 0x20 && b[k] < 0x7F) said[n++] = (char)b[k];
                    said[n] = 0;
                    if (n >= 12) text = said;
                }
            }
            if (code == 15) {   /* build 82: the room has other community packs; most often new ones are out */
                char problem[512];      /* build 83: the last sync failed (the hub line says why; error[] is short) */
                static char missing[96];    /* build 114: a pack whose folder is gone on this PC, by name */
                int gone = pc_content_missing(missing, sizeof(missing)), common = content_common_here();
                /* build 114: who has the odd packs, from the relays' counts (a pack every PC leaves out also fails
                 * the sync, so "not up to date" came first for the common side too) */
                text = gone > 0 ? missing
                     : pc_content_news(NULL, 0) > 0 ? NETPLAY_CONTENT_NEWS_LINE "."
                     : common == 1 ? "Your packs match most players': the other player needs to start the game from the launcher."
                     : pc_content_problem(problem, sizeof(problem)) ? "Your community content is not up to date: start the game from the launcher again."
                     : common == 0 ? "Your community packs differ from most players': start the game from the launcher again."
                     : "That room has other community packs than yours: both need the same ones.";
                fprintf(stderr, "[NETPLAY] room refused for other community packs: this PC's print %08X, %d pack(s) gone, common %d\n",
                        (unsigned)pc_content_print(), gone, common);
                if (N.lobby) pc_mods_check_start();     /* look again: the hub shows the news once it is known */
                if (pc_content_news(NULL, 0) > 0) content_update_note_refusal();    /* build 86: UPDATE NOW offered */
            }
            if (N.lobby && code == 12) {
                /* build 46 relays: this player's created fighter has stats Story mode never gives (a
                 * converted or edited save); the relay did not keep it (its empty RECORD already stopped
                 * the upload). Said, and the session goes on; a pending request is not this one's. */
                EnterCriticalSection(&g_cs);
                snprintf(N.roomv.error, sizeof(N.roomv.error), "%s", text);
                N.roomv.version++;
                LeaveCriticalSection(&g_cs);
                fprintf(stderr, "[NETPLAY] refused: %s\n", text);
                break;
            }
            if (N.lobby && (code == NETLOBBY_ERR_KICKED || code == NETLOBBY_ERR_IDLE)) {
                /* build 97 relays: the host removed this PC from its room (16), or the relay did for no activity (17);
                 * 16 to a JOIN, QUICK or SPECTATE: that room's host removed this PC less than five minutes ago */
                static char kicked[160];
                int asked = N.pend_len && (N.pend[5] == T_JOIN || N.pend[5] == T_SPECTATE);
                EnterCriticalSection(&g_cs);
                if (asked && code == NETLOBBY_ERR_KICKED) {
                    int same = L97.kicked_code[0] && !memcmp(N.pend + 14, L97.kicked_code, 6);
                    snprintf(kicked, sizeof(kicked), "You were removed from that room by its host: you can join it again in %d min.",
                             same ? netlobby_kick_minutes_left(GetTickCount64() - L97.kicked_at) : 5);
                    answered();
                } else {
                    unsigned version = N.roomv.version;
                    if (code == NETLOBBY_ERR_KICKED) {
                        memcpy(L97.kicked_code, N.roomv.code, 7);
                        L97.kicked_at = GetTickCount64();
                    }
                    snprintf(kicked, sizeof(kicked), "%s", code == NETLOBBY_ERR_KICKED ? "You were removed from the room by its host."
                             : "You were removed from the room: no activity for a long time.");
                    if (N.roomv.in_room) {
                        memcpy(N.left_room, N.roomv.code, 7);   /* a late ROOM of it does not bring it back */
                        N.left_at = GetTickCount64();
                    }
                    memset(&N.roomv, 0, sizeof(N.roomv));
                    N.roomv.version = version + 1;
                    N.room[0] = 0;
                    L97.afk_until = 0;
                    L97.search_since = 0;
                    if (N.pend_len && N.pend[5] != T_LIST) answered();
                }
                snprintf(N.roomv.error, sizeof(N.roomv.error), "%s", kicked);
                N.roomv.version++;
                LeaveCriticalSection(&g_cs);
                fprintf(stderr, "[NETPLAY] room: %s (ERROR %d)\n", kicked, code);
                break;
            }
            if (N.lobby && code == 9 && N.cp_waiting && !N.pend_len) {
                /* no request is pending, so this answers a RECGET of the START's wait for a created
                 * fighter's record: the relay has this PC in no room (a live case, build 61). The wait
                 * ends at once (the network thread), not after CP_WAIT_MS of asking again */
                if (!InterlockedExchange(&N.cp_refused, 1))
                    fprintf(stderr, "[NETPLAY] refused: %s (a created fighter's record, RECGET)\n", text);
                break;
            }
            if (N.lobby && code == 1 && N.pend_len && (N.pend[5] == T_JOIN || N.pend[5] == T_SPECTATE)) {
                /* ticket #200: a join or watch by a typed code that this relay does not know; the other relays are asked
                 * (netservers_tick moves the hub there), with a short status meanwhile */
                int more = netservers_code_miss((const char *)N.pend + 14);
                if (more == 1) text = "Looking on other servers...";
                else if (more == 2) text = "No server has a room with that code.";
            }
            if (N.lobby && (code == 1 || code == 2 || code == 3 || code == 8 || code == 9 || code == 10 || code == 13 ||
                            code == 15)) {
                /* refused, but the session goes on */
                EnterCriticalSection(&g_cs);
                /* "not in a room" to a room action (a vote, ready, settings) while this side still
                 * shows the room: the server let us go and the news was lost, e.g. the other
                 * player quit during the vote. Its word counts: back to the lobby, or the vote
                 * screen stays up with no way out (a player's report, 2026-10-22). */
                if (code == 1 && SPECTATOR_HERE() && !(N.pend_len && N.pend[5] == T_SPECTATE)) {
                    /* spectator mode: the room this PC watched closed (its last player left) */
                    unsigned version = N.roomv.version;
                    memset(&N.roomv, 0, sizeof(N.roomv));
                    N.roomv.version = version + 1;
                    N.room[0] = 0;
                    text = "The room closed: its players left.";
                    if (N.watching) InterlockedExchange(&N.lockstep, 0);
                } else if (code == 9 && N.roomv.in_room && N.pend_len && N.pend[5] != T_CREATE &&
                    N.pend[5] != T_JOIN && N.pend[5] != T_QUICK) {
                    unsigned version = N.roomv.version;
                    memset(&N.roomv, 0, sizeof(N.roomv));
                    N.roomv.version = version + 1;
                    N.room[0] = 0;
                    text = "The room is gone (the other player left).";
                }
                answered();
                snprintf(N.roomv.error, sizeof(N.roomv.error), "%s", text);
                N.roomv.version++;
                LeaveCriticalSection(&g_cs);
                fprintf(stderr, "[NETPLAY] refused: %s\n", text);
                break;
            }
            if (N.lobby && code == 7 && N.match_live && N.lockstep && resume_on()) {
                /* build 110: mid-fight, the relay no longer knows this session: its hold ran out */
                fprintf(stderr, "[NETPLAY] resume: the relay no longer knows this session (its seat was given up)\n");
                InterlockedExchange(&R.lost, 1);
                SetEvent(N.arrived);
            }
            if (N.lobby && code == 7) {             /* the server restarted: enter again */
                N.have_token = 0;
                N.started = GetTickCount64();
                memset(&N.roomv, 0, sizeof(N.roomv));
                InterlockedExchange(&N.state, NETPLAY_CONNECTING);
                { char shown[160]; set_status("Reconnecting to %s...", server_shown(N.server_text, shown, sizeof shown, NULL)); }
                break;
            }
            if (code == 11) {
                N.online_twice = 1;
                fprintf(stderr, "[NETPLAY] the relay refused this session: this PC is already online there\n");
            }
            InterlockedExchange(&N.lockstep, 0);
            InterlockedExchange(&N.state, NETPLAY_FAILED);
            set_status("%s", text);
        }
        break;
    }
}

/* ---- the network thread -------------------------------------------------------- */

static void send_live_pad(ULONGLONG now)
{
    XBOX_INPUT_STATE s;
    uint8_t p[5 + sizeof(XBOX_GAMEPAD)];
    memset(&s, 0, sizeof(s));
    xbox_HostInputGetLocalState(&s);
    if (!memcmp(&s.Gamepad, &N.last_sent, sizeof(XBOX_GAMEPAD)) && now - N.last_pad_sent < 100) return;
    N.last_sent = s.Gamepad;
    N.last_pad_sent = now;
    p[0] = P_LIVEPAD;
    put32(p + 1, ++N.local_seq);
    memcpy(p + 5, &s.Gamepad, sizeof(XBOX_GAMEPAD));
    send_data(p, (int)sizeof(p));
}

/* RECOMP_NETPLAY_LAG_MS=<ms>[,<jitter ms>[,<loss %>]] (tests): what arrives is handled that much later, so
 * two copies on one PC play as if far apart. In order: jitter delays, it does not reorder. With a loss, that share of
 * what arrives in a fight is dropped, whatever it is. */
/* 1 unless this is a King of the Hill room where this PC does not fight right now. */
static int koth_fighting_here(void)
{
    int i, on = 0;
    if (!NETPLAY_IS_HILL(N.roomv.settings.mode)) return 1;
    EnterCriticalSection(&g_cs);
    if (N.roomv.hill.valid && N.roomv.hill.phase == NETHILL_FIGHTING)
        for (i = 0; i < N.roomv.hill.count; i++)
            if (N.roomv.hill.line[i].slot == N.roomv.you && N.roomv.hill.line[i].state == NETLINE_FIGHTING) on = 1;
    LeaveCriticalSection(&g_cs);
    return on;
}

/* The fingerprint PC sends (ac_pc_id), or 0 for none. None to a relay on this PC (127.x: test copies,
 * several on one PC, as pc_settings.c's may_run_beside_another lets them run). RECOMP_NETPLAY_PCID
 * (tests): "off" none, "force" the real one even to a local relay, 32 hex digits that one instead. */
static int pc_id_for_relay(uint8_t id[16])
{
    const char *v = getenv("RECOMP_NETPLAY_PCID");
    const struct sockaddr_in *sa = (const struct sockaddr_in *)&N.server;
    int local = sa->sin_family == AF_INET && (ntohl(sa->sin_addr.s_addr) >> 24) == 127;
    if (v && !_stricmp(v, "off")) return 0;
    if (v && strlen(v) == 32) {
        int i;
        for (i = 0; i < 16; i++) {
            unsigned x;
            if (sscanf(v + 2 * i, "%2x", &x) != 1) return 0;
            id[i] = (uint8_t)x;
        }
        return 1;
    }
    if (local && !(v && !_stricmp(v, "force"))) return 0;
    return ac_pc_id(id);
}

#define LAG_QUEUE 1024
static uint8_t lag_buf[LAG_QUEUE][1500];
static int lag_len[LAG_QUEUE], lag_head, lag_n, lag_ms = -1, lag_jitter, lag_loss;
static ULONGLONG lag_due[LAG_QUEUE];

static DWORD WINAPI net_thread(LPVOID unused)
{
    uint8_t b[1500];
    (void)unused;
    if (lag_ms < 0) {
        const char *v = getenv("RECOMP_NETPLAY_LAG_MS");
        lag_ms = v ? atoi(v) : 0;
        lag_jitter = v && strchr(v, ',') ? atoi(strchr(v, ',') + 1) : 0;
        if (lag_jitter && strchr(strchr(v, ',') + 1, ',')) lag_loss = atoi(strchr(strchr(v, ',') + 1, ',') + 1);
        if (lag_ms > 0) fprintf(stderr, "[NETPLAY] tests: arriving packets held %d ms (+0..%d), %d%% lost in a fight\n", lag_ms, lag_jitter,
                                lag_loss);
    }
    {   /* named for crash reports (main.c prints the thread's name) */
#if defined(_WIN32)
        typedef HRESULT (WINAPI *SetThreadDescriptionFn)(HANDLE, PCWSTR);
        SetThreadDescriptionFn name = (SetThreadDescriptionFn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
                                                                                    "SetThreadDescription");
        if (name) name(GetCurrentThread(), L"online play");
#else
        host_thread_name("online play");
#endif
    }
    N.started = N.last_rx = GetTickCount64();
    data_print_ready();     /* made in the background since the start: waits only while that pass runs */
    while (!N.stop) {
        ULONGLONG now = GetTickCount64();
        int got;
        ac_net_tick(now);       /* a late pass: the whole game stood still (anticheat.c) */
        /* the relay's restart countdown (T_NOTICE): the notice, refreshed every second, until then */
        if (N.notice_at && now - N.notice_shown >= 1000) {
            unsigned left = now < N.notice_at ? (unsigned)((N.notice_at - now + 999) / 1000) : 0;
            EnterCriticalSection(&g_cs);
            snprintf(N.toast, sizeof(N.toast), "%s in %u:%02u. Fights already running are played to the end; "
                     "no new fight starts until then.", N.notice, left / 60, left % 60);
            N.toast_until = now + 1500;
            N.notice_shown = now;
            if (!left) N.notice_at = 0;
            LeaveCriticalSection(&g_cs);
        }
        /* The first match after the game starts reads everything from the disk: 20 to 40 s on the
         * menu's LOADING, which players took for a freeze (F9 reports, build 23). */
        /* (the versus screen says it itself while it is up) */
        if (N.match_live && N.start_tick && !N.load_done && !N.load_hinted && !N.start_deferred && !N.vs_start &&
            now - N.start_tick > 8000) {
            N.load_hinted = 1;
            toast(12000, "Loading the match... The first one after the game starts can take up to half a minute.");
        }
        hill_autoready_tick(now);   /* build 73: the call on this PC's results; its pick in a hill room */
        hill_pick_tick(now);
        community_pool_tick();
        /* King of the Hill: the next opponent waits, loaded, while this player stays on the last
         * fight's results (13, 14 and 61 s in build 33, pressing Rematch): say so until they leave */
        if (N.start_deferred && !N.watching && !N.hill_leave && now - N.deferred_toast >= 6000) {   /* not after a watched fight */
            int other = N.players == 2 ? 1 - N.pos : -1;
            N.deferred_toast = now;
            /* not while the other one is on its results too (its P_RTT says so): nobody waits yet */
            ULONGLONG since = N.hill_decided_at ? now - N.hill_decided_at : 0;
            ULONGLONG cap = HILL_CAP_MS();
            int left = N.hill_decided_at && since < cap ? (int)((cap - since + 999u) / 1000u) : 0;
            if ((other < 0 || !N.peer_on_results[other]) && left > 0)
                toast(6500, "%s waiting for you: choose No to start the next fight (it starts by itself in %d s).",
                      other < 0 ? "The other fighters are" : player_name(other), left);
            else if (other < 0 || !N.peer_on_results[other])
                toast(6500, "%s waiting for you: choose No to start the next fight.",
                      other < 0 ? "The other fighters are" : player_name(other));
        }
        if (N.state == NETPLAY_CONNECTING) {
            if (now - N.hello_sent >= 500) { send_hello(); N.hello_sent = now; }
            if (now - N.started > 10000) {
                char shown[160];
                int ours;
                server_shown(N.server_text, shown, sizeof shown, &ours);
                InterlockedExchange(&N.state, NETPLAY_FAILED);
                fprintf(stderr, "[NETPLAY] no answer from %s\n", N.server_text);
                if (N.lobby)
                    set_status("No answer from %s%s. It may be down, or an older server without the "
                               "online hub (play by code still works there).", ours ? "" : "the server ", shown);
                else
                    set_status("No answer from %s%s. %s", ours ? "" : "the server ", shown,
                               ours ? "It may be down." : "Check the address and that it is running.");
            }
        }
        if (N.have_token && N.state != NETPLAY_FAILED) {
            if (now - N.last_ping >= 1000) {
                N.ping_nonce++;
                N.last_ping = now;
                send_token_only(T_PING, N.ping_nonce, 1);
            }
            /* build 110: in a fight with the fight resume, a held seat lasts longer than this limit */
            ULONGLONG rx_limit = resume_on() && N.match_live && N.lockstep && R.hold_ms + 5000u > 15000u ? R.hold_ms + 5000u : 15000u;
            if (resume_on() && N.match_live && N.lockstep && !R.lost && now - N.last_rx >= RESUME_SOCK_MS &&
                now - R.sock_at >= RESUME_SOCK_MS) {
                char why[64];
                snprintf(why, sizeof(why), "nothing from the relay for %.1f s mid-fight", (now - N.last_rx) / 1000.0);
                resume_new_socket(now, why);
            }
            if (now - N.last_rx > rx_limit) {
                InterlockedExchange(&N.lockstep, 0);
                assign_input(0);
                InterlockedExchange(&N.state, NETPLAY_FAILED);
                set_status("The connection to the server was lost.");
            }
        }
        if (N.pend_len && now - N.pend_sent >= RETRY_MS) {
            uint8_t again[sizeof(N.pend)];
            int n = 0;
            EnterCriticalSection(&g_cs);
            if (N.pend_len && N.pend_tries >= RETRIES) {
                answered();
                snprintf(N.roomv.error, sizeof(N.roomv.error), "The server did not answer; try again.");
                N.roomv.version++;
            } else if (N.pend_len) {
                memcpy(again, N.pend, (size_t)N.pend_len);
                n = N.pend_len;
                N.pend_tries++;
                N.pend_sent = now;
            }
            LeaveCriticalSection(&g_cs);
            if (n) send_raw(again, n);
        }
        /* King of the Hill: CAPS until the relay answers (not a pending request: it must not
         * displace a JOIN or READY); no answer after CAPS_TRIES: an older relay, no King of the Hill */
        if (N.lobby && N.have_token && N.state == NETPLAY_LOBBY && N.relay_caps < 0 && now - N.caps_sent >= RETRY_MS) {
            if (N.caps_tries++ < CAPS_TRIES) {
                uint8_t cb[6 + 8 + 4 + 4];
                int n = header(cb, T_CAPS);
                memcpy(cb + n, N.token, 8); n += 8;
                /* (netplay_client_caps says the same for RINGS; tests/unit/test_rings_native.py keeps the two alike) */
                put32(cb + n, CAPS_KOTH | NETPLAY_CAP_RTS | CAPS_ORIGINAL | CAPS_CREATED | CAPS_SPECTATE | CAPS_STATS_ERR | CAPS_SPEC_REMATCH | CAPS_CHAT |
                              CAPS_CREW | CAPS_RB_MODES | CAPS_RB_PING | CAPS_RB_FRAMES | CAPS_SPEC_LATE | CAPS_CPULEVEL | CAPS_ROOMRULES | CAPS_UNLIMITED_OPT |
                              CAPS_PINGSUM | CAPS_DIRECT | CAPS_RELAYS | CAPS_TSET | CAPS_FFAROT | CAPS_RANDOM_VENUE | CAPS_HILL_WATCH | CAPS_HILL_READYUP |
                              CAPS_SKINS | CAPS_SKINSWIDE_OPT | CAPS_RTS_POINTS | CAPS_QUICKCAP | CAPS_XPLAY_OPT | CAPS_HILL_CREATED); n += 4;
                /* build 110: the extension word (the fight resume; build 113: Team rooms with CPU partners and illegal tech's stage 2), in the first
                 * tries only (an older relay drops it). RECOMP_TEST_NO_RESUME / _NO_TEAM_CPU / _NO_IT_ENFORCE / _NO_MODES (tests): without
                 * that bit, as an older game */
                if (N.caps_tries <= CAPS_EXT_TRIES) {
                    uint32_t ext = (getenv("RECOMP_TEST_NO_RESUME") ? 0u : EXT_RESUME) |
                                   (getenv("RECOMP_TEST_NO_TEAM_CPU") ? 0u : EXT_TEAM_CPU) |
                                   (getenv("RECOMP_TEST_NO_IT_ENFORCE") ? 0u : EXT_IT_ENFORCE) |
                                   (getenv("RECOMP_TEST_NO_MODES") ? 0u : EXT_MODES) |
                                   (getenv("RECOMP_TEST_NO_8WAY") ? 0u : EXT_8WAY) |
                                   (getenv("RECOMP_TEST_NO_FEED") ? 0u : EXT_FEED | EXT_VIEW | EXT_HILL_FEED) |
                                   (getenv("RECOMP_TEST_NO_LEAVE") ? 0u : EXT_LEAVE);
                    if (ext) { put32(cb + n, ext); n += 4; }
                }
                send_raw(cb, n);
            } else {
                N.relay_caps = 0;
                fprintf(stderr, "[NETPLAY] the relay did not answer CAPS: an older relay, no King of the Hill\n");
            }
            N.caps_sent = now;
        }
        /* F0: in a King of the Hill room the RINGS answers say whether it is a ring (the report's `ring`, the crown
         * banner), however it was joined (the Fight Complex, a code, a link): asked every 15 s while it is not known
         * (a ring's code is learnt within a round trip of the first ask; a player's own hill never is) */
        if (N.lobby && N.state == NETPLAY_LOBBY && N.roomv.in_room && NETPLAY_IS_KOTH(N.roomv.settings.mode)) {
            char code[7];
            EnterCriticalSection(&g_cs);
            memcpy(code, N.roomv.code, sizeof(code));
            LeaveCriticalSection(&g_cs);
            code[6] = 0;
            if (code[0] && !netservers_ring_of(-1, code, NULL)) netservers_fetch_rings(15000);
        }
        chat_tick(now);     /* room chat: IDENT, and the line being sent (relays answering CAPS_CHAT) */
        active_tick(now);   /* build 97: activity for the relay's AFK rule, the Quick Match max ping and search time */
        /* crew battles: CREWJOIN once the relay knows this account (IDENT), every CREW_RETRY_MS until in */
        if (N.lobby && N.have_token && N.state == NETPLAY_LOBBY && N.crew_want && N.relay_caps > 0 &&
            (N.relay_caps & CAPS_CREW) && (N.chat_ident == IDENT_OK || N.chat_ident == IDENT_MUTED) &&
            !N.roomv.in_room && now - N.crew_sent >= CREW_RETRY_MS) {
            uint8_t body[4];
            N.crew_sent = now;
            if (N.crew_tries++ < 30) {
                put32(body, N.crew_want);
                if (N.crew_tries == 1) fprintf(stderr, "[NETPLAY] crew battle %u: joining its room\n", N.crew_want);
                request(T_CREWJOIN, body, 4);
            } else {
                fprintf(stderr, "[NETPLAY] crew battle %u: the relay did not seat this PC\n", N.crew_want);
                N.crew_want = 0;
            }
        }
        /* tournament sets: TJOIN once the relay knows this account (IDENT), every TSET_RETRY_MS until a TSET
         * of the room or a refusal comes (the relay asks the account service first: no immediate answer) */
        if (N.lobby && N.have_token && N.state == NETPLAY_LOBBY && N.tset_wanting && N.relay_caps >= 0 &&
            !N.roomv.in_room && now - N.tset_sent >= TSET_RETRY_MS) {
            N.tset_sent = now;
            if (!(N.relay_caps & CAPS_TSET)) {
                EnterCriticalSection(&g_cs);
                snprintf(N.tset_why, sizeof(N.tset_why), "This server has no tournament matches.");
                N.tset_why_seq++;
                N.tset_wanting = 0;
                LeaveCriticalSection(&g_cs);
                fprintf(stderr, "[NETPLAY] tournament match %u: this relay has no tournament sets\n", N.tset_want);
            } else if (N.tset_tries++ >= TSET_TRIES) {
                EnterCriticalSection(&g_cs);
                snprintf(N.tset_why, sizeof(N.tset_why), "%s", N.chat_ident == IDENT_OK || N.chat_ident == IDENT_MUTED ?
                         "The server did not answer. Try again." : "The server could not check your sign-in. Try again.");
                N.tset_why_seq++;
                N.tset_wanting = 0;
                LeaveCriticalSection(&g_cs);
                fprintf(stderr, "[NETPLAY] tournament match %u: the relay did not seat this PC (ident %d)\n", N.tset_want,
                        N.chat_ident);
            } else if (N.chat_ident == IDENT_OK || N.chat_ident == IDENT_MUTED) {
                uint8_t tb[6 + 8 + 4];
                int n = header(tb, T_TJOIN);
                memcpy(tb + n, N.token, 8); n += 8;
                put32(tb + n, N.tset_want); n += 4;
                N.left_room[0] = 0;     /* into a room again (maybe the one just left): its ROOM counts */
                if (N.tset_tries <= 1 || N.tset_tries % 5 == 0)
                    fprintf(stderr, "[NETPLAY] tournament match %u: joining its room\n", N.tset_want);
                send_raw(tb, n);
            }
        }
        /* One session per PC (build 46): this PC's fingerprint, until the relay answers (a relay before
         * build 46 never does: PC_TRIES); a second live session from this PC gets ERROR 11 */
        if (N.lobby && N.have_token && N.state == NETPLAY_LOBBY && !N.pc_done && now - N.pc_sent >= RETRY_MS) {
            uint8_t id[16], pb[6 + 8 + 1 + 16];
            if (N.pc_tries++ < PC_TRIES && pc_id_for_relay(id)) {
                int n = header(pb, T_PC);
                memcpy(pb + n, N.token, 8); n += 8;
                pb[n++] = 16;
                memcpy(pb + n, id, 16); n += 16;
                send_raw(pb, n);
            } else {
                N.pc_done = 1;
            }
            N.pc_sent = now;
        }
        /* created fighters: upload this player's record once the relay allows them, until it is kept */
        if (N.lobby && N.have_token && N.state == NETPLAY_LOBBY && N.relay_caps > 0 && (N.relay_caps & CAPS_CREATED)) {
            uint8_t fb[6 + 8 + 2 + CP_REC_LEN];
            int n = 0;
            cp_tick_refresh();
            if (!N.cp_mine_state) {
                uint8_t rec[CP_REC_LEN];
                int have = cp_local_record(rec);    /* the player's pick (outside g_cs: it reads files) */
                EnterCriticalSection(&g_cs);
                if (!N.cp_mine_state) {
                    if (have) memcpy(N.cp_mine, rec, CP_REC_LEN);
                    N.cp_mine_state = have ? 1 : -1;
                    N.cp_tries = 0;
                }
                LeaveCriticalSection(&g_cs);
            }
            EnterCriticalSection(&g_cs);
            if (N.cp_mine_state > 0 && N.cp_acked != cp_record_crc(N.cp_mine) && N.cp_tries < RETRIES &&
                now - N.cp_sent >= RETRY_MS) {
                n = header(fb, T_FIGHTER);
                memcpy(fb + n, N.token, 8); n += 8;
                fb[n++] = (uint8_t)CP_REC_LEN; fb[n++] = (uint8_t)(CP_REC_LEN >> 8);
                memcpy(fb + n, N.cp_mine, CP_REC_LEN); n += CP_REC_LEN;
                N.cp_tries++;
                N.cp_sent = now;
            }
            LeaveCriticalSection(&g_cs);
            if (n) send_raw(fb, n);
        }
        if (N.cp_waiting) {
            int complete, late, left, refused;
            AutoMatch wm;
            EnterCriticalSection(&g_cs);
            /* the room said a player of this START left meanwhile (on_room: lockstep off), or the
             * relay refused a RECGET (ERROR 9: this PC is not in a room there): nothing is set up,
             * and the wait ends now, not after CP_WAIT_MS of asking for a record */
            refused = N.cp_refused != 0;
            left = !N.lockstep || refused;
            complete = !left && cp_records_complete(now - N.cp_get_sent >= RETRY_MS);
            if (now - N.cp_get_sent >= RETRY_MS) N.cp_get_sent = now;
            late = now - N.cp_wait_since >= CP_WAIT_MS;
            wm = N.cp_wait_m;
            if (complete || late || left) InterlockedExchange(&N.cp_waiting, 0);
            LeaveCriticalSection(&g_cs);
            if (refused) {
                fprintf(stderr, "[NETPLAY] the relay refused the created fighter's record (ERROR 9: not in a room "
                        "there) while this PC waited for it: the match is not set up\n");
                end_hub_match("the relay refused a created fighter's record (not in a room)");
                toast(6000, "The match could not start: the server lost the room.");
            } else if (left) {
                fprintf(stderr, "[NETPLAY] a player left while this PC waited for a created fighter's record: "
                        "the match is not set up\n");
                end_hub_match("The other player left before the fight started.");
                toast(6000, "The other player left before the fight started.");
            } else if (complete) {
                fprintf(stderr, "[NETPLAY] the created fighters' records are here\n");
                automatch_request(&wm);
            } else if (late) {
                fprintf(stderr, "[NETPLAY] a created fighter's record never came: the match is left\n");
                end_hub_match("a created fighter's record never came");
            }
        }
        leave_send_tick(now);       /* leaving a fight for the room: this PC's request */
        /* King of the Hill: this PC's RESULT, repeated until a HILL shows the fight over */
        if (N.lobby && N.have_token && N.koth_winner >= 0 && now - N.koth_sent >= RETRY_MS) {
            if (N.koth_tries++ < RESULT_TRIES) {
                uint8_t rb[6 + 8 + 5 + 2 + 7 + 1 + MAXP];    /* the seed and winner, illegal tech, tower, order */
                int n = header(rb, T_RESULT), k;
                memcpy(rb + n, N.token, 8); n += 8;
                put32(rb + n, N.start_seed); n += 4;
                rb[n++] = (uint8_t)N.koth_winner;
                if (N.it_res_on) {      /* illegal tech, stage 2: the void's offenders (relay/illegaltech.go) */
                    rb[n++] = IT_RESULT;
                    rb[n++] = N.it_res_slots;
                }
                if (N.tower_res_on) {   /* Team Tower Online: the floor's steps and the sides' health (relay/tower.go) */
                    rb[n++] = TOWER_RESULT;
                    put32(rb + n, N.tower_res_steps); n += 4;
                    rb[n++] = N.tower_res_health[0];
                    rb[n++] = N.tower_res_health[1];
                }
                /* FFA rotation (relays answering CAPS_FFAROT): the finishing order, best first */
                if (N.rot_match && N.koth_order_n > 0 && N.koth_order_n <= MAXP && N.relay_caps > 0 && (N.relay_caps & CAPS_FFAROT)) {
                    rb[n++] = (uint8_t)N.koth_order_n;
                    for (k = 0; k < N.koth_order_n; k++) rb[n++] = N.koth_order[k];
                }
                send_raw(rb, n);
            } else {
                N.koth_winner = -1;
            }
            N.koth_sent = now;
        }
        /* Hub: in a room, this PC's ping for the others' player cards and the high-ping warning */
        if (N.lobby && N.have_token && N.roomv.in_room && !SPECTATOR_HERE() && !N.match_live && N.rtt_ms >= 0 &&
            now - N.last_pinginfo >= PINGINFO_MS) {
            uint8_t p[4];
            int rtt = N.rtt_ms > 0xFFFF ? 0xFFFF : N.rtt_ms;
            p[0] = P_PINGINFO;
            p[1] = (uint8_t)rtt;
            p[2] = (uint8_t)(rtt >> 8);
            p[3] = (uint8_t)room_rollback_flags();    /* builds before 46 read the first three bytes only */
            send_data(p, 4);
            N.last_pinginfo = now;
        }
        /* Hub: our ping for this START, until the match is under way. */
        if (N.lobby && N.match_live && !N.match_seen && now - N.last_rtt_sent >= 100)
            send_rtt();
        if (N.lobby) feed_tick(now);
        if (N.lobby) spec_late_tick();
        p2p_tick(now);     /* the direct connection (P2P) */
        /* The room is playing but this PC never got its START: a VOTE makes the server send it again.
         * In a King of the Hill room only a fighter has a START to get (the HILL says who fights). */
        if (N.lobby && N.roomv.in_room && N.roomv.phase == 2 && !N.start_this_play && !N.over_pending &&
            koth_fighting_here() && now - N.last_recover >= 500 &&
            (!SPECTATOR_HERE() || (N.playing_since && now - N.playing_since < 10000))) {
            uint8_t vb[6 + 8 + 1];
            int n = header(vb, T_VOTE);
            memcpy(vb + n, N.token, 8); n += 8;
            vb[n++] = 0;
            send_raw(vb, n);
            N.last_recover = now;
        }
        if (!N.lobby && N.state == NETPLAY_SYNCING && N.creating && now - N.hello_sent >= 300) {
            uint8_t p[7];
            p[0] = P_GAMEHELLO;
            put32(p + 1, N.session);
            p[5] = (uint8_t)N.delay;
            p[6] = LOCKSTEP_VERSION;
            send_data(p, 7);
            N.hello_sent = now;
        }
        if ((N.state == NETPLAY_CONNECTED || N.state == NETPLAY_SYNCING) && !N.start_deferred && !N.watching)
            send_live_pad(now);
        {   /* wait up to 20 ms for a datagram, then take it; select() returns only when it is done,
             * unlike a blocking recv with SO_RCVTIMEO, whose timed-out request could still complete
             * later and write its status block into a stack slot another frame then used (the
             * "RIP=0x1E" crashes on this thread: 0x1E is a 30-byte packet's length;
             * docs/research/rip-1e-crash.md) */
            fd_set rd;
            struct timeval tv = { 0, 20000 };
            FD_ZERO(&rd);
            FD_SET(N.sock, &rd);
            got = select(0, &rd, NULL, NULL, &tv) > 0 ? recv(N.sock, (char *)b, sizeof(b), 0) : 0;
        }
        if (got > 0 && net_cut(0)) got = 0;     /* tests: RECOMP_TEST_NET_CUT */
        if (InterlockedExchange(&g_cut.renew, 0)) resume_new_socket(GetTickCount64(), "tests: the cut's new port");
        if (got >= 6 && N.match_live) {         /* build 110: this PC's longest time without the relay this match */
            ULONGLONG gap = GetTickCount64() - N.last_rx;
            if (gap > R.f_cut_ms) R.f_cut_ms = gap;
            if (gap >= 1500 && N.lockstep)
                fprintf(stderr, "[NETPLAY] data from the relay again after %.1f s (step %u)\n", gap / 1000.0, N.step);
        }
        if (got >= 6 && b[5] == NETP2P_T_DIRECT) {     /* the direct connection's own packets (P2P), key-checked */
            p2p_on_packet(b, got);
            got = 0;
        }
        if (got > 0 && lag_ms > 0) {        /* tests: hold every arriving packet for a while */
            if (lag_n < LAG_QUEUE && !(lag_loss && N.match_seen && rand() % 100 < lag_loss)) {
                int at = (lag_head + lag_n++) % LAG_QUEUE;
                memcpy(lag_buf[at], b, (size_t)got);
                lag_len[at] = got;
                lag_due[at] = now + (ULONGLONG)lag_ms + (lag_jitter > 0 ? (ULONGLONG)(rand() % (lag_jitter + 1)) : 0);
            }
        } else if (got > 0)
            on_packet(b, got);
        while (lag_n && GetTickCount64() >= lag_due[lag_head]) {
            on_packet(lag_buf[lag_head], lag_len[lag_head]);
            lag_head = (lag_head + 1) % LAG_QUEUE;
            lag_n--;
        }
    }
    if (N.have_token)
        send_token_only(T_BYE, 0, 0);
    return 0;
}

static int resolve(const char *server)
{
    char host[128], port[16];
    const char *colon = strrchr(server, ':');
    struct addrinfo hints, *res = NULL;
    if (colon && colon != server) {
        snprintf(host, sizeof(host), "%.*s", (int)(colon - server), server);
        snprintf(port, sizeof(port), "%s", colon + 1);
    } else {
        snprintf(host, sizeof(host), "%s", server);
        snprintf(port, sizeof(port), "%d", DEFAULT_PORT);
    }
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, port, &hints, &res) || !res) {
        /* The project's server by its address when its name does not resolve (a resolver that
         * still remembers the name as missing, or a DNS outage). */
        const char *known = netservers_known_ip(host);
        res = NULL;
        if (!known || getaddrinfo(known, port, &hints, &res) || !res)
            return -1;
        fprintf(stderr, "[NETPLAY] %s did not resolve; using %s\n", host, known);
    }
    memcpy(&N.server, res->ai_addr, res->ai_addrlen);
    N.server_len = (int)res->ai_addrlen;
    freeaddrinfo(res);
    return 0;
}

/* The build's fingerprint: the version, the build number and the lockstep rules. Without the number
 * (builds 21-25) every remaster build had the same one and old and new builds met in rooms. */
static void build_fingerprint_of(uint8_t out[8], uint32_t content)
{
    uint32_t h1 = 2166136261u, h2;
    const char *v;
    int k, build = updater_online_build();      /* a beta that plays with everyone: the public build's */
    for (v = DEFJAM_VERSION; *v; v++) h1 = (h1 ^ (uint8_t)*v) * 16777619u;
    for (k = 0; k < 4; k++) h1 = (h1 ^ (uint8_t)(build >> (8 * k))) * 16777619u;
    h2 = mix32(h1 ^ LOCKSTEP_VERSION);
    /* RECOMP_DETMATH=0 (the host libm, comparison runs only) computes other fight bits: such a copy
     * meets only copies like it. RECOMP_TEST_DETMATH_SAME_FP=1 (tests) lets it meet the others on
     * purpose, to measure the desync the libm difference causes. */
    if (recomp_detmath_mode() == 0 && !getenv("RECOMP_TEST_DETMATH_SAME_FP")) h2 = mix32(h2 ^ 0x444D3000u);
    /* The same on every system: which of them meet is the relay's switch (docs/crossplay.md), by HELLO's platform. */
    /* FFNY Online's community content (pc_content.c): a PC with `content` packs (new fighters,
     * clothing, venues) only meets PCs with the same set. None: the fingerprint builds before
     * 72 had. Replacements and language packs never count. */
    if (content) { h1 = mix32(h1 ^ content); h2 = mix32(h2 ^ content ^ 0x434F4E54u); }
    put32(out, h1); put32(out + 4, h2);
}

int netplay_who_rooms(const uint8_t *b, int len, NetPlayer *list, int count)
{
    int n, k, at = 1;
    if (len < 1) return 0;
    n = b[0];
    if (1 + 8 * n > len) return -1;
    for (k = 0; k < n; k++, at += 8) {
        int i = b[at];
        NetPlayer *p;
        if (i >= count) continue;
        p = &list[i];
        memcpy(p->room, b + at + 1, 6);
        p->room[6] = 0;
        p->room_mode = b[at + 7];
        p->room_known = p->room[0] ? 1 : 2;
        if (p->room_known == 2) p->room[0] = 0;
    }
    return n;
}

void netplay_build_fingerprint(uint8_t out[8])
{
    build_fingerprint_of(out, pc_content_print());
}

static int start(const char *server, const char *name, int creating, const char *room, int delay, int lobby)
{
    int i;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    netplay_stop();
    if (pc_content_offline_only()) {   /* Studio's Test in a fight: an unreviewed pack never goes online */
        InterlockedExchange(&N.state, NETPLAY_FAILED);
        set_status("Online is off in this test session (FFNY Studio).");
        fprintf(stderr, "[NETPLAY] refused: online is off in this test session (RECOMP_OFFLINE_ONLY)\n");
        return -1;
    }
    if (!pc_content_online_allowed()) {   /* build 90: the community content is off in this run (offline switch): another content
                                           * print than everyone's, so never a room or a match; the game offers the restart */
        InterlockedExchange(&N.state, NETPLAY_FAILED);
        set_status("%s", CU_ONLINE_REFUSED_TEXT);
        fprintf(stderr, "[NETPLAY] refused: the community content is off in this run (Community content in offline play)\n");
        return -1;
    }
    {   /* the player's own packs (FFNY Studio, "Use in my game") that add or change more than textures: other
         * PCs do not have them, so this PC stays offline until they are off (the launcher's Content page) */
        char names[256];
        if (pc_content_local_offline(names, sizeof names)) {
            InterlockedExchange(&N.state, NETPLAY_FAILED);
            set_status("%s", PC_CONTENT_LOCAL_LINE);
            fprintf(stderr, "[NETPLAY] refused: the player's own packs are on (%s)\n", names);
            return -1;
        }
        if (pc_content_online_broken()) {       /* build 118: no online files without the offline characters */
            InterlockedExchange(&N.state, NETPLAY_FAILED);
            set_status("%s", PC_CONTENT_BROKEN_LINE);
            fprintf(stderr, "[NETPLAY] refused: the online files are not composed on this PC\n");
            return -1;
        }
    }
    if (!server || !*server) { InterlockedExchange(&N.state, NETPLAY_FAILED); set_status("Enter the server address first."); return -1; }
    snprintf(N.server_text, sizeof(N.server_text), "%s", server);
    snprintf(N.name, sizeof(N.name), "%s", name && *name ? name : "Player");
    N.creating = creating;
    N.lobby = lobby;
    memset(N.room, 0, sizeof(N.room));
    if (!lobby && !creating) {
        for (i = 0; i < 6 && room && room[i]; i++) N.room[i] = (char)toupper((unsigned char)room[i]);
        if (i != 6) { InterlockedExchange(&N.state, NETPLAY_FAILED); set_status("A room code has 6 characters."); return -1; }
    }
    N.delay = delay >= 1 && delay <= 12 ? delay : 3;
    N.content = pc_content_print();
    build_fingerprint_of(N.build, N.content);
    /* build 94: the print the relay pairs by (rooms, quick matches and room lists meet only the same one) */
    if (updater_online_build() != updater_local_build())
        fprintf(stderr, "[NETPLAY] build %d plays online as build %d\n", updater_local_build(), updater_online_build());
    fprintf(stderr, "[NETPLAY] build print %02X%02X%02X%02X%02X%02X%02X%02X (content %08X)\n", N.build[0], N.build[1],
            N.build[2], N.build[3], N.build[4], N.build[5], N.build[6], N.build[7], (unsigned)N.content);
    N.have_token = 0;
    N.peer_name[0] = 0;
    N.rtt_ms = -1;
    memset(N.rtt_recent, 0, sizeof(N.rtt_recent));
    memset(N.rtt_hist, 0xFF, sizeof(N.rtt_hist));      /* -1: none yet */
    N.local_seq = 0;
    N.players = N.fighters = 2;
    N.pos = 0;
    for (i = 0; i < ROOMSLOTS; i++) { N.pos_of_slot[i] = i < 2 ? i : -1; N.slot_rtt[i] = N.slot_rb[i] = -1; }
    N.last_pinginfo = 0;
    N.relay_caps = -1;
    N.rb_modes_known = 0, N.rb_modes = 0, N.rb_max_ping = 0, N.rb_frames = 0;
    chat_reset();
    N.online_twice = 0;
    /* created fighters: read the player's own again (a new one may have been made meanwhile) */
    N.cp_mine_state = 0;
    N.cp_acked = 0;
    N.cp_prev_crc = 0;
    N.cp_tries = 0;
    memset(N.cp_have, 0, sizeof(N.cp_have));
    memset(N.cp_start_crc, 0, sizeof(N.cp_start_crc));
    N.cp_waiting = 0;
    N.cp_refused = 0;
    created_fighter_reload();
    N.koth_match = 0;
    N.set_match = 0;
    N.koth_winner = -1;
    N.koth_own_fighter = -1;
    N.start_deferred = 0;
    N.koth_results = 0;
    N.koth_pick = -1;
    N.koth_auto_at = 0;
    N.hill_room_req = N.hill_room_next = 0;
    memset(&N.rank, 0, sizeof(N.rank));
    memset(&N.tset, 0, sizeof(N.tset));
    reset_remote_pads();
    EnterCriticalSection(&g_cs);
    memset(N.in_tag, 0, sizeof(N.in_tag));
    memset(&N.roomv, 0, sizeof(N.roomv));
    N.room_count = 0;
    N.pend_len = 0;
    N.match_live = N.match_seen = N.over_pending = N.start_this_play = 0;
    N.start_seed = 0;
    N.match_count = 0;
    disarm_crash_report();
    LeaveCriticalSection(&g_cs);
    if (resolve(server)) { InterlockedExchange(&N.state, NETPLAY_FAILED); { char shown[160]; int ours; server_shown(server, shown, sizeof shown, &ours); set_status("Cannot find %s%s.", ours ? "" : "the server ", shown); } return -1; }
    N.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (N.sock == INVALID_SOCKET) { InterlockedExchange(&N.state, NETPLAY_FAILED); set_status("No network socket."); return -1; }
    {   /* non-blocking: net_thread waits in select(), never in recv */
        u_long nonblocking = 1;
        ioctlsocket(N.sock, FIONBIO, &nonblocking);
    }
    {   /* P2P: an ICMP "port unreachable" for a direct probe must not turn the socket's next recv into an error */
        BOOL reset = FALSE;
        DWORD ret = 0;
        WSAIoctl(N.sock, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &reset, sizeof(reset), NULL, 0, &ret, NULL, NULL);
    }
    N.stop = 0;
    N.hello_sent = 0;
    InterlockedExchange(&N.state, NETPLAY_CONNECTING);
    { char shown[160]; set_status("Connecting to %s...", server_shown(server, shown, sizeof shown, NULL)); }
    N.thread = CreateThread(NULL, 0, net_thread, NULL, 0, NULL);
    if (N.thread) SetThreadPriority(N.thread, THREAD_PRIORITY_ABOVE_NORMAL);
    return N.thread ? 0 : -1;
}

int netplay_host(const char *server, const char *name, int input_delay)
{
    return start(server, name, 1, NULL, input_delay, 0);
}

int netplay_join(const char *server, const char *name, const char *room)
{
    return start(server, name, 0, room, 3, 0);
}

int netplay_lobby(const char *server, const char *name)
{
    return start(server, name, 0, NULL, LOBBY_DELAY, 1);
}

void netplay_stop(void)
{
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    InterlockedExchange(&N.lockstep, 0);
    assign_input(0);
    if (N.thread) {
        N.stop = 1;
        WaitForSingleObject(N.thread, 2000);
        CloseHandle(N.thread);
        N.thread = NULL;
    }
    p2p_end("offline");
    if (N.sock != INVALID_SOCKET) { closesocket(N.sock); N.sock = INVALID_SOCKET; }
    N.have_token = 0;
    N.lobby = 0;
    N.match_live = N.match_seen = 0;
    disarm_crash_report();
    InterlockedExchange(&N.state, NETPLAY_OFF);
    SetEvent(N.arrived);
}

enum NetplayState netplay_state(void) { return (enum NetplayState)N.state; }

void netplay_status(char *text, int size)
{
    if (size <= 0) return;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    if (N.state == NETPLAY_CONNECTED && N.rtt_ms >= 0)
        snprintf(text, (size_t)size, "%s  Ping %d ms, input delay %d steps.%s", N.status, N.rtt_ms, N.delay,
                 N.desync ? "  The games went out of step in the last fight." : "");
    else if (N.state == NETPLAY_LOBBY && N.rtt_ms >= 0)
        snprintf(text, (size_t)size, "%s  Ping %d ms.", N.status, N.rtt_ms);
    else if (N.state == NETPLAY_OFF)
        snprintf(text, (size_t)size, "Not connected.");
    else
        snprintf(text, (size_t)size, "%s", N.status);
    LeaveCriticalSection(&g_cs);
}

void netplay_room(char *code, int size)
{
    if (size > 0) snprintf(code, (size_t)size, "%s", N.room);
}

/* Tests (src/hooks/test_control.c): the lockstep's state as one JSON object. */
int netplay_debug_json(char *out, int size)
{
    return snprintf(out, (size_t)size,
                    "{\"lockstep\":%d,\"lobby\":%d,\"players\":%d,\"pos\":%d,\"delay\":%d,\"step\":%u,"
                    "\"match\":\"%08X\",\"matches\":%u,\"desync\":%d,\"rtt_ms\":%d,\"match_live\":%d}",
                    (int)N.lockstep, N.lobby, N.players, N.pos, N.delay, (unsigned)N.step, (unsigned)N.match,
                    (unsigned)N.match_count, N.desync, N.rtt_ms, N.match_live);
}

/* ---- the hub, for the launcher and overlay ------------------------------------ */

int netplay_in_lobby(void) { return N.lobby; }

int netplay_lobby_address(char *out, int size)
{
    enum NetplayState st = (enum NetplayState)N.state;
    if (!N.lobby || st == NETPLAY_OFF || st == NETPLAY_FAILED || size <= 0) return 0;
    snprintf(out, (size_t)size, "%s", N.server_text);
    return 1;
}

int netplay_rtt(void) { return N.state != NETPLAY_OFF && N.state != NETPLAY_FAILED ? N.rtt_ms : -1; }

int netplay_room_ping(int slot)
{
    if (!N.lobby || !N.roomv.in_room || slot < 0 || slot >= ROOMSLOTS) return -1;
    if (slot == N.roomv.you) return N.rtt_ms;
    return N.slot_rtt[slot];
}

/* This PC's rollback byte for P_PINGINFO: bit 0 when it rolls back in the next match as far as it
 * decides (the setting on for this session and the relay allowing it, as START sets peer_rb), bit 1 when
 * the setting is on but this session runs without it (a restart would use it), bit 2 when its build cannot roll back
 * at all (a Mac: no restart helps; builds before 131 show nothing for it, or "rollback off"). */
static int room_rollback_flags(void)
{
    int allowed = N.relay_caps > 0 && (N.relay_caps & CAPS_ROLLBACK);
    if (!allowed) return 0;
    if (!rollback_in_build()) return NETPLAY_RB_NOT_BUILT;
    if (rb_server_decides())    /* build 52: the server decides by the room's mode */
        return this_pc_rolls_back() ? 1 : rb_mandatory_here() && !rollback_wanted() ? 2 : 0;
    return this_pc_rolls_back() ? 1 : rollback_setting_idle() ? 2 : 0;
}

/* A room member's rollback byte (relay slot): -1 not known (not reported yet, or a build before 46). */
int netplay_room_rollback(int slot)
{
    if (!N.lobby || !N.roomv.in_room || slot < 0 || slot >= ROOMSLOTS) return -1;
    if (slot == N.roomv.you) return room_rollback_flags();
    return N.slot_rb[slot];
}

/* The relay keeps a room playing until every member sent OVER (since build 46, 60 s after the first
 * one at most): this PC is back from the match while a player stays on its results. The players still
 * there as far as this PC knows: those whose No on the results (P_REMATCH, "went back") has not come. */
int netplay_room_results_wait(unsigned *slots)
{
    int on, i;
    unsigned m = 0;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    on = N.lobby && N.roomv.in_room && N.roomv.phase == 2 && !SPECTATOR_HERE() &&
         !NETPLAY_IS_HILL(N.roomv.settings.mode) && !N.match_live && N.over_pending;
    for (i = 0; on && i < N.players && i < MAXP; i++)
        if (i != N.pos && N.rematch_want[i] != REMATCH_NO && N.start_slots[i] >= 0 && N.start_slots[i] < 32)
            m |= 1u << N.start_slots[i];
    LeaveCriticalSection(&g_cs);
    if (slots) *slots = m;
    return on;
}

int netplay_lobby_caps(void) { return N.lobby ? N.relay_caps : 0; }
int netplay_team_cpu(void) { return N.lobby && N.relay_caps > 0 && (N.relay_ext & EXT_TEAM_CPU) != 0; }
int netplay_8way(void) { return N.lobby && N.relay_caps > 0 && (N.relay_ext & EXT_8WAY) != 0; }
int netplay_modes(void) { return N.lobby && N.relay_caps > 0 && (N.relay_ext & EXT_MODES) != 0; }
int netplay_community_ready(void)
{
    return netplay_modes() && pc_content_print() != 0 && !content_release_community_off(NULL, 0);
}

int netplay_quick_kind(int mode)
{
    const char *t = getenv("RECOMP_TEST_QUICK_ORIGINAL");       /* tests: 0 an all-fighters search, as builds before 115 */
    if (NETPLAY_IS_RTS(mode)) return FMODE_ALL;
    if (NETPLAY_IS_8WAY(mode)) return FMODE_STANDARD;       /* the game's own fighters only (relay eightway.go) */
    if (t && t[0] == '0' && !t[1]) return FMODE_ALL;
    if (t && t[0] == '1' && !t[1]) return FMODE_STANDARD;
    return netplay_fighter_mode() == FMODE_COMMUNITY && netplay_community_ready() ? FMODE_COMMUNITY : FMODE_STANDARD;
}

/* ---- room chat (the Social Update, stage 2b) ------------------------------------------------------
 *
 * Lines through the relay (T_CHAT) to everyone in this PC's room, spectators included; only with a
 * relay answering CAPS_CHAT. The relay names the sender (its account's name once IDENT was accepted)
 * and echoes this PC's own line back after its word filter: that echo is what shows, and it ends the
 * line's retries. Nothing here touches a match: the lines are no DATA, never in the lockstep's input
 * or its checksums, and they are only read by the overlay. Under g_cs unless said otherwise. */

static void chat_reset(void)
{
    N.chat_gen++;
    N.chat_ident = -1;
    N.chat_mute_min = 0;
    N.chat_ident_tries = 0;
    N.chat_ident_sent = 0;
    N.chat_out_n = 0;
    N.chat_tries = 0;
    N.chat_sent = 0;
}

/* A new room: its own lines (the last room's are not shown in it). */
static void chat_room_check(void)
{
    if (!N.roomv.in_room || !strcmp(N.chat_room, N.roomv.code)) return;
    snprintf(N.chat_room, sizeof(N.chat_room), "%s", N.roomv.code);
    N.chat_n = 0;
    N.chat_out_n = 0;
    memset(N.slot_acct, 0, sizeof(N.slot_acct));
    memset(N.slot_acct_name, 0, sizeof(N.slot_acct_name));
}

static void chat_add(int slot, unsigned account, int flags, const char *name, int nl, const char *text, int tl)
{
    NetChatLine *l;
    int i, o;
    if (N.chat_n == NETPLAY_CHAT_LINES) {
        memmove(N.chat, N.chat + 1, sizeof(N.chat[0]) * (NETPLAY_CHAT_LINES - 1));
        N.chat_n--;
    }
    l = &N.chat[N.chat_n++];
    memset(l, 0, sizeof(*l));
    l->seq = ++N.chat_seq;
    l->system = (flags & CHAT_SYSTEM) != 0;
    l->slot = l->system ? -1 : slot;
    l->account = account;
    l->spectator = (flags & CHAT_SPECTATOR) != 0;
    l->mine = (flags & CHAT_YOURS) != 0;
    l->history = (flags & CHAT_HISTORY) != 0;
    for (i = o = 0; i < nl && o < (int)sizeof(l->name) - 1; i++)
        if ((unsigned char)name[i] >= 0x20 && name[i] != 0x7F) l->name[o++] = name[i];
    for (i = o = 0; i < tl && o < (int)sizeof(l->text) - 1; i++)
        if ((unsigned char)text[i] >= 0x20 && text[i] != 0x7F) l->text[o++] = text[i];
    if (!l->system && account) {    /* who sits in this slot, and what their name is: a muted player is muted by account */
        vmute_learn(l->name, account);
        if (slot >= 0 && slot < ROOMSLOTS && !l->spectator) {
            N.slot_acct[slot] = account;
            snprintf(N.slot_acct_name[slot], sizeof(N.slot_acct_name[slot]), "%s", l->name);
        }
    }
    /* an earlier line: not new (no fight overlay, no unread), and its time is not known */
    l->at = l->history ? 0 : GetTickCount64();
    l->unix_at = l->history ? 0 : (long long)time(NULL);
}

/* T_IDENT from the relay (network thread). */
static void chat_on_ident(int status, int minutes)
{
    EnterCriticalSection(&g_cs);
    if (N.chat_ident != status || N.chat_mute_min != minutes)
        fprintf(stderr, "[NETPLAY] room chat: %s\n", status == IDENT_OK ? "the relay knows this account" :
                status == IDENT_NO_SERVICE ? "this relay checks no accounts (lines carry the lobby name)" :
                status == IDENT_REFUSED ? "account refused: reading only" :
                status == IDENT_MUTED ? "muted by a moderator: reading only" : "the account service did not answer");
    N.chat_ident = status;
    N.chat_mute_min = status == IDENT_MUTED ? minutes : 0;
    N.chat_ident_sent = GetTickCount64();
    LeaveCriticalSection(&g_cs);
}

/* T_CHAT from the relay (network thread): slot, account, flags, id, name, text. */
static void chat_on_line(const uint8_t *p, int n)
{
    int slot, flags, nl, tl;
    unsigned account, id;
    if (n < 1 + 4 + 1 + 2 + 1 + 1) return;
    slot = p[0];
    account = get32(p + 1);
    flags = p[5];
    id = (unsigned)p[6] | (unsigned)p[7] << 8;
    nl = p[8];
    if (9 + nl + 1 > n) return;
    tl = p[9 + nl];
    if (9 + nl + 1 + tl != n) return;
    EnterCriticalSection(&g_cs);
    chat_room_check();
    if ((flags & CHAT_YOURS) && N.chat_out_n && id == N.chat_id) {   /* our line's echo (or its refusal) */
        memmove(N.chat_out, N.chat_out + 1, sizeof(N.chat_out[0]) * (CHAT_QUEUE - 1));
        N.chat_out_n--;
        N.chat_id++;
        N.chat_tries = 0;
        N.chat_sent = 0;
    } else if ((flags & CHAT_YOURS) && N.chat_n && N.chat[N.chat_n - 1].mine && !(flags & CHAT_SYSTEM)) {
        LeaveCriticalSection(&g_cs);    /* a retry's echo of a line already shown */
        return;
    }
    if (flags & CHAT_HISTORY) {         /* joining again (after a match): the lines this PC has already */
        int i, dup = 0;
        for (i = 0; i < N.chat_n && !dup; i++)
            dup = N.chat[i].account == account && (int)strlen(N.chat[i].text) == tl && !memcmp(N.chat[i].text, p + 10 + nl, (size_t)tl);
        if (dup) { LeaveCriticalSection(&g_cs); return; }
    }
    if (N.roomv.in_room) {
        chat_add(slot, account, flags, (const char *)p + 9, nl, (const char *)p + 10 + nl, tl);
        fprintf(stderr, "[NETPLAY] room chat%s from %s%s: %s\n", flags & CHAT_SYSTEM ? " (relay)" : flags & CHAT_HISTORY ? " (earlier)" : "",
                flags & CHAT_SYSTEM ? "the relay" : N.chat[N.chat_n - 1].name,
                flags & CHAT_SPECTATOR ? " (spectator)" : flags & CHAT_YOURS ? " (this PC)" : "", N.chat[N.chat_n - 1].text);
    }
    LeaveCriticalSection(&g_cs);
}

/* Fetches the account service's ticket (it blocks: its own thread), then IDENT goes out from the
 * network thread. Not signed in: an empty ticket, which a relay with an account service refuses
 * (reading only) and a relay without one does not look at. */
static DWORD WINAPI chat_ident_thread(LPVOID param)
{
    char t[33];
    uint8_t tk[TICKET_LEN];
    unsigned gen = (unsigned)(UINT_PTR)param;
    int i;
    memset(tk, 0, sizeof(tk));
    /* the saved session is still being checked at the game's start: wait for it (20 s at most) */
    for (i = 0; i < 80 && (account_state() == ACCOUNT_CHECKING || account_state() == ACCOUNT_WAITING); i++) Sleep(250);
    if (account_state() == ACCOUNT_IN && account_ranked_ticket(t)) {
        for (i = 0; i < TICKET_LEN; i++) {
            unsigned v = 0;
            sscanf(t + 2 * i, "%2x", &v);
            tk[i] = (uint8_t)v;
        }
    }
    SecureZeroMemory(t, sizeof(t));
    EnterCriticalSection(&g_cs);
    if (N.chat_gen == gen && N.chat_ident == -2) {
        static const uint8_t none[TICKET_LEN];
        N.chat_unsigned = !memcmp(tk, none, sizeof(tk));
        memcpy(N.chat_ticket, tk, sizeof(tk));
        N.chat_ident = -3;
        N.chat_ident_tries = 0;
        N.chat_ident_sent = 0;
    }
    LeaveCriticalSection(&g_cs);
    SecureZeroMemory(tk, sizeof(tk));
    return 0;
}

/* RECOMP_TEST_ROOM_CHAT="room:S:TEXT;fight:S:TEXT;...": tests send TEXT S seconds after this PC
 * entered its room (room) or after a fight began on it (fight), each step once, in order. */
static void chat_test_tick(ULONGLONG now, ULONGLONG room_at, ULONGLONG fight_at)
{
    static char steps[16][3][208];
    static int count = -1, next;
    if (count < 0) {
        const char *e = getenv("RECOMP_TEST_ROOM_CHAT");
        count = 0;
        while (e && *e && count < 16) {
            const char *end = strchr(e, ';'), *a = strchr(e, ':'), *b = a ? strchr(a + 1, ':') : NULL;
            size_t len = end ? (size_t)(end - e) : strlen(e);
            if (a && b && (size_t)(b - e) < len) {
                snprintf(steps[count][0], sizeof(steps[0][0]), "%.*s", (int)(a - e), e);
                snprintf(steps[count][1], sizeof(steps[0][1]), "%.*s", (int)(b - a - 1), a + 1);
                snprintf(steps[count][2], sizeof(steps[0][2]), "%.*s", (int)(len - (size_t)(b - e) - 1), b + 1);
                count++;
            }
            e = end ? end + 1 : NULL;
        }
    }
    if (next >= count) return;
    {
        ULONGLONG since = !strcmp(steps[next][0], "fight") ? fight_at : room_at;
        if (!since || now - since < (ULONGLONG)(atof(steps[next][1]) * 1000.0)) return;
    }
    fprintf(stderr, "[NETPLAY] room chat test: %s %s s: %s\n", steps[next][0], steps[next][1], steps[next][2]);
    netplay_room_chat_send(steps[next][2]);
    next++;
}

/* The network thread, every pass: IDENT, then the line being sent until its echo comes. */
static void chat_tick(ULONGLONG now)
{
    uint8_t b[6 + 8 + 2 + 1 + 200];
    int n = 0;
    static ULONGLONG room_at, fight_at;
    static char room_code[7];
    if (!(N.lobby && N.have_token && (N.state == NETPLAY_LOBBY || N.state == NETPLAY_CONNECTED) && N.relay_caps > 0 &&
          (N.relay_caps & CAPS_CHAT)))
        return;
    if (N.roomv.in_room && strcmp(room_code, N.roomv.code)) { snprintf(room_code, sizeof(room_code), "%s", N.roomv.code); room_at = now; }
    if (!N.roomv.in_room) { room_code[0] = 0; room_at = 0; }
    if (N.match_live) { if (!fight_at) fight_at = now; }     /* (not netplay_in_fight: guest memory may not be mapped yet) */
    else fight_at = 0;
    chat_test_tick(now, room_at, fight_at);
    EnterCriticalSection(&g_cs);
    chat_room_check();
    if (N.chat_ident == IDENT_WAIT && now - N.chat_ident_sent >= 30000) N.chat_ident = -1;    /* ask again */
    if (N.chat_ident == IDENT_REFUSED && N.chat_unsigned && account_state() == ACCOUNT_IN) {   /* signed in since */
        N.chat_unsigned = 0;
        N.chat_ident = -1;
    }
    if (N.chat_ident == -1) {
        HANDLE h;
        N.chat_ident = -2;
        h = CreateThread(NULL, 0, chat_ident_thread, (LPVOID)(UINT_PTR)N.chat_gen, 0, NULL);
        if (h) CloseHandle(h);
        else N.chat_ident = -1;
    } else if (N.chat_ident == -3 && now - N.chat_ident_sent >= RETRY_MS) {
        N.chat_ident_sent = now;
        if (N.chat_ident_tries++ < CHAT_TRIES) {
            n = header(b, T_IDENT);
            memcpy(b + n, N.token, 8); n += 8;
            memcpy(b + n, N.chat_ticket, TICKET_LEN); n += TICKET_LEN;
        } else {
            N.chat_ident = IDENT_WAIT;      /* no answer: again in 30 s */
        }
    }
    LeaveCriticalSection(&g_cs);
    if (n) send_raw(b, n);
    n = 0;
    EnterCriticalSection(&g_cs);
    if (N.chat_out_n && N.roomv.in_room && now - N.chat_sent >= CHAT_RETRY_MS) {
        N.chat_sent = now;
        if (N.chat_tries++ < CHAT_TRIES) {
            int tl = (int)strlen(N.chat_out[0]);
            n = header(b, T_CHAT);
            memcpy(b + n, N.token, 8); n += 8;
            b[n++] = (uint8_t)N.chat_id;
            b[n++] = (uint8_t)(N.chat_id >> 8);
            b[n++] = (uint8_t)tl;
            memcpy(b + n, N.chat_out[0], (size_t)tl); n += tl;
        } else {    /* no echo: dropped, and said so */
            static const char lost[] = "Not sent: the server did not answer.";
            chat_add(-1, 0, CHAT_SYSTEM | CHAT_YOURS, "", 0, lost, (int)sizeof(lost) - 1);
            memmove(N.chat_out, N.chat_out + 1, sizeof(N.chat_out[0]) * (CHAT_QUEUE - 1));
            N.chat_out_n--;
            N.chat_id++;
            N.chat_tries = 0;
            N.chat_sent = 0;
        }
    }
    LeaveCriticalSection(&g_cs);
    if (n) send_raw(b, n);
}

int netplay_room_chat(NetChatLine *out, int max, unsigned *last_seq)
{
    int i, n = 0, from;
    if (last_seq) *last_seq = 0;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    if (N.lobby && N.roomv.in_room && !strcmp(N.chat_room, N.roomv.code)) {
        from = N.chat_n > max ? N.chat_n - max : 0;
        for (i = from; i < N.chat_n; i++) out[n++] = N.chat[i];
        if (last_seq && N.chat_n) *last_seq = N.chat[N.chat_n - 1].seq;
    }
    LeaveCriticalSection(&g_cs);
    return n;
}

int netplay_room_chat_can_write(char *why, int size)
{
    int r;
    const char *w = "";
    char mute[64];
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    if (!N.lobby || !N.roomv.in_room || N.relay_caps <= 0 || !(N.relay_caps & CAPS_CHAT)) {
        r = -1;
        w = N.lobby && N.roomv.in_room && N.relay_caps >= 0 ? "This server has no room chat yet." : "";
    } else if (N.chat_ident == IDENT_OK || N.chat_ident == IDENT_NO_SERVICE) {
        r = 1;
    } else {
        r = 0;
        if (N.chat_ident == IDENT_REFUSED) w = "Room chat needs a signed-in account (sign in with Discord in the launcher).";
        else if (N.chat_ident == IDENT_MUTED) {
            snprintf(mute, sizeof(mute), "You are muted in chat for %d more minute%s.", N.chat_mute_min, N.chat_mute_min == 1 ? "" : "s");
            w = mute;
        } else if (N.chat_ident == IDENT_WAIT) w = "The account service did not answer; trying again.";
        else w = "Checking your account...";
    }
    if (why && size > 0) snprintf(why, (size_t)size, "%s", w);
    LeaveCriticalSection(&g_cs);
    return r;
}

int netplay_room_chat_send(const char *text)
{
    size_t len;
    int ok = 0;
    if (!text) return 0;
    len = strlen(text);
    if (len < 1 || len > 200) return 0;
    if (netplay_room_chat_can_write(NULL, 0) != 1) return 0;
    EnterCriticalSection(&g_cs);
    if (N.chat_out_n < CHAT_QUEUE) {
        memcpy(N.chat_out[N.chat_out_n], text, len + 1);
        if (!N.chat_out_n) { N.chat_tries = 0; N.chat_sent = 0; }
        N.chat_out_n++;
        ok = 1;
    }
    LeaveCriticalSection(&g_cs);
    return ok;
}
int netplay_online_twice(void) { return N.state == NETPLAY_FAILED && N.online_twice; }

void netplay_lobby_list(int mode)
{
    uint8_t m = (uint8_t)mode;
    request(T_LIST, &m, 1);
}

/* Not a pending request (the online screens ask every few seconds, and a lost answer is simply
 * asked again), so it never displaces a JOIN or READY that is waiting for its ROOM. */
void netplay_lobby_who(void)
{
    uint8_t b[32];
    int n;
    if (!N.lobby || !N.have_token) return;
    n = header(b, T_WHO);
    memcpy(b + n, N.token, 8);
    send_raw(b, n + 8);
}

int netplay_lobby_players(NetPlayer *out, int max, int *online, int *rooms)
{
    int n;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    n = N.who_online < 0 ? -1 : (N.who_count < max ? N.who_count : max);
    if (n > 0) memcpy(out, N.who, sizeof(out[0]) * (size_t)n);
    if (online) *online = N.who_online;
    if (rooms) *rooms = N.who_rooms;
    LeaveCriticalSection(&g_cs);
    return n;
}

int netplay_lobby_rooms(NetRoomInfo *out, int max, unsigned *version)
{
    int n;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    n = N.room_count < max ? N.room_count : max;
    if (n > 0) memcpy(out, N.rooms, sizeof(out[0]) * (size_t)n);
    if (version) *version = N.rooms_version;
    LeaveCriticalSection(&g_cs);
    return n;
}

void netplay_lobby_create(const NetRoomSettings *settings)
{
    uint8_t b[80];
    L97.search_since = 0;
    request(T_CREATE, b, put_settings(b, settings));
}

void netplay_lobby_join(const char *code)
{
    uint8_t b[8];
    int i;
    for (i = 0; i < 6; i++) b[i] = (uint8_t)toupper((unsigned char)(code && code[i] ? code[i] : 0));
    L97.search_since = 0;
    request(T_JOIN, b, 6 + put_ping(b + 6));
}

void netplay_lobby_spectate(const char *code)
{
    uint8_t b[6];
    int i;
    for (i = 0; i < 6; i++) b[i] = (uint8_t)toupper((unsigned char)(code && code[i] ? code[i] : 0));
    request(T_SPECTATE, b, 6);
}

int netplay_last_match_key(char *out, int size)
{
    int n;
    if (size <= 0) return 0;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    n = snprintf(out, (size_t)size, "%s", N.watching ? "" : N.report_key);
    LeaveCriticalSection(&g_cs);
    return n < size ? n : size - 1;
}

int netplay_listen_only(void)
{
    int on;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    on = (N.watching && !N.hill_watch) || (N.lobby && SPECTATOR_HERE());
    LeaveCriticalSection(&g_cs);
    return on;
}

int netplay_hill_watch_quiet(void) { return N.lobby && ((N.watching && N.hill_watch) || N.hill_leave); }

int netplay_hill_watch(NetHillWatch *out)
{
    int on, i;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    memset(out, 0, sizeof(*out));
    EnterCriticalSection(&g_cs);
    on = HILL_WATCHING() && N.match_seen && !N.spec_results && N.roomv.in_room;
    if (on) {
        out->count = N.players < MAXP ? N.players : MAXP;
        for (i = 0; i < out->count; i++) {
            out->slot[i] = N.start_slots[i];
            snprintf(out->name[i], sizeof(out->name[i]), "%s", N.report_names[i][0] ? N.report_names[i] : "?");
        }
        out->king = N.vs_king;
        out->streak = N.vs_streak;
        out->called = N.hill_called;
        out->leaving = N.hill_leave;
    }
    LeaveCriticalSection(&g_cs);
    return on;
}

/* The spectator overlay (netplay.h). Reads only. */
int netplay_watch_info(NetWatchInfo *out)
{
    int here, i;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    memset(out, 0, sizeof(*out));
    EnterCriticalSection(&g_cs);
    here = N.lobby && N.watching && !N.hill_watch && N.match_live && !N.spec_late && N.state == NETPLAY_CONNECTED;
    if (here) {
        out->up = N.match_seen && N.lockstep && !N.spec_results;
        out->fight = N.match_seen ? N.match : 0;
        out->catching = N.spec_catch != 0;
        out->late = N.spec_from_late != 0;
        out->eight = N.eight != 0;
        out->count = N.report_m.count < 2 ? 2 : N.report_m.count > MAXP ? MAXP : N.report_m.count;
        for (i = 0; i < out->count; i++) {
            int cpu = cpu_slot(i) || N.report_m.pad[i] < 0;
            out->fighter[i] = N.report_m.fighter[i];
            out->side[i] = side_of_slot(i);
            out->slot[i] = cpu ? -1 : N.start_slots[fpos(i)];
            snprintf(out->name[i], sizeof(out->name[i]), "%s", cpu ? "CPU" : N.report_names[fpos(i)][0] ? N.report_names[fpos(i)] : "?");
        }
        room_streak_key(out->room_key, (int)sizeof(out->room_key));
    }
    LeaveCriticalSection(&g_cs);
    return here;
}

int netplay_hill_menu(NetHillMenu *out)
{
    ULONGLONG now;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    memset(out, 0, sizeof(*out));
    now = GetTickCount64();
    EnterCriticalSection(&g_cs);
    out->results = hill_on_own_results();
    out->next_set = N.start_deferred && !N.watching;
    out->room_req = N.hill_room_req;
    out->room_next = N.hill_room_next;
    out->auto_ms = N.koth_auto_at && HILL_MENU_ROOM() && hill_my_state() == NETLINE_CALLED
                   ? (N.koth_auto_at > now ? (int)(N.koth_auto_at - now) : 0) : -1;
    out->hold_ms = N.hill_start_since && !N.hill_start_long ? (int)(now - N.hill_start_since) : 0;
    out->hold_total_ms = (int)HILL_HOLD_LEAVE_MS;
    out->stopped_seed = N.hill_start_seed;
    out->pick = N.koth_pick;
    out->readyup = READYUP_HERE();
    out->room_ms = hill_readyup_left(now);
    LeaveCriticalSection(&g_cs);
    return out->results;
}

int netplay_spectating(void)
{
    int on;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    on = N.watching || (N.lobby && SPECTATOR_HERE());
    LeaveCriticalSection(&g_cs);
    return on;
}

void netplay_lobby_quick(int mode, int max)
{
    int most = room_max(mode), n, kind = netplay_quick_kind(mode), i;
    if (!L97.search_since) L97.search_since = GetTickCount64();     /* build 97: kept across moves between relays */
    send_active(GetTickCount64());      /* build 97: the max ping and the search time before the QUICK */
    uint8_t b[11 + 1 + 2 * (NETSERVER_MAX - NETSERVER_LEGACY)] = { (uint8_t)mode, (uint8_t)(max < 2 ? 2 : max > most ? most : max) };
    n = 2 + put_ping(b + 2);
    if (relay_has(CAPS_ORIGINAL)) {     /* build 86: the search's choice after the ping (unknown: 0xFFFF) */
        if (n == 2) { b[2] = b[3] = 0xFF; n = 4; }
        b[n++] = (uint8_t)kind;         /* 0 all fighters, 1 STANDARD, 2 COMMUNITY (build 115) */
        if (relay_has(CAPS_PINGSUM)) {  /* build 90: the pings to the three relays (0 unknown), listed with the room */
            NetServerInfo sv[NETSERVER_COUNT];
            int got = netservers_get(sv, NETSERVER_COUNT), pings[NETSERVER_COUNT];
            char line[160];
            int at = 0;
            for (i = 0; i < NETSERVER_COUNT; i++) {
                int ms = i < got && sv[i].state == NETSERVER_UP && sv[i].ping_ms > 0 ? sv[i].ping_ms : 0;
                const char *tp = getenv("RECOMP_TEST_RELAY_PINGS");     /* tests (build 97): "70,150,300" by relay */
                if (tp && *tp) {
                    int k;
                    for (k = 0; k < i && tp; k++) { tp = strchr(tp, ','); if (tp) tp++; }
                    ms = tp ? atoi(tp) : 0;
                }
                pings[i] = ms > 0xFFFF ? 0xFFFF : ms < 0 ? 0 : ms;
                at += snprintf(line + at, sizeof(line) - (size_t)at, "%s%s %d", i ? ", " : "", sv[i].id, pings[i]);
                if (at >= (int)sizeof(line)) at = (int)sizeof(line) - 1;
            }
            for (i = 0; i < NETSERVER_LEGACY; i++) {
                b[n++] = (uint8_t)pings[i];
                b[n++] = (uint8_t)(pings[i] >> 8);
            }
            if (relay_has(CAPS_RELAYS))     /* build 91: and to the relays beyond the three */
                n += netservers_put_more_pings(b + n, pings, NETSERVER_COUNT);
            fprintf(stderr, "[NETPLAY] quick match: pings %s ms%s\n", line,
                    relay_has(CAPS_RELAYS) ? "" : " (the relay takes the first three)");
        }
    }
    fprintf(stderr, "[NETPLAY] quick match: mode %d, %s%s\n", mode,
            kind == FMODE_COMMUNITY ? "COMMUNITY" : kind == FMODE_STANDARD ? "STANDARD" : "all fighters",
            relay_has(CAPS_ORIGINAL) ? "" : " (the relay takes no choice)");
    request(T_QUICK, b, n);
}

/* Asks the account service for a ticket (it blocks), then joins the queue with it. */
static DWORD WINAPI ranked_thread(LPVOID param)
{
    char ticket[33];
    uint8_t b[TICKET_LEN + 1 + NETRANK_EXT_LEN + 1 + 2 * (NETSERVER_MAX - NETSERVER_LEGACY)];
    int i, fighter = (int)(INT_PTR)param, pings[NETSERVER_COUNT] = { 0 }, n, len = TICKET_LEN + 1 + NETRANK_EXT_LEN;
    NetServerInfo sv[NETSERVER_COUNT];
    unsigned modes;
    int primary;
    char code[7];
    if (!account_ranked_ticket(ticket)) {
        EnterCriticalSection(&g_cs);
        if (N.queue_state == NETQUEUE_TICKET) {
            N.queue_state = NETQUEUE_REFUSED;
            snprintf(N.queue_text, sizeof(N.queue_text), "%s", account_state() == ACCOUNT_IN ?
                     "The account service did not answer; try again." :
                     "Ranked play needs a signed-in account (sign in with Discord in the launcher).");
        }
        LeaveCriticalSection(&g_cs);
        return 0;
    }
    for (i = 0; i < TICKET_LEN; i++) {
        unsigned v;
        sscanf(ticket + 2 * i, "%2x", &v);
        b[i] = (uint8_t)v;
    }
    SecureZeroMemory(ticket, sizeof(ticket));
    b[TICKET_LEN] = (uint8_t)fighter;
    /* the long form: the modes, the primary, rollback, the pings to the three relays, a MOVE's code */
    n = netservers_get(sv, NETSERVER_COUNT);
    for (i = 0; i < n && i < NETSERVER_COUNT; i++) pings[i] = sv[i].state == NETSERVER_UP ? sv[i].ping_ms : 0;
    EnterCriticalSection(&g_cs);
    modes = N.rk_modes;
    primary = N.rk_primary;
    memcpy(code, N.rk_code, sizeof(code));
    LeaveCriticalSection(&g_cs);
    {   /* rollback: this session can; with the server's mode mask (build 52), as it says for ranked sets */
        int rb;
        EnterCriticalSection(&g_cs);
        rb = rollback_enabled() && (rb_server_decides() ? (N.rb_modes & NETPLAY_RB_RANKED) != 0 : rollback_opted_in());
        LeaveCriticalSection(&g_cs);
        netranked_encode_ext(b + TICKET_LEN + 1, modes, primary, rb, pings, code);
        b[TICKET_LEN + 1 + 1] |= NETRANK_FLAG_WHY | NETRANK_FLAG_TIERS;     /* build 54: a refusal says why (QUEUE 2's reason) */
        EnterCriticalSection(&g_cs);
        if (relay_has(CAPS_ORIGINAL))       /* build 124: always: ranked is the base roster in its own looks */
            b[TICKET_LEN + 1 + 1] |= NETRANK_FLAG_ORIGINAL;    /* build 86: original fighters only: no skins */
        if (relay_has(CAPS_RELAYS))     /* build 91: the pings to the relays beyond the three, after the code */
            len += netservers_put_more_pings(b + len, pings, NETSERVER_COUNT);
        LeaveCriticalSection(&g_cs);
    }
    fprintf(stderr, "[NETPLAY] ranked: queueing for %s (modes %u)%s%s, pings %d/%d/%d/%d/%d ms (eu/na/sg/sa/mia)\n",
            netranked_mode_title(primary), modes, code[0] ? ", set " : "", code, pings[0], pings[1], pings[2],
            pings[NETSERVER_SA], pings[NETSERVER_MIA]);
    EnterCriticalSection(&g_cs);
    i = N.queue_state == NETQUEUE_TICKET;   /* not cancelled meanwhile */
    if (i) N.queue_state = NETQUEUE_CHECKING;
    LeaveCriticalSection(&g_cs);
    if (i) request(T_RANKED, b, len);
    return 0;
}

void netplay_lobby_ranked(int fighter)
{
    netplay_lobby_ranked_ex(fighter, 1u << NETRANK_STANDARD, NETRANK_STANDARD);
}

static void ranked_start(int fighter, int again)
{
    HANDLE h;
    if (!N.lobby || !N.have_token) return;
    EnterCriticalSection(&g_cs);
    if (!again && N.queue_state != NETQUEUE_NONE && N.queue_state != NETQUEUE_REFUSED) {
        LeaveCriticalSection(&g_cs);
        return;                             /* already searching */
    }
    N.queue_accepted = -1;
    N.queue_match[0] = 0;
    memset(&N.queue_ext, 0, sizeof(N.queue_ext));
    N.queue_state = NETQUEUE_TICKET;
    N.queue_waited = N.queue_searching = 0;
    snprintf(N.queue_text, sizeof(N.queue_text), "Checking your account...");
    LeaveCriticalSection(&g_cs);
    h = CreateThread(NULL, 0, ranked_thread, (LPVOID)(INT_PTR)fighter, 0, NULL);
    if (h) CloseHandle(h);
}

void netplay_lobby_ranked_ex(int fighter, unsigned modes, int primary)
{
    if (primary < 0 || primary >= NETRANK_MODES) primary = NETRANK_STANDARD;
    modes |= 1u << primary;
    if (fighter == 99) fighter = 55;        /* ranked is the base roster only */
    if (is_number(fighter)) fighter = unl_template(fighter);        /* build 86: ranked is stock only (RANKED's byte) */
    EnterCriticalSection(&g_cs);
    N.rk_fighter = fighter;
    N.rk_modes = modes & 7u;
    N.rk_primary = primary;
    N.rk_code[0] = 0;
    LeaveCriticalSection(&g_cs);
    ranked_start(fighter, 0);
}

void netplay_lobby_ranked_again(const char *code)
{
    EnterCriticalSection(&g_cs);
    snprintf(N.rk_code, sizeof(N.rk_code), "%s", code ? code : "");
    LeaveCriticalSection(&g_cs);
    ranked_start(N.rk_fighter, 1);
}

void netplay_lobby_ranked_moved(int ok)
{
    EnterCriticalSection(&g_cs);
    if (N.queue_state == NETQUEUE_MOVE) {
        N.queue_state = ok ? NETQUEUE_TICKET : NETQUEUE_REFUSED;    /* TICKET: the new relay's RANKED follows */
        snprintf(N.queue_text, sizeof(N.queue_text), "%s", ok ? "Moving to the set's server..." :
                 "The set's server could not be reached; search again.");
    }
    LeaveCriticalSection(&g_cs);
}

void netplay_lobby_accept(int yes)
{
    uint8_t b[6 + 8 + 1];
    int n;
    EnterCriticalSection(&g_cs);
    if (N.queue_state != NETQUEUE_ACCEPT || !N.lobby || !N.have_token) { LeaveCriticalSection(&g_cs); return; }
    N.queue_accepted = yes ? 1 : 0;
    LeaveCriticalSection(&g_cs);
    fprintf(stderr, "[NETPLAY] ranked: %s set %s\n", yes ? "accepting" : "declining", N.queue_match);
    n = header(b, T_ACCEPT);
    memcpy(b + n, N.token, 8); n += 8;
    b[n++] = (uint8_t)(yes ? 1 : 0);
    send_raw(b, n);     /* no answer comes: the next QUEUE says how it went; sent twice against a loss */
    send_raw(b, n);
}

int netplay_lobby_accepted(void)
{
    int a;
    EnterCriticalSection(&g_cs);
    a = N.queue_state == NETQUEUE_ACCEPT || N.queue_state == NETQUEUE_SEARCHING ? N.queue_accepted : -1;
    LeaveCriticalSection(&g_cs);
    return a;
}

int netplay_lobby_queue_ext(NetQueueExt *out)
{
    int ok;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    *out = N.queue_ext;
    ok = out->valid;
    LeaveCriticalSection(&g_cs);
    return ok;
}

int netplay_lobby_rank_opponent(const char *room, char *out, int size)
{
    int ok;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    ok = room && N.rank_opp_name[0] && !strncmp(N.rank_opp_room, room, 6);
    if (size > 0) snprintf(out, (size_t)size, "%s", ok ? N.rank_opp_name : "");
    LeaveCriticalSection(&g_cs);
    return ok;
}

int netplay_lobby_rankinfo(NetRankInfo *out)
{
    int ok;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    ok = N.rank.valid && N.roomv.in_room && !memcmp(N.rank_room, N.roomv.code, 6);
    if (ok) *out = N.rank;
    else memset(out, 0, sizeof(*out));
    LeaveCriticalSection(&g_cs);
    return ok;
}

int netplay_lobby_draft(NetDraft *out)
{
    int ok;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    ok = N.draft.valid && N.roomv.in_room && !memcmp(N.draft_room, N.roomv.code, 6);
    if (ok) *out = N.draft;
    else memset(out, 0, sizeof(*out));
    LeaveCriticalSection(&g_cs);
    return ok;
}

void netplay_lobby_draft_act(int step, int action, int id)
{
    uint8_t b[6 + 8 + 3];
    int n;
    EnterCriticalSection(&g_cs);
    if (!N.lobby || !N.have_token || !N.roomv.in_room) { LeaveCriticalSection(&g_cs); return; }
    LeaveCriticalSection(&g_cs);
    if (action != NETDRAFT_ACT_CURSOR)
        fprintf(stderr, "[NETPLAY] draft: step %d action %d id %d\n", step, action, id);
    n = header(b, T_DRAFTACT);
    memcpy(b + n, N.token, 8); n += 8;
    n += netdraft_encode_act(b + n, step, action, id);
    send_raw(b, n);     /* the next DRAFT is the answer; a lock goes twice against a loss (a repeat gets DRAFT) */
    if (action != NETDRAFT_ACT_CURSOR) send_raw(b, n);
}

int netplay_lobby_queue(int *waited, int *searching, char *text, int size)
{
    int state;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    state = N.queue_state;
    if (waited) *waited = N.queue_waited;
    if (searching) *searching = N.queue_searching;
    if (text && size > 0) snprintf(text, (size_t)size, "%s", N.queue_text);
    LeaveCriticalSection(&g_cs);
    return state;
}

void netplay_lobby_settings(const NetRoomSettings *settings)
{
    uint8_t b[80];
    request(T_SETTINGS, b, put_settings(b, settings));
}

void netplay_lobby_seat(int seat)
{
    uint8_t b[1] = { (uint8_t)seat };
    if (seat >= 0 && seat < NETPLAY_8WAY_MAX && netplay_8way()) request(T_SEAT, b, 1);
}

void netplay_lobby_ready(int ready, int fighter)
{
    /* build 85: the look the hub's last pick took with this fighter (its skin window), when this PC has that skin;
     * RECOMP_TEST_SKIN=<n> (tests) plays skin n of any fighter that has one */
    const char *test = getenv("RECOMP_TEST_SKIN");
    int skin = 0;
    if (fighter >= 0 && fighter < 98) {
        if (test && *test) skin = atoi(test);
        else {
            /* build 115: the look of this room's mode: COMMUNITY's own pick first, none in a STANDARD room */
            FighterPicks p;
            int kind;
            InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
            EnterCriticalSection(&g_cs);
            kind = N.roomv.in_room ? fmode_of_rules(N.roomv.settings.fighter_rules) : FMODE_ALL;
            LeaveCriticalSection(&g_cs);
            picks_read(&p);
            if (kind == FMODE_COMMUNITY && p.community == fighter && p.community_skin > 0) skin = p.community_skin;
            else if (kind != FMODE_STANDARD && p.fighter == fighter) skin = p.skin;
        }
        if (skin && !fighter_skin_get(fighter, skin, NULL)) skin = 0;
    }
    netplay_lobby_ready_skin(ready, fighter, skin);
}

int netplay_lobby_unlimited(void)
{
    int on;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    on = relay_has(CAPS_UNLIMITED);
    LeaveCriticalSection(&g_cs);
    return on;
}

int netplay_lobby_skins(void)
{
    int on;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    on = relay_has(CAPS_SKINS);
    LeaveCriticalSection(&g_cs);
    return on;
}

void netplay_lobby_ready_skin(int ready, int fighter, int skin)
{
    /* build 85: the skin as a third byte, only to a relay that answered CAPS_SKINS (an older one reads two);
     * build 86: a community fighter's number after it (relays answering CAPS_UNLIMITED), its template in the byte */
    uint8_t b[9] = { 0 };
    int len = 2, number = is_number(fighter) ? fighter : 0, wide = 0;
    if (skin < 0 || skin > FIGHTER_SKINS_PER) skin = 0;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    if (number >= FB_OWN_FIRST) {       /* build 118: an offline character (the saved pick of an offline run) never goes online */
        fprintf(stderr, "[NETPLAY] READY: fighter %d is an offline character; it sends Doc (55)\n", number);
        fighter = 55;
        number = skin = 0;
    }
    if (content_release_community_off(NULL, 0)) {
        /* build 118: community fighters are off online: none leaves this PC in any kind of room */
        if (number || fmode_is_community(fighter, 0)) {
            int f = -1;
            if (netplay_pick_for(FMODE_STANDARD, &f, NULL) == FMODE_PICK_CHOOSE) f = 55;
            fprintf(stderr, "[NETPLAY] READY: community fighters are off online: fighter %d plays instead of %d\n", f, fighter);
            fighter = f;
            number = 0;
        }
        skin = 0;
    }
    if (!number && netlineup_ready_fighter(fighter) != fighter) {
        /* build 95: never a fighter byte outside 0..254 (255 is the relay's "no fighter", which START then carried and
         * every PC of the match crashed on: builds 93/94 saved a community fighter's number as 255) */
        fprintf(stderr, "[NETPLAY] READY: fighter %d is no fighter; it sends Doc (55)\n", fighter);
        fighter = netlineup_ready_fighter(fighter);
    }
    b[0] = (uint8_t)(ready ? 1 : 0);
    b[1] = (uint8_t)fighter;
    b[2] = (uint8_t)(skin > 0 && skin <= FIGHTER_SKINS_PER ? skin : 0);
    if (number) {
        b[1] = (uint8_t)unl_template(number);
        skin = 0;
    }
    EnterCriticalSection(&g_cs);
    /* build 94: with CAPS_SKINSWIDE the skin is a u16 (the number's u32 follows it); a relay without the bit takes
     * skins up to FIGHTER_SKINS_WIRE_OLD, a higher one is sent as Default (the match then agrees on Default) */
    wide = relay_has(CAPS_SKINS) && relay_has(CAPS_SKINSWIDE);
    if (!wide && skin > FIGHTER_SKINS_WIRE_OLD) skin = 0;
    b[2] = (uint8_t)skin;
    if (wide) b[3] = (uint8_t)(skin >> 8);
    if (relay_has(CAPS_SKINS) && fighter >= 0 && fighter < 0xFF) len = wide ? 4 : 3;
    if (number && relay_has(CAPS_UNLIMITED)) {
        len = wide ? 8 : 7;
        put32(b + (wide ? 4 : 3), (uint32_t)number);
    } else if (number) {
        if (relay_has(CAPS_SKINS)) len = wide ? 4 : 3;
        fighter = b[1];     /* a relay without the bit: the template, as the room will show it */
    }
    if (N.roomv.in_room && NETPLAY_IS_HILL(N.roomv.settings.mode) && ((fighter >= 0 && fighter < 0xFF) || is_number(fighter)) &&
        (!(N.roomv.settings.fighter_rules & NETPLAY_RULES_COMMUNITY) || fmode_is_community(fighter, skin))) {
        /* build 73: kept until the room has it (hill_pick_tick), and the fighter of this PC's next ready */
        if (N.koth_pick != fighter) N.koth_pick_tries = 0;
        N.koth_pick = fighter;
        N.koth_pick_sent = GetTickCount64();
    }
    LeaveCriticalSection(&g_cs);
    /* build 95: every READY, as it goes out (the fighter-255 crash of builds 93/94 had no line for its READY) */
    fprintf(stderr, "[NETPLAY] READY: ready %d, fighter byte %d, skin %d, number %d (%d bytes)\n", b[0], b[1],
            len >= 3 ? skin : 0, (len == 7 || len == 8) ? number : 0, len);
    if (skin && !number && len >= 3) fprintf(stderr, "[SKINS] READY: fighter %d, skin %d%s\n", fighter, skin, wide ? " (wide)" : "");
    if (len == 7 || len == 8) fprintf(stderr, "[BANKS] READY: community fighter %d (template %d)\n", number, b[1]);
    else if (number) fprintf(stderr, "[BANKS] READY: community fighter %d plays its template %d (the relay takes no "
                             "fighter numbers)\n", number, b[1]);
    request(T_READY, b, len);
}

void netplay_lobby_vote(int choice)
{
    if (choice == NETPLAY_VOTE_RANDOM)
        fprintf(stderr, "[NETPLAY] voting RANDOM (the relay draws the venue if it wins)\n");
    uint8_t b = (uint8_t)choice;
    request(T_VOTE, &b, 1);
}

void netplay_lobby_yield(void)
{
    request(T_YIELD, NULL, 0);
}

void netplay_lobby_crew_join(unsigned battle)
{
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    N.crew_want = battle;
    N.crew_tries = 0;
    N.crew_sent = 0;
    N.roomv.error[0] = 0;
    LeaveCriticalSection(&g_cs);
}

int netplay_lobby_crew(NetCrew *out)
{
    int ok;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    ok = N.roomv.in_room && N.crew.battle && !memcmp(N.crew_room, N.roomv.code, 7);
    if (ok) *out = N.crew;
    else memset(out, 0, sizeof(*out));
    LeaveCriticalSection(&g_cs);
    return ok;
}

void netplay_lobby_tset_join(unsigned match)
{
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    N.tset_want = match;
    N.tset_wanting = 1;
    N.tset_tries = 0;
    N.tset_sent = 0;
    N.roomv.error[0] = 0;
    LeaveCriticalSection(&g_cs);
    fprintf(stderr, "[NETPLAY] tournament match %u: asked to join\n", match);
}

int netplay_lobby_tset(NetTSet *out)
{
    int ok;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    ok = N.roomv.in_room && N.tset.match && !memcmp(N.tset_room, N.roomv.code, 7);
    if (ok) *out = N.tset;
    else memset(out, 0, sizeof(*out));
    LeaveCriticalSection(&g_cs);
    return ok;
}

void netplay_lobby_tower_choice(int choice)
{
    uint8_t c[2] = { (uint8_t)choice, TOWER_RULES_VERSION };
    fprintf(stderr, "[NETPLAY] tower room: the host chooses %s" "\n", choice == TOWERNET_CHOICE_RESUME ? "to resume the climb" : "a new climb");
    request(T_TCHOICE, c, 2);
}

void netplay_lobby_tset_pick(int venue)
{
    uint8_t v = (uint8_t)venue;
    fprintf(stderr, "[NETPLAY] tournament set: picking venue %d\n", venue);
    request(T_TPICK, &v, 1);
}

unsigned netplay_lobby_tset_refusal(char *why, int size)
{
    unsigned seq;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    if (why && size > 0) snprintf(why, (size_t)size, "%s", N.tset_why);
    seq = N.tset_why_seq;
    LeaveCriticalSection(&g_cs);
    return seq;
}

int netplay_lobby_tset_joining(void) { return N.tset_wanting != 0; }

void netplay_lobby_leave(void)
{
    L97.search_since = 0;       /* build 97: LEAVE ends a quick search (a move between relays does not leave) */
    L97.afk_until = 0;
    EnterCriticalSection(&g_cs);
    if (N.roomv.in_room) {
        memcpy(N.left_room, N.roomv.code, 7);
        N.left_at = GetTickCount64();
    }
    N.crew_want = 0;                /* a crew battle not entered yet: no more CREWJOIN */
    N.tset_wanting = 0;             /* a tournament match not entered yet: no more TJOIN */
    memset(&N.tset, 0, sizeof(N.tset));
    N.tower_hello[0] = 0;           /* Team Tower Online: hello again in the next tower room (the same one too) */
    towers_online_room_left();
    memset(&N.roomv, 0, sizeof(N.roomv));
    N.roomv.version = (unsigned)GetTickCount64();
    N.room[0] = 0;
    N.pend_len = 0;                 /* whatever was waiting belonged to the room */
    N.queue_state = NETQUEUE_NONE;  /* LEAVE also ends a ranked search */
    memset(&N.rank, 0, sizeof(N.rank));
    LeaveCriticalSection(&g_cs);
    /* The relay never answers LEAVE (docs/netplay-protocol.md), so it is sent twice and not
     * waited for; if both are lost the server still has this client in the room and says so
     * with its next ROOM, which brings the room back here. */
    if (N.lobby && N.have_token) {
        uint8_t b[6 + 8];
        int n = header(b, T_LEAVE);
        memcpy(b + n, N.token, 8);
        n += 8;
        send_raw(b, n);
        send_raw(b, n);
    }
    netplay_lobby_list(0xFF);
}

void netplay_lobby_room(NetRoom *out)
{
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    *out = N.roomv;
    LeaveCriticalSection(&g_cs);
}

/* A JSON string member's value: the names here are the game's printable ASCII. */
static int json_put(char *out, int size, int n, const char *s)
{
    if (n < size) out[n++] = '"';
    for (; *s && n < size - 2; s++) {
        if (*s == '"' || *s == '\\') out[n++] = '\\';
        if ((unsigned char)*s >= 0x20) out[n++] = *s;
    }
    if (n < size) out[n++] = '"';
    return n;
}

/* Towers (towers.c, T1): the fight files' print as the online reports carry it, appended at n (,"files":{...}). */
int netplay_files_json(char *json, int size, int n)
{
    if (!g_data_print || n >= size - 64) return n;
    n += snprintf(json + n, (size_t)(size - n), ",\"files\":{\"print\":\"%08X\",\"override\":", (unsigned)g_data_print);
    n = json_put(json, size - 2, n, g_data_over);
    if (n < size - 1) json[n++] = '}';
    json[n < size ? n : size - 1] = 0;
    return n;
}

/* The room match for the account service (account.c), from a signed-in player's game: "start"
 * once the fight is loaded, then "result" when it is decided (winners as a mask of fighter slots,
 * `draw`), or "left" naming the players (mask) who stopped answering before that; "crashed" from
 * the crash handler when this game dies during the fight (netplay_on_crash). The service counts a
 * result when every player's game reports it alike, gives a player who left the loss, and makes a
 * match whose leaver's game crashed a no contest (server/relay/accounts/stats.go). Positions are
 * the fighters' controller slots: the room's players in slot order, then the CPU fighters. The
 * JSON goes to json; returns its length, 0 when there is no match to report. Called with g_cs
 * not held. */
/* Build 78: the match's connection facts for the account service ("net", rollback-high-ping-study.md 5), so the
 * server collects real players' data per path: the path and delay, R0 (0: the build-76 formula or lockstep), the
 * fight's pacing (steps, steps a second, the 95th percentile step gap, steps that waited), and with rollback its
 * counts: rollbacks, steps run again, deepest, depths 1-9 and 10+, what the wrong guesses got wrong, the snap
 * (thousandths of a world unit) and the frame advantage (hundredths of a step). Integers only. */
static int net_json(char *json, int size, int n)
{
    int i;
    if (n <= 0 || n >= size - 600 || !N.fighting_seen) return n;
    n += snprintf(json + n, (size_t)(size - n), ",\"net\":{\"rb\":%d,\"path\":%d,\"delay\":%d,\"r0\":%d,\"steps\":%u,"
                  "\"sps\":%d,\"gap95\":%d,\"waited\":%u,\"waited8\":%u", N.rb_match ? 1 : 0, path_ping_ms(), N.delay,
                  N.rb_match ? match_rb_r0() : 0, g_fight_waits.steps,
                  (int)(fight_sps() + 0.5), fight_gap_pct(95), g_fight_waits.waited, g_fight_waits.waited8);
    n += snprintf(json + n, (size_t)(size - n), ",\"scenes\":%u,\"frames\":%u,\"still\":%u,\"jump\":%u,\"cut\":%u,\"step_us\":%u",
                  g_fight_waits.scenes, g_fight_waits.frames.all, g_fight_waits.frames.still, g_fight_waits.frames.jump,
                  g_fight_waits.frames.cut, fight_step_us());
    if (N.rbm.on) {
        n += snprintf(json + n, (size_t)(size - n), ",\"rollbacks\":%u,\"rerun\":%u,\"deepest\":%u,\"depth\":[", N.rbm.count,
                      N.rbm.steps, N.rbm.deepest);
        for (i = 1; i <= 10; i++) n += snprintf(json + n, (size_t)(size - n), "%s%u", i > 1 ? "," : "", N.rbm.depth[i]);
        n += snprintf(json + n, (size_t)(size - n), "],\"wrong\":{\"held\":%u,\"edge\":%u,\"stick\":%u,\"other\":%u,"
                      "\"mixed\":%u},\"same\":%u,\"given\":%u,\"ahead\":%d,\"snap_avg\":%d,\"snap_max\":%d,\"adv\":%d",
                      N.rbm.mis_held, N.rbm.mis_edge,
                      N.rbm.mis_stick, N.rbm.mis_other, N.rbm.mis_mixed,
                      /* build 117: wrong guesses that could not change the step, clock ticks given back, hundredths of
                       * a step this PC was ahead by both PCs' counts */
                      N.rbm.same, N.rbm.given,
                      N.rbm.ahead_n ? (int)(N.rbm.ahead_sum * 100.0 / N.rbm.ahead_n + (N.rbm.ahead_sum >= 0 ? 0.5 : -0.5)) : 0,
                      N.rbm.snaps ? (int)(N.rbm.snap_sum * 1000.0 / N.rbm.snaps + 0.5) : 0,
                      (int)(N.rbm.snap_max * 1000.0 + 0.5),
                      N.rbm.adv_windows ? (int)(N.rbm.adv_sum * 100.0 / N.rbm.adv_windows + (N.rbm.adv_sum >= 0 ? 0.5 : -0.5)) : 0);
    }
    /* Build 109: the match's connection (the resend window at g_steps_match): waits that showed the notice, resend
     * packets and their entries, entries that came in one; per other player the STEPS packets and the last step that
     * came from it, the entries this PC holds of it (have) and what it said it holds of this PC's (ack, -1: an older
     * build); after a give-up the step waited for, whose, and how long the relay and that player had been silent.
     * So a lost downlink (the relay heard it, its packets did not come) shows apart from a stalled game. */
    if (n < size - 320) {
        int first = 1;
        EnterCriticalSection(&g_cs);
        n += snprintf(json + n, (size_t)(size - n), ",\"conn\":{\"stalls\":%u,\"resends\":%u,\"resent\":%u,\"refilled\":%u,"
                      "\"local\":%u,\"peers\":[", g_conn.stalls, g_conn.resends, g_conn.resent, g_conn.refilled, N.local_last);
        for (i = 0; i < N.players && i < MAXP && n < size - 120; i++) {
            if (i == N.pos) continue;
            n += snprintf(json + n, (size_t)(size - n), "%s{\"pos\":%d,\"rx\":%u,\"last\":%u,\"have\":%u,\"ack\":%d}",
                          first ? "" : ",", i, g_conn.rx[i], g_conn.last[i], have_of(i),
                          g_peer_acks[i] && g_peer_ack_match[i] == N.match ? (int)g_peer_ack[i] : -1);
            first = 0;
        }
        n += snprintf(json + n, (size_t)(size - n), "]");
        if (g_conn.gave && n < size - 100)
            n += snprintf(json + n, (size_t)(size - n), ",\"gave\":{\"need\":%u,\"late\":%u,\"relay_ms\":%u,\"peer_ms\":%u}",
                          g_conn.gave_need, g_conn.gave_late_pos, g_conn.gave_relay_ms, g_conn.gave_peer_ms);
        /* build 110: the fight resume, when it was on for this fight */
        if (R.on_seed && R.on_seed == N.start_seed && n < size - 140)
            n += snprintf(json + n, (size_t)(size - n), ",\"resume\":{\"holds\":%u,\"held_ms\":%u,\"resumed\":%u,"
                          "\"cut_ms\":%u,\"stopped\":%u,\"end\":\"%s\"}", R.f_holds, (unsigned)R.f_held_ms, R.f_resumed,
                          (unsigned)R.f_cut_ms, R.f_stopped, R.f_end);
        n += snprintf(json + n, (size_t)(size - n), "}");
        LeaveCriticalSection(&g_cs);
    }
    n += snprintf(json + n, (size_t)(size - n), "}");
    return n < size ? n : size;
}

static int report_json(const char *event, uint32_t winners, uint32_t left, int draw, char *json, int size)
{
    AutoMatch m;
    char names[MAXP][25], key[32];
    const OnlineMode *mode;
    int i, n = 0, pos, first = 1, ring;
    EnterCriticalSection(&g_cs);
    if (!N.report_key[0]) {
        LeaveCriticalSection(&g_cs);
        return 0;
    }
    m = N.report_m;
    for (i = 0; i < MAXP; i++) snprintf(names[i], sizeof(names[i]), "%s", fpos(i) >= 0 ? N.report_names[fpos(i)] : "");
    memcpy(key, N.report_key, sizeof(key));
    pos = fslot(N.pos);
    ring = N.report_ring;
    LeaveCriticalSection(&g_cs);
    mode = online_mode(m.type);
    n += snprintf(json + n, (size_t)(size - n), "{\"key\":\"%s\",\"mode\":%d,\"mode_name\":", key, m.type);
    /* F0: a ring bout names its ring's type ("ring":"cage"); mode stays 0, mode_name is display text */
    n = json_put(json, size, n, N.eight ? (m.type == ONLINE_MODE_TEAM ? NETPLAY_8WAY_TEAM_NAME : NETPLAY_8WAY_NAME) : ring_type_id(ring) ? ring_type_title(ring) : mode ? mode->name : "");
    /* 8-way: what the account service keeps it apart by, and each side's fighters' slots */
    if (N.eight) {
        n += snprintf(json + n, (size_t)(size - n), ",\"eightway\":\"%s\"", m.type == ONLINE_MODE_TEAM ? "team" : "ffa");
        if (m.type == ONLINE_MODE_TEAM) {
            n += snprintf(json + n, (size_t)(size - n), ",\"sides\":[");
            for (i = 0; i < m.count && i < MAXP; i++) n += snprintf(json + n, (size_t)(size - n), "%s%d", i ? "," : "", N.side_of[i]);
            n += snprintf(json + n, (size_t)(size - n), "]");
        }
    }
    if (ring_type_id(ring)) n += snprintf(json + n, (size_t)(size - n), ",\"ring\":\"%s\"", ring_type_id(ring));
    /* build 126: under Wine, its version and the system below it; in every event, "start" too, so a game that stops
     * in the fight has said it already */
    {
        wine_info wine;
        if (wine_info_read(&wine) && n < size - 80) n += wine_info_json(&wine, json + n, (size_t)(size - n));
    }
    n += snprintf(json + n, (size_t)(size - n), ",\"venue\":%d,\"venue_name\":", m.venue);
    n = json_put(json, size, n, online_venue_name(m.venue));
    n += snprintf(json + n, (size_t)(size - n), ",\"you\":%d,\"players\":[", pos);
    for (i = 0; i < m.count && i < MAXP && n < size - 200; i++) {
        int cpu = cpu_slot(i);
        n += snprintf(json + n, (size_t)(size - n), "%s{\"slot\":%d,\"name\":", i ? "," : "", i);
        n = json_put(json, size, n, cpu ? "CPU" : names[i]);
        n += snprintf(json + n, (size_t)(size - n), ",\"fighter\":%d,\"fighter_name\":", m.fighter[i]);
        n = json_put(json, size, n, online_fighter_name(m.fighter[i]));
        n += snprintf(json + n, (size_t)(size - n), ",\"cpu\":%s}", cpu ? "true" : "false");
    }
    n += snprintf(json + n, (size_t)(size - n), "],\"winners\":[");
    for (i = 0; i < m.count && i < MAXP; i++)
        if (winners & (1u << i)) { n += snprintf(json + n, (size_t)(size - n), "%s%d", first ? "" : ",", i); first = 0; }
    n += snprintf(json + n, (size_t)(size - n), "],\"draw\":%s,\"event\":\"%s\"", draw ? "true" : "false", event);
    if (left) {
        first = 1;
        n += snprintf(json + n, (size_t)(size - n), ",\"left\":[");
        for (i = 0; i < m.count && i < MAXP; i++)
            if (left & (1u << i)) { n += snprintf(json + n, (size_t)(size - n), "%s%d", first ? "" : ",", i); first = 0; }
        n += snprintf(json + n, (size_t)(size - n), "]");
    }
    if (strcmp(event, "start") && strcmp(event, "crashed")) {
        /* build 37: the fight as it stood (time, each fighter's health in percent) and this PC's
         * anti-cheat facts, for the account service and the team's #cheat-flags */
        n += snprintf(json + n, (size_t)(size - n), ",\"fight\":{\"steps\":%u,\"health\":[", (unsigned)N.step);
        for (i = 0; i < m.count && i < MAXP && n < size - 40; i++) {
            float h = MEMF(ACTORS + (uint32_t)i * STRIDE + 0x350u), top = MEMF(ACTORS + (uint32_t)i * STRIDE + 0x354u);
            int pct = top > 0.0f && h == h ? (int)(100.0f * h / top + 0.5f) : -1;
            n += snprintf(json + n, (size_t)(size - n), "%s%d", i ? "," : "", pct < -1 ? -1 : pct > 100 ? 100 : pct);
        }
        n += snprintf(json + n, (size_t)(size - n), "]");
        /* build 76: a perfect round (the winners never under the health they began with; fight_hud.c), by
         * slot. TODO(server): the account service does not read it yet (a perfects count in the stats). */
        if (!strcmp(event, "result") && !draw) {
            uint32_t perfect = fight_hud_report_perfect(winners);
            if (perfect) {
                first = 1;
                n += snprintf(json + n, (size_t)(size - n), ",\"perfect\":[");
                for (i = 0; i < m.count && i < MAXP; i++)
                    if (perfect & (1u << i)) { n += snprintf(json + n, (size_t)(size - n), "%s%d", first ? "" : ",", i); first = 0; }
                n += snprintf(json + n, (size_t)(size - n), "]");
            }
        }
        n += snprintf(json + n, (size_t)(size - n), "}");
        /* build 37: the fingerprint of the fight files and the ones read from the override folder */
        n += snprintf(json + n, (size_t)(size - n), ",\"files\":{\"print\":\"%08X\",\"override\":", (unsigned)g_data_print);
        n = json_put(json, size, n, g_data_over);
        n += snprintf(json + n, (size_t)(size - n), "}");
        n = ac_json(json, size - 2, n);
        n = ac_device_json(json, size - 2, n);      /* build 126 */
        n = net_json(json, size - 2, n);
        /* build 112: the illegal-tech detections of a ranked or tournament set game (illegal_tech.c; stage 1: facts for
         * the team, no penalty) */
        n = illegal_tech_json(json, size - 2, n);
    }
    n += snprintf(json + n, (size_t)(size - n), "}");
    return n < size ? n : 0;
}

/* for ac_match_begin: the match whose start was reported is still on */
static int reported_fight_runs(void) { return N.match_live && N.start_reported; }

static void report_event(const char *event, uint32_t winners, uint32_t left, int draw)
{
    char json[6144];        /* build 112: 3072 before the illegal-tech list (up to 16 detections) */
    static int show = -1;   /* RECOMP_NETPLAY_REPORT_LOG=1 (tests): every report as it is made */
    if (!report_json(event, winners, left, draw, json, (int)sizeof(json))) return;
    if (show < 0) show = getenv("RECOMP_NETPLAY_REPORT_LOG") != NULL;
    if (show) fprintf(stderr, "[NETPLAY] report: %s\n", json);
    if (strcmp(event, "start")) ac_match_end();     /* its last word on this fight */
    account_report_match(json);
}

/* The "crashed" report of the running match, built when its "start" goes out so that the crash
 * handler only copies host memory it owns: no guest memory, no g_cs (the crashed thread may hold
 * it), no allocation. Armed from the start report until the match is reported or ends. */
#define CRASH_REPORT_MS 1500        /* how long the crash handler waits for the service */
static char g_crash_report[3072];      /* eight players: some 1,300 bytes */
static volatile LONG g_crash_armed;

static void disarm_crash_report(void) { InterlockedExchange(&g_crash_armed, 0); }

static void arm_crash_report(void)
{
    char json[3072];
    int n;
    disarm_crash_report();
    n = report_json("crashed", 0, 0, 0, json, (int)sizeof(json));
    if (n <= 0 || n >= (int)sizeof(g_crash_report)) return;
    memcpy(g_crash_report, json, (size_t)n + 1);
    InterlockedExchange(&g_crash_armed, 1);
}

/* From the crash handler (main.c), after the crash report is written: when an online match this
 * game reported the start of is running and not yet decided, tell the account service that this
 * game crashed, so the match counts for nobody instead of as this player's loss. Bounded
 * (CRASH_REPORT_MS); once. */
void netplay_on_crash(void)
{
    int status;
    if (!InterlockedExchange(&g_crash_armed, 0)) return;
    fprintf(stderr, "[NETPLAY] the game crashed during an online match: telling the account service (no contest)\n");
    fflush(stderr);
    status = account_report_crash(g_crash_report, CRASH_REPORT_MS);
    if (status > 0) fprintf(stderr, "[ACCOUNT] crash report sent: HTTP %d\n", status);
    else fprintf(stderr, "[ACCOUNT] crash report: %s\n", status < 0 ? "not sent (not signed in)" : "no answer in time");
    fflush(stderr);
}

/* Illegal tech, stage 2: the players' notice of an enforced match's void, once per match, from a final step (the
 * decision's reading). Returns 1 when this match is void. */
static int it_void_notice(void)
{
    int rule, attacker, tell;
    char who[40];
    if (!N.lobby || !N.match_live || !N.it_enforce || !illegal_tech_voided(&rule, &attacker, NULL, NULL)) return 0;
    EnterCriticalSection(&g_cs);
    tell = !N.it_told;
    N.it_told = 1;
    if (attacker >= 0 && attacker < MAXP && N.report_names[attacker][0])
        snprintf(who, sizeof(who), "%s", N.report_names[attacker]);
    else
        snprintf(who, sizeof(who), "player %d", attacker + 1);
    LeaveCriticalSection(&g_cs);
    if (tell) toast(10000, "Illegal tech: %s by %s. The game is played again.", illegal_tech_rule_title(rule), who);
    return 1;
}

/* Stage 2: a set game voided by illegal tech: its RESULT is WINNER_VOID with the offenders' room slots, so the relay
 * neither counts it nor moves the set on (the same game is played again). From koth_check_result (final steps). */
static void it_void_result(void)
{
    unsigned attackers = 0;
    int k;
    uint8_t slots = 0;
    illegal_tech_voided(NULL, NULL, NULL, &attackers);
    it_void_notice();
    for (k = 0; k < N.fighters && k < MAXP; k++)
        if ((attackers & (1u << k)) && N.start_slots[k] >= 0 && N.start_slots[k] < 8) slots |= (uint8_t)(1u << N.start_slots[k]);
    EnterCriticalSection(&g_cs);
    N.koth_done = 1;
    N.koth_tries = 0;
    N.koth_sent = 0;
    N.koth_winner = (int)WINNER_VOID;
    N.it_res_on = 1;
    N.it_res_slots = slots;
    LeaveCriticalSection(&g_cs);
    fight_waits_log();
    fprintf(stderr, "[NETPLAY] ranked set: the fight is void (illegal tech by room slots %02X); sending RESULT %u\n",
            (unsigned)slots, (unsigned)WINNER_VOID);
}

/* The winners of a room match whose decision named fighter slot w: that slot, or in a Team match
 * (2 vs 2) its whole side. The game's decision names one fighter (the last one put out's primary
 * opponent; docs/research/team-and-special-match-types.md 3.4), and the side is the slot's pair:
 * slots 0 and 1 against 2 and 3. */
static uint32_t winners_of(uint32_t w)
{
    if (N.eight) return eightway_winners();     /* the decision's word knows the game's four slots only */
    if (w >= MAXP) return 0;
    if (N.report_m.type == ONLINE_MODE_TEAM && N.fighters == 4) return 3u << (w & 2u);
    return 1u << w;
}

/* The room match decided, from netplay_on_step (code 4 a draw); once per match. */
void netplay_on_result(uint32_t winners, uint32_t losers, uint32_t code)
{
    int voided;
    (void)losers;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    voided = it_void_notice();  /* stage 2: a fight voided by illegal tech is no draw: nobody's streak changes */
    EnterCriticalSection(&g_cs);
    /* Build 98: the room streaks on the fight HUD (hud_stats.c), once per match, signed in or not; the same
     * decision every PC of the match reports, so every PC counts the same */
    if (N.lobby && N.match_live && !N.eight && !N.streak_counted && !N.desync && (N.lockstep || N.decided_alone) && !N.watching && !voided) {
        char names[MAXP][25], key[40];
        const char *list[MAXP];
        int i, n = N.report_m.count < 2 ? 2 : N.report_m.count > MAXP ? MAXP : N.report_m.count;
        N.streak_counted = 1;
        for (i = 0; i < n; i++) {
            int cpu = i >= N.players || N.report_m.pad[i] < 0;
            snprintf(names[i], sizeof(names[i]), "%s", cpu ? "" : N.report_names[i]);
            list[i] = names[i];
        }
        room_streak_key(key, (int)sizeof(key));
        LeaveCriticalSection(&g_cs);
        hud_stats_result(key, list, n, (code & 4u) ? 0u : winners);
        EnterCriticalSection(&g_cs);
    }
    /* Build 54: also when the match was decided in lockstep and the other PC then went on ahead (the rest
     * ran here alone): its decision is the room's. Only one of the two games reported such a game, and
     * the account service paused ranked sets for it ("1 of 2 players reported a result"; a ranked test
     * run with the test knockout, logs/dj/20261104-040658-online). */
    if (!N.lobby || !N.match_live || N.reported || !N.report_key[0] || N.desync || (!N.lockstep && !N.decided_alone) ||
        N.watching) {
        LeaveCriticalSection(&g_cs);
        return;
    }
    N.reported = 1;
    LeaveCriticalSection(&g_cs);
    disarm_crash_report();
    if (voided) {   /* no winner; the report's "it" and "it_void" say why (illegal_tech_json) */
        winners = 0;
        code = 4u;
    }
    fprintf(stderr, "[NETPLAY] match result: winners 0x%X, code 0x%X%s; reporting it when signed in\n",
            (unsigned)winners, (unsigned)code, voided ? " (void: illegal tech)" : "");
    report_event("result", winners, fslots(N.eight_left), (code & 4u) != 0);
}

/* Back in the menus after a room match whose decision was recorded but never reported: a ring out
 * (result code 0x801) ends the fight without the decided phases and without the decided flag, so the
 * step's reading saw no winner and the match went unreported (two-copy Ringout test, 2026-10-26). The
 * game marks every fighter it put out as ended (+0x932 bit 0x200, team-and-special-match-types.md
 * 3.4); the ones still standing are the winners, a Team match's side among them. */
#define F_DEFEAT_WORD 0x932u
static void report_missed_result(void)
{
    uint32_t count = MEM32(G_RESULT_COUNT), code = 0, standing = 0;
    int slot;
    if (N.reported || !N.fighting_seen || N.koth_match || !N.lockstep || N.desync) return;
    if (count && count <= RESULTS_MAX) code = MEM16(G_RESULTS + (count - 1u) * 0x10u + 0xEu);
    if (!(code & 1u)) return;                           /* nothing decisive recorded */
    if (code & 4u) { netplay_on_result(0, 0, 4u); return; }
    for (slot = 0; slot < N.fighters && slot < MAXP; slot++)
        if (!(MEM16(ACTORS + (uint32_t)slot * STRIDE + F_DEFEAT_WORD) & 0x200u)) standing |= 1u << slot;
    if (N.eight) standing = eightway_winners();
    if (!standing) return;
    if (N.report_m.type == ONLINE_MODE_TEAM && N.fighters == 4) {
        standing = (standing & 3u ? 3u : 0u) | (standing & 0xCu ? 0xCu : 0u);
        if (standing == 0xFu) return;                   /* both sides standing: no side decided */
    } else if (N.eight && N.report_m.type == ONLINE_MODE_TEAM) {
        uint32_t s, sides = 0;
        for (s = 0; s < (uint32_t)N.fighters && s < MAXP; s++) if (standing >> s & 1u) sides |= 1u << N.side_of[s];
        if (sides == 3u) return;
    } else if (standing & (standing - 1u)) {
        return;                                         /* more than one standing: not one winner */
    }
    fprintf(stderr, "[NETPLAY] the decision (code %04X) came without the decided phase: the fighters standing win\n",
            (unsigned)code);
    netplay_on_result(standing, 0, 1u);
}

/* Players stopped answering, or left the room, during this match's fight, before it was decided:
 * a match left that way kept the leaver's record clean, and the one who stayed played on against
 * an idle fighter for nothing (players' reports, 2026-10-24). Reported once, as "left". */
static void report_left(uint32_t left)
{
    int send;
    EnterCriticalSection(&g_cs);
    send = N.lobby && N.match_live && N.match_seen && N.start_reported && !N.reported && !N.desync && left && !N.watching;
    /* 8-way: the fight goes on for the others and still has a result: that one names everybody who left. A "left" of its
     * own would settle the match at the service before the fight is over (relay accounts/eightway.go). */
    if (send && N.eight) { N.eight_left |= left; send = 0; }
    if (send) N.reported = 1;
    LeaveCriticalSection(&g_cs);
    if (!send) return;
    disarm_crash_report();
    fprintf(stderr, "[NETPLAY] left the match before it was decided: players 0x%X; reporting it when signed in\n",
            (unsigned)left);
    report_event("left", 0, fslots(left), 0);
}

/* At the sync point of a match that plays in lockstep: why, one log line each, in the order
 * every_player_rolls_back checks. The players get a short notice when this PC meant to roll back (the
 * server made it mandatory for the mode, or the player's setting). */
static void rb_off_reasons(void)
{
    char first[120] = "";
    int i, koth = getenv("RECOMP_ROLLBACK_KOTH") && *getenv("RECOMP_ROLLBACK_KOTH") == '1';
    int meant = N.pos >= 0 && N.pos < MAXP && (N.peer_rb[N.pos] || N.peer_rb_must[N.pos]) && !N.peer_rb_off[N.pos];
    if (N.koth_match && !koth && !every_player_must()) {
        if (N.pos >= 0 && N.pos < MAXP && N.peer_rb_must[N.pos])
            snprintf(first, sizeof(first), "the other player's game is an older build");
        else
            meant = 0;      /* the hill without the server's rollback: lockstep, as it always was */
        fprintf(stderr, "[NETPLAY] rollback off for this match: King of the Hill fights play in lockstep%s; lockstep\n",
                first[0] ? " (a player's build does not take the server's rollback for the hill)" : "");
    }
    for (i = 0; i < N.players && i < MAXP; i++) {
        char who[40], why[80];
        int slot = N.start_slots[i], rb = slot >= 0 && slot < ROOMSLOTS ? N.slot_rb[slot] : -1;
        if (N.peer_rb[i]) continue;
        if (i == N.pos) snprintf(who, sizeof(who), "this PC (player %d)", i + 1);
        else if (!netplay_room_name(slot, who, (int)sizeof(who)))
            snprintf(who, sizeof(who), "player %d", i + 1);
        if (N.peer_rb_off[i])       /* build 110 */
            snprintf(why, sizeof(why), "set Rollback: Off");
        else if (i == N.pos ? !rollback_in_build() : rb > 0 && (rb & NETPLAY_RB_NOT_BUILT))
            snprintf(why, sizeof(why), "plays on a system without rollback");
        else if (i == N.pos && N.peer_rb_must[i] && !rollback_wanted())
            snprintf(why, sizeof(why), "started without rollback (a restart turns it on)");
        else if (i == N.pos && rb_server_decides() && !N.peer_rb_must[i])
            snprintf(why, sizeof(why), "has it off (the server leaves this mode in lockstep)");
        else if (i != N.pos && rb > 0 && (rb & 2))
            snprintf(why, sizeof(why), "must restart the game for rollback");
        else if (N.peer_rtt[i] < 0)
            snprintf(why, sizeof(why), "has it off (its ping did not arrive)");
        else
            snprintf(why, sizeof(why), "has it off");
        fprintf(stderr, "[NETPLAY] rollback off for this match: %s %s; lockstep\n", who, why);
        if (!first[0]) {
            if (i == N.pos) snprintf(first, sizeof(first), "%s", N.peer_rb_off[i] ? "it is off in your settings" :
                                     N.peer_rb_must[i] ? "restart your game once to turn it on" : "it is off here");
            else if (N.peer_rb_off[i]) snprintf(first, sizeof(first), "%.30s turned rollback off", who);
            else snprintf(first, sizeof(first), "%.30s %s", who, rb > 0 && (rb & 2) ? "must restart their game" :
                          N.peer_rtt[i] < 0 ? "did not answer in time" : "has an older build or rollback off");
        }
    }
    if (match_has_created() && every_peer_rb_cp_missing()) {
        fprintf(stderr, "[NETPLAY] rollback off for this match: a created fighter plays and a player's build "
                "does not roll back with them; lockstep\n");
        if (!first[0]) snprintf(first, sizeof(first), "a created fighter plays and a player's build is older");
    }
    {
        int older, lim = rb_path_limit(&older);
        if (rb_path_ms() > lim) {
            fprintf(stderr, "[NETPLAY] rollback off for this match: the ping between the players is too high (%d ms, "
                    "over %d%s); lockstep\n", rb_path_ms(), lim,
                    older ? ", a player's build is older" : N.rb_max_ping > 0 ? ", the relay's limit" : ", the default limit");
            if (!first[0]) snprintf(first, sizeof(first), "the ping is too high (%d ms)", rb_path_ms());
        }
    }
    if (meant && first[0]) {
        fprintf(stderr, "[NETPLAY] notice: this match runs without rollback: %s\n", first);
        toast(9000, "This match runs without rollback: %s.", first);
    }
}

void netplay_sync_point(void)
{
    if (!N.lockstep) return;
    if (N.lobby && N.match_live && !N.delay_fixed && N.watching) {
        /* Spectator mode: the delay the players agreed, from their P_RTT (byte 13, once their sync
         * point fixed it); players of older builds do not send it: then from their pings, as they
         * derive it. It never rolls back. */
        ULONGLONG t0 = GetTickCount64();
        int i, from = -1;
        for (;;) {
            for (i = 0; i < N.players && from < 0; i++) if (N.peer_delay[i] > 0) from = i;
            if (from >= 0 || GetTickCount64() - t0 > SPEC_DELAY_WAIT_MS || !N.lockstep) break;
            WaitForSingleObject(N.arrived, 20);
        }
        N.delay = from >= 0 ? N.peer_delay[from] : agreed_delay();
        N.rb_match = 0;
        N.delay_fixed = 1;
        fprintf(stderr, "[NETPLAY] input delay %d steps (pings %d/%d/%d/%d ms) (watching: %s)\n", N.delay,
                N.peer_rtt[0], N.peer_rtt[1], N.peer_rtt[2], N.peer_rtt[3],
                from >= 0 ? "the players' agreed delay" : "derived from the players' pings");
    } else if (N.lobby && N.match_live && !N.delay_fixed) {
        /* Every player's ping for this START, then the delay they all derive from them. */
        ULONGLONG t0 = GetTickCount64();
        int known, i;
        for (;;) {
            known = 1;
            for (i = 0; i < N.players; i++) if (N.peer_rtt[i] < 0) known = 0;
            if (known || GetTickCount64() - t0 > RTT_WAIT_MS || !N.lockstep) break;
            WaitForSingleObject(N.arrived, 20);
        }
        N.delay = agreed_delay();
        N.rb_match = every_player_rolls_back();     /* from the same flags as the delay's discount */
        N.delay_fixed = 1;
        g_rb_people_last = N.rb_match ? g_rb_people : 0;
        send_rtt();
        fprintf(stderr, "[NETPLAY] input delay %d steps (pings %d/%d/%d/%d ms%s)\n", N.delay,
                N.peer_rtt[0], N.peer_rtt[1], N.peer_rtt[2], N.peer_rtt[3], known ? "" : ", some missing");
        if (N.rb_match) {
            int r0 = match_rb_r0();
            fprintf(stderr, "[NETPLAY] rollback on for this match: every player has it on%s (path ping %d ms, limit %d, "
                    "%s)\n", every_player_must() ? " (the server makes it mandatory)" : "", path_ping_ms(),
                    rb_path_limit(NULL), r0 > 0 ? "hybrid delay" : "build-76 delay");
            fprintf(stderr, "[NETPLAY] rollback decided on the usual path: %d ms (usual pings %d/%d/%d/%d)\n", rb_path_ms(),
                    N.peer_usual[0], N.peer_usual[1], N.peer_usual[2], N.peer_usual[3]);
            if (r0 > 0) fprintf(stderr, "[NETPLAY] hybrid delay: R0 %d, path %d ms, delay %d steps\n", r0, path_ping_ms(), N.delay);
        } else {
            rb_off_reasons();
        }
    }
    EnterCriticalSection(&g_cs);
    memset(N.seeds, 0, sizeof(N.seeds));
    LeaveCriticalSection(&g_cs);
    fprintf(stderr, "[NETPLAY] sync point: setting up the room's match\n");
}

/* Build 95 (automatch, right after the sync point): the lineup every PC of the match plays. A position whose fighter
 * any player (or this PC) has no row for plays its template (a number) or Doc (netplay_lineup_rules.h); the masks came
 * in P_RTT, which the sync point waited for. Offline it changes nothing. */
void netplay_lineup_agree(AutoMatch *m)
{
    unsigned missing;
    int i, n, before[MAXP], now[MAXP], cpu_said = 0;
    if (!m || !N.lobby || !N.match_live) return;
    EnterCriticalSection(&g_cs);
    missing = N.lineup_mine;
    for (i = 0; i < N.players && i < MAXP; i++) missing |= N.peer_lineup[i];
    for (i = 0; i < MAXP; i++) before[i] = now[i] = m->fighter[fslot(i)];      /* by position */
    n = netlineup_agree(now, N.start_template, m->count < N.players ? m->count : N.players, missing, lineup_stock);
    for (i = 0; i < m->count && i < N.players && i < MAXP; i++) m->fighter[fslot(i)] = now[i];
    /* Build 115: the CPU fighters of a COMMUNITY room. Every player's P_RTT carries the print of its community draw (0: the
     * game's own fighters); that draw plays only when all said the same. Decided once for a START (its rematches keep
     * it). A spectator sends nothing and follows the players. */
    if (m->count > N.players && N.cpu_print && N.cpu_use < 0) {
        int agreed = fmode_cpu_agree(N.cpu_print, N.cpu_wanted, N.cpu_said, N.cpu_heard, N.players < MAXP ? N.players : MAXP,
                                     N.watching ? -1 : N.pos);
        N.cpu_use = agreed != 0;
        if (N.cpu_use || N.cpu_wanted) cpu_said = agreed > 0 ? 1 : agreed < 0 ? 2 : 3;
    }
    for (i = N.players; N.cpu_use >= 0 && i < m->count && i < MAXP; i++) {
        m->fighter[i] = N.cpu_use ? N.cpu_com[i] : N.cpu_stock[i];
        if (i < N.report_m.count) N.report_m.fighter[i] = m->fighter[i];
    }
    LeaveCriticalSection(&g_cs);
    if (cpu_said)
        fprintf(stderr, "[NETPLAY] CPU fighters: %s\n", cpu_said == 1 ? "community fighters, the same on every PC"
                : cpu_said == 2 ? "community fighters, but the players' community content differs from this PC's"
                                : "the game's own (the players' games do not agree on a community draw)");
    for (i = 0; n && i < m->count && i < N.players && i < MAXP; i++)
        if (before[i] != now[i]) {
            fprintf(stderr, "[BANKS] lineup: position %d plays %d instead of %d (a player has no row for it)\n", i + 1,
                    now[i], before[i]);
            m->skin[fslot(i)] = 0;
        }
}

void xbox_NoteAnchorEvent(const char *text);     /* kernel.h: an event a pad script can wait for */

/* Back in the menus with rollback still on: the per-update check that turns it off (every step final after the
 * decision) never passed, e.g. the other PC went to its results or the room before this one had its last entries.
 * Write tracking and the held frees stayed on through the menus, and the next venue loaded "in a fight" (ranked
 * launch night: No after game 1, Game.Quit(), and the set's next game never came). Off here, on the game thread.
 * Before a deferred START too: a hill's next fight, agreed while the results still showed, is set up at once,
 * and its load would run with the last fight's rollback on. */
static void rollback_off_in_menus(void)
{
    if (!N.rb_on) return;
    fprintf(stderr, "[ROLLBACK] off: back in the menus with rollback still on (step %u, final %u)\n", N.step, N.final_step);
    N.rb_on = N.predicting = N.resim = 0;
    rollback_reset();
}

void netplay_on_main_menu(void)
{
    if (g_hill_left_deferred) {     /* build 73: left the room with a next fight set while a watched one was left */
        g_hill_left_deferred = 0;
        if (N.match_live) end_hub_match("You left the room.");
    }
    if (N.lobby && N.hill_room_req && N.start_deferred && N.watching && InterlockedExchange(&N.start_deferred, 0)) {
        /* build 73: START on the results asked for the room screen; the next fight's WATCH that came meanwhile
         * is not run (the room screen shows the names, and LEAVE ROOM) */
        fprintf(stderr, "[NETPLAY] hill: the watched fight is not set up: this PC asked for the room screen\n");
        N.hill_skip_seed = N.start_seed;
        end_hub_match("Back in the room.");
    }
    if (N.lobby && N.hill_room_req && N.koth_results) {
        const char *t = getenv("RECOMP_TEST_HILL_ROOM"), *pick = t ? strchr(t, ':') : NULL;
        fprintf(stderr, "[NETPLAY] hill: on the room screen (asked for on the results)\n");
        if (pick && atoi(pick + 1) > 0) {   /* tests: "K:F" picks fighter F there, as CHOOSE FIGHTER does */
            int ready = 0;
            EnterCriticalSection(&g_cs);
            room_my_fighter(&ready);
            LeaveCriticalSection(&g_cs);
            fprintf(stderr, "[NETPLAY] tests: fighter %d picked on the room screen (RECOMP_TEST_HILL_ROOM)\n", atoi(pick + 1));
            g_test_hill_pick = atoi(pick + 1);  /* the test's later READYs keep it, as a player's A does */
            netplay_lobby_ready(ready, atoi(pick + 1));
        }
    }
    if (N.lobby && !N.hill_room_req && N.koth_results && !N.start_deferred && READYUP_HERE()) {
        /* build 76: back on the room screen from this PC's own results (pressed through, or left by themselves) */
        static int backs;
        const char *t = getenv("RECOMP_TEST_HILL_PICK"), *pick = t ? strchr(t, ':') : NULL;
        backs++;
        fprintf(stderr, "[NETPLAY] hill: on the room screen after this PC's fight (%d); the next fight waits for READY here\n", backs);
        if (pick && atoi(t) == backs && atoi(pick + 1) > 0) {   /* tests: "K:F" picks fighter F after fight K */
            int ready = 0;
            EnterCriticalSection(&g_cs);
            room_my_fighter(&ready);
            LeaveCriticalSection(&g_cs);
            fprintf(stderr, "[NETPLAY] tests: fighter %d picked on the room screen (RECOMP_TEST_HILL_PICK)\n", atoi(pick + 1));
            g_test_hill_pick = atoi(pick + 1);  /* the test's later READYs keep it, as a player's A does */
            netplay_lobby_ready(ready, atoi(pick + 1));
        }
    }
    if (N.lobby && InterlockedExchange(&N.start_deferred, 0)) {
        /* King of the Hill: back from the last fight's results; the next one, agreed meanwhile. Build 70:
         * or back from a watched fight that was left for this one (its own, or the next one watched) */
        int was_results = N.koth_results, was_watching = N.hill_leave;
        rollback_off_in_menus();
        N.koth_results = N.koth_quit = 0;
        N.hill_summary = N.hill_menu = 0;
        N.spec_results = 0;
        N.spec_menu = 0;
        N.spec_leave = N.spec_rematch = N.spec_quit = 0;
        N.hill_leave = N.hill_called = 0;
        N.hill_quit_at = 0;
        log_contiguous("at the match end");
        fprintf(stderr, "[NETPLAY] back from the last %s: setting up the next King of the Hill fight%s\n",
                was_watching && !was_results ? "watched fight" : "fight's results", N.watching ? " (watched)" : "");
        if (was_results || !was_watching)
            xbox_NoteAnchorEvent("netplay.hill-back");     /* tests: a pad script's end of one fight's presses */
        N.start_tick = GetTickCount64();    /* the load starts now */
        become_connected();
        automatch_request(&N.deferred_m);
        return;
    }
    N.spec_results = 0;         /* spectator mode: the results are behind it */
    N.spec_menu = 0;
    N.spec_leave = N.spec_rematch = N.spec_quit = 0;
    N.hill_quit_at = 0;
    if (N.lobby && N.match_live && N.match_seen && N.watching) {
        end_hub_match("Back in the room; watching the next match when it starts.");
        spec_rearm();
        N.koth_results = N.koth_quit = 0;
        return;
    }
    if (N.lobby && N.match_live && N.match_seen) {
        report_missed_result();     /* a decision the phase word never showed (a ring out) */
        koth_check_result(1);   /* King of the Hill: the fight's RESULT, a draw if none was recorded */
        end_hub_match("Match over; back in the room.");
    }
    rollback_off_in_menus();
    if (N.koth_results) {       /* also after the next fight was called off meanwhile */
        fprintf(stderr, "[NETPLAY] back from the last fight's results: on the hill\n");
        xbox_NoteAnchorEvent("netplay.hill-back");     /* tests: a pad script's end of one fight's presses */
    }
    N.koth_results = 0;
    N.koth_quit = 0;
    N.hill_summary = N.hill_menu = 0;
    N.set_menu = 0;
    N.set_leave = 0;
}

/* At the sync point, before the match is set up: the room's START came, but a player has left
 * since (the room says so, and the lockstep is off). Then no match is set up at all: the match
 * is over for this PC and it stays in the menu, instead of starting a fight the other side will
 * never join and dropping back to the main menu without a word. */
int netplay_match_abandoned(void)
{
    if (!N.lobby || !N.match_live || N.match_seen || N.lockstep) return 0;
    if (N.hill_leave && InterlockedExchange(&N.start_deferred, 0)) {
        /* a watcher (a slow PC) whose last fight was still being set up here when the next START came: there is
         * no fight to leave and no way back to the menus to wait for; the next one is set up at once */
        N.hill_leave = N.hill_called = 0;
        N.spec_results = 0;
        N.spec_menu = 0;
        N.spec_leave = N.spec_rematch = N.spec_quit = 0;
        N.hill_quit_at = 0;
        fprintf(stderr, "[NETPLAY] the last watched fight was not set up yet: the next one instead%s\n", N.watching ? " (watched)" : "");
        N.start_tick = GetTickCount64();
        become_connected();
        automatch_request(&N.deferred_m);
        return 1;
    }
    end_hub_match("The other player left before the fight started.");
    toast(6000, "The other player left before the fight started.");
    fprintf(stderr, "[NETPLAY] a player left before the match was set up; it is not started\n");
    return 1;
}

/* Tests (RECOMP_TEST_KOTH_SCRIPT): the actions of `script` due now. Each is "fighter:N@k",
 * "yield@k" or "leave@k" (while watching the k-th fight this copy is not in), or the same with
 * "@cK" (when called for the K-th time, before readying). Returns 1 when one acted. */
static int koth_script_run(const char *script, int called, int n, int *fighter)
{
    const char *p = script;
    int acted = 0;
    while (p && *p) {
        const char *at = strchr(p, '@'), *next = strchr(p, ',');
        if (at && (!next || at < next) && (at[1] == 'c') == (called != 0) && atoi(at + 1 + (called != 0)) == n) {
            const char *when = called ? "called" : "watching";
            if (!strncmp(p, "fighter:", 8)) {
                *fighter = atoi(p + 8);
                fprintf(stderr, "[NETPLAY] tests: %s (%d); fighter %d from the next fight\n", when, n, *fighter);
                netplay_lobby_ready(0, *fighter);
            } else if (!strncmp(p, "yield", 5)) {
                fprintf(stderr, "[NETPLAY] tests: %s (%d); giving up the spot\n", when, n);
                netplay_lobby_yield();
            } else if (!strncmp(p, "leave", 5)) {
                fprintf(stderr, "[NETPLAY] tests: %s (%d); leaving the hill\n", when, n);
                netplay_lobby_leave();
            }
            acted = 1;
        }
        p = next ? next + 1 : NULL;
    }
    return acted;
}

/* Unattended sessions for tests: RECOMP_NETPLAY=host or join, RECOMP_NETPLAY_SERVER, and
 * RECOMP_NETPLAY_CODE_FILE, where the host writes its room code once it has one and the
 * guest waits for it (up to a minute). RECOMP_NETPLAY=quick enters the hub, quick-matches
 * (RECOMP_NETPLAY_QUICK="mode,players", default "0,2") and readies with RECOMP_NETPLAY_FIGHTER
 * (default 55), voting for the first venue (King of the Hill, RECOMP_NETPLAY_QUICK="65,3": ready when
 * called, RECOMP_NETPLAY_READY_DELAY_MS later; RECOMP_NETPLAY_NAME names the player); =ranked does the same through the ranked queue
 * (the copy must be signed in; RECOMP_ACCOUNT_SERVER for test accounts); =lobby only
 * enters the hub. */
/* RECOMP_TEST_DRAFT=auto (tests): in a Draft set's pick and ban, make a legal choice on each of this
 * player's turns, a moment after the turn starts (the pages show it), as a player would. */
static void test_draft_tick(int you)
{
    static int seen_step = -1, seen_turn = -1, seen_game = -1, seen_bans = -1, seen_struck = -1;
    static ULONGLONG since;
    static unsigned acts;
    const char *on = getenv("RECOMP_TEST_DRAFT");
    const OnlineFighter *all;
    int ids[160], n, i, action, id;
    NetDraft d;
    if (!on || strcmp(on, "auto") || !netplay_lobby_draft(&d) || !netdraft_my_turn(&d, you)) return;
    if (d.step != seen_step || d.turn != seen_turn || d.game != seen_game || d.ban_count != seen_bans ||
        d.struck_count != seen_struck) {
        seen_step = d.step; seen_turn = d.turn; seen_game = d.game; seen_bans = d.ban_count; seen_struck = d.struck_count;
        since = GetTickCount64();
        return;
    }
    if (GetTickCount64() - since < 1500) return;
    n = online_fighters(&all);
    for (i = 0; i < n && i < 160; i++) ids[i] = all[i].id;
    if (!netdraft_auto(&d, you, ids, i, (unsigned)GetTickCount64() * 2654435761u + (unsigned)you + ++acts, &action, &id))
        return;
    fprintf(stderr, "[NETPLAY] tests: draft step %d: %s %d\n", d.step,
            action == NETDRAFT_ACT_BAN ? "ban" : action == NETDRAFT_ACT_STRIKE ? "strike" :
            action == NETDRAFT_ACT_VENUE ? "venue" : "pick", id);
    netplay_lobby_draft_act(d.step, action, id);
    since = GetTickCount64();       /* a lost one goes again after the same wait */
}

/* The tests' vote: the first candidate, or RANDOM (RECOMP_NETPLAY_TEST_VOTE=random) where the relay
 * offers it and the vote has more than one venue. */
static int test_vote(const NetRoom *r, int want_random)
{
    if (want_random && N.relay_caps > 0 && (N.relay_caps & CAPS_RANDOM_VENUE) && r->candidate_count > 1)
        return NETPLAY_VOTE_RANDOM;
    return 0;
}

/* build 108: FACTION WAR's search for tests (online_screen.cpp, faction_ui.inc) */
void faction_test_search(int size);
void faction_test_tick(void);
int faction_test_seated(void);
int faction_test_crew_random(void);    /* build 112: RANDOM within the crew in a crew-only faction room, else -1 */
int online_test_menu_seen(void);       /* build 112: the main menu has been up once (online_screen.cpp) */
/* build 110: CREATE A ROOM's settings for tests (online_screen.cpp) */
void online_test_room_settings(NetRoomSettings *out, int mode, int max, int is_public);

/* Team Tower Online tests (RECOMP_NETPLAY=tower): into the room, and the room's own steps. */
static char g_test_tower_code[8];
static void test_tower_enter(const char *who, const char *file)
{
    const char *role = getenv("RECOMP_TEST_TOWER_ROLE");
    int host = role && !strcmp(role, "host"), i;
    NetRoom tr;
    if (!host && getenv("RECOMP_TEST_TOWER_JOIN_DELAY_S")) {   /* the host's waiting page (and the list) shows a while */
        int d = atoi(getenv("RECOMP_TEST_TOWER_JOIN_DELAY_S"));
        fprintf(stderr, "[NETPLAY] tests: joining the Team Tower room in %d s""\n", d);
        for (i = 0; i < d * 10 && !N.stop; i++) Sleep(100);
    }
    for (i = 0; i < 40 && !N.stop; i++) {
        netplay_lobby_room(&tr);
        if (tr.in_room) break;
        if (host) {
            NetRoomSettings ts;
            memset(&ts, 0, sizeof(ts));
            snprintf(ts.name, sizeof(ts.name), "Team Tower");
            ts.mode = NETPLAY_MODE_TOWER;
            ts.max = 2;
            ts.pool_count = 1;
            ts.pool[0] = 1;
            ts.is_public = getenv("RECOMP_TEST_TOWER_PUBLIC") && *getenv("RECOMP_TEST_TOWER_PUBLIC") == '1';
            ts.rounds = getenv("RECOMP_TEST_TOWER_RESUME") && *getenv("RECOMP_TEST_TOWER_RESUME") == '1';
            fprintf(stderr, "[NETPLAY] tests: opening a %s Team Tower Online room (%s)" "\n", ts.is_public ? "public" : "private",
                    ts.rounds ? "resume" : "new climb");
            netplay_lobby_create(&ts);
        } else if (role && !strcmp(role, "list")) {
            /* the room list, as FIND A ROOM: the first open Team Tower room, joined without its code */
            NetRoomInfo list[32];
            int n, k;
            netplay_lobby_list(0xFF);
            Sleep(1500);
            n = netplay_lobby_rooms(list, 32, NULL);
            for (k = 0; k < n; k++)
                fprintf(stderr, "[NETPLAY] tests: listed room %s \"%s\" mode %d %d/%d phase %d" "\n", list[k].code, list[k].name,
                        list[k].mode, list[k].players, list[k].max, list[k].phase);
            for (k = 0; k < n; k++)
                if (NETPLAY_IS_TOWER(list[k].mode) && list[k].players < list[k].max && list[k].phase == 0) {
                    fprintf(stderr, "[NETPLAY] tests: joining the listed Team Tower room %s \"%s\"" "\n", list[k].code, list[k].name);
                    netplay_lobby_join(list[k].code);
                    break;
                }
        } else {
            char code[16] = "";
            FILE *f = file && *file ? fopen(file, "r") : NULL;
            if (f) { if (!fgets(code, sizeof(code), f)) code[0] = 0; fclose(f); }
            code[6] = 0;
            if (strlen(code) == 6) {     /* (the tests remove an earlier session's file first) */
                fprintf(stderr, "[NETPLAY] tests: joining the Team Tower Online room %s by its code" "\n", code);
                netservers_code_begin(1, code, who);
                netplay_lobby_join(code);
            }
        }
        Sleep(3000);
    }
    netplay_lobby_room(&tr);
    if (tr.in_room) snprintf(g_test_tower_code, sizeof(g_test_tower_code), "%s", tr.code);
    if (host && tr.in_room && file && *file) {
        FILE *f = fopen(file, "w");
        if (f) { fputs(tr.code, f); fclose(f); }
    }
    fprintf(stderr, "[NETPLAY] tests: Team Tower Online room: %s" "\n", tr.in_room ? tr.code : "none");
}

/* The room's test steps; 1 when this pass is taken (no READY now). RECOMP_TEST_TOWER_LEAVE="<floor>[,<s>]": once
 * the summary after that floor shows, leave the room (as SAVE & QUIT); with s, join it again s seconds later.
 * RECOMP_TEST_TOWER_NEW=1: after the end, the host starts a new climb (once). */
static int test_tower_tick(const NetRoom *r, const char *who, const char *file)
{
    static int left_after = -2, rejoin_s = -1, left, rejoined, newed, over_told;
    static ULONGLONG left_at;
    TowerNetView t;
    (void)file;
    if (left_after == -2) {
        const char *lv = getenv("RECOMP_TEST_TOWER_LEAVE");
        left_after = lv && *lv ? atoi(lv) : -1;
        rejoin_s = lv && strchr(lv, ',') ? atoi(strchr(lv, ',') + 1) : -1;
    }
    if (left && r->in_room && strcmp(r->code, g_test_tower_code) && rejoin_s >= 0 && !rejoined) {
        /* the hub took a scripted press meanwhile (QUICK MATCH): out of that room, back to the climb's */
        fprintf(stderr, "[NETPLAY] tests: in room %s instead of the climb's: leaving it""\n", r->code);
        netplay_lobby_leave();
        return 1;
    }
    if (left && !r->in_room) {
        if (rejoin_s >= 0 && !rejoined && GetTickCount64() - left_at >= (ULONGLONG)rejoin_s * 1000u && g_test_tower_code[0]) {
            fprintf(stderr, "[NETPLAY] tests: back into the Team Tower Online room %s" "\n", g_test_tower_code);
            netservers_code_begin(1, g_test_tower_code, who);
            netplay_lobby_join(g_test_tower_code);
            rejoined = 1;
        }
        return 1;
    }
    if (!r->in_room || !NETPLAY_IS_TOWER(r->settings.mode) || N.match_live || !towers_online_view_net(&t)) return 0;
    {   /* RECOMP_TEST_TOWER_LEAVE2=<floor>: after that floor's summary, leave for good (after a first leave and return) */
        static int for_good = -2;
        if (for_good == -2) for_good = getenv("RECOMP_TEST_TOWER_LEAVE2") ? atoi(getenv("RECOMP_TEST_TOWER_LEAVE2")) : -1;
        if (for_good > 0 && left && rejoined && t.state == TOWERNET_SUMMARY && t.last_floor == for_good &&
            t.last_how == TOWERNET_HOW_WIN) {
            fprintf(stderr, "[NETPLAY] tests: leaving the Team Tower Online room for good after floor %d" "\n", for_good);
            netplay_lobby_leave();
            rejoin_s = -1;
            for_good = -1;
            return 1;
        }
    }
    if (left_after > 0 && !left && (t.state == TOWERNET_SUMMARY || t.state == TOWERNET_WAITING) && t.last_floor == left_after &&
        t.last_how == TOWERNET_HOW_WIN) {
        fprintf(stderr, "[NETPLAY] tests: leaving the Team Tower Online room after floor %d%s" "\n", left_after,
                rejoin_s >= 0 ? " (back soon)" : "");
        netplay_lobby_leave();
        left = 1;
        left_at = GetTickCount64();
        return 1;
    }
    if (t.state == TOWERNET_OVER) {
        if (over_told != t.floor + 1000 * t.beaten + 1) {
            over_told = t.floor + 1000 * t.beaten + 1;
            fprintf(stderr, "[NETPLAY] tests: Team Tower Online climb over: %s, %d floors beaten (%s)" "\n", t.end, t.beaten, t.why);
        }
        if (getenv("RECOMP_TEST_TOWER_NEW") && r->you == r->host && newed < 1) {
            static ULONGLONG at;
            if (!at) at = GetTickCount64();
            if (GetTickCount64() - at > 4000) { netplay_lobby_tower_choice(TOWERNET_CHOICE_NEW); newed++; at = 0; }
        }
        return 1;
    }
    {   /* RECOMP_TEST_TOWER_VOTE_DELAY_S=<s>: the continue vote that much after the summary shows (its pictures) */
        static int delay = -2, key = -1;
        static ULONGLONG since;
        if (delay == -2) delay = getenv("RECOMP_TEST_TOWER_VOTE_DELAY_S") ? atoi(getenv("RECOMP_TEST_TOWER_VOTE_DELAY_S")) : 0;
        if (delay > 0 && t.state == TOWERNET_SUMMARY) {
            int k = t.last_floor * 16 + t.last_how;
            if (k != key) { key = k; since = GetTickCount64(); }
            if (GetTickCount64() - since < (ULONGLONG)delay * 1000u) return 1;
        }
    }
    return t.state == TOWERNET_STARTING || t.state == TOWERNET_PLAYING;
}

static DWORD WINAPI autostart_thread(LPVOID unused)
{
    const char *mode = getenv("RECOMP_NETPLAY"), *server = getenv("RECOMP_NETPLAY_SERVER");
    const char *file = getenv("RECOMP_NETPLAY_CODE_FILE");
    static char chosen[128];
    int i;
    (void)unused;
    /* RECOMP_NETPLAY_SERVER=auto|eu|na|sg|sa|all: the server choice as a player makes it (build 30), with
     * RECOMP_NETPLAY_SERVER_EU/_NA/_SG/_SA for the relays' addresses; anything else is the address */
    if (netservers_choice() != NETCHOICE_CUSTOM) {
        server = netservers_address_wait(chosen, sizeof(chosen), 4000);
        fprintf(stderr, "[NETPLAY] tests: server %s\n", server);
    }
    if (!strcmp(mode, "lobby")) {
        netplay_lobby(server, "Test player");
        return 0;
    }
    if (!strcmp(mode, "spectate")) {
        /* RECOMP_NETPLAY=spectate (tests, spectator mode): enter the hub and watch the first listed room
         * that is not a King of the Hill (RECOMP_NETPLAY_SPECTATE=<code>: that room), from the room list
         * as a player does with WATCH; again whenever this PC is in no room (its room closed). */
        const char *name = getenv("RECOMP_NETPLAY_NAME"), *want = getenv("RECOMP_NETPLAY_SPECTATE");
        ULONGLONG asked = 0, tried = 0;
        netplay_lobby(server, name && *name ? name : "Test spectator");
        for (i = 0; i < 600 && N.state == NETPLAY_CONNECTING; i++) Sleep(100);
        for (i = 0; i < 50 && N.relay_caps < 0; i++) Sleep(100);
        if (!(N.relay_caps > 0 && (N.relay_caps & CAPS_SPECTATE))) {
            fprintf(stderr, "[NETPLAY] tests: the relay does not take spectators (caps %d)\n", N.relay_caps);
            return 0;
        }
        if (getenv("RECOMP_TEST_WATCH_ANY")) {
            /* RECOMP_TEST_WATCH_ANY=1 (build 96): watch, in one go, the first room with players that the room list
             * shows on ANOTHER relay, as WATCH (RB) in FIND A ROOM does: netservers_spectate_on moves the hub there
             * and the SPECTATE goes out once it is in that relay's lobby (netservers_tick 4); logged either way */
            ULONGLONG until = GetTickCount64() + 60000;
            int started = 0, k, n, got = 0;
            while (!N.stop && GetTickCount64() < until && !started) {
                NetServerRoom list[32];
                int here = netservers_connected();
                netservers_fetch_rooms();
                n = netservers_rooms(list, 32, NULL);
                for (k = 0; k < n && !started; k++)
                    if (list[k].server >= 0 && list[k].server != here && list[k].room.players > 0 &&
                        !NETPLAY_IS_HILL(list[k].room.mode)) {
                        fprintf(stderr, "[NETPLAY] tests: watch-any: room %s on %s (phase %d), the hub on %s\n",
                                list[k].room.code, netservers_short(list[k].server), list[k].room.phase,
                                netservers_short(here));
                        netservers_spectate_on(list[k].server, list[k].room.code, name && *name ? name : "Test spectator");
                        started = 1;
                    }
                Sleep(250);
            }
            if (!started) fprintf(stderr, "[NETPLAY] tests: watch-any: no room on another relay within 60 s\n");
            while (started && !N.stop && (got = netservers_tick(NULL)) == 0 && netservers_moving()) Sleep(50);
            if (started) fprintf(stderr, "[NETPLAY] tests: watch-any: tick %d, the hub on %s\n", got, netservers_short(netservers_connected()));
            while (!N.stop && N.state != NETPLAY_FAILED && N.state != NETPLAY_OFF) Sleep(200);
            return 0;
        }
        while (!N.stop && N.state != NETPLAY_FAILED && N.state != NETPLAY_OFF) {
            NetRoom r;
            ULONGLONG now = GetTickCount64();
            netplay_lobby_room(&r);
            if (!r.in_room && now - tried >= 1000) {
                const char *code = NULL;
                NetRoomInfo list[32];
                int n, k;
                if (now - asked >= 1000) { netplay_lobby_list(0xFF); asked = now; }
                n = netplay_lobby_rooms(list, 32, NULL);
                if (want && *want) code = want;
                for (k = 0; k < n && !code; k++)
                    if (!NETPLAY_IS_HILL(list[k].mode) && list[k].players > 0) code = list[k].code;
                if (code) {
                    fprintf(stderr, "[NETPLAY] tests: watching room %.6s\n", code);
                    netplay_lobby_spectate(code);
                    tried = now;
                }
            }
            Sleep(100);
        }
        return 0;
    }
    if (!strcmp(mode, "quick") || !strcmp(mode, "ranked") || !strcmp(mode, "crew") || !strcmp(mode, "tset") ||
        !strcmp(mode, "faction") || !strcmp(mode, "tower")) {
        const char *f = getenv("RECOMP_NETPLAY_FIGHTER"), *name = getenv("RECOMP_NETPLAY_NAME");
        const char *delay = getenv("RECOMP_NETPLAY_READY_DELAY_MS");
        /* RECOMP_TEST_READY_PLAYERS=<n> (tests of three or four copies): ready (or, on the hill, answer
         * a call) only while the room holds n players. The relay starts a room's vote once two are
         * present and every one of them is ready, so the first two copies of a three-copy test started
         * their match before the third joined, and the third opened a room of its own. */
        const char *rp = getenv("RECOMP_TEST_READY_PLAYERS");
        int fighter = f && *f ? atoi(f) : 55, readied = 0, ready_delay = delay ? atoi(delay) : 0;
        /* RECOMP_NETPLAY_TEST_VOTE=random (tests, build 67): vote RANDOM where the relay offers it */
        const char *tv = getenv("RECOMP_NETPLAY_TEST_VOTE");
        int vote_random = tv && !_stricmp(tv, "random");
        int ready_players = rp && *rp ? atoi(rp) : 0, told_wait = 0;
        /* build 112: a faction room's tests rest RECOMP_NETPLAY_READY_DELAY_MS after each fight too (its select is shown) */
        int faction_played = 0;
        ULONGLONG faction_back = 0;
        /* RECOMP_TEST_READY_SPECTATORS=<n> (spectator tests): ready only while n spectators watch the room */
        const char *rs = getenv("RECOMP_TEST_READY_SPECTATORS");
        int ready_spectators = rs && *rs ? atoi(rs) : 0, told_spec = 0;
        unsigned voted_in = 0;
        ULONGLONG called_at = 0;
        /* tests (build 76): RECOMP_TEST_HILL_IDLE=<k>: from this copy's k-th call on it never readies (an idle
         * player on the room screen: the relay must skip it after the ready time) */
        const char *idle_env = getenv("RECOMP_TEST_HILL_IDLE");
        int idle_from = idle_env && *idle_env ? atoi(idle_env) : 0, call_no = 0, idle_told = 0;
        netplay_lobby(server, name && *name ? name : "Test player");
        for (i = 0; i < 600 && N.state == NETPLAY_CONNECTING; i++) Sleep(100);
        {   /* RECOMP_TEST_SERVER_SWITCH="<ms>,<eu|na|sg|sa|auto>": after that long in the lobby, switch the
             * server the way the hub's server picker does (netservers_reconnect), then quick-match there */
            const char *sw = getenv("RECOMP_TEST_SERVER_SWITCH");
            if (sw && *sw && strchr(sw, ',')) {
                const char *to = strchr(sw, ',') + 1;
                Sleep((DWORD)atoi(sw));
                fprintf(stderr, "[NETPLAY] tests: switching the server to %s\n", to);
                if (!_stricmp(to, "auto")) netservers_set_choice(NETCHOICE_AUTO);
                else netservers_use(netservers_choice_relay(netservers_parse_choice(to)) >= 0 ?
                                    netservers_choice_relay(netservers_parse_choice(to)) : NETSERVER_EU);
                netservers_reconnect(name && *name ? name : "Test player");
                for (i = 0; i < 600 && N.state != NETPLAY_LOBBY && N.state != NETPLAY_FAILED; i++) Sleep(100);
                fprintf(stderr, "[NETPLAY] tests: now on %s\n", N.server_text);
            }
        }
        /* RECOMP_NETPLAY_QUICK="mode,players", default "0,2" (One on One) */
        const char *q = getenv("RECOMP_NETPLAY_QUICK"), *listed = getenv("RECOMP_TEST_JOIN_LISTED");
        const char *join_ring = getenv("RECOMP_TEST_JOIN_RING");
        char ring_readied[7] = "";      /* F0 tests: the ring room this copy stepped into the line of */
        if (join_ring && !*join_ring) join_ring = NULL;
        const char *who = name && *name ? name : "Test player";
        int qmode = 0, qmax = 2, moves = 0;
        char alone_in[7] = "";
        ULONGLONG alone_since = 0, search_since = 0;
        unsigned scope_seen = 0;
        if (q && *q) sscanf(q, "%d,%d", &qmode, &qmax);
        if (f && !_stricmp(f, "random")) {     /* RECOMP_NETPLAY_FIGHTER=random: the hub's RANDOM pick */
            fighter = online_random_fighter();
            fprintf(stderr, "[NETPLAY] tests: RANDOM fighter: %d (%s)\n", fighter, online_fighter_name(fighter));
        }
        /* the relay lets only a client that announced King of the Hill into such a room; build 91: every mode waits
         * for the CAPS answer, since a QUICK sent before it carries no pings (its room is then listed without them
         * and the other games fall back to the age rule instead of the ping sum) */
        for (i = 0; i < 50 && N.relay_caps < 0; i++) Sleep(100);
        /* a created fighter (fighter 99): only once the relay keeps this player's record */
        for (i = 0; i < 100 && fighter == NETPLAY_CREATED_FIGHTER && !netplay_created_available(); i++) Sleep(100);
        if (fighter == NETPLAY_CREATED_FIGHTER)
            fprintf(stderr, "[NETPLAY] tests: the created fighter is %savailable\n", netplay_created_available() ? "" : "NOT ");
        /* RECOMP_TEST_CP_REPICK=<index>: once the relay keeps the first pick, pick another created
         * fighter as the fighter select does, and wait until the relay keeps that one */
        {
            const char *repick = getenv("RECOMP_TEST_CP_REPICK");
            if (repick && *repick && fighter == NETPLAY_CREATED_FIGHTER && netplay_created_available()) {
                uint32_t want = 0, kept = 0;
                int picked = netplay_created_pick(atoi(repick));
                EnterCriticalSection(&g_cs);
                want = cp_record_crc(N.cp_mine);
                LeaveCriticalSection(&g_cs);
                for (i = 0; i < 100 && picked; i++) {
                    EnterCriticalSection(&g_cs);
                    kept = N.cp_acked;
                    LeaveCriticalSection(&g_cs);
                    if (kept == want) break;
                    Sleep(100);
                }
                fprintf(stderr, "[NETPLAY] tests: picked created fighter %s: record %08X, the relay keeps %08X\n",
                        repick, want, kept);
            }
        }
        const char *cr = getenv("RECOMP_TEST_CREATE_ROOM");
        if (cr && *cr) {
            /* RECOMP_TEST_CREATE_ROOM=private|listed (tests, build 110): CREATE A ROOM's OPEN THE ROOM, with the settings
             * that page starts on (RECOMP_ROOM_VENUES, RECOMP_ROOM_VENUES_ON=1: the remembered venue list) */
            NetRoomSettings rs;
            NetRoom made;
            /* RECOMP_TEST_ROOM_SERVER=auto|<relay id> (build 111): the SERVER row's choice, through netservers_create_on
             * as OPEN THE ROOM does (Automatic: a fresh ping round, then the lowest ping; the hub moves when needed) */
            const char *rsv = getenv("RECOMP_TEST_ROOM_SERVER");
            online_test_room_settings(&rs, qmode, qmax, strcmp(cr, "private") != 0);
            if (NETPLAY_IS_8WAY(qmode)) {
                /* RECOMP_TEST_8WAY=<fighters>,<fill 0|1>,<CPU seat mask> (tests): an 8-way room's own settings */
                const char *ew = getenv("RECOMP_TEST_8WAY");
                rs.fighters = NETPLAY_8WAY_MAX;
                rs.fill = 1;
                rs.cpu_seats = 0;
                if (ew) sscanf(ew, "%d,%d,%i", &rs.fighters, &rs.fill, &rs.cpu_seats);
            }
            if (rsv && *rsv) netservers_create_on(netservers_room_parse(rsv), &rs, who);
            else netplay_lobby_create(&rs);
            moves = 6;                  /* no quick search: it waits here */
            for (i = 0, made.in_room = 0; i < (rsv && *rsv ? 300 : 100) && !N.stop; i++) {
                if (rsv && *rsv) netservers_tick(NULL);
                netplay_lobby_room(&made);
                if (made.in_room) break;
                Sleep(100);
            }
            fprintf(stderr, "[NETPLAY] tests: room %s created (%s, %d venues) on %s\n", made.in_room ? made.code : "NONE", cr,
                    made.in_room ? made.settings.pool_count : 0, netservers_short(netservers_connected()));
        } else if (getenv("RECOMP_TEST_JOIN_CODE") && *getenv("RECOMP_TEST_JOIN_CODE")) {
            /* RECOMP_TEST_JOIN_CODE=<code> (tests, ticket #200): JOIN BY CODE as the hub's page does it; a relay that does
             * not know the room is followed by the others (netservers_code_begin / netservers_tick) */
            const char *jc = getenv("RECOMP_TEST_JOIN_CODE");
            fprintf(stderr, "[NETPLAY] tests: joining room %s by its code on %s\n", jc, netservers_short(netservers_connected()));
            netservers_code_begin(1, jc, who);
            netplay_lobby_join(jc);
        } else if (listed && *listed) {
            /* RECOMP_TEST_JOIN_LISTED=<s>: no quick match; join the first open room the room list shows
             * (with RECOMP_NETPLAY_SERVER=all the other relays' rooms too, moving there to join), as a
             * player does from FIND A ROOM. Every change of the list is logged; nothing is joined when
             * no room shows within <s> seconds. */
            NetServerRoom list[32];
            ULONGLONG until = GetTickCount64() + (ULONGLONG)atoi(listed) * 1000, asked = 0;
            int shown = -1, joined = 0;
            while (!N.stop && GetTickCount64() < until && !joined) {
                int n, k;
                if (GetTickCount64() - asked >= 3000) { netplay_lobby_list(0xFF); asked = GetTickCount64(); }
                netservers_fetch_rooms();
                n = netservers_rooms(list, 32, NULL);
                if (n != shown) {
                    shown = n;
                    fprintf(stderr, "[NETPLAY] tests: the room list shows %d room%s", n, n == 1 ? "" : "s");
                    for (k = 0; k < n && k < 6; k++)
                        fprintf(stderr, "%s %s on %s (mode %d, %d/%d, %d ms)", k ? "," : ":", list[k].room.code,
                                netservers_short(list[k].server),
                                list[k].room.mode, list[k].room.players, list[k].room.max, list[k].ping_ms);
                    fprintf(stderr, "\n");
                }
                for (k = 0; k < n; k++) {
                    const NetRoomInfo *x = &list[k].room;
                    if (x->phase != 0 || x->players >= x->max || NETPLAY_IS_HILL(x->mode)) continue;
                    fprintf(stderr, "[NETPLAY] tests: joining the listed room %s on %s\n", x->code,
                            netservers_short(list[k].server));
                    if (list[k].server == netservers_connected()) netplay_lobby_join(x->code);
                    else netservers_join_on(list[k].server, x->code, x->mode, who);
                    joined = 1;
                    break;
                }
                Sleep(250);
            }
            if (!joined) fprintf(stderr, "[NETPLAY] tests: no open room listed within %s s; joining nothing\n", listed);
        } else if (join_ring) {
            /* RECOMP_TEST_JOIN_RING=<s> (tests, F0): no quick match; JOIN the first ring the relays' RINGS list (the
             * lowest ping first) as the Fight Complex's JOIN does; in the room (a ring's new member is away) READY 1
             * below puts it in the line. Nothing is joined when no ring shows within <s> seconds. */
            NetRing rings[16];
            ULONGLONG until = GetTickCount64() + (ULONGLONG)atoi(join_ring) * 1000;
            int joined = 0, k, n;
            while (!N.stop && GetTickCount64() < until && !joined) {
                netservers_fetch_rings(3000);
                n = netservers_rings(rings, 16, NULL);
                for (k = 0; k < n && !joined; k++) {
                    if (rings[k].card.flags & RING_FLAG_FULL) continue;
                    fprintf(stderr, "[NETPLAY] tests: joining ring %s \"%s\" (type %d, ch %d) on %s\n", rings[k].card.code,
                            rings[k].card.name, rings[k].card.type, rings[k].card.channel, netservers_short(rings[k].server));
                    if (rings[k].server == netservers_connected()) netplay_lobby_join(rings[k].card.code);
                    else netservers_join_on(rings[k].server, rings[k].card.code, ring_room_mode(&rings[k].card), who);
                    joined = 1;
                }
                Sleep(250);
            }
            if (!joined) fprintf(stderr, "[NETPLAY] tests: no ring listed within %s s; joining nothing\n", join_ring);
        } else if (!strcmp(mode, "faction")) {
            /* RECOMP_NETPLAY=faction (tests, build 108): FACTION WAR's search (RECOMP_TEST_FACTION_SIZE 1 or 2) as its
             * page's A starts it; its legs (open the match's room, or join it by code, and tell the service) run here
             * until this copy sits in the match's room, up to 5 minutes; then the room as any other */
            const char *fs = getenv("RECOMP_TEST_FACTION_SIZE");
            NetRoom fr;
            if (getenv("RECOMP_TEST_FACTION_AFTER_MENU")) {
                /* build 112: search once the main menu was up (and 3 s more), so the online screens are open in the
                 * room (RECOMP_TEST_OPEN_ONLINE opens them at the first main menu) */
                for (i = 0; i < 1800 && !N.stop && !online_test_menu_seen(); i++) Sleep(100);
                Sleep(3000);
                fprintf(stderr, "[NETPLAY] tests: faction search after the main menu\n");
            }
            faction_test_search(fs && *fs == '2' ? 2 : 1);
            for (i = 0; i < 3000 && !N.stop; i++) {
                netservers_tick(NULL);
                faction_test_tick();
                netplay_lobby_room(&fr);
                if (fr.in_room && faction_test_seated()) break;
                Sleep(100);
            }
            fprintf(stderr, "[NETPLAY] tests: faction match: %s\n", fr.in_room ? fr.code : "no room");
            if (fr.in_room && f && !_stricmp(f, "random")) {
                /* build 112: the crew rule and this side come with the service's answers: up to 10 s for them */
                int crew = -1;
                for (i = 0; i < 100 && !N.stop && (crew = faction_test_crew_random()) < 0; i++) {
                    faction_test_tick();
                    Sleep(100);
                }
                if (crew >= 0) {
                    fighter = crew;
                    fprintf(stderr, "[NETPLAY] tests: RANDOM fighter within the crew: %d (%s)\n", fighter, online_fighter_name(fighter));
                }
            }
            if (fr.in_room && ready_delay > 0) {    /* build 112: the room (and its select) a while before READY */
                for (i = 0; i < ready_delay / 100 && !N.stop; i++) { faction_test_tick(); Sleep(100); }
            }
        } else if (!strcmp(mode, "ranked")) {
            /* RECOMP_TEST_RANKED_MODES="banned" or "classic,banned": the modes, the first the primary
             * (default Standard); the found set is accepted (RECOMP_TEST_RANKED_ACCEPT=0 declines) */
            const char *rm = getenv("RECOMP_TEST_RANKED_MODES");
            unsigned mask = 0;
            int primary = -1, k;
            for (k = 0; rm && k < NETRANK_MODES; k++) {
                const char *at = strstr(rm, netranked_mode_id(k));
                if (at) {
                    mask |= 1u << k;
                    if (primary < 0 || at < strstr(rm, netranked_mode_id(primary))) primary = k;
                }
            }
            if (primary < 0) netplay_lobby_ranked(fighter);
            else netplay_lobby_ranked_ex(fighter, mask, primary);
        } else if (!strcmp(mode, "crew")) {
            /* RECOMP_NETPLAY=crew (tests, crew battles): the social features find this crew's battle
             * (accepted or live, social.cpp); then JOIN BATTLE as the crew page does. Up to 10 minutes. */
            long long battle = 0;
            char region[16] = "";
            social_start();
            for (i = 0; i < 6000 && !N.stop && !(battle = social_battle_ready(region, sizeof(region))); i++) Sleep(100);
            fprintf(stderr, "[NETPLAY] tests: crew battle %lld (%s)%s\n", battle, region, battle ? "; joining" : ": none came");
            if (battle) netplay_lobby_crew_join((unsigned)battle);
        } else if (!strcmp(mode, "tower")) {
            /* RECOMP_NETPLAY=tower (tests, Team Tower Online): RECOMP_TEST_TOWER_ROLE=host opens a tower room as the
             * Team Tower card's HOST does and writes its code to RECOMP_NETPLAY_CODE_FILE; any other role reads the code
             * there and joins by it (JOIN BY CODE). Both again every 3 s until in the room (the relay wants the IDENT
             * first), for up to 2 minutes. The loop below readies (the fighter pick, then each floor's continue). */
            test_tower_enter(who, file);
        } else if (!strcmp(mode, "tset")) {
            /* RECOMP_NETPLAY=tset (tests, tournament sets): TOURNAMENT MATCH as the hub's entry does it (TJOIN
             * RECOMP_TEST_TSET_MATCH, default 0: this account's ready match); again after a refusal, every 5 s
             * for up to 2 minutes (the host may make the match after the copies are up). With
             * RECOMP_TEST_TOURNAMENT_AUTO=1 the tournaments menu enters the matches (tournament_ui.inc); the loop below
             * readies and picks, and leaves each set's room once it is over. */
            const char *tm = getenv("RECOMP_TEST_TSET_MATCH"), *by_menu = getenv("RECOMP_TEST_TOURNAMENT_AUTO");
            unsigned want = tm && *tm ? (unsigned)atoi(tm) : 0, seen = netplay_lobby_tset_refusal(NULL, 0);
            NetRoom tr;
            for (i = by_menu && *by_menu == '1' ? 24 : 0; i < 24 && !N.stop; i++) {
                int k;
                netplay_lobby_tset_join(want);
                for (k = 0; k < 50 && netplay_lobby_tset_joining(); k++) Sleep(100);
                netplay_lobby_room(&tr);
                if (tr.in_room) break;
                if (netplay_lobby_tset_refusal(NULL, 0) != seen) {
                    char why[80];
                    seen = netplay_lobby_tset_refusal(why, sizeof(why));
                    fprintf(stderr, "[NETPLAY] tests: tournament match refused (%s); again in 5 s\n", why);
                }
                Sleep(5000);
            }
        } else {
            /* RECOMP_TEST_QUICK_DELAY_MS (tests, build 68): QUICK that much later, so another copy's room (and
             * its MAX PING) is there first */
            const char *qd = getenv("RECOMP_TEST_QUICK_DELAY_MS");
            if (qd && atoi(qd) > 0) {
                fprintf(stderr, "[NETPLAY] tests: QUICK in %d ms (this PC's ping now %d ms)\n", atoi(qd), N.rtt_ms);
                Sleep((DWORD)atoi(qd));
            }
            netplay_lobby_quick(qmode, qmax);
        }
        ULONGLONG koth_readied = 0;
        /* RECOMP_TEST_KOTH_SCRIPT="fighter:22@1,yield@c2,leave@3" (tests, koth_script_run): change the
         * fighter (from the next fight), give up the spot or leave the hill while watching a fight or
         * when called, as the hill screens' X, LB and a second LB do */
        const char *kscript = getenv("RECOMP_TEST_KOTH_SCRIPT");
        uint32_t watched_seed = 0;
        int watched = 0, calls = 0, in_call = 0;
        /* build 97 tests: RECOMP_TEST_KICK_AFTER_S=<s>: as the host, remove the first other member once a second
         * player has been in the room that long (keep the copies from readying with RECOMP_TEST_READY_PLAYERS above
         * their count); RECOMP_TEST_REJOIN=1: once removed, JOIN that room again 3 s later, then QUICK (neither may
         * put this copy back into it) */
        const char *ka = getenv("RECOMP_TEST_KICK_AFTER_S"), *rj = getenv("RECOMP_TEST_REJOIN");
        int kick_after = ka && *ka ? atoi(ka) : 0, kicked_once = 0, rejoin = rj && *rj == '1', rejoin_step = 0;
        ULONGLONG kick_since = 0, rejoin_at = 0;
        /* a move to another relay ends this session and starts the next: go on */
        while (netservers_moving() || (!N.stop && N.state != NETPLAY_FAILED && N.state != NETPLAY_OFF)) {
            NetRoom r;
            netservers_tick(NULL);
            netplay_lobby_room(&r);
            if (kick_after > 0 && !kicked_once && r.in_room && r.phase == 0 && r.you == r.host && r.player_count >= 2) {
                ULONGLONG tnow = GetTickCount64();
                if (!kick_since) kick_since = tnow;
                else if (tnow - kick_since >= (ULONGLONG)kick_after * 1000u) {
                    int k, slot = -1;
                    for (k = 0; k < r.player_count && slot < 0; k++) if (r.players[k].slot != r.you) slot = r.players[k].slot;
                    fprintf(stderr, "[NETPLAY] tests: the host removes %s (slot %d) from room %s\n",
                            slot >= 0 ? r.players[k - 1].name : "-", slot, r.code);
                    if (slot >= 0) netplay_lobby_kick(slot);
                    kicked_once = 1;
                }
            }
            if (rejoin && L97.kicked_code[0] && !r.in_room) {
                ULONGLONG tnow = GetTickCount64();
                if (rejoin_step == 0 && tnow - L97.kicked_at > 3000) {
                    fprintf(stderr, "[NETPLAY] tests: joining room %s again (removed by its host)\n", L97.kicked_code);
                    netplay_lobby_join(L97.kicked_code);
                    rejoin_step = 1;
                    rejoin_at = tnow;
                } else if (rejoin_step == 1 && tnow - rejoin_at > 4000) {
                    fprintf(stderr, "[NETPLAY] tests: rejoin of %s: %s; quick match now\n", L97.kicked_code,
                            r.error[0] ? r.error : "no answer");
                    netplay_lobby_quick(qmode, qmax);
                    rejoin_step = 2;
                    rejoin_at = tnow;
                }
            }
            if (rejoin_step == 2 && r.in_room && GetTickCount64() - rejoin_at > 3000) {
                fprintf(stderr, "[NETPLAY] tests: after the quick match in room %s (%s the room it was removed from)\n", r.code,
                        strcmp(r.code, L97.kicked_code) ? "not" : "BACK IN");
                rejoin_step = 3;
            }
            {   /* RECOMP_TEST_AFTER_HILL="0,2" (tests): out of its hill room (koth_script_run's leave, a START held) and its
                 * game back from the last fight, this copy looks for a quick match of that mode, as a player does */
                static int was_hill, asked_after;
                static ULONGLONG out_since;
                const char *ah = getenv("RECOMP_TEST_AFTER_HILL");
                int am = 0, ax = 2;
                if (r.in_room && NETPLAY_IS_HILL(r.settings.mode)) was_hill = 1;
                if (!ah || !*ah || !was_hill || r.in_room || N.match_live) out_since = 0;
                else if (!asked_after && sscanf(ah, "%d,%d", &am, &ax) >= 1) {
                    if (!out_since) out_since = GetTickCount64();
                    else if (GetTickCount64() - out_since > 5000) {
                        asked_after = 1;
                        fprintf(stderr, "[NETPLAY] tests: out of the hill room; quick match of mode %d for %d now\n", am, ax);
                        netplay_lobby_quick(am, ax);
                    }
                }
            }
            if (!strcmp(mode, "ranked")) {
                /* the found set: accept it (as the ACCEPT popup's A); a move to the host relay: go */
                if (netplay_lobby_queue(NULL, NULL, NULL, 0) == NETQUEUE_ACCEPT && netplay_lobby_accepted() < 0) {
                    const char *acc = getenv("RECOMP_TEST_RANKED_ACCEPT");
                    Sleep(1500);    /* the popup shows a moment (gallery and screenshots) */
                    netplay_lobby_accept(!(acc && !strcmp(acc, "0")));
                }
                netservers_ranked_move(who);
                if (r.in_room) test_draft_tick(r.you);
            }
            /* The staged search (build 38), as the online screens do it: alone in the quick room, this
             * relay first, then the other North American one from 10 s (Automatic, All), every relay from
             * 30 s; a player waiting there for this mode is met (at most three moves). The search time
             * runs from the first wait alone and is kept across moves. */
            if (!listed && !strcmp(mode, "quick") && r.in_room && r.phase == 0 && r.player_count < 2 &&
                !NETPLAY_IS_HILL(r.settings.mode) && !netservers_moving() && moves < 6) {
                int waiting = 0, ping = -1, to, search_s, alone_s;
                unsigned scope = 0;
                ULONGLONG now = GetTickCount64();
                if (strcmp(alone_in, r.code)) { snprintf(alone_in, sizeof(alone_in), "%s", r.code); alone_since = now; }
                if (!search_since) search_since = now;
                search_s = (int)((now - search_since) / 1000);
                alone_s = (int)((now - alone_since) / 1000);
                to = netservers_quick_move(qmode, search_s, alone_s, r.code, &waiting, &ping, &scope);
                if (scope && scope != scope_seen) {
                    int k;
                    fprintf(stderr, "[NETPLAY] tests: quick match searching on");
                    for (k = 0; k < NETSERVER_COUNT; k++) if (scope >> k & 1u) fprintf(stderr, " %s", netservers_short(k));
                    fprintf(stderr, " after %d s\n", search_s);
                    scope_seen = scope;
                }
                if (to >= 0) {
                    moves++;
                    toast(8000, "Nobody here yet: moving to %s (%d ms), where %d player%s waiting.",
                          netservers_name(to), ping, waiting, waiting == 1 ? " is" : "s are");
                    fprintf(stderr, "[NETPLAY] tests: moving the quick match to %s after %d s\n", netservers_short(to), search_s);
                    alone_in[0] = 0;
                    scope_seen = 0;
                    netservers_quick_on(to, qmode, qmax, who);
                    continue;
                }
            } else if (r.in_room && r.player_count >= 2) {
                alone_in[0] = 0;
                search_since = 0;           /* met: a later wait alone starts over */
            } else if (!r.in_room) {
                alone_in[0] = 0;
            }
            if (r.in_room && ready_players > 0 && r.player_count < ready_players && !N.match_live) {
                if (!told_wait) {
                    fprintf(stderr, "[NETPLAY] tests: %d of %d players in the room; not ready until all are\n",
                            r.player_count, ready_players);
                    told_wait = 1;
                }
                Sleep(100);
                continue;
            }
            if (r.in_room && ready_spectators > 0 && r.watchers < ready_spectators && !N.match_live &&
                !NETPLAY_IS_HILL(r.settings.mode)) {
                if (!told_spec) {
                    fprintf(stderr, "[NETPLAY] tests: %d of %d spectators in the room; not ready until all are\n",
                            r.watchers, ready_spectators);
                    told_spec = 1;
                }
                Sleep(100);
                continue;
            }
            if (told_spec) {
                fprintf(stderr, "[NETPLAY] tests: %d spectators watch the room; readying\n", r.watchers);
                told_spec = 0;
            }
            if (r.in_room && r.player_count >= ready_players && told_wait) {
                fprintf(stderr, "[NETPLAY] tests: the room holds %d players; readying\n", r.player_count);
                told_wait = 0;
            }
            {   /* RECOMP_TEST_8WAY_SEAT=<seat> (tests): takes that seat of its 8-way room once, before READY */
                static int seat_asked;
                const char *seat = getenv("RECOMP_TEST_8WAY_SEAT");
                if (seat && *seat && r.in_room && NETPLAY_IS_8WAY(r.settings.mode) && !N.match_live && !seat_asked) {
                    int k, mine = -1;
                    seat_asked = 1;
                    netplay_lobby_seat(atoi(seat));
                    Sleep(500);
                    netplay_lobby_room(&r);
                    for (k = 0; k < r.seat_count; k++) if (r.seats[k] == r.you) mine = k;
                    fprintf(stderr, "[NETPLAY] tests: asked for seat %s, sitting in seat %d\n", seat, mine);
                    continue;
                }
            }
            if (r.in_room && NETPLAY_IS_HILL(r.settings.mode)) {
                /* King of the Hill (and FFA rotation): ready when called (back from the last fight), after
                 * RECOMP_NETPLAY_READY_DELAY_MS (tests: the "YOU'RE UP" screen shows meanwhile);
                 * vote when fighting */
                int me, state = -1;
                for (me = 0; me < r.hill.count; me++)
                    if (r.hill.line[me].slot == r.you) state = r.hill.line[me].state;
                if (join_ring && state == NETLINE_AWAY && strcmp(ring_readied, r.code) && !N.match_live) {
                    /* F0 tests: a ring's new member watches; READY 1 steps into the line, as the page's JOIN does */
                    snprintf(ring_readied, sizeof(ring_readied), "%s", r.code);
                    fprintf(stderr, "[NETPLAY] tests: in ring room %s (away); into the line with fighter %d\n", r.code, fighter);
                    netplay_lobby_ready(1, fighter);
                }
                if (state != NETLINE_CALLED || N.match_live) called_at = 0;
                else if (!called_at) {
                    called_at = GetTickCount64();
                    call_no++;
                }
                if (idle_from > 0 && call_no >= idle_from && called_at) {
                    if (idle_told != call_no) {
                        idle_told = call_no;
                        fprintf(stderr, "[NETPLAY] tests: called (call %d), staying idle on the room screen "
                                "(RECOMP_TEST_HILL_IDLE)\n", call_no);
                    }
                }
                if (kscript && *kscript && r.hill.valid && r.hill.phase == NETHILL_FIGHTING && state >= 0 &&
                    state != NETLINE_FIGHTING && r.hill.seed && r.hill.seed != watched_seed) {
                    watched_seed = r.hill.seed;
                    koth_script_run(kscript, 0, ++watched, &fighter);
                }
                {
                    int now_called = r.hill.valid && r.hill.phase == NETHILL_CALLING &&
                                     (state == NETLINE_CALLED || state == NETLINE_READY) && !N.match_live;
                    if (now_called && !in_call && kscript && *kscript && koth_script_run(kscript, 1, ++calls, &fighter)) {
                        in_call = 1;
                        Sleep(300);
                        continue;
                    }
                    in_call = now_called;
                }
                if (r.hill.valid && r.hill.phase == NETHILL_CALLING && state == NETLINE_CALLED && !N.match_live &&
                    !(idle_from > 0 && call_no >= idle_from) &&
                    GetTickCount64() - called_at >= (ULONGLONG)ready_delay && GetTickCount64() - koth_readied > 1000) {
                    int f = N.koth_pick >= 0 ? N.koth_pick : g_test_hill_pick > 0 ? g_test_hill_pick : fighter;  /* build 73: a pick in the room, as A does */
                    fprintf(stderr, "[NETPLAY] tests: called on the hill; ready with fighter %d\n", f);
                    netplay_lobby_ready(1, f);
                    koth_readied = GetTickCount64();
                }
                if (r.phase == 1 && state == NETLINE_FIGHTING && voted_in != r.version) {
                    for (me = 0; me < r.player_count; me++)
                        if (r.players[me].slot == r.you && r.players[me].voted < 0) { netplay_lobby_vote(test_vote(&r, vote_random)); break; }
                    voted_in = r.version;
                }
                Sleep(100);
                continue;
            }
            {   /* RECOMP_NETPLAY_TEST_POOL="4,6" (tests): the host makes its room vote on these venues */
                const char *tp = getenv("RECOMP_NETPLAY_TEST_POOL");
                if (tp && *tp && r.in_room && r.phase == 0 && r.you == r.host && !N.match_live) {
                    NetRoomSettings want = r.settings;
                    const char *c = tp;
                    want.pool_count = 0;
                    while (*c && want.pool_count < 32) {
                        int v = atoi(c);
                        if (v > 0 && v < 256) want.pool[want.pool_count++] = (unsigned char)v;
                        while (*c && *c != ',') c++;
                        if (*c == ',') c++;
                    }
                    if (want.pool_count && (want.pool_count != r.settings.pool_count ||
                                            memcmp(want.pool, r.settings.pool, (size_t)want.pool_count))) {
                        static ULONGLONG asked;
                        if (GetTickCount64() - asked > 1000) {
                            asked = GetTickCount64();
                            fprintf(stderr, "[NETPLAY] tests: the room votes on venues %s\n", tp);
                            netplay_lobby_settings(&want);
                        }
                        Sleep(100);
                        continue;
                    }
                }
            }
            {   /* RECOMP_TEST_CPU_LEVEL=easy|normal|hard (tests, build 67): the host sets its room's CPU level */
                const char *tc = getenv("RECOMP_TEST_CPU_LEVEL");
                int want_level = !tc || !*tc ? -1 : !strcmp(tc, "easy") ? NETPLAY_CPU_EASY
                               : !strcmp(tc, "normal") ? NETPLAY_CPU_NORMAL : NETPLAY_CPU_HARD;
                if (want_level >= 0 && r.in_room && r.phase == 0 && r.you == r.host && !N.match_live &&
                    NETPLAY_CPU_FILL_ROOM(r.settings.mode, r.settings.max) && relay_has(CAPS_CPULEVEL) &&
                    r.settings.cpu_level != want_level) {
                    static ULONGLONG asked;
                    if (GetTickCount64() - asked > 1000) {
                        NetRoomSettings want = r.settings;
                        asked = GetTickCount64();
                        want.cpu_level = want_level;
                        fprintf(stderr, "[NETPLAY] tests: the room's CPU level is %s\n", cpu_level_name(want_level));
                        netplay_lobby_settings(&want);
                    }
                    Sleep(100);
                    continue;
                }
            }
            {   /* RECOMP_TEST_RTS_RULES=<minutes>,<KOs> (tests, build 87; minutes 5, 10, 15 or 0 for none, KOs 5, 10,
                 * 20): the host sets its Run the Streets room's round rules (the rounds byte). Once the room holds a
                 * second player, and not ready before: the relay's QUICK only joins rooms at the default rules, so a
                 * host that changed them at once stayed alone (each test copy opened a room of its own). */
                const char *tt = getenv("RECOMP_TEST_RTS_RULES");
                if (tt && *tt && strchr(tt, ',') && r.in_room && r.phase == 0 && r.you == r.host && !N.match_live &&
                    NETPLAY_IS_RTS(r.settings.mode)) {
                    /* build 95: a third field "points" (",points") asks for the Points round mode */
                    int want_rules = ow_rules_rts_encode_mode(ow_rules_rts_time_index(atoi(tt) * 60),
                                                              ow_rules_rts_ko_index(atoi(strchr(tt, ',') + 1)),
                                                              strstr(tt, "points") != NULL);
                    if (r.settings.rounds != want_rules) {
                        static ULONGLONG asked;
                        if (r.player_count >= 2 && GetTickCount64() - asked > 1000) {
                            NetRoomSettings want = r.settings;
                            asked = GetTickCount64();
                            want.rounds = want_rules;
                            fprintf(stderr, "[NETPLAY] tests: the Run the Streets room's round rules are %02X (%s)\n",
                                    want_rules, tt);
                            netplay_lobby_settings(&want);
                        }
                        Sleep(100);
                        continue;
                    }
                }
            }
            {   /* RECOMP_TEST_FIGHTER_RULES=all|nobanned|nocreated|stock[+standard]|standard|community and
                 * RECOMP_TEST_MAX_PING=MS (tests, build 68; "standard": STANDARD ONLY, build 82; "community": COMMUNITY
                 * ONLY, build 115): the host sets its room's rules */
                const char *tr = getenv("RECOMP_TEST_FIGHTER_RULES"), *tp = getenv("RECOMP_TEST_MAX_PING");
                int want_rules = !tr || !*tr ? -1 : !strncmp(tr, "nobanned", 8) ? NETPLAY_RULES_NO_BANNED
                               : !strncmp(tr, "nocreated", 9) ? NETPLAY_RULES_NO_CREATED : !strncmp(tr, "stock", 5) ? NETPLAY_RULES_STOCK
                               : NETPLAY_RULES_ALL;
                if (want_rules >= 0 && strstr(tr, "standard")) want_rules |= NETPLAY_RULES_STANDARD;
                if (want_rules >= 0 && strstr(tr, "community")) want_rules = NETPLAY_RULES_COMMUNITY;
                int want_ping = tp && *tp ? atoi(tp) : -1;
                if ((want_rules >= 0 || want_ping >= 0) && r.in_room && r.phase == 0 && r.you == r.host && !N.match_live &&
                    relay_has(CAPS_ROOMRULES) &&
                    ((want_rules >= 0 && r.settings.fighter_rules != want_rules) || (want_ping >= 0 && r.settings.max_ping != want_ping))) {
                    static ULONGLONG asked;
                    if (GetTickCount64() - asked > 1000) {
                        NetRoomSettings want = r.settings;
                        asked = GetTickCount64();
                        if (want_rules >= 0) want.fighter_rules = want_rules;
                        if (want_ping >= 0) want.max_ping = want_ping;
                        fprintf(stderr, "[NETPLAY] tests: the room's fighter rules are %d, its max ping %d ms\n",
                                want.fighter_rules, want.max_ping);
                        netplay_lobby_settings(&want);
                    }
                    Sleep(100);
                    continue;
                }
            }
            if (!strcmp(mode, "tower") && test_tower_tick(&r, who, file)) {
                Sleep(100);
                continue;
            }
            if (!strcmp(mode, "tset") && r.in_room && !N.match_live) {
                /* tests, tournament sets: the loser's stage pick (RECOMP_TEST_TSET_PICK="7,8": the first of these
                 * the relay offers, else its first choice) two seconds after the pick opened; nothing after
                 * the set is over (the relay refuses READY then) */
                static unsigned pick_key, over_told;
                static ULONGLONG pick_at, over_at;
                NetTSet ts;
                if (netplay_lobby_tset(&ts)) {
                    unsigned key = ts.match * 64u + (unsigned)ts.game;
                    if (ts.state != NETTSET_OVER) {
                        /* RECOMP_TEST_TOURNAMENT_LEAVE=<match>: this player leaves its room once after its first game */
                        static const char *lv; static int lv_read, lv_done;
                        if (!lv_read) { lv_read = 1; lv = getenv("RECOMP_TEST_TOURNAMENT_LEAVE"); }
                        if (over_told == ts.match) over_told = 0;       /* played again */
                        if (lv && !lv_done && (unsigned)atoi(lv) == ts.match && ts.wins[0] + ts.wins[1] == 1) {
                            lv_done = 1;
                            fprintf(stderr, "[NETPLAY] tests: tournament set %u: leaving in the middle, at %d-%d\n", ts.match, ts.wins[0], ts.wins[1]);
                            netplay_lobby_leave();
                            readied = 0;
                            Sleep(2000);
                            continue;
                        }
                    }
                    if (ts.state == NETTSET_OVER) {
                        if (over_told != ts.match) {
                            fprintf(stderr, "[NETPLAY] tests: tournament set %u over, winner slot %d, %d-%d\n", ts.match,
                                    ts.winner, ts.wins[0], ts.wins[1]);
                            over_told = ts.match;
                            over_at = GetTickCount64();
                        } else if (getenv("RECOMP_TEST_TOURNAMENT_AUTO") && over_at && GetTickCount64() - over_at > 6000) {
                            fprintf(stderr, "[NETPLAY] tests: tournament set %u: leaving its room\n", ts.match);
                            over_at = 0;
                            netplay_lobby_leave();
                        }
                        Sleep(100);
                        continue;
                    }
                    if (ts.state == NETTSET_PICK && ts.picker == r.you && ts.choice_count && r.phase == 0) {
                        if (pick_key != key) { pick_key = key; pick_at = GetTickCount64(); }
                        if (pick_at && GetTickCount64() - pick_at >= 2000) {
                            const char *tp = getenv("RECOMP_TEST_TSET_PICK");
                            int v = ts.choices[0], k;
                            for (const char *c = tp; c && *c; ) {
                                int want = atoi(c), hit = 0;
                                for (k = 0; k < ts.choice_count; k++) if (ts.choices[k] == want) hit = 1;
                                if (hit) { v = want; break; }
                                while (*c && *c != ',') c++;
                                if (*c == ',') c++;
                            }
                            fprintf(stderr, "[NETPLAY] tests: tournament set game %d: picking venue %d of %d choices\n",
                                    ts.game, v, ts.choice_count);
                            netplay_lobby_tset_pick(v);
                            pick_at = 0;
                        }
                        Sleep(100);
                        continue;
                    }
                }
            }
            if (r.in_room && r.phase == 0 && !N.match_live) {
                /* Ready again whenever this player shows as not ready: after a
                   match, or after a scripted press toggled it in the overlay. */
                int me, mine = !readied;
                for (me = 0; me < r.player_count; me++)
                    if (r.players[me].slot == r.you) { mine = !r.players[me].ready; break; }
                if (mine && !readied && faction_played && ready_delay > 0 && !strcmp(mode, "faction")) {
                    if (!faction_back) faction_back = GetTickCount64();
                    if (GetTickCount64() - faction_back < (ULONGLONG)ready_delay) mine = 0;     /* not yet */
                }
                if (mine && !readied) {
                    if (f && !_stricmp(f, "random") && r.blocked_count > 0) {
                        /* build 68: the room's FIGHTER RULES block some fighters: RANDOM draws among the others,
                         * as the hub's RANDOM card does */
                        int k;
                        for (k = 0; k < r.blocked_count && r.blocked[k] != fighter; k++) {}
                        if (k < r.blocked_count) {
                            fighter = online_random_fighter_except(r.blocked, r.blocked_count);
                            fprintf(stderr, "[NETPLAY] tests: RANDOM fighter again (the room blocks %d fighters): %d (%s)\n",
                                    r.blocked_count, fighter, online_fighter_name(fighter));
                        }
                    }
                    netplay_lobby_ready(1, fighter);
                    readied = 1;
                } else if (mine && readied) {
                    readied = 0;    /* the server shows us not ready: send it again next pass */
                }
            }
            if (r.in_room && r.phase == 1 && voted_in != r.version) {
                int me;
                for (me = 0; me < r.player_count; me++)
                    if (r.players[me].slot == r.you && r.players[me].voted < 0) { netplay_lobby_vote(test_vote(&r, vote_random)); break; }
                voted_in = r.version;
            }
            if (r.phase == 2) { readied = 0; faction_played = 1; faction_back = 0; }
            Sleep(100);
        }
        return 0;
    }
    if (!strcmp(mode, "host")) {
        netplay_host(server, "Test host", 3);
        for (i = 0; i < 600 && !N.room[0] && N.state != NETPLAY_FAILED; i++) Sleep(100);
        if (N.room[0] && file && *file) {
            FILE *f = fopen(file, "w");
            if (f) { fputs(N.room, f); fclose(f); }
        }
    } else {
        char code[16] = "";
        for (i = 0; i < 600 && file && *file; i++) {
            FILE *f = fopen(file, "r");
            if (f) {
                if (fgets(code, sizeof(code), f) && strlen(code) >= 6) { fclose(f); break; }
                fclose(f);
            }
            Sleep(100);
        }
        code[6] = 0;
        netplay_join(server, "Test guest", code);
    }
    return 0;
}

void netplay_autostart(void)
{
    const char *mode = getenv("RECOMP_NETPLAY"), *server = getenv("RECOMP_NETPLAY_SERVER");
    static LONG once;
    HANDLE t;
    if (InterlockedExchange(&once, 1)) return;
    if (!mode || !server || (strcmp(mode, "host") && strcmp(mode, "join") && strcmp(mode, "quick") && strcmp(mode, "ranked") && strcmp(mode, "lobby") &&
                               strcmp(mode, "spectate") && strcmp(mode, "crew") && strcmp(mode, "tset") && strcmp(mode, "faction") &&
                               strcmp(mode, "tower"))) return;
    t = CreateThread(NULL, 0, autostart_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

int netplay_active(void) { return N.lockstep != 0; }
/* The match phase stays 1 ("fighting") when a fight is left from the pause menu's QUIT: the game sets it
 * again only at the next fight. Once the main menu or the match-type screen is up with the phase still at
 * 1, that 1 is stale (player report, build 79: after a quit round the main menu's EXIT, ESC and VIEW did
 * nothing, as for a fight). Stale until the next match starts or the phase moves. Host only; nothing of
 * the game is written. */
static volatile LONG g_phase_stale;
void netplay_note_front_end(void)
{
    if (MEM32(G_MATCH_PHASE) == 1u && !InterlockedExchange(&g_phase_stale, 1))
        fprintf(stderr, "[NETPLAY] the menus are up with the match phase still at fighting (a fight was quit): no fight\n");
}
int netplay_in_fight(void)
{
    if (MEM32(G_MATCH_PHASE) != 1u) {
        if (g_phase_stale) InterlockedExchange(&g_phase_stale, 0);
        return 0;
    }
    return !g_phase_stale;
}
/* fight_hud.c: the number of the fight step that runs now, when this PC counts them (a lockstep or
 * rollback fight, the rollback soak): rollback's second runs carry the numbers of the first. */
int netplay_fight_step(uint32_t *step)
{
    if (!N.lockstep && !N.rb_on) return 0;
    *step = N.step;
    return 1;
}
/* tests (RECOMP_TEST_PICTURE_REPORT_STEP): the step of the first match in lockstep, else 0 */
unsigned netplay_test_step(void) { return N.lockstep && N.match_count == 1 ? N.step : 0; }
int netplay_on_results(void) { return N.lobby && N.match_live && !N.watching && N.on_results; }
int netplay_match_locked(void) { return N.lobby && N.match_live; }

int netplay_voice_room(void)
{
    return N.lobby && N.have_token && (N.roomv.in_room || N.match_live) &&
           (N.state == NETPLAY_LOBBY || N.state == NETPLAY_CONNECTED);
}

void netplay_send_voice(const uint8_t *payload, int len)
{
    if (netplay_voice_room() && !netplay_listen_only()) send_data(payload, len);    /* a spectator only listens */
}

int netplay_room_name(int slot, char *out, int size)
{
    int i, found = 0;
    if (size <= 0) return 0;
    out[0] = 0;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.roomv.player_count; i++)
        if (N.roomv.players[i].slot == slot) {
            snprintf(out, (size_t)size, "%s", N.roomv.players[i].name);
            found = out[0] != 0;
        }
    LeaveCriticalSection(&g_cs);
    return found;
}

/* The account behind a room slot: known once that player has written a line in this room (the relay names the
 * account on it), and only while the slot's player is still the one who wrote it (a slot is handed to the next
 * player who joins); 0 otherwise. */
unsigned netplay_room_account(int slot)
{
    unsigned account = 0;
    int i;
    if (slot < 0 || slot >= ROOMSLOTS) return 0;
    EnterCriticalSection(&g_cs);
    if (N.slot_acct[slot] && !strcmp(N.chat_room, N.roomv.code))
        for (i = 0; i < N.roomv.player_count; i++)
            if (N.roomv.players[i].slot == slot && !strncmp(N.roomv.players[i].name, N.slot_acct_name[slot], 24))
                account = N.slot_acct[slot];
    LeaveCriticalSection(&g_cs);
    return account;
}

/* ---- the game's hooks ------------------------------------------------------------ */

#define AI_GENS       0x003BFC70u   /* the CPU fighters' four generators, 0x88 bytes each (docs/research/fight-determinism.md) */
#define SHARED_GEN    0x0039C0E0u   /* the utility generator menus, camera and effects draw too */
#define TIME_SCALE    0x00349764u   /* CLogic+4, the step's scale (slow motion) */
#define MATCH_GEN     0x003C1400u   /* the match generator the fight handlers draw (0x88 bytes, state at +4) */

/* The checksum of the state a step starts from, its parts, and the raw fighter words it covers
 * (netcheck_field: action, position x/y/z, facing, health). */
static uint32_t fighter_hash(uint32_t parts[HASH_PARTS], uint32_t raw[NETCHECK_SLOTS][NETCHECK_FIELDS],
                             uint32_t split[3])
{
    uint32_t h = 2166136261u, a;
    int slot;
    unsigned i;
    memset(parts, 0, sizeof(uint32_t) * HASH_PARTS);
    memset(raw, 0, sizeof(uint32_t) * NETCHECK_SLOTS * NETCHECK_FIELDS);
    for (slot = 0; slot < (N.fighters > N.players ? N.fighters : N.players); slot++) {
        uint32_t one = 2166136261u;
        for (i = 0; i < NETCHECK_FIELDS; i++) {
            uint32_t v = MEM32(ACTORS + (uint32_t)slot * STRIDE + netcheck_field[i]);
            h = (h ^ v) * 16777619u;
            one = (one ^ v) * 16777619u;
            if (slot < NETCHECK_SLOTS) raw[slot][i] = v;
        }
        if (slot < 4) parts[slot] = one;
    }
    parts[4] = parts[5] = 2166136261u;
    for (a = 0; a < 4u * 0x88u; a += 4) parts[4] = (parts[4] ^ MEM32(AI_GENS + a)) * 16777619u;
    for (a = 0; a < 0x88u; a += 4) parts[5] = (parts[5] ^ MEM32(SHARED_GEN + a)) * 16777619u;
    if (N.eight) {      /* fighters 5 to 8: their AI's generators (their records are in h above) */
        uint32_t gens = eightway_actors() + EW_T_S3BFC70;
        for (a = 0; a < 4u * 0x88u; a += 4) h = (h ^ MEM32(gens + a)) * 16777619u;
    }
    split[0] = parts[5];                /* the shared generator alone (P_HASH extras, build 35 on) */
    parts[5] = (parts[5] ^ MEM32(TIME_SCALE)) * 16777619u;     /* part 5 as builds 23..34 send it */
    split[1] = MEM32(TIME_SCALE);       /* the word itself: the report prints both values */
    split[2] = 2166136261u;
    for (a = 0; a < 0x88u; a += 4) split[2] = (split[2] ^ MEM32(MATCH_GEN + a)) * 16777619u;
    return h;
}

/* The checksums of steps up to `upto` (the state each one started from), once they are final. */
static void send_hashes(uint32_t upto)
{
    uint32_t t;
    for (t = N.hash_sent + 1; t <= upto; t++) {
        uint8_t p[NETCHECK_LEN_FULL];
        NetCheck c;
        uint32_t k = t % RING;
        if (t % HASH_EVERY || N.hash_tag[k] != t + 1) continue;
        memset(&c, 0, sizeof(c));
        c.match = N.match; c.step = t; c.hash = N.hash_at[k];
        memcpy(c.parts, N.hash_parts[k], sizeof(c.parts));
        memcpy(c.fields, N.hash_fields[k], sizeof(c.fields));
        memcpy(c.gens, N.hash_gens[k], sizeof(c.gens));
        c.crowd = N.hash_crowd[k];
        c.shared = N.hash_split[k][0]; c.time_scale = N.hash_split[k][1]; c.match_gen = N.hash_split[k][2];
        c.has_parts = c.has_extra = 1;
        EnterCriticalSection(&g_cs);
        memmove(&N.local_hash[1], &N.local_hash[0], sizeof(N.local_hash[0]) * 15);
        N.local_hash[0] = c;
        check_hashes();
        LeaveCriticalSection(&g_cs);
        send_data(p, netcheck_pack(p, (int)sizeof(p), P_HASH, &c));     /* older builds read the first 37 bytes */
    }
    if (upto > N.hash_sent) N.hash_sent = upto;
}

/* RECOMP_ROLLBACK_SOAK=<depth> (tests, offline): every few updates of a fight the game goes back
 * <depth> steps (2..12) and runs them again, and the per-step fingerprints of the second run
 * (test_telemetry.c) are compared with the first. A difference names the first step that came out
 * otherwise: what the save states miss. */
static int soak_depth(void)
{
    static int d = -1;
    if (d < 0) {
        const char *v = getenv("RECOMP_ROLLBACK_SOAK");
        d = v ? atoi(v) : 0;
        if (d && (d < 2 || d > 12)) d = 6;
    }
    return d;
}

static void rollback_crash_state(void);

/* One line per match with rollback: its own counts, not the session's (B7 of rollback-plan-2026-11.md). */
static void rbm_summary(const char *why)
{
    if (!N.rbm.on || N.rbm.told) return;
    N.rbm.told = 1;
    if (N.rbm.saves)
        fprintf(stderr, "[ROLLBACK] match %u saves: %u, %.2f ms average, %.2f ms longest\n", N.rbm.num, N.rbm.saves,
                N.rbm.ms_saves / N.rbm.saves, N.rbm.ms_save_max);
    fprintf(stderr, "[ROLLBACK] match %u %s: %u rollbacks, %u steps run again, deepest %u, %.2f ms average, %.2f ms longest, "
            "%u slow; first prediction %s%u\n", N.rbm.num, why, N.rbm.count, N.rbm.steps, N.rbm.deepest,
            N.rbm.count ? N.rbm.ms_total / N.rbm.count : 0.0, N.rbm.ms_max, N.rbm.slow,
            N.rbm.first_pred ? "at step " : "never", N.rbm.first_pred);
    if (N.rbm.count)
        fprintf(stderr, "[ROLLBACK] match %u time: loads %.2f ms, re-run saves %.2f ms, re-run pose passes %.2f ms (%u, %.3f ms "
                "each), per rollback; pose passes in normal steps %.3f ms each (%u); passes leaving a binding %u\n",
                N.rbm.num, N.rbm.ms_load / N.rbm.count, N.rbm.ms_save / N.rbm.count, N.rbm.ms_pose / N.rbm.count,
                N.rbm.poses, N.rbm.poses ? N.rbm.ms_pose / N.rbm.poses : 0.0,
                N.rbm.poses_step ? N.rbm.ms_pose_step / N.rbm.poses_step : 0.0, N.rbm.poses_step, N.rbm.pose_binds);
    {   /* build 78 (rollback-high-ping-study.md section 4) */
        const unsigned *h = N.rbm.depth;
        fprintf(stderr, "[ROLLBACK] match %u depths 1-9,10+: %u %u %u %u %u %u %u %u %u %u; wrong guesses: held %u, edge %u, "
                "stick %u, other %u, mixed %u; snap %.2f average, %.2f largest (%u); frame advantage %.2f average (%u windows, "
                "%.2f to %.2f)\n", N.rbm.num, h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], N.rbm.mis_held,
                N.rbm.mis_edge, N.rbm.mis_stick, N.rbm.mis_other, N.rbm.mis_mixed,
                N.rbm.snaps ? N.rbm.snap_sum / N.rbm.snaps : 0.0, N.rbm.snap_max, N.rbm.snaps,
                N.rbm.adv_windows ? N.rbm.adv_sum / N.rbm.adv_windows : 0.0, N.rbm.adv_windows, N.rbm.adv_min, N.rbm.adv_max);
        /* build 117 (netplay_feel_rules.h) */
        fprintf(stderr, "[ROLLBACK] match %u feel: %u wrong guesses could not change the step, %u exact stick angles read on "
                "a guess; ahead %.2f steps on average (%.1f to %.1f, %u steps), %u clock ticks given back\n", N.rbm.num,
                N.rbm.same, N.rbm.exact, N.rbm.ahead_n ? N.rbm.ahead_sum / N.rbm.ahead_n : 0.0, N.rbm.ahead_min,
                N.rbm.ahead_max, N.rbm.ahead_n, N.rbm.given);
    }
}

/* Build 78: what a wrong guess (the first step of a rollback) got wrong, by the entry's words: held buttons,
 * poll edge, the four stick floats, the rest; mixed: the step read two different guesses. */
static void rbm_note_wrong(int i, uint32_t k)
{
    const uint8_t *u = N.used[i][k], *r = N.in[i][k];
    if (!N.rbm.on) return;
    if (N.used_mixed[i][k]) N.rbm.mis_mixed++;
    if (memcmp(u, r, 4)) N.rbm.mis_held++;
    if (memcmp(u + 4, r + 4, 4)) N.rbm.mis_edge++;
    if (memcmp(u + 8, r + 8, 16)) N.rbm.mis_stick++;
    if (memcmp(u + 24, r + 24, ENTRY - 24)) N.rbm.mis_other++;
}

static double qpc_ms(LARGE_INTEGER a, LARGE_INTEGER b)
{
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

static void rbm_reset(void)
{
    rbm_summary("ended with rollback still on (the next match started)");
    memset(&N.rbm, 0, sizeof(N.rbm));
}

static void bus_audit(void);
static int g_cp_stale = 1;     /* created fighters' controllers: collect them again at the next step */
static unsigned g_ndynvb;       /* EAGL draw commands whose dynamic vertex buffer grew in this fight (below) */

static void soak_match_start(void)
{
    g_cp_stale = 1;
    g_ndynvb = 0;
    rbm_reset();
    N.step = 0;
    N.final_step = N.hash_sent = N.updates = 0;
    N.rb_on = N.rb_ref_due = N.resim = N.predicting = 0;
    memset(N.snap, 0, sizeof(N.snap));
    rollback_reset();
    fprintf(stderr, "[ROLLBACK] soak: going back %d steps every few updates\n", soak_depth());
}

/* ---- the room's CPU level, and a fight left to CPU fighters (build 67) ----------------------------
 *
 * The CPU level. The game gives each fighter slot a difficulty (0 Easy, 1 Normal, 2 Hard: the four
 * words at 0x3B90A8, copied from the match setup by sub_000871F0 just before it calls sub_001A4D90).
 * The CPU fighters' brains read their own slot's word when the fight loads them (sub_000D6EE0 picks
 * the "easy", "normal" or "hard" tendency list of each CPU fighter's AI file, sub_000C9110 loads it);
 * the momentum scale reads only slot 0's word, a human's. Online every PC sets the game's difficulty
 * to Hard (automatch.c), so a CPU fighter always played Hard; with a room level other than Hard its
 * slots get that level here, from sub_001A4D90's entry, after the copy and before the brains load.
 * The level comes from START, so every PC of the match (and every spectator) writes the same words.
 *
 * Only CPU fighters left. In a 3-Way or Free for All whose human fighters are all out (knocked out,
 * or gone mid-fight), the rest of the fight was CPU fighters beating each other while the players
 * watched. The fight ends then: the CPU fighter with the most health (the lowest slot of equals)
 * wins, and every other fighter still up is knocked out the way the test knockout does it
 * (test_telemetry.c: zero health and the knockout state through the game's own routine), each once it
 * stands free (state 1, so no hold or throw has it), with the winner as its primary opponent (the game
 * names the last one put out's primary opponent as the match's winner). The game's win check then
 * records the result and runs its own ending. Two CPU fighters can stay locked in a hold, a ground
 * move or a wall loop: CPU_END_WAIT steps after the humans were all out, the rest are knocked out
 * whatever they do (as the test knockout does after its grace). That moment is counted in fight steps:
 * each run of a step notes in a ring whether the humans were all out at it, and a step looks at the
 * note of the step CPU_END_WAIT before it. That step is final on every PC by then (more than RB_AHEAD
 * back), and its note is from its last run, the one a rollback left, so every PC reads the same. It runs at the start of a fight step, before the step's checksum, and keeps no
 * state: it reads only the fighters' records, the step number and the agreed rest step of a gone
 * player, so a step run again after a rollback does what its first run did, on every PC alike. A gone
 * player counts as out only CPU_END_GONE_STEPS after its port rests: no PC runs a step that late,
 * not even on predicted entries, before every PC has agreed that rest step. */
#define G_SLOT_DIFFICULTY  0x003B90A8u  /* the game's difficulty of each fighter slot, 4 words */
#define F_STATE_WORD       0x30u        /* a fighter's state: 1 standing or walking, 0x18 knocked out */
#define F_HEALTH_NOW       0x350u
#define F_HEALTH_TOP       0x354u
#define F_HEALTH_SHARE     0x35Cu
#define F_KO_FALL          0x943u
#define STATE_FREE         1u
#define STATE_KNOCKED_OUT  0x18u
#define CPU_END_GONE_STEPS (RB_AHEAD + 1)
#define CPU_END_WAIT       300          /* steps (5 s) after the humans were out: the rest go down anyway */
static uint32_t g_cpu_end_tag[RING], g_cpu_end_match[RING];     /* per step: s + 1 when the humans were out */
extern void sub_001B5420(void);     /* (record, state): the state set and restarted */

static void cpu_level_apply(void)
{
    int i;
    uint32_t level;
    if (!N.lobby || !N.match_live || N.fighters <= N.players || N.start_cpu == NETPLAY_CPU_HARD) return;
    level = (uint32_t)(2 - N.start_cpu);    /* the game's index: 2 Hard, 1 Normal, 0 Easy */
    for (i = 0; i < N.fighters && i < 4; i++)       /* slots 4.. (8-way): eightway_own_setup, from the match's description */
        if (cpu_slot(i)) MEM32(G_SLOT_DIFFICULTY + 4u * (uint32_t)i) = level;
    fprintf(stderr, "[NETPLAY] CPU level %s: the slots' difficulty words are now %u %u %u %u\n",
            cpu_level_name(N.start_cpu), MEM32(G_SLOT_DIFFICULTY), MEM32(G_SLOT_DIFFICULTY + 4u),
            MEM32(G_SLOT_DIFFICULTY + 8u), MEM32(G_SLOT_DIFFICULTY + 12u));
}

static int fighter_out(uint32_t rec)
{
    /* the knockout state, or the defeat word's knockout bit or its "ended" bit (0x200: put out by any
     * ending, team-and-special-match-types.md 3.4; a knocked-out fighter of a Free for All leaves the
     * knockout state with only that bit) */
    return MEM32(rec + F_STATE_WORD) == STATE_KNOCKED_OUT || (MEM16(rec + 0x932u) & 0x201u);
}

/* The game's state routine on a fighter, from a step hook (as test_telemetry.c's call_set_state). */
static void fighter_set_state(uint32_t rec, uint32_t state)
{
    uint32_t eax_ = g_eax, ecx_ = g_ecx, edx_ = g_edx, ebx_ = g_ebx, esi_ = g_esi, edi_ = g_edi,
             ebp_ = g_ebp, sp = g_esp;
    double fp[8];
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    memcpy(fp, g_fp_stack, sizeof(fp));
    g_esp = (sp - 0x80u) & ~3u;         /* below the hook's frame */
    PUSH32(g_esp, state);
    PUSH32(g_esp, rec);
    PUSH32(g_esp, 0u);                  /* a return address the lifted ret only pops */
    sub_001B5420();
    g_eax = eax_; g_ecx = ecx_; g_edx = edx_; g_ebx = ebx_; g_esi = esi_; g_edi = edi_; g_ebp = ebp_;
    g_esp = sp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
}

/* RECOMP_CPU_END=off (tests): CPU fighters fight on after the last human is out, as before build 67;
 * RECOMP_CPU_END=late (tests): no free stance counts, so only the CPU_END_WAIT fallback ends the fight. */
static int cpu_end_mode(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("RECOMP_CPU_END");
        v = e && !strcmp(e, "off") ? 0 : e && !strcmp(e, "late") ? 2 : 1;
    }
    return v;
}
static int cpu_end_on(void) { return cpu_end_mode() != 0; }

/* At the start of fight step s (offline: the fight went on on this PC alone, the others count as gone). */
static void cpus_only_end(uint32_t s, int offline)
{
    static int offline_out;         /* offline (this PC alone, nothing to agree): calls since the humans were out */
    int i, winner = -1, out = 1, late;
    float best = -1.0f;
    if (!N.lobby || !N.match_live || N.fighters <= N.players || N.fighters > MAXP || !cpu_end_on() ||
        MEM32(G_MATCH_PHASE) != 1u || (offline && (N.watching || N.pos < 0)))
        return;
    for (i = 0; i < N.players && out; i++) {
        uint32_t rec = ACTORS + (uint32_t)fslot(i) * STRIDE;
        int gone = offline ? i != N.pos
                 : (N.gone_mask >> i & 1) && N.gone_from[i] && s >= N.gone_from[i] + CPU_END_GONE_STEPS;
        if (!gone && !fighter_out(rec)) out = 0;    /* a human still fights */
    }
    if (offline) {
        offline_out = out ? offline_out + 1 : 0;
        late = offline_out > CPU_END_WAIT;
    } else {
        uint32_t k = s % RING, w = s - CPU_END_WAIT;
        g_cpu_end_tag[k] = out ? s + 1u : 0u;       /* this run's note; a later run of the step replaces it */
        g_cpu_end_match[k] = N.match;
        late = s > CPU_END_WAIT && g_cpu_end_tag[w % RING] == w + 1u && g_cpu_end_match[w % RING] == N.match;
    }
    if (!out) return;
    for (i = N.eight ? 0 : N.players; i < N.fighters; i++) {
        uint32_t rec = ACTORS + (uint32_t)i * STRIDE;
        float h = MEMF(rec + F_HEALTH_NOW), top = MEMF(rec + F_HEALTH_TOP), share;
        if (fighter_out(rec)) continue;
        share = top > 0.0f && h == h ? h / top : 0.0f;
        if (share > best) { best = share; winner = i; }
    }
    if (winner < 0) return;                         /* every CPU fighter is out too: the game decides */
    for (i = 0; i < N.fighters; i++) {
        uint32_t rec = ACTORS + (uint32_t)i * STRIDE;
        int held = MEM32(rec + F_STATE_WORD) != STATE_FREE || cpu_end_mode() == 2;
        if (i == winner || fighter_out(rec) || (held && !late)) continue;
        /* build 113: a Team match (Team rooms with CPU partners, a Team Tower floor): the winner's partner stays up,
         * only the other side goes down */
        if (N.report_m.type == ONLINE_MODE_TEAM && N.fighters == 4 && (i >> 1) == (winner >> 1)) continue;
        if (N.eight && N.side_of[i] >= 0 && N.side_of[i] == N.side_of[winner]) continue;
        MEMF(rec + F_HEALTH_NOW) = 0.0f;
        MEMF(rec + F_HEALTH_SHARE) = 0.0f;
        MEM8(rec + F_KO_FALL) = 1;      /* the plain knockout fall */
        /* the game's decision names the last fighter put out's primary opponent (+0) as the winner, and
         * its record of each knockout that fighter as the one who won it: the winner, for every one */
        MEM32(rec) = ACTORS + (uint32_t)winner * STRIDE;
        fighter_set_state(rec, STATE_KNOCKED_OUT);
        if (!N.resim)
            fprintf(stderr, "[NETPLAY] only CPU fighters are left: fighter %d knocked out at step %u; fighter %d "
                    "(the most health, %.0f%%) wins%s\n", i + 1, s, winner + 1, (double)(best * 100.0f),
                    held ? " (not waiting any longer for a free stance: the humans were out 300 steps ago)" : "");
    }
}

/* Build 76: the fight overlays (fight_hud.c: the PERFECT banner, the name tags) see every match and every
 * step through these two hooks, offline too, after this file's own work: a rollback done in the step is
 * then already in the state they read. They only read. (Called from here and not from recomp_manual.c,
 * whose every change makes the generated code stale.) */
static void match_start_body(void);
void netplay_on_match_start(void)
{
    match_start_body();
    fight_hud_match_start();
}

static void match_start_body(void)
{
    InterlockedExchange(&g_phase_stale, 0);     /* a new fight: the phase is the game's again */
    start_countdown_match_start();
    if (!N.lockstep) { if (soak_depth()) soak_match_start(); return; }
    cpu_level_apply();          /* the room's CPU level, before the brains load */
    g_cp_stale = 1;
    g_ndynvb = 0;
    rbm_reset();        /* the last match's line, if it never said "off for the rest" (B3, G2) */
    if (g_fight_waits.steps > 1) {      /* build 78: a rematch counts its own pacing */
        fight_waits_log();
        memset(&g_fight_waits, 0, sizeof(g_fight_waits));
    }
    EnterCriticalSection(&g_cs);
    N.match_count++;
    N.match = mix32(N.session ^ (N.match_count * 0x9E3779B9u));   /* the same on every PC, new per match */
    N.step = 0;
    memset(&g_conn, 0, sizeof(g_conn));     /* build 109: this match's connection facts */
    R.f_holds = R.f_resumed = R.f_stopped = 0;  /* build 110: the fight resume's */
    R.f_held_ms = R.f_cut_ms = 0;
    R.f_end[0] = 0;
    InterlockedExchange(&R.lost, 0);
    /* every match of a START is reported on its own (the results screen's rematch runs a
     * second match without a new START): the key gets the match's number */
    if (N.lobby && N.match_live && N.fighting_seen && !N.reported && !N.watching)   /* build 111: say so in the log */
        fprintf(stderr, "[NETPLAY] the last match (%s) was fought but never reported\n", N.report_key);
    if (N.report_key[0]) {
        char *dash = strchr(N.report_key, '-');
        if (dash && (dash = strchr(dash + 1, '-')) != NULL) *dash = 0;
        snprintf(N.report_key + strlen(N.report_key), sizeof(N.report_key) - strlen(N.report_key), "-%u",
                 (unsigned)N.match_count);
    }
    N.reported = N.fighting_seen = N.start_reported = 0;
    N.eight_left = 0;
    N.streak_counted = 0;
    N.decided_alone = 0;
    InterlockedExchange(&N.on_results, 0);      /* a rematch's fight: the results are behind */
    disarm_crash_report();
    memset(N.latest_local, 0, sizeof(N.latest_local));
    N.local_last = 0;
    N.desync = 0;
    if (N.match_live) N.match_seen = 1;
    N.final_step = N.hash_sent = N.updates = 0;
    N.rb_on = N.rb_ref_due = N.resim = N.predicting = N.rb_fought = 0;
    N.rb_decided_step = 0;
    memset(N.used_tag, 0, sizeof(N.used_tag));
    memset(g_sync_match, 0, sizeof(g_sync_match));
    netsync_reset(&g_sync);
    memset(N.hash_tag, 0, sizeof(N.hash_tag));
    memset(N.snap, 0, sizeof(N.snap));
    LeaveCriticalSection(&g_cs);
    rollback_reset();
    /* From the load on, not from the first step: a START pressed while the venue loads or the
     * fighters' intro runs (players press it to skip the intro) paused that game before its
     * first step, and the others waited for it until they gave up (seen on The Pit, whose load is
     * the longest). */
    fight_input();
    N.load_done = 1;
    if (N.watching && N.players >= 4 && N.lockstep) assign_input(1);  /* build 84: a watcher's pad off every port */
    fprintf(stderr, "[NETPLAY] match %08X starts in lockstep (%d players, delay %d); loaded in %.1f s since the START%s\n",
            N.match, N.players, N.delay, N.start_tick ? (GetTickCount64() - N.start_tick) / 1000.0 : -1.0,
            N.watching ? " (watching)" : "");
    if (N.lobby && N.match_live && N.report_key[0] && !N.watching) {
        N.start_reported = 1;
        ac_match_begin(N.report_key, reported_fight_runs);
        report_event("start", 0, 0, 0);
        arm_crash_report();
    }
    log_contiguous("at the match start");
}

void netplay_on_pad_pass(void) {}

/* Under g_cs: a STEPS packet of this PC's entries first..last into p, with the trailer (build 109, the resend
 * window at g_steps_match); returns its length. */
static int steps_packet(uint8_t *p, uint32_t first, uint32_t last)
{
    uint32_t s;
    int count = 0, local = N.pos, n, i, acks = 0;
    p[0] = P_STEPS;
    put32(p + 1, N.match);
    put32(p + 5, last);
    for (s = first; s <= last && count < RESEND_MAX; s++) {
        uint32_t k = s % RING;
        if (N.in_tag[local][k] == s + 1)
            memcpy(p + 10 + count * ENTRY, N.in[local][k], ENTRY);
        else
            memset(p + 10 + count * ENTRY, 0, ENTRY);
        count++;
    }
    p[9] = (uint8_t)count;
    n = 10 + count * ENTRY;
    p[n] = ACK_MARK;
    for (i = 0; i < N.players && i < MAXP; i++) {
        if (i == local || (N.gone_mask >> i & 1)) continue;
        p[n + 2 + acks * 5] = (uint8_t)i;
        put32(p + n + 3 + acks * 5, have_of(i));
        acks++;
    }
    p[n + 1] = (uint8_t)acks;
    return n + 2 + acks * 5;
}

static void send_steps(uint32_t last)
{
    uint8_t p[1 + 9 + RESEND_MAX * ENTRY + 2 + 5 * MAXP];
    uint32_t first = last >= REDUNDANT ? last - REDUNDANT + 1 : 1, lo = first, end = last;
    ULONGLONG now = GetTickCount64();
    int i, len, behind = -1;
    EnterCriticalSection(&g_cs);
    /* build 109: a player whose entries stop before this window and whose count stands still lost some: from
     * the oldest one it lacks, once every RESEND_GAP_MS */
    if (now - g_last_resend >= RESEND_GAP_MS)
        for (i = 0; i < N.players && i < MAXP; i++) {
            uint32_t h = g_peer_ack[i];
            if (i == N.pos || (N.gone_mask >> i & 1) || !g_peer_acks[i] || g_peer_ack_match[i] != N.match) continue;
            if (h + 1 < lo && h < last && g_peer_ack_seen[i] >= g_peer_ack_at[i] + ACK_STUCK_MS &&
                now - g_peer_ack_seen[i] < ACK_FRESH_MS) { lo = h + 1; behind = i; }
        }
    if (lo < first) {
        static unsigned told;
        if (last - lo + 1 > RESEND_MAX) end = lo + RESEND_MAX - 1;
        len = steps_packet(p, lo, end);
        g_last_resend = now;
        g_conn.resends++;
        g_conn.resent += end - lo + 1;
        LeaveCriticalSection(&g_cs);
        if (told++ < 40 || told % 100 == 0)
            fprintf(stderr, "[NETPLAY] resend: player %d has this PC's entries only up to %u (step %u here, still %.1f s): "
                    "entries %u..%u again (%u resends so far)\n", behind + 1, lo - 1, last,
                    (now - g_peer_ack_at[behind]) / 1000.0, lo, end, told);
        send_data(p, len);
        if (end == last) return;    /* the newest are in it too */
        EnterCriticalSection(&g_cs);
    }
    len = steps_packet(p, first, last);
    LeaveCriticalSection(&g_cs);
    send_data(p, len);
}

/* ---- the crowd, the same on every PC ------------------------------------------------------------
 *
 * The arena's spectators start animating while the match loads, at host timing, and one of the
 * generators they draw from (0x33DB5C) is seeded from the wall clock at boot, so each PC's crowd
 * leaves the loading window in a state of its own. Through the crowd's record table that reaches
 * the fight as catches, holds and weapon offers, which parted the lockstep. At the first fight step
 * every PC therefore restarts the crowd the way the game does at a match start on a loaded arena
 * (sub_00080880), from shared seeds, and evens out what that restart leaves alone. From then on the
 * crowd updates once a step on every PC. docs/research/crowd-lockstep-reset.md (recipe a, G1). */
extern void sub_000AA0D0(void);     /* generator seed: ecx = generator, two words */
extern void sub_0002A720(void);     /* the global generator 0x33DB5C from one word */
extern void sub_00080880(void);     /* the crowd's match-start restart: ecx = manager */
extern void sub_0007F030(void);     /* publishes the spectators' records: ecx = manager */
extern void sub_0007D240(void);     /* resets one member's state: ecx = member */
extern void sub_0007F3D0(void);     /* crowd intensity: ecx = manager, one float */
extern void sub_0007F6E0(void);     /* deals the next idle state by quota: ecx = manager, returns it */
extern void sub_0007D2F0(void);     /* starts a member's clip: ecx = member, state, -1 */
extern void sub_0007D560(void);     /* samples a member's pose: ecx = member, 0 */

#define CROWD_VTABLE    0x0029EBE8u
#define GLOBAL_GEN      0x0033DB5Cu     /* 6 words; the crowd and other, host-timed users draw it */

/* The crowd's own copy of the global generator for the match (crowd_reset makes it from the match
 * seed); netplay_crowd_update swaps it in around every crowd update, so draws elsewhere at host
 * timing cannot reach the crowd. */
static uint32_t g_crowd_gen[6];
static int g_crowd_gen_on;
#define CROWD_MANAGER   0x0002B9F0u     /* the manager inside the arena object */

static void guest_call(void (*fn)(void), uint32_t ecx, int nargs, const uint32_t *args)
{
    uint32_t sp = g_esp;
    int i;
    g_esp = (sp - 0x80u) & ~3u;         /* below the hook's frame */
    for (i = nargs - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, 0u);                  /* a return address the lifted ret only pops */
    g_ecx = ecx;
    fn();
    g_esp = sp;                         /* whatever the callee popped */
}

/* ---- created fighters' skeletons, posed in the step -----------------------------------------------
 *
 * A created fighter's model (the pad's CP-Fighter object, vtable 0x298B18) has +0xABB4 bit 0 set and
 * poses the skeleton at *(+0x9D0) through its own animation controller at +0x8B0. That controller's
 * pose pass (sub_00097F90, a virtual method: the animation sample sub_000230A0, the world matrices
 * sub_00024070, the attachments sub_000252A0) runs only from the render traversal, once per drawn
 * frame, and the fight step reads the joints (+0xDC.. of the fighter record, sub_001A7610 ->
 * sub_000445A0 -> sub_0009EC10) from whatever pose it left. So the joints a step saw depended on
 * how many frames each PC drew and when (measured with one copy unpaced: created fighters desynced
 * 4 of 4 matches, stock fighters 0 of 4; docs/research/created-fighter-online.md, section 7). In a
 * lockstep fight every PC now runs that pass for each created fighter at the start of every step,
 * so the step reads a pose made from the simulation alone. The render's own passes still run (the
 * model is drawn from them; skipping them hid the fighters), and the measurement says they leave
 * nothing the next step's pass does not redo. RECOMP_NETPLAY_CP_EVAL=game (tests): as the game. */
extern void sub_00097F90(void);
#define CP_MODEL_VTABLE 0x00298B18u
#define CP_ALT_CONTROL  0x8B0u
#define CP_ALT_FLAGS    0xABB4u
static uint32_t g_cp_ctrl[4];
static int g_cp_ctrls;
static uint32_t g_cp_ctrl_match;

#define CP_CTRL_MODEL   0x11Cu      /* the controller's EAGL model (sub_00027B80 draws it) */

static int cp_eval_in_step(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_NETPLAY_CP_EVAL");
        on = !(e && !strcmp(e, "game"));
    }
    return on;
}

static int cp_draw_in_step(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_NETPLAY_CP_DRAW");
        on = e && !strcmp(e, "on");
    }
    return on;
}

static void cp_collect(void)
{
    int pad;
    g_cp_ctrls = 0;
    for (pad = 0; pad < 4; pad++) {
        uint32_t obj = created_fighter_model(pad);
        if (obj && MEM32(obj) == CP_MODEL_VTABLE && (MEM32(obj + CP_ALT_FLAGS) & 1u))
            g_cp_ctrl[g_cp_ctrls++] = obj + CP_ALT_CONTROL;
    }
    g_cp_ctrl_match = N.match;
    g_cp_stale = 0;
    if (g_cp_ctrls) {
        uint32_t m = MEM32(g_cp_ctrl[0] + CP_CTRL_MODEL);
        fprintf(stderr, "[NETPLAY] created fighters: %d skeleton(s) posed in the step (match %08X; model %08X, %u parts, "
                "drawn in the step: %s)\n", g_cp_ctrls, N.match, m, m >= GUEST_WINDOW_LO && m < GUEST_WINDOW_HI ? MEM32(m + 4u) : 0u,
                cp_draw_in_step() ? "yes" : "no");
    }
}

/* At the start of every step of a lockstep fight: each created fighter's pose pass, once. Also in
 * the steps a rollback runs again (and in the offline rollback soak): nothing is drawn there, so
 * without it a re-run's steps read the pose the load put back, or the one the step before left,
 * instead of the one the first run read (rollback-plan-2026-11.md, fifth round). */
static void cp_pose_in_step(void)
{
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    double fp[8];
    int fp_top = g_fp_top, i;
    uint16_t fp_cw = g_fp_control_word;
    LARGE_INTEGER t0, t1;
    int bound;
    if (!(N.lockstep || (soak_depth() && N.rb_on)) || !cp_eval_in_step()) return;
    if (g_cp_stale || g_cp_ctrl_match != N.match) cp_collect();
    if (!g_cp_ctrls) return;
    QueryPerformanceCounter(&t0);
    bound = rollback_device_bindings();
    memcpy(fp, g_fp_stack, sizeof(fp));
    for (i = 0; i < g_cp_ctrls; i++) {
        /* The pass ends in the controller's model update (sub_00027B80, its tail jump), which ends in
         * EAGL's model draw sub_00114C80(ecx = the model at +0x11C): for each of the model's parts
         * (count +4, array +0xC, 0x10 each) the material set-up and the part's command list
         * (sub_00114FE0: the commands' own handlers, D3D calls among them). That is drawing: it binds
         * the model's textures and palettes (the count wrap of 7cd9c19) and was most of a created
         * fighter's rollback cost (about 5.8 ms per rollback for each, against 1.2-1.7 ms with stock
         * fighters, build 46). The step reads the skeleton (sub_000230A0 / sub_00024070 above it), and
         * the render traversal's own pass draws the model in the frame, so the step's pass runs with
         * the part count at 0 for its duration: the same pass, every matrix the same, no part drawn.
         * RECOMP_NETPLAY_CP_DRAW=on (tests): the parts drawn in the step as before. */
        uint32_t ctrl = g_cp_ctrl[i], model = MEM32(ctrl + CP_CTRL_MODEL), parts = 0;
        int hide = cp_draw_in_step() == 0 && model >= GUEST_WINDOW_LO && model < GUEST_WINDOW_HI;
        if (hide) { parts = MEM32(model + 4u); MEM32(model + 4u) = 0; }
        guest_call(sub_00097F90, ctrl, 0, NULL);
        if (hide) MEM32(model + 4u) = parts;
    }
    QueryPerformanceCounter(&t1);
    if (N.resim) { N.rbm.ms_pose += qpc_ms(t0, t1); N.rbm.poses++; }
    else { N.rbm.ms_pose_step += qpc_ms(t0, t1); N.rbm.poses_step++; }
    if (!bound && rollback_device_bindings()) N.rbm.pose_binds++;
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
}

/* The crowd's update (vtable+8 of the crowd manager, called only indirectly by the arena), as
 * recomp_lookup_manual hands it out: in a lockstep fight it draws from the crowd's copy of the
 * global generator. */
extern void sub_00081170(void);
/* Build 112: in an online room the spectators hand out no weapons in a game update without a fight step (the venue's
 * intro and loading states, the results): those updates run at each PC's own pace, so a weapon offered there was a
 * slot one PC had and the other had not, or had elsewhere (Faction War crew, fight 2 at Chop Shop: the weapons
 * differed at step 1, desync at step 60). The game's own "no interactions" bit (0x3BE0F4 bit 0, which sub_00080A00 and
 * the offer gate sub_0007EA70 test) is set for such a crowd update and put back after it. RECOMP_NETPLAY_CROWD_OFFERS=all
 * (tests, every copy): as the game. */
static int g_stepped;                   /* a fight step ran in this game update (netplay_on_step; weapon_update) */
#define CROWD_HUSH 0x003BE0F4u
static int crowd_offers_in_step(void)
{
    static int on = -1;
    if (on < 0) on = !(getenv("RECOMP_NETPLAY_CROWD_OFFERS") && !strcmp(getenv("RECOMP_NETPLAY_CROWD_OFFERS"), "all"));
    return on;
}

void netplay_crowd_update(void)
{
    uint32_t real[6], i;
    int hush = N.lobby && !g_stepped && crowd_offers_in_step();
    uint8_t was = MEM8(CROWD_HUSH);
    if (hush) MEM8(CROWD_HUSH) = (uint8_t)(was | 1u);
    if (!N.lockstep || !g_crowd_gen_on) {
        sub_00081170();
    } else {
        for (i = 0; i < 6; i++) { real[i] = MEM32(GLOBAL_GEN + 4u * i); MEM32(GLOBAL_GEN + 4u * i) = g_crowd_gen[i]; }
        sub_00081170();
        for (i = 0; i < 6; i++) { g_crowd_gen[i] = MEM32(GLOBAL_GEN + 4u * i); MEM32(GLOBAL_GEN + 4u * i) = real[i]; }
    }
    if (hush) MEM8(CROWD_HUSH) = (uint8_t)((MEM8(CROWD_HUSH) & ~1u) | (was & 1u));
}

/* The spectators' draw lists. Each member's animation object (member + 0xE0) is "shown" by
 * sub_00084110, which appends it, without looking, to two arrays: the draw list of the crowd
 * renderer at [A+4] (entries +0x130, count +0x220; drawn by sub_00083BD0) and the list at
 * [A+0x10] + 0x510 (entries +0x440, count +0x530; sub_000838E0). "Hide" (sub_00084140) takes it out
 * again. The game pairs them: the match-end cleanup hides every member (sub_00086F40 ->
 * sub_0007E710) before a light restart shows them again (sub_000891A0 -> sub_00080880 ->
 * sub_0007D240). The restart below runs on a crowd that is shown, so without this every spectator
 * was listed, and drawn, once more per match (2-3 identical draws per frame online: faded
 * spectators near the camera looked solid, alpha 0.2 drawn twice is 0.36, and the GPU did the
 * work twice; F9 reports 81db9e, a91ed1, 04723a, 83a66d, 2026-10-28). The lists are render
 * bookkeeping only (read by the renderers at draw time, not by the crowd's update), so taking the
 * members out before the restart puts them back exactly once and leaves the simulation alone. */
#define CROWD_DRAW_CAP  60u     /* entries of either array (0x130..0x220, 0x440..0x530) */
static int crowd_list_ok(uint32_t a) { return a >= GUEST_WINDOW_LO && a < GUEST_WINDOW_HI; }

/* Takes every listed spectator out of (drop != 0), or counts them and their repeats in, both lists. */
static void crowd_draw_lists(uint32_t mgr, uint32_t n, int drop, unsigned *entries, unsigned *repeats)
{
    uint32_t owners[2][16], i, j, k;
    unsigned nown[2] = { 0, 0 };
    static const uint32_t base[2] = { 0x130u, 0x440u }, cnt[2] = { 0x220u, 0x530u };
    if (entries) *entries = 0;
    if (repeats) *repeats = 0;
    for (i = 0; i < n; i++) {           /* the lists the members are on (one renderer per model kind) */
        uint32_t m = MEM32(mgr + 0xA90u + 4u * i), a, o[2];
        int t;
        if (!crowd_list_ok(m)) continue;
        a = m + 0xE0u;
        o[0] = MEM32(a + 4u);
        o[1] = MEM32(a + 0x10u) + 0x510u;
        for (t = 0; t < 2; t++) {
            if (!crowd_list_ok(o[t]) || MEM32(o[t] + cnt[t]) > CROWD_DRAW_CAP) continue;
            for (k = 0; k < nown[t] && owners[t][k] != o[t]; k++) {}
            if (k == nown[t] && nown[t] < 16) owners[t][nown[t]++] = o[t];
        }
    }
    for (j = 0; j < 2; j++)
        for (k = 0; k < nown[j]; k++) {
            uint32_t o = owners[j][k], c = MEM32(o + cnt[j]), out = 0, e, u;
            for (e = 0; e < c; e++) {
                uint32_t v = MEM32(o + base[j] + 4u * e);
                int member = 0, seen = 0;
                for (i = 0; i < n && !member; i++) member = MEM32(mgr + 0xA90u + 4u * i) + 0xE0u == v;
                for (u = 0; u < e && !seen; u++) seen = MEM32(o + base[j] + 4u * u) == v;
                if (entries && member) (*entries)++;
                if (repeats && member && seen) (*repeats)++;
                if (drop && member) continue;               /* the order of the rest is kept */
                MEM32(o + base[j] + 4u * out) = v;
                out++;
            }
            if (drop) MEM32(o + cnt[j]) = out;
        }
}

/* RECOMP_CROWD_SCALE=keep (tests only): every spectator keeps the size its PC drew at load, as before build 112 */
static int crowd_scale_on(void)
{
    static int on = -1;
    if (on < 0) on = !(getenv("RECOMP_CROWD_SCALE") && !strcmp(getenv("RECOMP_CROWD_SCALE"), "keep"));
    return on;
}

extern void sub_000BADA0(void);
static void crowd_reset(uint32_t arena)
{
    uint32_t mgr = arena + CROWD_MANAGER, xml, n, i, args[2];
    unsigned listed = 0, repeats = 0, listed_after = 0, repeats_after = 0;
    int with_text;
    static int crowd_dedupe = -1;   /* RECOMP_CROWD_LISTS=keep (tests only): the old repeated listing */
    if (crowd_dedupe < 0) crowd_dedupe = !(getenv("RECOMP_CROWD_LISTS") && !strcmp(getenv("RECOMP_CROWD_LISTS"), "keep"));
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    double fp[8];
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    if (MEM32(mgr) != CROWD_VTABLE) {
        fprintf(stderr, "[NETPLAY] crowd: no crowd manager at %08X (vtable %08X); left as it is\n", mgr, MEM32(mgr));
        return;
    }
    n = MEM32(mgr + 0x18u);
    xml = MEM32(mgr + 0x24u);
    if (!n || n > 256 || !MEM32(mgr + 0xA90u) || (MEM32(mgr + 0x20u) & 1u)) {
        fprintf(stderr, "[NETPLAY] crowd: not in a state to restart (members %u, flags %08X); left as it is\n",
                n, MEM32(mgr + 0x20u));
        return;
    }
    /* The game's restart re-reads the arena's crowd text; by the first fight step that text can be
     * gone, and then the same restart is done field by field (recipe b). */
    with_text = xml && MEM32(xml + 0xA4u) && (int32_t)MEM32(xml + 0xA8u) > 0;
    memcpy(fp, g_fp_stack, sizeof(fp));
    /* 1. the crowd's own generator, and the global one, from the match's seed */
    args[0] = mix32(N.session ^ 0xC0A7D001u);
    args[1] = mix32(N.session ^ 0x5EED0002u) | 1u;
    N.seed_bypass = 1;
    guest_call(sub_000AA0D0, mgr + 0xE18u, 2, args);
    N.seed_bypass = 0;
    {   /* the crowd's own copy of the global generator, made by the game's own seeding routine */
        uint32_t real[6];
        for (i = 0; i < 6; i++) real[i] = MEM32(GLOBAL_GEN + 4u * i);
        args[0] = mix32(N.session ^ 0x0033DB5Cu);
        guest_call(sub_0002A720, 0, 1, args);
        for (i = 0; i < 6; i++) { g_crowd_gen[i] = MEM32(GLOBAL_GEN + 4u * i); MEM32(GLOBAL_GEN + 4u * i) = real[i]; }
        g_crowd_gen_on = 1;
    }
    /* 2. the game's own restart: states, clip times, variants, offers, intensity. It shows every
     * member again, so they leave the draw lists first (the game hides them at a match's end). */
    crowd_draw_lists(mgr, n, 0, &listed, &repeats);
    if (crowd_dedupe) crowd_draw_lists(mgr, n, 1, NULL, NULL);
    if (with_text) {
        guest_call(sub_00080880, mgr, 0, NULL);
    } else {
        uint32_t recs = MEM32(0x003494E4u);
        for (i = 0; i < n; i++) {
            uint32_t m = MEM32(mgr + 0xA90u + 4u * i), idx;
            if (!m) continue;
            guest_call(sub_0007D240, m, 0, NULL);
            MEM32(m + 0xC8u) = 0xFFFFFFFFu;
            MEM32(m + 0x10u) = MEM32(m);
            idx = MEM32(m + 0x0Cu);
            if (recs && idx != 0xFFFFFFFFu && idx < MEM32(0x003494E0u)) MEM32(recs + idx * 0x34u + 0x30u) = 0xFFFFFFFFu;
        }
        MEM32(mgr + 0xC98u) = 0;
        MEM32(mgr + 0xCD0u) = 0;
        MEM32(mgr + 0xCCCu) = 0xFFFFFFFFu;
        MEM32(mgr + 0xCD4u) = 0;
        MEM32(mgr + 0xC20u) = MEM32(mgr + 0xC24u) = 0x42700000u;     /* 60.0 */
        MEM32(mgr + 0xC2Cu) = 0xBF800000u;                           /* -1.0 */
        MEM32(mgr + 0xC34u) = 0;
        args[0] = 0;                                                  /* 0.0f */
        guest_call(sub_0007F3D0, mgr, 1, args);
        for (i = 0; i < n; i++) {                                     /* member order, as the game deals */
            uint32_t m = MEM32(mgr + 0xA90u + 4u * i), state;
            if (!m || MEM32(m) == 0xCu) continue;
            guest_call(sub_0007F6E0, mgr, 0, NULL);
            state = g_eax;
            args[0] = state;
            args[1] = 0xFFFFFFFFu;
            guest_call(sub_0007D2F0, m, 2, args);
            args[0] = 0;
            guest_call(sub_0007D560, m, 1, args);
        }
    }
    /* 3. what it leaves: the update rotation, each spectator's speed and two timers */
    MEM32(mgr + 0x1Cu) = 0;
    for (i = 0; i < n; i++) {
        uint32_t m = MEM32(mgr + 0xA90u + 4u * i), bits;
        float speed;
        if (!m) continue;
        speed = MEM32(m) == 0xDu ? 0.75f : (float)((int)(mix32(N.session ^ (0xC20D0000u + i)) % 60u) - 30) * 0.01f + 1.0f;
        memcpy(&bits, &speed, 4);
        MEM32(m + 0x68u) = bits;
        MEM8(m + 0xDCu) = 0;
        MEM32(m + 0xD8u) = 0;
        /* Build 112: the spectator's size (+0x11C, sub_0007D2C0), drawn at load by sub_0007E170 from the host-timed global
         * generator: (rand() % 10 - 5) * [0x292378] + [0x289478]. The weapon a spectator holds is placed by it (the slot's
         * hold offset, mgr slot +0x4C, is a constant times this size), so a spectator's weapon lay elsewhere on each PC and
         * the CPUs' weapon targets (brain +0x08..+0x10) parted with it, in lockstep and rollback alike (towersteam-online
         * floor 30: the size 0.97 against 0.98, the offset 3.686 against 3.724). Now drawn from the session, as the speed. */
        if (crowd_scale_on()) {
            float k = MEMF(0x00292378u), c = MEMF(0x00289478u), scale;
            int r = (int)(mix32(N.session ^ (0xC20E0000u + i)) % 10u) - 5;
            scale = (float)((double)r * (double)k + (double)c);
            if (!(scale > 0.5f && scale < 1.5f)) scale = 1.0f;     /* not the constants this was read from: the plain size */
            if (i == 0) {
                static int told;
                if (!told++) fprintf(stderr, "[NETPLAY] crowd sizes from the session: (r - 5) * %g + %g\n", (double)k, (double)c);
            }
            memcpy(&bits, &scale, 4);
            MEM32(m + 0x11Cu) = bits;
        }
    }
    {   /* Build 112: 3. also cleared the records' weapon handles, so a weapon a spectator was holding (made before this
         * step, at each PC's own pace) belongs to nobody now: such slots go, as the game's round-end reset (sub_000BC060)
         * takes every slot (sub_000BADA0). RECOMP_NETPLAY_CROWD_OFFERS=all (tests): kept, as before. */
        uint32_t sl, freed = 0;
        for (sl = 0; crowd_offers_in_step() && sl < 16u; sl++) {
            uint32_t obj = 0x00376144u + sl * 0xD0u + 0xCu, owner = MEM32(obj + 8u);
            if (MEM32(obj + 4u) == 0xFFFFFFFFu || owner < 4u || owner > 0x1000u) continue;
            guest_call(sub_000BADA0, obj, 0, NULL);
            freed++;
        }
        if (freed) fprintf(stderr, "[NETPLAY] crowd: %u weapon(s) spectators held before the first step taken out\n", freed);
    }
    /* 4. the records the fighters read, before the step's first update */
    guest_call(sub_0007F030, mgr, 0, NULL);
    crowd_draw_lists(mgr, n, 0, &listed_after, &repeats_after);
    fprintf(stderr, "[NETPLAY] crowd draw lists: %u spectator entries (%u repeated) before the restart, %u (%u repeated) "
            "after%s\n", listed, repeats, listed_after, repeats_after, crowd_dedupe ? "" : " (RECOMP_CROWD_LISTS=keep)");
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
    fprintf(stderr, "[NETPLAY] crowd restarted for the match (%u spectators, %s)\n", n,
            with_text ? "the game's restart" : "field by field");
}

/* ---- the shared generator, pinned to the step ---------------------------------------------------
 *
 * The object-form generator at 0x39C0E0 is drawn inside the fight step (the camera director) and
 * outside it at host timing: the music/ambience director when an audio voice is idle, the screen
 * transition machine, a render-path effect, animation creation and CArena's update. On The Terror
 * Dome, where it is drawn about once a second, two PCs came out of the loading window three draws
 * apart and the fighters parted by step 31 (docs/research/generator-timescale-desync.md, the lab
 * case). So at the start of every online step, and of every step rollback runs again, every PC
 * seeds it the same way through the game's own seed routine (this = generator, state, odd
 * increment; it writes the 32-float table and the two words, nothing else): whatever was drawn
 * outside the step is gone before the step can read it. */
/* RECOMP_NETPLAY_GEN_PIN=off (tests only): the generator as the game leaves it, to compare */
static int shared_gen_pin(void)
{
    static int on = -1;
    if (on < 0) on = !(getenv("RECOMP_NETPLAY_GEN_PIN") && !strcmp(getenv("RECOMP_NETPLAY_GEN_PIN"), "off"));
    return on;
}
static void shared_gen_reseed(uint32_t step)
{
    uint32_t args[2];
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    double fp[8];
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    memcpy(fp, g_fp_stack, sizeof(fp));
    args[0] = mix32(N.match ^ mix32(step * 0x9E3779B9u ^ SHARED_GEN));
    args[1] = mix32(N.match ^ mix32(step * 0x85EBCA6Bu ^ 0x5EED39C1u)) | 1u;   /* the increment stays odd */
    N.seed_bypass = 1;
    defjam_test_quiet_seed = 1;     /* not a [TEST-SEED] line a step */
    guest_call(sub_000AA0D0, SHARED_GEN, 2, args);
    defjam_test_quiet_seed = 0;
    N.seed_bypass = 0;
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
}

/* King of the Hill: the fight decided, so the relay can rotate the line: RESULT with the winner's
 * room slot, or WINNER_DRAW. The phase word alone missed fights that end without the decided
 * phases: both fighters killed by the venue (result code 0x1105, "everybody out", a draw) went from
 * phase 1 straight to the summary, no RESULT went out and the hill stood at "fighting" (three-copy
 * test, 2026-10-25). The game's own result record (docs/research/match-end-state.md: the history
 * ring and its code) says it in every case; a code without the decisive bit is an elimination
 * along the way. Also when the fight went on offline (one report decides after 10 s). `final`: the
 * game has left the fight; with nothing decisive recorded it counts as a draw, so the hill moves on. */
/* Team Tower Online: a floor's RESULT is the side that won (0 the players, 1 the CPUs, a draw), from towers.c's own
 * reading of the 2 vs 2 decision, with the steps and the sides' health; a floor this PC saw desync, or left with no
 * decision, is void (fought again, relay/tower.go). */
static void tower_check_result(int final)
{
    int side = -2, health = -1, cpu_health = -1;
    unsigned steps = 0;
    int winner;
    if (!towers_online_result(&side, &health, &cpu_health, &steps, final) && !final && !N.desync) return;
    winner = N.desync || side == -2 ? TOWERNET_WINNER_VOID : side < 0 ? (int)WINNER_DRAW : side;
    EnterCriticalSection(&g_cs);
    N.koth_done = 1;
    N.koth_tries = 0;
    N.koth_sent = 0;
    N.koth_winner = winner;
    N.tower_res_on = 1;
    N.tower_res_steps = steps;
    N.tower_res_health[0] = (uint8_t)(health >= 0 && health <= 100 ? health : 255);
    N.tower_res_health[1] = (uint8_t)(cpu_health >= 0 && cpu_health <= 100 ? cpu_health : 255);
    LeaveCriticalSection(&g_cs);
    fight_waits_log();
    fprintf(stderr, "[NETPLAY] tower floor: %s (side %d at step %u, health %d%% / %d%%%s); sending RESULT %d" "\n",
            winner == TOWERNET_WINNER_VOID ? (N.desync ? "void: this PC saw the floor desync" : "void: no decision") :
            winner == (int)WINNER_DRAW ? "a draw" : side == 0 ? "the team won" : "the CPUs won", side, steps, health, cpu_health,
            final ? ", the game left the fight" : "", winner);
}

static void koth_check_result(int final)
{
    uint32_t phase, count, code = 0, w = 0xFFFFFFFFu;
    int winner = -1;
    const char *how = "";
    /* match_seen: this START's match is set up (the last one's phase and records linger until then) */
    if (!N.lobby || !(N.koth_match || N.set_match) || !N.match_live || !N.match_seen || N.koth_done || N.resim ||
        N.watching) return;     /* a hill watcher (build 70) reports nothing */
    if (!final && N.lockstep && N.rb_on && N.step > N.final_step) return;  /* the state may come from a prediction */
    phase = MEM32(G_MATCH_PHASE);
    if (phase == 1u) N.koth_fought = 1;
    if (!N.koth_fought) return;
    if (N.tower_match) { tower_check_result(final); return; }
    if (N.set_match && N.it_enforce && illegal_tech_voided(NULL, NULL, NULL, NULL)) {
        it_void_result();       /* illegal tech, stage 2: the game is void, the same one is played again */
        return;
    }
    if (N.rot_match) {
        /* FFA rotation: who is put out when (the game marks a fighter it puts out as ended, +0x932 bit
         * 0x200, as report_missed_result reads it), for the finishing order the relay rotates the line by */
        int k;
        for (k = 0; k < N.players && k < MAXP; k++)
            if (!N.rot_out[k] && (MEM16(ACTORS + (uint32_t)k * STRIDE + F_DEFEAT_WORD) & 0x200u)) {
                N.rot_out[k] = ++N.rot_outs;
                fprintf(stderr, "[NETPLAY] FFA rotation: player %d is out (%d of %d)\n", k + 1, N.rot_outs, N.players);
            }
    }
    count = MEM32(G_RESULT_COUNT);
    if (count && count <= RESULTS_MAX) code = MEM16(G_RESULTS + (count - 1u) * 0x10u + 0xEu);
    if ((code & 1u) && (code & 4u)) {
        winner = (int)WINNER_DRAW;
        how = "a draw";
    } else if ((code & 1u) || (phase >= 2u && phase <= 3u)) {
        /* the winner slot is written with the decision; wait for it if only the record says so */
        if (phase == 3u) w = MEM32(G_MATCH_WINNER);
        else if (phase == 2u || (MEM32(G_MATCH_FLAGS) & 8u)) w = MEM32(G_MATCH_TWIN);
        else if (!final) return;
        winner = w < (uint32_t)N.players && w < MAXP ? N.start_slots[w] : (int)WINNER_DRAW;
        how = winner == (int)WINNER_DRAW ? "no winner slot" : "won";
    } else if (final) {
        winner = (int)WINNER_DRAW;
        how = "left the fight with no result recorded, counted as a draw";
    } else {
        return;
    }
    EnterCriticalSection(&g_cs);
    if (N.rot_match) {
        /* the finishing order, best first: the winner, those never put out (by position), then the
         * ones put out, the last one first */
        int k, o, n = 0;
        if (winner != (int)WINNER_DRAW) N.koth_order[n++] = (uint8_t)winner;
        for (k = 0; k < N.players && k < MAXP && n < MAXP; k++)
            if (!N.rot_out[k] && N.start_slots[k] != winner) N.koth_order[n++] = (uint8_t)N.start_slots[k];
        for (o = N.rot_outs; o >= 1; o--)
            for (k = 0; k < N.players && k < MAXP && n < MAXP; k++)
                if (N.rot_out[k] == o && N.start_slots[k] != winner) N.koth_order[n++] = (uint8_t)N.start_slots[k];
        N.koth_order_n = n;
    }
    N.koth_done = 1;
    if (N.koth_match) {
        N.koth_results = 1;     /* the winner's scene, the summary and the results follow, until the menu */
        N.hill_decided_at = GetTickCount64();
        N.hill_force_at = 0;
        N.hill_summary = N.hill_menu = 0;
    }
    N.koth_tries = 0;
    N.koth_sent = 0;
    N.koth_winner = winner;
    LeaveCriticalSection(&g_cs);
    fight_waits_log();
    fprintf(stderr, "[NETPLAY] %s: the fight is decided (%s; code %04X, phase %u), winner %s %d; sending RESULT\n",
            N.rot_match ? "FFA rotation" : N.koth_match ? "King of the Hill" : "ranked set", how, (unsigned)code, (unsigned)phase, winner == (int)WINNER_DRAW ? "none, slot" : "room slot", winner);
}
/* A player's own controller dropped mid-fight and the game showed "Controller Disconnected"
 * (port 2) that START could not close (players' report, 2026-10-26). Our input layer never
 * unplugs a port (a lost pad reads as a pad at rest), so this logs when the title itself sees a
 * room port unplugged (the XAPI handle sub_001EB960 tests) and tells the player when the PC's
 * last controller goes and comes back. */
#define G_PAD_HANDLE(port) (0x3C9340u + (uint32_t)(port) * 0x90u)
int xbox_HostInputSlotInfo(int slot, char *name, int size);
static void watch_pads(void)
{
    static int had_pad = -1;
    static unsigned told;
    unsigned gone = 0;
    int i, pads = 0;
    if (!N.lobby || !N.match_seen) { had_pad = -1; told = 0; return; }
    for (i = 0; i < 4; i++)
        if (xbox_HostInputSlotInfo(i, NULL, 0) & 1) pads++;
    for (i = 0; i < 4; i++)
        if (!cpu_slot(i) && !MEM32(G_PAD_HANDLE(i))) gone |= 1u << i;
    if (gone != told) {
        fprintf(stderr, "[NETPLAY] the game sees ports %X unplugged (this PC is player %d; lockstep %d, live %d, step %u)\n",
                gone, N.pos + 1, (int)N.lockstep, N.match_live, (unsigned)N.step);
        told = gone;
    }
    if (had_pad == 1 && !pads) {
        fprintf(stderr, "[NETPLAY] this PC's last controller disconnected during an online match\n");
        toast(10000, "Your controller disconnected: reconnect it to keep fighting.");
    }
    if (had_pad == 0 && pads) toast(4000, "Controller connected again.");
    had_pad = pads > 0;
}

/* The fight's first step waits until the versus screen has been up VS_MIN_MS: with an instant load
 * it covered the venue intro (the fighters walking in, the announcer) and was gone in a moment.
 * Nothing of the fight has run yet, so the state is the same on every PC; the others wait for this
 * PC's entries as for a slower load (START_LIMIT_MS). RECOMP_VERSUS_HOLD=0 turns it off (tests). */
static void versus_hold(void)
{
    static int off = -1;
    ULONGLONG start = N.vs_start;
    if (off < 0) off = getenv("RECOMP_VERSUS_HOLD") && !strcmp(getenv("RECOMP_VERSUS_HOLD"), "0");
    if (off || N.step != 0 || N.resim || !N.lobby || !start) return;
    while (N.lockstep && N.match_live && N.vs_start == start && GetTickCount64() - start < VS_MIN_MS)
        WaitForSingleObject(N.arrived, 10);
}

/* RECOMP_NETPLAY_STEPLOG (tests): the fighter records, the match globals (0x3B8F28..0x3B9074), the
 * fight's weapon table (0x3BE778, 16 x 0xA4) and the weapon manager (0x376144) of the last STEPLOG_RING
 * steps, kept in memory and written to logs/desync-<match>-p<position>.bin when this PC sees a desync,
 * so the copies' files show the first step and the very fields where they parted (the checksum covers
 * six fields a fighter). Each record: u32 step, then the ranges' bytes in this order. */
static uint32_t weapon_hash(void);      /* the weapon manager, below with its update */
#define WEAPON_MANAGER 0x00376144u
#define WEAPON_TABLE     0x003BE778u    /* the fight's weapon entries, 16 x 0xA4 (weapon-position-timing.md) */
#define WEAPON_TABLE_END 0x003BF1B8u
static unsigned g_weapon_waits;
static unsigned g_weapon_idle;          /* weapon manager updates left out: no fight step in their game update */
#define STEPLOG_RING 256
static uint32_t k_steplog_ranges[][2] = {     /* 8-way: [0] is the records, filled in at use */
    { 0, 0 }, { 0x003B8F28u, 0x003B9074u }, { 0x003BE778u, 0x003BF1B8u },
    { 0x00376144u, 0x00376E70u },
};
#define STEPLOG_BYTES (MAXP * STRIDE + (0x003B9074u - 0x003B8F28u) + (0x003BF1B8u - 0x003BE778u) + \
                       (0x00376E70u - 0x00376144u))
static uint8_t *g_steplog;
static uint32_t g_steplog_step[STEPLOG_RING], g_steplog_dumped;

static void steplog_keep(uint32_t s)
{
    uint8_t *at;
    uint32_t i, r, n = 0;
    if (!g_steplog && !(g_steplog = (uint8_t *)malloc((size_t)STEPLOG_RING * STEPLOG_BYTES))) return;
    at = g_steplog + (size_t)(s % STEPLOG_RING) * STEPLOG_BYTES;
    k_steplog_ranges[0][0] = ACTORS; k_steplog_ranges[0][1] = ACTORS + MAXP * STRIDE;   /* 8-way: all eight */
    for (r = 0; r < sizeof(k_steplog_ranges) / sizeof(k_steplog_ranges[0]); r++)
        for (i = k_steplog_ranges[r][0]; i < k_steplog_ranges[r][1]; i++) at[n++] = MEM8(i);
    g_steplog_step[s % STEPLOG_RING] = s;
    if (N.desync && g_steplog_dumped != N.match) {     /* the game thread writes it, once per match */
        char path[96];
        FILE *f;
        uint32_t first = s >= STEPLOG_RING ? s - STEPLOG_RING + 1 : 1, t;
        g_steplog_dumped = N.match;
        snprintf(path, sizeof(path), "logs\\desync-%08X-p%d.bin", N.match, N.pos + 1);
        if ((f = fopen(path, "wb")) != NULL) {
            for (t = first; t <= s; t++) {
                if (g_steplog_step[t % STEPLOG_RING] != t) continue;
                fwrite(&t, 4, 1, f);
                fwrite(g_steplog + (size_t)(t % STEPLOG_RING) * STEPLOG_BYTES, 1, STEPLOG_BYTES, f);
            }
            fclose(f);
            fprintf(stderr, "[NETPLAY] the last %u steps' fighter records are in %s\n", s - first + 1, path);
        }
    }
}

static void hill_stop_watching(const char *why);
#define HILL_BEHIND_STEPS (60u * 25u)   /* build 70: a hill watcher this far behind the fighters stops watching */

/* RECOMP_TEST_SPEC_STOP_STEP=<n> (tests): the spectator stops watching at step n of the first match it
 * watches, as with START (the test copies' pads cannot press it at a given step). */
static int spec_test_stop(uint32_t s)
{
    static int at = -1, done;
    if (at < 0) at = getenv("RECOMP_TEST_SPEC_STOP_STEP") ? atoi(getenv("RECOMP_TEST_SPEC_STOP_STEP")) : 0;
    if (at <= 0 || done || s != (uint32_t)at) return 0;
    done = 1;
    fprintf(stderr, "[NETPLAY] tests: the spectator presses START at step %u\n", s);
    return 1;
}

static volatile LONG g_spec_stop_req;       /* ESC on the spectator's keyboard: its ENTER is the chat's, not START */
void netplay_spectate_stop(void) { InterlockedExchange(&g_spec_stop_req, 1); }

static void netplay_spectate_stop_clear(void) { InterlockedExchange(&g_spec_stop_req, 0); }

/* START pressed on this PC's own controller (an edge), or ESC: a spectator stops watching with it. */
static int spec_stop_pressed(void)
{
    XBOX_INPUT_STATE st;
    int down;
    if (InterlockedExchange(&g_spec_stop_req, 0)) return 1;
    memset(&st, 0, sizeof(st));
    down = xbox_HostInputGetLocalState(&st) == ERROR_SUCCESS && (st.Gamepad.wButtons & 0x0010);
    if (down && !N.spec_start_down) { N.spec_start_down = 1; return 1; }
    if (!down) N.spec_start_down = 0;
    return 0;
}

/* Spectator mode, step s (its checksum taken): compare it with the players', then wait for every
 * player's entry of the step. Never a give-up that counts for anyone: a feed that stops only stops
 * the watching, and this PC leaves the fight for the room (spec_tick), as when START stops it. */
/* After a stop for late entries (and before the fight's first steps): wait until every player's entry
 * of step s + spec_buffer_steps() is here, at most SPEC_FILL_MS, and not once the match is decided (the
 * feed ends there). */
static void spec_fill(uint32_t s)
{
    int view = viewer_buffer_steps(s);
    uint32_t want = s + (uint32_t)(view ? view : spec_buffer_steps());
    ULONGLONG since = GetTickCount64(), limit = view ? (ULONGLONG)view * 25u : SPEC_FILL_MS;    /* 60 steps: a second, and half more */
    LARGE_INTEGER t0, t1;
    int full = 0;
    if (!g_spec_play.fill_due || want == s) return;
    g_spec_play.fill_due = 0;
    if (N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u) return;
    QueryPerformanceCounter(&t0);
    while (N.lockstep && GetTickCount64() - since < limit) {
        int i;
        full = 1;
        EnterCriticalSection(&g_cs);
        for (i = 0; i < N.players; i++) if (!spec_entry(i, want, NULL)) full = 0;
        LeaveCriticalSection(&g_cs);
        if (full || viewer_feed_ended()) break;
        WaitForSingleObject(N.arrived, 4);
        if (spec_stop_pressed()) {
            fprintf(stderr, "[NETPLAY] watching: stopped with START at step %u\n", s);
            InterlockedExchange(&N.lockstep, 0);
            N.spec_quit = 1;        /* spec_tick, between two updates */
            if (N.hill_watch) hill_stop_watching("START");
            toast(8000, N.hill_watch ? "You stopped watching: back to the hill screen." : "You stopped watching: back to the room.");
            break;
        }
    }
    QueryPerformanceCounter(&t1);
    g_spec_play.fills++;
    g_spec_play.fill_ms += qpc_ms(t0, t1);
    if (!full) g_spec_play.fills_short++;
}

/* This PC's checksum of step s against the players'. */
static void spec_own_hash(uint32_t s)
{
    if (s % HASH_EVERY == 0 && N.hash_tag[s % RING] == s + 1) {
        uint32_t k = s % RING;
        unsigned slot = (s / HASH_EVERY) % SPEC_HASHES;
        NetCheck c;
        memset(&c, 0, sizeof(c));
        c.match = N.match; c.step = s; c.hash = N.hash_at[k];
        memcpy(c.parts, N.hash_parts[k], sizeof(c.parts));
        memcpy(c.fields, N.hash_fields[k], sizeof(c.fields));
        memcpy(c.gens, N.hash_gens[k], sizeof(c.gens));
        c.crowd = N.hash_crowd[k];
        c.shared = N.hash_split[k][0]; c.time_scale = N.hash_split[k][1]; c.match_gen = N.hash_split[k][2];
        c.has_parts = c.has_extra = 1;
        EnterCriticalSection(&g_cs);
        g_spec_lh[slot] = c;
        spec_sums_due(s);
        spec_compare(slot);
        LeaveCriticalSection(&g_cs);
    }
}

#define SPEC_OVER_MS 3000

/* The watched fight is over and this PC has not seen its end: to the room, as START does. */
static void leave_watch_over(const char *why)
{
    InterlockedExchange(&N.lockstep, 0);
    N.spec_quit = 1;            /* spec_tick, between two updates */
    fprintf(stderr, "[NETPLAY] watching: left the fight for the room: %s\n", why);
    toast(8000, "The fight is over (%s): back to the room.", why);
}

static void spec_step(uint32_t s)
{
    ULONGLONG since;
    LARGE_INTEGER t0, t1;
    int waited_long = 0, waited = 0;
    spec_own_hash(s);
    if (N.hill_watch && s % 60 == 0 && !N.hill_leave && !N.spec_catch) {
        /* build 70: a hill watcher far behind the fighters (a slow load, a slow PC) drops to the hill screen:
         * the next fight is called before it sees this one end */
        uint32_t ahead = 0;
        int i;
        for (i = 0; i < N.players && i < MAXP; i++)
            if (g_steps_match[i] == N.match && g_steps_last[i] > s && g_steps_last[i] - s > ahead) ahead = g_steps_last[i] - s;
        if (ahead > HILL_BEHIND_STEPS) {
            fprintf(stderr, "[NETPLAY] watching: %u steps behind the fighters at step %u; back to the hill screen\n", ahead, s);
            InterlockedExchange(&N.lockstep, 0);
            hill_stop_watching("too far behind");
            toast(8000, "Too far behind the fight: back to the hill screen.");
            return;
        }
    }
    if (spec_stop_pressed() || spec_test_stop(s)) {
        fprintf(stderr, "[NETPLAY] watching: stopped with START at step %u; leaving the fight for the %s\n", s,
                N.hill_watch ? "hill screen" : "room");
        InterlockedExchange(&N.lockstep, 0);
        N.spec_quit = 1;        /* spec_tick, between two updates */
        if (N.hill_watch) hill_stop_watching("START");
        toast(8000, N.hill_watch ? "You stopped watching: back to the hill screen. The next fight shows again."
                                 : "You stopped watching: back to the room.");
        return;
    }
    if (s <= (uint32_t)N.delay) return;
    since = GetTickCount64();
    QueryPerformanceCounter(&t0);
    for (;;) {
        int ready = 1, i, late = -1;
        ULONGLONG now;
        EnterCriticalSection(&g_cs);
        for (i = 0; i < N.players; i++) if (!spec_entry(i, s, NULL)) { ready = 0; late = i; }
        LeaveCriticalSection(&g_cs);
        if (ready || !N.lockstep) {
            if (ready && waited_long)
                fprintf(stderr, "[NETPLAY] watching: waited %.1f s for player %d's entries at step %u\n",
                        (GetTickCount64() - since) / 1000.0, N.last_late + 1, s);
            if (ready) {
                double ms;
                QueryPerformanceCounter(&t1);
                ms = qpc_ms(t0, t1);
                g_spec_play.steps++;
                if (waited && s > (uint32_t)N.delay + 1 && N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u) {
                    g_spec_play.stalls_after++;     /* after the decision the players no longer predict: */
                    g_spec_play.stall_ms_after += ms;   /* the feed itself slows down, no buffer helps */
                } else if (waited && s > (uint32_t)N.delay + 1) {   /* a stop: the buffer ran dry */
                    g_spec_play.stalls++;
                    g_spec_play.stall_ms += ms;
                    g_spec_play.fill_due = 1;
                }
                spec_fill(s);
            }
            break;
        }
        waited = 1;
        N.last_late = late;
        WaitForSingleObject(N.arrived, 4);
        now = GetTickCount64();
        if (now - since >= 1000) waited_long = 1;
        if (spec_stop_pressed()) {
            fprintf(stderr, "[NETPLAY] watching: stopped with START at step %u; leaving the fight for the %s\n", s,
                    N.hill_watch ? "hill screen" : "room");
            InterlockedExchange(&N.lockstep, 0);
            N.spec_quit = 1;
            if (N.hill_watch) hill_stop_watching("START");
            toast(8000, N.hill_watch ? "You stopped watching: back to the hill screen. The next fight shows again."
                                     : "You stopped watching: back to the room.");
            break;
        }
        if (!N.hill_watch && !(N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u)) {
            /* the players stopped the fight, or it ended without a decision here (one of them left before its first
             * step, or while this PC still loaded): its missing steps never come. Waiting START_LIMIT_MS for them
             * froze the picture for 90 s. SPEC_OVER_MS is for entries still under way. */
            int stopped = leave_over(1);
            if (stopped || (now - since >= SPEC_OVER_MS && g_spec_room_over)) {
                fprintf(stderr, "[NETPLAY] watching: the fight is over at step %u (%s)\n", s, stopped ? "the players stopped it" :
                        "the room is back in its lobby");
                leave_watch_over(stopped ? "the players stopped the game" : "the fight ended");
                break;
            }
        }
        {
            int decided = N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u;
            ULONGLONG limit = STALL_LIMIT_MS;
            {   /* build 110, the fight resume: a fighter whose seat the relay holds; the feed waits for it */
                int ls = late >= 0 && late < MAXP ? N.start_slots[late] : -1;
                ResumeSlot r;
                memset(&r, 0, sizeof(r));
                EnterCriticalSection(&g_cs);
                if (ls >= 0 && ls < ROOMSLOTS) r = R.slot[ls];
                LeaveCriticalSection(&g_cs);
                if (!decided && r.state == RESUME_HELD && r.at >= since && now - r.at < RESUME_FRESH_MS) {
                    ULONGLONG lim = r.deadline + RESUME_MARGIN_MS > since ? r.deadline + RESUME_MARGIN_MS - since : 0;
                    if (lim > limit) limit = lim;
                    if (now - since >= 1000) {     /* the notice, over the last picture presented again */
                        extern void d3d11_translator_present_again(void);
                        static ULONGLONG presented;
                        EnterCriticalSection(&g_cs);
                        snprintf(N.toast, sizeof(N.toast), "Waiting for %s to reconnect (%u s)", player_name(late),
                                 r.deadline > now ? (unsigned)((r.deadline - now + 999) / 1000) : 0u);
                        N.toast_until = now + 1500;
                        LeaveCriticalSection(&g_cs);
                        if (now - presented >= 33) { presented = now; d3d11_translator_present_again(); }
                    }
                }
            }
            if (now - since > (decided ? DECIDED_LIMIT_MS : s <= (uint32_t)N.delay + 1 ? START_LIMIT_MS : limit)) {
                InterlockedExchange(&N.lockstep, 0);
                if (decided) {
                    fprintf(stderr, "[NETPLAY] watching: the match is decided and the players went on (step %u): "
                            "the rest runs on this PC\n", s);
                } else {
                    fprintf(stderr, "[NETPLAY] watching: the feed stopped at step %u (player %d's entries); not "
                            "watching any more, leaving the fight for the %s\n", s, late + 1, N.hill_watch ? "hill screen" : "room");
                    N.spec_quit = 1;
                    if (N.hill_watch) hill_stop_watching("the feed stopped");
                    toast(8000, N.hill_watch ? "The fight's feed stopped: back to the hill screen." : "The match's feed stopped: back to the room.");
                }
                break;
            }
        }
    }
}

/* This PC's own entry for `target` (build 76): the latest poll, once per step, never changed once sent
 * (the others store what arrives). Steps in between that no read committed (none known) get the same poll,
 * so the entries this PC sends stay contiguous. Not in re-runs: their steps are committed already. */
static void commit_local(uint32_t target)
{
    uint32_t t;
    if (N.resim || N.watching || N.pos < 0 || target <= N.local_last) return;
    EnterCriticalSection(&g_cs);
    for (t = N.local_last ? N.local_last + 1 : target; t <= target; t++) {
        uint32_t k = t % RING;
        /* build 77: a step of the start countdown goes out at rest (start_countdown.h), so what the
         * others, the relay's recording and a spectator get is what the fight used */
        if (start_countdown_enabled() && start_countdown_held_at(1, t)) memset(N.in[N.pos][k], 0, ENTRY);
        else memcpy(N.in[N.pos][k], N.latest_local, ENTRY);
        N.in_tag[N.pos][k] = t + 1;
        N.in_match[N.pos][k] = N.match;
    }
    N.local_last = target;
    gone_fill(target);                  /* a gone player's rest entries, once its step is agreed */
    LeaveCriticalSection(&g_cs);
    send_steps(target);
    gone_send();
}

static void step_body(void);
static LARGE_INTEGER g_wait_q0;        /* step_body's wait for the others' entries began (0: none this step) */

/* RECOMP_TEST_BLAZIN=<n> (tests): every n-th step of the fight the momentum meter of each fighter without BLAZIN' is
 * filled through the game's own gain (cheats.c max_blazin, which is off online), the same step on every PC and again in
 * a re-run; RECOMP_TEST_BOT_STICK's right stick then starts it. */
extern void sub_001A5190(void);         /* momentum gain (record, amount); cdecl, a float comes back in st(0) */
static void test_blazin_step(void)
{
    static int every = -1;
    long long step = defjam_test_current_step();
    uint32_t slot;
    if (every < 0) every = getenv("RECOMP_TEST_BLAZIN") ? atoi(getenv("RECOMP_TEST_BLAZIN")) : 0;
    if (every <= 0 || step < 420 || step % every || MEM32(G_MATCH_PHASE) != 1u) return;
    for (slot = 0; slot < (uint32_t)N.fighters && slot < MAXP; slot++) {
        uint32_t args[2] = { ACTORS + slot * STRIDE, 0x447A0000u /* 1000.0 */ };
        uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
        int fp_top = g_fp_top;
        if (MEM8(args[0] + 0x93Eu) & 3u) continue;
        guest_call(sub_001A5190, g_ecx, 2, args);
        g_eax = eax; g_ecx = ecx; g_edx = edx; g_fp_top = fp_top;
    }
}

void netplay_on_step(void)
{
    g_stepped = 1;
    step_body();
    fight_hud_step();
}

static void step_run(void);
extern void defjam_frame_clock_give_back(void);     /* src/recomp_manual.c */

/* The step, then its pacing (build 78, g_fight_waits): the wait for the others' entries and the gap since the
 * last step, normal fight steps only. */
static void step_body(void)
{
    g_wait_q0.QuadPart = 0;
    test_blazin_step();
    step_run();
    defjam_test_window_apply();     /* tests: RECOMP_TEST_WINDOW_STEP's window finish, inside the step */
    if (N.lockstep && !N.resim && !N.watching && N.fighting_seen && MEM32(G_MATCH_PHASE) == 1u) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (!N.predicting) {    /* with input delay: ahead of the others, this PC lets a tick go by (waitsync_step) */
            static WaitSync ws;
            static uint32_t ws_match;
            if (ws_match != N.match) { ws_match = N.match; memset(&ws, 0, sizeof(ws)); }
            if (waitsync_step(&ws, g_wait_q0.QuadPart ? qpc_ms(g_wait_q0, now) : 0.0)) {
                g_fight_waits.ahead++;
                defjam_frame_clock_give_back();
            }
        }
        if (g_wait_q0.QuadPart) {
            double w = qpc_ms(g_wait_q0, now);
            if (w >= 1.0) g_fight_waits.waited++;
            if (w >= 8.0) g_fight_waits.waited8++;
            g_fight_waits.wait_ms += w;
            if (w > g_fight_waits.wait_max) g_fight_waits.wait_max = w;
        }
        if (g_fight_waits.steps) {
            double gap = qpc_ms(g_fight_waits.last, now);
            if (g_fight_waits.idle >= SCENE_UPDATES) {
                g_fight_waits.scenes++;
                g_fight_waits.scene_ms += gap;
            } else {
                g_fight_waits.span_ms += gap;
                if (gap > 20.0) g_fight_waits.gap20++;
                if (gap > 33.4) g_fight_waits.gap33++;
                g_fight_waits.gaph[gap < 63.0 ? (int)gap : 63]++;
            }
            g_fight_waits.frames.all = g_frame_counts.all - g_fight_waits.frames0.all;
            g_fight_waits.frames.still = g_frame_counts.still - g_fight_waits.frames0.still;
            g_fight_waits.frames.jump = g_frame_counts.jump - g_fight_waits.frames0.jump;
            g_fight_waits.frames.cut = g_frame_counts.cut - g_fight_waits.frames0.cut;
            g_fight_waits.frames.stepped = g_frame_counts.stepped - g_fight_waits.frames0.stepped;
            g_fight_waits.frames.step_us = g_frame_counts.step_us - g_fight_waits.frames0.step_us;
        } else {
            g_fight_waits.frames0 = g_frame_counts;
        }
        g_fight_waits.idle = 0;
        g_fight_waits.last = now;
        g_fight_waits.steps++;
    } else if (g_fight_waits.steps > 1 && !g_fight_waits.told && !N.resim && N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u) {
        fight_waits_log();      /* decided: a room match in a test or a match not reported goes no other way */
    }
}

/* Build 109: the notice of a wait mid-fight, while it lasts, and which side the trouble is on as far as this
 * PC can tell: nothing at all from the relay for SILENT_SELF_MS (pings answered every second): this PC's own
 * connection; the relay answers but the late player's packets stop: it sends nothing; its packets come and say
 * it lacks this PC's entries (their count stands still): it does not receive; else a plain wait. The game
 * draws nothing while it waits here, so the last picture is presented again with the notice over it
 * (d3d11_translator_present_again, every STALL_PRESENT_MS; RECOMP_NET_STALL_PRESENT=0 leaves it out). */
#define STALL_NOTICE_MS  1000
#define STALL_PRESENT_MS 33
#define SILENT_SELF_MS   1500     /* the relay answers this PC's ping every second */
extern void d3d11_translator_present_again(void);
volatile LONG g_netplay_step_wait;  /* how long this step has waited mid-fight, ms (d3d11_translator.c's test) */
static volatile LONGLONG g_resume_shown;    /* when the fight resume's notice was last up (modes 1 and 2) */
/* The hang watch: the game stands still because the fight resume waits (up to 22 s, past HANG_SECS), and says so. */
int netplay_resume_waiting(void)
{
    LONGLONG at = InterlockedCompareExchange64(&g_resume_shown, 0, 0);
    return at && (LONGLONG)GetTickCount64() - at < 1500;
}
/* Build 110: mode 1 the fight resume waits for a held player (left: seconds of its hold), mode 2 this PC is the
 * one cut off (resume_wait). */
static void stall_notice(int late, ULONGLONG now, ULONGLONG waited, ULONGLONG *last_present, int mode, unsigned left)
{
    static int present = -1, last_cause = -1;
    static uint32_t told_match;
    unsigned secs = (unsigned)((waited + 500) / 1000);
    ULONGLONG relay_ms = now > N.last_rx ? now - N.last_rx : 0, peer_ms = now > g_steps_at[late] ? now - g_steps_at[late] : 0;
    int cause;
    char text[160];
    if (present < 0) present = !(getenv("RECOMP_NET_STALL_PRESENT") && *getenv("RECOMP_NET_STALL_PRESENT") == '0');
    EnterCriticalSection(&g_cs);
    if (relay_ms >= SILENT_SELF_MS) cause = 0;
    else if (peer_ms >= SILENT_SELF_MS) cause = 1;
    else if (g_peer_acks[late] && g_peer_ack_match[late] == N.match && g_peer_ack[late] < N.local_last &&
             g_peer_ack_seen[late] >= g_peer_ack_at[late] + STALL_NOTICE_MS && now - g_peer_ack_seen[late] < ACK_FRESH_MS) cause = 2;
    else cause = 3;
    if (mode == 1) cause = 4;
    else if (mode == 2) cause = 5;
    if (mode) InterlockedExchange64(&g_resume_shown, (LONGLONG)now);
    if (cause == 4) snprintf(text, sizeof(text), "Waiting for %s to reconnect (%u s)\nSTART: stop waiting", player_name(late), left);
    else if (cause == 5) snprintf(text, sizeof(text), "Reconnecting... (%u s)", left);
    else if (cause == 0) snprintf(text, sizeof(text), "Connection problem: you are not receiving any data (%u s)", secs);
    else if (cause == 1) snprintf(text, sizeof(text), "Connection problem: %s is not sending (%u s)", player_name(late), secs);
    else if (cause == 2) snprintf(text, sizeof(text), "Connection problem: %s is not receiving your data (%u s)", player_name(late), secs);
    else snprintf(text, sizeof(text), "Connection problem: waiting for %s... (%u s)", player_name(late), secs);
    memcpy(N.toast, text, sizeof(N.toast) < sizeof(text) ? sizeof(N.toast) : sizeof(text));
    N.toast[sizeof(N.toast) - 1] = 0;
    N.toast_until = now + 1500;
    LeaveCriticalSection(&g_cs);
    if (!*last_present) g_conn.stalls++;        /* a new wait (step_run's last_present starts at 0) */
    if (cause != last_cause || !*last_present || told_match != N.match) {
        told_match = N.match;
        last_cause = cause;
        char flat[160];
        int k;
        snprintf(flat, sizeof(flat), "%s", text);
        for (k = 0; flat[k]; k++) if (flat[k] == '\n') flat[k] = '|';     /* one log line */
        fprintf(stderr, "[NETPLAY] stall notice (step %u, player %d, %.1f s; relay heard %.1f s ago, player %.1f s ago): %s\n",
                N.step, late + 1, waited / 1000.0, relay_ms / 1000.0, peer_ms / 1000.0, flat);
    }
    if (!*last_present) *last_present = 1;
    if (present && now - *last_present >= STALL_PRESENT_MS) {
        *last_present = now;
        d3d11_translator_present_again();
    }
}

/* Build 110, the fight resume: mid-fight, while this PC waits for player `late`'s entries since `since`, how long
 * the wait may last (ms from since) and what it shows. 0: today's wait (STALL_LIMIT_MS: the resume is off, the
 * relay said the player is not held, or the limits are used); 1: a held player (its countdown, START stops the
 * wait); 2: this PC is the one cut off; -1: the hold is over (RESUME GONE, or the relay gave this PC's seat up):
 * give up now. *left: the countdown's seconds. Without a word from the relay (it arrives 3 s into a full cut; a
 * downlink-only cut gets none) the wait is the hold this PC's own counts allow. */
static int resume_wait(int late, ULONGLONG now, ULONGLONG since, ULONGLONG *limit, unsigned *left)
{
    int ls, me, own, who;
    ULONGLONG deadline = 0;
    *limit = STALL_LIMIT_MS;
    *left = 0;
    if (!resume_on() || late < 0 || late >= MAXP || N.pos < 0 || N.pos >= MAXP) return 0;
    if (R.lost) return -1;
    ls = N.start_slots[late];
    me = N.start_slots[N.pos];
    own = now > N.last_rx && now - N.last_rx >= SILENT_SELF_MS;
    EnterCriticalSection(&g_cs);
    resume_counts();
    if (ls >= 0 && ls < ROOMSLOTS && R.slot[ls].at >= since) {
        const ResumeSlot *r = &R.slot[ls];
        if (r->state == RESUME_GONE) { LeaveCriticalSection(&g_cs); return -1; }
        if (r->state == RESUME_NOHOLD) { LeaveCriticalSection(&g_cs); return 0; }
        if (r->state == RESUME_HELD && now - r->at < RESUME_FRESH_MS) deadline = r->deadline;
    }
    if (!deadline && me >= 0 && me < ROOMSLOTS && R.slot[me].at >= since && R.slot[me].state == RESUME_HELD &&
        now - R.slot[me].at < RESUME_FRESH_MS) {
        deadline = R.slot[me].deadline;     /* this PC's uplink is cut: the relay holds its seat */
        own = 1;
    }
    who = own ? N.pos : late;
    if (!deadline) {
        ULONGLONG hold = R.hold_ms;
        if (R.holds[who] >= R.max_holds || R.used[who] >= R.budget_ms) { LeaveCriticalSection(&g_cs); return 0; }
        if (R.budget_ms - R.used[who] < hold) hold = R.budget_ms - R.used[who];
        deadline = since + hold;
    }
    LeaveCriticalSection(&g_cs);
    *limit = deadline + RESUME_MARGIN_MS > since ? deadline + RESUME_MARGIN_MS - since : 0;
    if (*limit < STALL_LIMIT_MS) *limit = STALL_LIMIT_MS;
    *left = deadline > now ? (unsigned)((deadline - now + 999) / 1000) : 0;
    return own ? 2 : 1;
}

/* Build 110: a long wait of the fight resume is over (the entries came, or it ended): this PC's counts (per START,
 * the same limits as the relay's) and the match's facts. own: this PC was the one cut off. */
static void resume_wait_over(int late, ULONGLONG waited, int own, const char *end)
{
    int who = own ? N.pos : late;
    if (!resume_on() || waited < STALL_LIMIT_MS || who < 0 || who >= MAXP) return;
    EnterCriticalSection(&g_cs);
    resume_counts();
    R.holds[who]++;
    R.used[who] += waited;
    LeaveCriticalSection(&g_cs);
    R.f_holds++;
    R.f_held_ms += waited;
    if (!strcmp(end, "back")) R.f_resumed++;
    snprintf(R.f_end, sizeof(R.f_end), "%s", end);
    fprintf(stderr, "[NETPLAY] resume: a %.1f s wait for %s ended: %s (step %u; %s long waits this START: %u, %.1f s)\n",
            waited / 1000.0, own ? "this PC's own connection" : player_name(late), end, N.step,
            own ? "this PC's" : "that player's", R.holds[who], R.used[who] / 1000.0);
}

/* START pressed on this PC's own controller during the wait since `since` (an edge; a press already held when the
 * wait began is not one). Tests: RECOMP_TEST_RESUME_STOP_MS=<ms> presses it once the wait is that long. */
static int resume_stop_pressed(ULONGLONG since, ULONGLONG now)
{
    static ULONGLONG armed_for;
    static int was_down, test_ms = -1;
    XBOX_INPUT_STATE st;
    int down;
    if (test_ms < 0) test_ms = getenv("RECOMP_TEST_RESUME_STOP_MS") ? atoi(getenv("RECOMP_TEST_RESUME_STOP_MS")) : 0;
    if (test_ms > 0 && now - since >= (ULONGLONG)test_ms) {
        fprintf(stderr, "[NETPLAY] tests: START pressed during the wait (RECOMP_TEST_RESUME_STOP_MS)\n");
        test_ms = 0;
        return 1;
    }
    memset(&st, 0, sizeof(st));
    down = xbox_HostInputGetLocalState(&st) == ERROR_SUCCESS && (st.Gamepad.wButtons & 0x0010);
    if (armed_for != since) { armed_for = since; was_down = down; return 0; }
    if (down && !was_down) { was_down = 1; return 1; }
    was_down = down;
    return 0;
}

/* The room match decided (the game's phase word: 1 fighting, 2 decided, 3 finished; see
 * test_telemetry.c): report its result. Only after this match was seen fighting, as the
 * phase still holds the last match's value for a moment after a START. Read at the top of each
 * step (step_run) and, since build 111, at the start of every game update (netplay_on_update): the
 * window finish of Crow's Office (sub_001DA400: the thrown fighter's defeat word 0x20, the decision,
 * code 0x201, and the match-over flag at once) ends the fight in the update of its step, and no later
 * fight step comes, so the step's reading never saw it; with a Rematch the next match's start then
 * cleared it and the win went unreported (room JNE44R, match 2, 2026-11-24). N.step is the same in
 * both places: the last step that ran. */
/* With rollback: the step at which the match was decided, by any ending. Some endings stop the fight steps
 * at once and skip the phase words 2 and 3 (venue 26, code 0x201): a PC that had predicted a step past
 * the others' last one never saw it final, so it never reported the result nor switched rollback off, and
 * the room's next match never started (two-copy run at venue 26, 2026-11-02). The decision counts once
 * the step it was seen at is final. */
static void decision_check(void)
{
    if (N.lobby && N.match_live && N.rb_on && !N.resim && !N.rb_decided_step && N.rb_fought) {
        uint32_t phase = MEM32(G_MATCH_PHASE), count = MEM32(G_RESULT_COUNT), code = 0;
        if (count && count <= RESULTS_MAX) code = MEM16(G_RESULTS + (count - 1u) * 0x10u + 0xEu);
        if ((phase >= 2u && phase <= 3u) || ((code & 1u) && ((code & 4u) || (MEM32(G_MATCH_FLAGS) & 8u))))
            N.rb_decided_step = N.step;
    }
    if (N.lobby && N.match_live && !N.reported && !N.resim &&
        (!N.rb_on || N.step <= N.final_step || (N.rb_decided_step && N.final_step >= N.rb_decided_step))) {
        /* The game's result record says draws too (a double knockout, a venue taking both out, a
         * time-up tie): read only through the phase word, those were reported as "slot 0 won", and the
         * venue endings that skip phases 2 and 3 not at all (docs/research/team-and-special-match-types.md
         * 10; the same reading as koth_check_result). */
        uint32_t phase = MEM32(G_MATCH_PHASE), count = MEM32(G_RESULT_COUNT), code = 0;
        if (phase == 1u && !N.fighting_seen && N.koth_match && !N.watching && N.hill_decided_at) {
            fprintf(stderr, "[NETPLAY] hill: this fight is under way %.1f s after this PC's last one was decided\n",
                    (GetTickCount64() - N.hill_decided_at) / 1000.0);
            N.hill_decided_at = 0;
        }
        if (phase == 1u) N.fighting_seen = 1;
        if (N.fighting_seen && N.match_seen && count && count <= RESULTS_MAX)
            code = MEM16(G_RESULTS + (count - 1u) * 0x10u + 0xEu);
        if ((code & 1u) && (code & 4u)) {
            netplay_on_result(0, 0, 4u);                            /* a decisive draw */
        } else if (N.fighting_seen && phase != 1u && phase >= 2u && phase <= 3u) {
            uint32_t w = MEM32(G_MATCH_WINNER);
            netplay_on_result(winners_of(w), 0, (N.eight ? winners_of(w) != 0 : w < MAXP) ? 1u : 4u);
        } else if ((code & 1u) && (MEM32(G_MATCH_FLAGS) & 8u)) {   /* decided, the phase word skipped */
            uint32_t w = MEM32(G_MATCH_TWIN);
            netplay_on_result(winners_of(w), 0, (N.eight ? winners_of(w) != 0 : w < MAXP) ? 1u : 4u);
        }
    }
}

static void step_run(void)
{
    uint32_t s, k, need;
    ULONGLONG waited_since, last_send, last_note, last_present = 0;
    recomp_detmath_fenv_guard();    /* round to nearest, no flush-to-zero: whatever a driver or overlay set */
    start_countdown_step(N.resim);
    if (N.lockstep) versus_hold();
    created_fighter_on_step();  /* created fighters: unlinked once their looks are built */
    cp_pose_in_step();          /* created fighters: posed once a step, on every PC alike */
    fight_input();              /* also after a fight went on offline */
    if (!N.resim) watch_pads();
    koth_check_result(0);
    if (!N.lockstep) {
        cpus_only_end(0, 1);    /* a room match that went on on this PC alone */
        if (soak_depth()) {     /* tests: the soak counts steps and prepares the save states itself */
            s = ++N.step;
            if (s == 1 && !N.resim && rollback_prepare() == 0) {
                N.rb_on = N.rb_ref_due = N.rbm.on = 1;
                N.rbm.num = ++N.rb_matches;
                rollback_crash_cb = rollback_crash_state;
            }
        }
        return;
    }
    /* RECOMP_ONLINE_CROWD=off (tests only): the spectators cannot touch the fight. Their animation
     * differs between the PCs (it starts while the match loads, at host timing) and reaches the
     * fighters through the crowd's record table as catches, holds and weapons, which parts the
     * lockstep. With the record count at 0 no scan sees a spectator. Catches and crowd weapons are
     * part of the game, so this is a comparison switch, not the fix. docs/research/spectator-shove.md */
    {
        static int crowd_off = -1;
        if (crowd_off < 0) crowd_off = getenv("RECOMP_ONLINE_CROWD") && !strcmp(getenv("RECOMP_ONLINE_CROWD"), "off");
        if (crowd_off) MEM32(G_CROWD_RECORDS) = 0;
    }
    decision_check();
    s = ++N.step;
    if (s == 1) {
        static int crowd_on = -1;   /* RECOMP_ONLINE_CROWD=keep: tests compare without the restart */
        if (crowd_on < 0) crowd_on = !(getenv("RECOMP_ONLINE_CROWD") && !strcmp(getenv("RECOMP_ONLINE_CROWD"), "keep"));
        if (crowd_on) crowd_reset(g_ecx);
        if (!N.resim && match_rolls_back() && !N.rb_slow_off && rollback_prepare() == 0) {
            N.rb_on = N.rb_ref_due = N.rbm.on = 1;
            N.rbm.num = ++N.rb_matches;
            rollback_crash_cb = rollback_crash_state;   /* a crash before the first rollback says its state too */
            bus_audit();
        }
        {   /* what the fight made of the setup: the mode mask (1 one on one, 2 team, 4 3-way, 8 4-way), the
             * arena kind, and per fighter its flags (+0x937: 4 = team side marker) and the slots its
             * opponent (+0) and partner (+4) pointers name (docs/research/team-and-special-match-types.md 3.2) */
            char line[400];
            int n = 0, slot;
            for (slot = 0; slot < N.fighters && slot < MAXP; slot++) {
                uint32_t rec = ACTORS + (uint32_t)slot * STRIDE, opp = MEM32(rec), mate = MEM32(rec + 4u);
                int o = opp >= ACTORS && (opp - ACTORS) % STRIDE == 0 ? (int)((opp - ACTORS) / STRIDE) : -1;
                int m = mate >= ACTORS && (mate - ACTORS) % STRIDE == 0 ? (int)((mate - ACTORS) / STRIDE) : -1;
                n += snprintf(line + n, sizeof(line) - (size_t)n, " %d:flags %02X opp %d mate %d", slot, MEM8(rec + 0x937u), o, m);
            }
            fprintf(stderr, "[NETPLAY] fight setup: type %d, mode mask %02X, arena kind %u;%s\n", N.report_m.type,
                    MEM8(0x003B907Eu), MEM32(0x003B9084u), line);
            fprintf(stderr, "[NETPLAY] weapons at the first step: %08X (their update waited %u times; %u updates without a "
                    "fight step since the last match)\n", weapon_hash(), g_weapon_waits, g_weapon_idle);
            g_weapon_waits = g_weapon_idle = 0;
            {   /* build 112: which slots are taken as the fight starts (type, owner, position), to compare two PCs' logs */
                uint32_t sl, used = 0;
                n = 0;
                line[0] = 0;
                for (sl = 0; sl < 16u; sl++) {
                    uint32_t obj = 0x00376144u + sl * 0xD0u + 0xCu;
                    if (MEM32(obj + 4u) == 0xFFFFFFFFu) continue;
                    used++;
                    if (n < (int)sizeof(line) - 40)
                        n += snprintf(line + n, sizeof(line) - (size_t)n, " %u:%X/%d@%.1f,%.1f", sl, MEM32(obj + 4u),
                                      (int)MEM32(obj + 8u), (double)MEMF(obj + 0x3Cu), (double)MEMF(obj + 0x44u));
                }
                for (sl = 0; sl < 16u; sl++) {     /* and the fight's weapon entries in use */
                    uint32_t e = WEAPON_TABLE + sl * 0xA4u;
                    if (MEM32(e) == 0xFFFFFFFFu) continue;
                    used++;
                    if (n < (int)sizeof(line) - 40)
                        n += snprintf(line + n, sizeof(line) - (size_t)n, " e%u:%X/%d@%.1f,%.1f", sl, MEM32(e + 4u),
                                      (int)MEM32(e + 0xCu), (double)MEMF(e + 0x64u), (double)MEMF(e + 0x6Cu));
                }
                if (used) fprintf(stderr, "[NETPLAY] weapon slots at the first step:%s\n", line);
            }
        }
    }
    cpus_only_end(s, 0);        /* only CPU fighters left: the fight ends (before the checksum) */
    /* before anything in the step draws, and before the checksum: the same state on every PC */
    if (shared_gen_pin()) shared_gen_reseed(s);
    {
        /* The arena hands its frame argument (edi, kept by sub_00087700 for the crowd update that
         * follows) to the crowd; it is the host's measured frame time, so the spectators' clips
         * advanced by a different amount on each PC. Online the crowd gets the fight's fixed step. */
        uint32_t dt = g_edi;
        float f;
        memcpy(&f, &dt, 4);
        if (s <= 3 || s == 300)
            fprintf(stderr, "[NETPLAY] crowd frame argument at step %u: %08X (%g as a float)\n", s, dt, (double)f);
        if (f > 0.001f && f < 0.25f) {
            f = 1.0f / 60.0f;
            memcpy(&g_edi, &f, 4);
        }
    }
    if (s <= 120 && getenv("RECOMP_CROWD_TRACE")) {
        /* tests: the crowd's three parts, every step, to see which parts first and when */
        uint32_t hr = 2166136261u, hg = 2166136261u, hu = 2166136261u, k, recs = MEM32(0x003494E4u);
        uint32_t count = MEM32(0x003494E0u);
        for (k = 0; recs && k < count * 0x34u && k < 0x4000u; k++) hr = (hr ^ MEM8(recs + k)) * 16777619u;
        for (k = 0; k < 0x88u; k++) hg = (hg ^ MEM8(g_ecx + CROWD_MANAGER + 0xE18u + k)) * 16777619u;
        for (k = 0; k < 6u; k++) hu = (hu ^ g_crowd_gen[k]) * 16777619u;
        fprintf(stderr, "[NETPLAY] crowd parts at step %u: records %08X crowd-gen %08X global-gen %08X\n", s, hr, hg, hu);
    }
    k = s % RING;
    if (s == 1 || s == 2 || s % HASH_EVERY == 0) {
        /* the crowd's state, to compare between the PCs: the records, its generator, the global one;
         * on every checksum's step it goes out with the checksum (diagnostic only), and the two
         * pre-fight CLogic generators with it (docs/research/fight-determinism.md) */
        uint32_t h = 2166136261u, j, recs = MEM32(0x003494E4u), count = MEM32(0x003494E0u);
        for (j = 0; recs && j < count * 0x34u && j < 0x4000u; j++) h = (h ^ MEM8(recs + j)) * 16777619u;
        for (j = 0; j < 0x88u; j++) h = (h ^ MEM8(g_ecx + CROWD_MANAGER + 0xE18u + j)) * 16777619u;
        for (j = 0; j < 6u; j++) h = (h ^ g_crowd_gen[j]) * 16777619u;     /* the crowd's copy, not the real one */
        if (s == 1 || s == 2 || s == 60 || s == 300 || s == 900 || s == 1800)
            fprintf(stderr, "[NETPLAY] crowd hash at step %u: %08X (%u records)\n", s, h, count);
        N.hash_crowd[k] = h;
        for (j = 0; j < NETCHECK_GENS; j++) {
            uint32_t g = 2166136261u, a;
            for (a = 0; a < 0x88u; a += 4) g = (g ^ MEM32(netcheck_gen[j] + a)) * 16777619u;
            N.hash_gens[k][j] = g;
        }
    }
    N.step_runs[k] = (uint8_t)(N.hash_tag[k] == s + 1 ? N.step_runs[k] + 1 : 1);
    N.step_reads[k] = 0;
    N.step_upd[k] = N.updates;
    N.hash_at[k] = fighter_hash(N.hash_parts[k], N.hash_fields[k], N.hash_split[k]);   /* the state as this step starts */
    {   /* the weapons: the manager's slots and the fight's weapon table. In the checksum since build 112, so a weapon
         * that lies elsewhere on one PC is seen when it parts, not when a fighter picks it up (match 97EDC0C9,
         * 2026-11-03: the floor weapon's position differed long before fighter 2 walked to it, state 0x69); FINALLOG
         * prints them. RECOMP_NETPLAY_HASH_WEAPONS=0 (tests, on every copy): out of the checksum, as before. */
        static int fold = -1;
        uint32_t w = weapon_hash(), a;
        for (a = WEAPON_TABLE; a < WEAPON_TABLE_END; a += 0xA4u) {     /* build 112: the entries in use only */
            uint32_t b;
            if (MEM32(a) == 0xFFFFFFFFu) continue;
            for (b = 0; b < 0xA4u; b += 4) w = (w ^ MEM32(a + b)) * 16777619u;
        }
        N.hash_weapons[k] = w;
        if (fold < 0) fold = !(getenv("RECOMP_NETPLAY_HASH_WEAPONS") && *getenv("RECOMP_NETPLAY_HASH_WEAPONS") == '0');
        if (fold) N.hash_at[k] = (N.hash_at[k] ^ w) * 16777619u;
    }
    {   /* Big Arena's scores and respawns (0 and no change while no such fight runs) */
        uint32_t ow = ow_state_hash();
        if (ow) N.hash_at[k] = (N.hash_at[k] ^ ow) * 16777619u;
    }
    {   /* Team Tower Online: the floor's AI ramp and its counters (towers.c; 0 while no tower floor runs) */
        uint32_t tw = towers_online_hash();
        if (tw) N.hash_at[k] = (N.hash_at[k] ^ tw) * 16777619u;
    }
    /* build 112: the illegal-tech detector (illegal_tech.c), in every online fight: its combos and detections are the
     * same on both PCs of a match, so a verdict one PC reached and the other did not shows as a desync */
    N.hash_at[k] = (N.hash_at[k] ^ illegal_tech_hash()) * 16777619u;
    {   /* the x87 control word the step starts with (its precision bits round every result): a
         * change is logged, at most 12 a match, to compare the PCs of a desynced match */
        static uint16_t last_cw;
        static uint32_t cw_match, cw_told;
        if (cw_match != N.match) { cw_match = N.match; cw_told = 0; last_cw = 0; }
        if (g_fp_control_word != last_cw && !N.resim) {
            if (cw_told++ < 12)
                fprintf(stderr, "[NETPLAY] x87 control word at step %u: %04X (was %04X)\n", s, g_fp_control_word, last_cw);
            last_cw = g_fp_control_word;
        }
    }
    N.hash_tag[k] = s + 1;
    {   /* RECOMP_NETPLAY_STEPLOG=1 (tests): the checksum's fields of every fighter at every step, to find
         * the step and the field where the PCs of a desynced match part (the checksum goes out every 60) */
        static int steplog = -1;
        if (steplog < 0) steplog = getenv("RECOMP_NETPLAY_STEPLOG") != NULL;
        if (steplog) {          /* a step rollback runs again gets another line: a step's last one is what became final */
            static const uint32_t fields[] = { 0x30, 0x44, 0x48, 0x4C, 0x54, 0x350 };
            char line[700];
            int n, slot;
            unsigned fi;
            {   /* and the crowd's records the fighters read (spectator-shove.md): a part of its own */
                uint32_t h = 2166136261u, kk, recs = MEM32(0x003494E4u), count = MEM32(0x003494E0u);
                for (kk = 0; recs && kk < count * 0x34u && kk < 0x4000u; kk++) h = (h ^ MEM8(recs + kk)) * 16777619u;
                n = snprintf(line, sizeof(line), "[STEPHASH%s] %08X %u crowd %08X", N.resim ? "-RERUN" : "", N.match, s, h);
            }
            {   /* the checksum itself, and the parts of it that no fighter's fields show */
                uint32_t gens = 2166136261u, kk;
                for (kk = 0; N.eight && kk < 4u * 0x88u; kk += 4)
                    gens = (gens ^ MEM32(eightway_actors() + EW_T_S3BFC70 + kk)) * 16777619u;
                n += snprintf(line + n, sizeof(line) - (size_t)n, " sum %08X weapons %08X tech %08X gens5 %08X", N.hash_at[k],
                              N.hash_weapons[k], illegal_tech_hash(), gens);
            }
            for (slot = 0; slot < N.fighters && slot < MAXP; slot++) {
                n += snprintf(line + n, sizeof(line) - (size_t)n, " |");
                for (fi = 0; fi < sizeof(fields) / sizeof(fields[0]); fi++)
                    n += snprintf(line + n, sizeof(line) - (size_t)n, " %08X", MEM32(ACTORS + (uint32_t)slot * STRIDE + fields[fi]));
            }
            fprintf(stderr, "%s\n", line);
            for (slot = 0; slot < 16; slot++) {     /* the weapons somebody holds: manager slot, its words */
                uint32_t obj = WEAPON_MANAGER + (uint32_t)slot * 0xD0u + 0xCu, kk;
                if (MEM32(obj + 4u) == 0xFFFFFFFFu || MEM32(obj + 8u) == 0xFFFFFFFFu) continue;
                n = snprintf(line, sizeof(line), "[STEPWEAPON] %u slot %d:", s, slot);
                for (kk = 0; kk < 0xD0u / 4u; kk++) n += snprintf(line + n, sizeof(line) - (size_t)n, " %08X", MEM32(obj + 4u * kk));
                fprintf(stderr, "%s\n", line);
            }
            steplog_keep(s);    /* the ring holds each step's latest run too */
        }
        {   /* RECOMP_NETPLAY_MEMDUMP=<folder>,<from>,<to> (tests): the fight's memory as each of these steps starts, one
             * file a step, to compare two copies byte by byte (tools/eightway-memdiff.py) */
            static int from = -1, to;
            static char folder[260];
            if (from < 0) {
                const char *v = getenv("RECOMP_NETPLAY_MEMDUMP"), *c = v ? strchr(v, ',') : NULL;
                from = to = 0;
                if (c && c - v < (int)sizeof(folder)) { memcpy(folder, v, (size_t)(c - v)); sscanf(c + 1, "%d,%d", &from, &to); }
            }
            if (from && (int)s >= from && (int)s <= to && !N.resim) {
                static const struct { uint32_t at, size; } part[] = {
                    { 0x003A0000u, 0x0002A000u } };
                char path[320];
                FILE *f;
                snprintf(path, sizeof(path), "%s/p%d-s%05u.bin", folder, N.pos, s);
                f = fopen(path, "wb");
                if (f) {
                    fwrite((const void *)XBOX_PTR(part[0].at), 1, part[0].size, f);
                    fwrite((const void *)XBOX_PTR(eightway_actors()), 1, 0x40000u, f);
                    {   /* each fighter's model object, then its three pose buffers (+0x17C) */
                        static const uint8_t none[0xAD20];
                        int k, b;
                        for (k = 0; k < 8; k++) {
                            uint32_t obj = MEM32(k < 4 ? 0x00375120u + 4u * (uint32_t)k : eightway_actors() + 0x0B680u + 4u * (uint32_t)(k - 4));
                            int in = k < N.fighters && obj >= 0x10000u && obj < 0x04000000u;
                            fwrite(in ? (const void *)XBOX_PTR(obj) : none, 1, 0xAD20u, f);
                            for (b = 0; b < 3; b++) {
                                uint32_t p = in ? MEM32(obj + 0x17Cu + 4u * (uint32_t)b) : 0;
                                fwrite(p >= 0x80000000u && p < 0x84000000u ? (const void *)XBOX_PTR(p) : none, 1, 0x1200u, f);
                            }
                        }
                    }
                    fclose(f);
                }
            }
        }
    }
    if (N.catching) spec_own_hash(s);
    if (N.resim) return;                /* a re-run: the entries are all known or predicted */
    if (N.watching) { spec_step(s); return; }
    /* Build 76: this PC's entry for step s + delay is committed by this step's own pad read
     * (netplay_on_pad_read), from the poll of this update. Before, it was committed here, before the
     * read, from the poll of the update before: every press counted one step later than the delay
     * (input study 2026-11-11: a grab at step 401 offline came at 404 online at delay 2). A step whose
     * read did not happen (none is known) still gets its entry here, from the last poll, as before. */
    {   /* RECOMP_NETPLAY_COMMIT_AT_STEP=1 (tests): build 75's timing, the entry for step s + delay committed and sent
         * here, before the wait and before this step's own read, from the poll of the update before (one step
         * more input delay, one step more lead for the network) */
        static int at_step = -1;
        if (at_step < 0) at_step = getenv("RECOMP_NETPLAY_COMMIT_AT_STEP") && *getenv("RECOMP_NETPLAY_COMMIT_AT_STEP") == '1';
        if (at_step) commit_local(s + (uint32_t)N.delay);
        else if (s > 1) commit_local(s - 1 + (uint32_t)N.delay);
    }
    {   /* tests: RECOMP_TEST_LEAVE_STEP=<n> leaves the room at fight step n of the START's first match (a
         * player who quits mid-fight through the room), then plays that fight on offline */
        static int leave_at = -1;
        if (leave_at < 0) leave_at = getenv("RECOMP_TEST_LEAVE_STEP") ? atoi(getenv("RECOMP_TEST_LEAVE_STEP")) : 0;
        if (leave_at > 0 && s == (uint32_t)leave_at && N.lobby && N.match_live && N.match_count == 1) {
            fprintf(stderr, "[NETPLAY] tests: leaving the room mid-fight at step %u (RECOMP_TEST_LEAVE_STEP)\n", s);
            netplay_lobby_leave();
            InterlockedExchange(&N.lockstep, 0);
            fight_input();
            return;
        }
    }

    if (!N.rb_on) send_hashes(s);      /* with rollback, once the steps before are final (netplay_on_update) */

    /* Wait for every other player's entry for this step; while they fight, with rollback, only
     * for the entries RB_AHEAD steps back (the newer ones are predicted). */
    if (s <= (uint32_t)N.delay) return;
    /* only once every other PC is under way (an entry of its own has arrived): one may still be
     * loading the venue, and a PC that ran ahead would give up on it after STALL_LIMIT_MS */
    /* Not once this PC has seen the match decided (rb_decided_step: the phase word or the result
     * record): the rest of the fight is the knockout's scene, and a step predicted there and run again
     * re-ran the end of the match (announcer, slow motion, crowd) on restored state under a sound engine
     * that had already played it. Two players' crashes came in the first normal update after such a
     * rollback (F9 3b0da3: decided, then back to step 10722 from 10722, a crash at 10723; 3ee301), both
     * in the sound engine walking from its pool (80886E04) into junk. From the decision on, every
     * step waits for the real entries, as in lockstep. RECOMP_ROLLBACK_PREDICT_DECIDED=1 (tests): as before. */
    {
        static int old = -1;
        if (old < 0) old = getenv("RECOMP_ROLLBACK_PREDICT_DECIDED") && *getenv("RECOMP_ROLLBACK_PREDICT_DECIDED") == '1';
        /* Nor once the games went out of sync (check_hashes): the match no longer counts, and every
         * re-run from then on is risk without a use (F9 b379eb, build 47: out of sync at step 1740,
         * still predicting and running steps again, then a crash at step 1772). The steps already
         * predicted are put right, then rollback goes off for the rest (netplay_on_update). */
        /* Nor once this PC turned out too slow for rollback (rb_budget_tick): the steps already predicted
         * are put right, then rollback goes off until the next START. */
        N.predicting = N.rb_on && rollback_ready() && MEM32(G_MATCH_PHASE) == 1u && N.final_step > (uint32_t)N.delay &&
                       (old || !N.rb_decided_step) && !N.desync && !N.rb_slow_off;
    }
    if (N.predicting && !N.rbm.first_pred) {   /* B3/G4: whether a match predicts at all, and from when */
        N.rbm.first_pred = s;
        fprintf(stderr, "[ROLLBACK] first prediction in match %u at step %u (final %u, delay %d)\n", N.rbm.num, s,
                N.final_step, N.delay);
    }
    need = N.predicting ? (s > RB_AHEAD ? s - RB_AHEAD : 0) : s;
    if (need <= (uint32_t)N.delay) return;
    waited_since = last_send = GetTickCount64();
    InterlockedExchange(&g_netplay_step_wait, 0);
    QueryPerformanceCounter(&g_wait_q0);    /* fight pacing (netplay_on_step) */
    last_note = 0;
    for (;;) {
        int ready = 1, i, late = -1;
        static int rmode_was;               /* build 110: the fight resume's mode of this wait (resume_wait) */
        static int rmode_logged;            /* the mode its log line named */
        uint32_t t = need;
        if (N.rb_on) { t = N.final_step + 1; if (t <= (uint32_t)N.delay) t = (uint32_t)N.delay + 1; }
        EnterCriticalSection(&g_cs);
        for (; t <= need; t++)
            for (i = 0; i < N.players; i++)
                if (i != N.pos && !entry_known(i, t)) { ready = 0; late = i; }
        LeaveCriticalSection(&g_cs);
        if (ready || !N.lockstep) {
            ULONGLONG waited = GetTickCount64() - waited_since;
            if (rmode_was > 0)      /* the entries came, or lockstep went off meanwhile (the ROOM: the held one was removed) */
                resume_wait_over(N.last_late, waited, rmode_was == 2, ready ? "back" : "gone");
            rmode_was = 0;
            if (ready && waited >= 100 && s > (uint32_t)N.delay + 1 && N.fighting_seen && MEM32(G_MATCH_PHASE) == 1u) {
                g_fight_waits.n++;
                if (waited > g_fight_waits.longest) g_fight_waits.longest = waited;
            }
            /* a frozen picture of half a second or more: say why once it moves again */
            if (ready && waited >= 500 && s > (uint32_t)N.delay + 1 && !last_note)
                toast(4000, "Waited %.1f s for %s (connection).", waited / 1000.0, player_name(N.last_late));
            if (waited >= 1000 && last_note) {     /* the screen could not say it meanwhile: say it now */
                /* King of the Hill: the other one (the king) sat on the last fight's results, which
                 * its P_RTT said; the 13 to 61 s waits of build 33 were that, not a slow load */
                int results = N.last_late >= 0 && N.last_late < MAXP && N.peer_results[N.last_late];
                const char *why = results ? "leave the last fight's results" : "finish loading the fight";
                toast(5000, "Waited %.1f s for %s to %s.", waited / 1000.0, player_name(N.last_late), why);
                fprintf(stderr, "[NETPLAY] waited %.1f s at the fight's start for player %d to %s\n",
                        waited / 1000.0, N.last_late, results ? "leave the last fight's results" : "finish loading");
            }
            break;
        }
        N.last_late = late;
        WaitForSingleObject(N.arrived, 4);
        if (leave_over(0) && !leave_decided()) {    /* stopped by the players (netplay_leave_fight.h): no more steps come */
            InterlockedExchange(&N.lockstep, 0);    /* leave_tick, at the next update */
            continue;
        }
        {
            ULONGLONG now = GetTickCount64();
            /* At the fight's start the other PC may still be loading the venue (a slower drive): the
             * picture stands on "FIGHT!" meanwhile, which players took for a freeze (four F9
             * reports, 2026-10-23). The game draws nothing while it waits here, so this is noted and
             * said once the fight moves (above). */
            if (late >= 0 && g_steps_match[late] != N.match && now - waited_since >= 1500) last_note = now;
            if (now - last_send >= 50) { if (N.local_last) send_steps(N.local_last); last_send = now; }   /* the others may be waiting for ours */
            gone_send();
            if (need > (uint32_t)N.delay + 60) InterlockedExchange(&g_netplay_step_wait, (LONG)(now - waited_since));
            /* build 110: the fight resume (resume_wait): how long this wait may last, and what it shows */
            ULONGLONG stall_limit = STALL_LIMIT_MS;
            unsigned rleft = 0;
            int rmode = 0, rstop = 0;
            if (late >= 0 && late < MAXP && N.lobby && !N.watching && g_steps_match[late] == N.match &&
                need > (uint32_t)N.delay + 1 && !(N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u))
                rmode = resume_wait(late, now, waited_since, &stall_limit, &rleft);
            if (rmode > 0 && now - waited_since < RESUME_NOTICE_MS) rmode_logged = 0;
            if (rmode > 0 && now - waited_since >= RESUME_NOTICE_MS && rmode != rmode_logged && (rmode_logged = rmode) != 0)  /* long waits only */
                fprintf(stderr, "[NETPLAY] resume: %s (step %u, waiting since %.1f s, up to %.1f s)\n",
                        rmode == 2 ? "this PC is cut off: reconnecting" : "waiting for the held player", s,
                        (now - waited_since) / 1000.0, stall_limit / 1000.0);
            if (rmode > rmode_was) rmode_was = rmode;     /* 2 (this PC cut off) stays for the wait's end */
            /* START stops the wait only once the notice that says so is up (below): in the short waits of every fight
             * a pressed START (the pause habit; the fight itself never sees it) ended the fight at once */
            if (rmode == 1 && now - waited_since >= RESUME_NOTICE_MS && resume_stop_pressed(waited_since, now)) rstop = 1;
            /* build 109: a wait mid-fight says so on screen while it lasts (stall_notice), not only once it is over */
            if (late >= 0 && late < MAXP && N.lobby && !N.watching && g_steps_match[late] == N.match &&
                need > (uint32_t)N.delay + 1 && now - waited_since >= STALL_NOTICE_MS &&
                !(N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u))
                stall_notice(late, now, now - waited_since, &last_present,
                             /* the resume's text once the wait is long (a short stall keeps build 109's causes) */
                             rmode > 0 && now - waited_since >= RESUME_NOTICE_MS ? rmode : 0, rleft);
            /* The fight decided (KO, time): what follows is the winner's scene and the results, the same
             * on every PC however they part, and a PC that skips ahead stops sending steps. Waiting the
             * mid-fight ten seconds there froze the winner's scene and then said the fight would not
             * count, after it had (Farouk's F9 report 63684c, 2026-10-23). */
            int decided = N.fighting_seen && MEM32(G_MATCH_PHASE) >= 2u;
            /* A rematch that started on this PC (every player chose it) while that player went back
             * to the room instead (its results' No, or it never started the rematch): nothing of
             * this match will come from it. Waiting START_LIMIT_MS froze the picture for 90 s
             * (F9 report 40f4d1, 2026-11-02). */
            int declined = late >= 0 && late < MAXP && N.rematch_want[late] == REMATCH_NO && g_steps_match[late] != N.match &&
                           !(N.gone_mask >> late & 1);     /* gone mid-fight: its port rests (P_GONE) */
            if (declined) {
                /* the START's first match: that PC never set it up (it left at its START, e.g. a created
                 * fighter's record that never came, end_hub_match) */
                int first = N.match_count == 1;
                fprintf(stderr, "[NETPLAY] player %d went back to the room instead of the %s (step %u)\n", late + 1,
                        first ? "match" : "rematch", s);
                InterlockedExchange(&N.lockstep, 0);
                set_status("The other player went back to the room; this fight runs offline.");
                toast(10000, "%s went back to the room instead of the %s: START, then Quit, goes back too.",
                      player_name(late), first ? "fight" : "rematch");
                break;
            }
            /* The games went out of sync earlier in this match (check_hashes): from then on each PC plays its
             * own fight on the same entries, and the one that saw its own knockout went on to the results and
             * stopped sending steps. Waiting STALL_LIMIT_MS for steps that never come froze the picture for 10 s
             * mid-fight, then named that player as one who stopped answering (F9 926777, build 46: out of sync
             * at step 4980 of a rollback rematch, given up at step 8748 while player 2 had already chosen
             * Rematch). The match no longer counts, so this PC leaves the fight for the room at once when that
             * player is past the fight (it chose Rematch or went back to the room), or after DESYNC_WAIT_MS. */
            if (N.desync && late >= 0 && late < MAXP && !N.watching) {
                uint32_t want = N.rematch_want[late];
                int past = want == REMATCH_NO || (want == N.match_count && N.match_count);
                if (past || now - waited_since > DESYNC_WAIT_MS) {
                    fprintf(stderr, "[NETPLAY] out of sync since step %u and player %d sends no more steps (%s, step %u): "
                            "leaving the fight for the room\n", N.desync_step, late + 1,
                            past ? (want == REMATCH_NO ? "it went back to the room" : "it is on the results") :
                            "nothing for a while", s);
                    InterlockedExchange(&N.lockstep, 0);
                    N.desync_quit = 1;      /* desync_quit_tick, between two updates */
                    set_status("The games went out of sync; back to the room.");
                    toast(10000, "The games went out of sync, so this match doesn't count. Back to the room.");
                    break;
                }
            }
            /* At the fight's start a player this PC has heard nothing from since the START is not in
             * this match: a PC in it sends its P_RTT every 100 ms from the START until its fight is under
             * way, however long it loads, and no entry of this match came from it either. Waiting
             * START_LIMIT_MS for it froze the picture for 90 s (F9 0ee740, build 61: the other PC gave
             * up at its START, waiting for a created fighter's record, and none of its packets came);
             * STALL_LIMIT_MS is enough. */
            int unheard = N.lobby && !N.watching && late >= 0 && late < MAXP && N.peer_rtt[late] < 0 &&
                          g_steps_match[late] != N.match && N.match_count == 1;
            /* Build 81: a rematch's first step, and the late player chose this rematch too but nothing of it
             * came from that PC yet. Its choice reached this PC, this PC's may not have reached it: then it
             * still waits on its results for this one (F9 13ca19, build 79: 53 s frozen here, its choice
             * repeated all along). This PC's choice goes again every REMATCH_RESEND_MS: that PC starts the
             * rematch on it (any build since 45), and a build-81 one answers that it runs (also while it
             * loads). A build-81 player with no such answer after REMATCH_START_LIMIT_MS is not coming:
             * this fight goes on offline (it never ran there, so nobody left it: no leave is reported). */
            int rematch_start = N.lobby && !N.watching && N.match_count > 1 && need <= (uint32_t)N.delay + 1 &&
                                late >= 0 && late < MAXP && g_steps_match[late] != N.match &&
                                N.rematch_want[N.pos] == N.match_count - 1u && N.rematch_want[late] == N.match_count - 1u;
            int rematch_lost = rematch_start && N.rematch_acks[late] && N.rematch_ack[late] != N.match_count &&
                               now - waited_since > REMATCH_START_LIMIT_MS;
            /* only to a build-81 PC: an older one, between starting the rematch and setting its match up
             * (the load), took the same choice again as a new go and could call Game.Rematch() twice */
            if (rematch_start && N.rematch_acks[late] && now - N.rematch_resent >= REMATCH_RESEND_MS) {
                if (!N.rematch_resent || now - N.rematch_resent > 5000)
                    fprintf(stderr, "[NETPLAY] rematch: nothing from player %d at its first step: this PC's choice again "
                            "(step %u)\n", late + 1, s);
                N.rematch_resent = now;
                rematch_send(N.match_count - 1u, REMATCH_F_RESEND);
            }
            if (rematch_lost || rmode < 0 || rstop || now - waited_since > (decided ? DECIDED_LIMIT_MS :
                                      need <= (uint32_t)N.delay + 1 && !unheard ? START_LIMIT_MS : stall_limit)) {
                uint32_t u;
                /* build 110: the fight resume's ends (resume_wait): the relay gave this PC's seat up; this PC's
                 * player stopped waiting (START: today's give-up, then back to the room); its hold ran out */
                if (!decided && (rmode != 0 || rmode_was > 0)) {
                    int lost = R.lost != 0;
                    resume_wait_over(late, now - waited_since, lost || rmode == 2 || rmode_was == 2,
                                     lost ? "lost" : rstop ? "start" : rmode < 0 ? "gone" : "limit");
                    if (rstop) R.f_stopped++;
                    if (lost) {
                        fprintf(stderr, "[NETPLAY] resume: this PC's seat was given up (its hold ran out, step %u): the "
                                "fight goes on offline\n", s);
                        rmode_was = 0;
                        InterlockedExchange(&N.lockstep, 0);
                        set_status("Your connection dropped for too long; continuing offline.");
                        toast(10000, "Your connection dropped for too long: the fight goes on offline and counts as your "
                              "loss if you were signed in. START quits.");
                        break;
                    }
                    if (rmode == 2 || (rmode == 0 && rmode_was == 2)) {
                        fprintf(stderr, "[NETPLAY] resume: this PC did not get back in time (step %u, %.1f s): continuing "
                                "offline; no player is named\n", s, (now - waited_since) / 1000.0);
                        rmode_was = 0;
                        InterlockedExchange(&N.lockstep, 0);
                        set_status("Your connection is unstable; continuing offline.");
                        toast(10000, "Could not reconnect in time. The fight goes on offline; a drop on your side can "
                              "count as your loss. START quits.");
                        break;
                    }
                    if (rstop) {
                        fprintf(stderr, "[NETPLAY] resume: this PC's player stopped waiting for player %d (START, step %u, "
                                "%.1f s): back to the room\n", late + 1, s, (now - waited_since) / 1000.0);
                        g_quit_why = "stopped waiting";
                        N.desync_quit = 1;      /* desync_quit_tick, between two updates: back to the room */
                    }
                }
                rmode_was = 0;
                if (decided) {
                    fprintf(stderr, "[NETPLAY] the match is decided and player %d went on ahead (step %u): the rest "
                            "runs on this PC alone\n", late, s);
                    /* its result is still the room's (netplay_on_result), once the step it was decided at is
                     * final: not a decision seen on predicted entries */
                    N.decided_alone = !N.rb_on || (N.rb_decided_step && N.final_step >= N.rb_decided_step);
                    InterlockedExchange(&N.lockstep, 0);
                    set_status("The match is over; the rest runs on this PC.");
                    break;
                }
                /* Three or more players and the one who stopped answering is not this PC's own link: it is
                 * gone for the others, who go on in lockstep with its port at rest (P_GONE; the relay says a
                 * crashed game is gone only after its 15 s). A player already gone whose rest step is still
                 * not agreed, or the last one left: offline, as below. */
                if (late >= 0 && late < MAXP && !(N.gone_mask >> late & 1)) {
                    ULONGLONG rx = N.last_rx, at;
                    uint32_t silent[MAXP], relay = rx < now ? (uint32_t)(now - rx) : 0, fresh = 0;
                    int q, go_on = 0;
                    for (q = 0; q < MAXP; q++) {
                        at = g_steps_at[q] ? g_steps_at[q] : waited_since;
                        silent[q] = at < now ? (uint32_t)(now - at) : 0;
                    }
                    if (netcheck_silent_cause(N.players, N.pos, late, silent, relay, SILENT_OWN_MS) != NETCHECK_OWN_LINK) {
                        EnterCriticalSection(&g_cs);
                        go_on = N.lockstep && gone_can_go_on(1u << late);
                        if (go_on) fresh = gone_mark(1u << late, "it stopped answering");
                        LeaveCriticalSection(&g_cs);
                    }
                    if (go_on) {
                        fprintf(stderr, "[NETPLAY] player %d sent no entries for %.1f s (step %u, waiting for %u)\n",
                                late + 1, (now - waited_since) / 1000.0, s, need);
                        if (fresh) gone_announce(fresh, need > (uint32_t)N.delay + 60);
                        waited_since = now;
                        continue;
                    }
                }
                g_conn.gave = 1;        /* build 109: the give-up's numbers for the "left" report (net_json) */
                g_conn.gave_need = need;
                g_conn.gave_late_pos = late >= 0 ? (uint32_t)late : 0;
                g_conn.gave_relay_ms = now > N.last_rx ? (uint32_t)(now - N.last_rx) : 0;
                g_conn.gave_peer_ms = late >= 0 && g_steps_at[late] && now > g_steps_at[late] ? (uint32_t)(now - g_steps_at[late]) : 0;
                fprintf(stderr, "[NETPLAY] connection at the give-up: relay heard %u ms ago, player %d's STEPS %u ms ago "
                        "(%u this match, the last for step %u); it holds this PC's entries up to %u (%s), this PC up to %u; "
                        "resends %u (%u entries), entries refilled %u\n", g_conn.gave_relay_ms, late + 1, g_conn.gave_peer_ms,
                        late >= 0 ? g_conn.rx[late] : 0, late >= 0 ? g_conn.last[late] : 0,
                        late >= 0 ? g_peer_ack[late] : 0, late >= 0 && g_peer_acks[late] ? "its trailer" : "an older build: unknown",
                        N.local_last, g_conn.resends, g_conn.resent, g_conn.refilled);
                fprintf(stderr, "[NETPLAY] gave up at step %u waiting for the entries up to %u (final %u, phase %u, "
                        "predicting %d, rollback %d); player %d has:", s, need, N.final_step, MEM32(G_MATCH_PHASE),
                        N.predicting, N.rb_on, late + 1);
                /* entries of another match are an earlier match's leftovers in the ring, never used */
                for (u = N.final_step + 1; u <= need + 2 && late >= 0; u++)
                    fprintf(stderr, " %u:%u/%08X", u, N.in_tag[late][u % RING], N.in_match[late][u % RING]);
                fprintf(stderr, " (match %08X; STEPS packets from it %u this session, the latest for match %08X "
                        "step %u)\n", N.match, late >= 0 ? g_steps_rx[late] : 0, late >= 0 ? g_steps_match[late] : 0,
                        late >= 0 ? g_steps_last[late] : 0);
                InterlockedExchange(&N.lockstep, 0);
                {   /* this PC heard nobody: its own connection dropped, not that player's */
                    ULONGLONG rx = N.last_rx, at;
                    uint32_t silent[MAXP], relay = rx < now ? (uint32_t)(now - rx) : 0, quiet;
                    int i;
                    for (i = 0; i < MAXP; i++) {
                        at = g_steps_at[i] ? g_steps_at[i] : waited_since;   /* read once: the network thread writes it */
                        silent[i] = at < now ? (uint32_t)(now - at) : 0;
                    }
                    if (netcheck_silent_cause(N.players, N.pos, late, silent, relay, SILENT_OWN_MS) == NETCHECK_OWN_LINK) {
                        quiet = netcheck_least_silence(N.players, N.pos, silent, relay);
                        fprintf(stderr, "[NETPLAY] this PC's connection is unstable: no data from the other players for "
                                "%.1f s (the relay's last packet %.1f s ago); no player is named\n", quiet / 1000.0,
                                relay / 1000.0);
                        set_status("Your connection is unstable; continuing offline.");
                        /* fits toast[160]: say that a drop on this side can still count (allcapskuma, 2026-11-05) */
                        toast(10000, "Your connection is unstable (no data for %u s). The fight goes on offline; "
                              "a drop on your side can count as your loss. START quits.", (quiet + 500) / 1000);
                        break;
                    }
                }
                if (rematch_lost) {
                    fprintf(stderr, "[NETPLAY] player %d never started the rematch (no answer in %.1f s): it runs offline\n",
                            late + 1, (now - waited_since) / 1000.0);
                    set_status("A player never started the rematch; it runs offline.");
                    toast(10000, "%s didn't start the rematch: it goes on offline and won't count. START quits.",
                          player_name(late));
                    break;
                }
                if (unheard) {
                    fprintf(stderr, "[NETPLAY] player %d sent nothing since the START: it is not in this match\n", late + 1);
                    set_status("A player never joined the match; it runs offline.");
                    toast(10000, "%s never joined the fight: it goes on offline and won't count. START quits.",
                          player_name(late));
                    break;
                }
                set_status("A player stopped answering during the fight; continuing offline.");
                if (late >= 0 && N.fighting_seen && need > (uint32_t)N.delay + 60 && !N.desync) {
                    report_left(1u << late);
                    if (rstop)      /* build 110: START stopped the wait */
                        toast(10000, "You stopped waiting: it counts as %s's loss if they were signed in. Back to the room.",
                              player_name(late));
                    else
                    toast(10000, "%s stopped answering: it counts as their loss if they were signed in. START quits.",
                          player_name(late));
                } else
                    toast(10000, "%s stopped answering: the fight goes on offline and won't count.", player_name(late));
                break;
            }
        }
    }
}

/* Tests (the offline soak): each step's pad words as the first pass read them, put back when the step
 * runs again, as an online match puts back the entries. Without it a re-run read whatever the test bot
 * decided anew (its memory is not rewound), so the soak counted the bot's second thoughts as steps that
 * "came out otherwise" (2026-11-02: 6% of steps; two re-runs of the same steps agreed on all). */
#define SOAK_PAD_RING 64
static uint32_t s_soak_pad[SOAK_PAD_RING][MAXP][8], s_soak_pad_tag[SOAK_PAD_RING][MAXP];
/* RECOMP_ROLLBACK_SOAK_WRONG: this re-run gets other buttons (a wrong prediction) for the steps from
 * s_soak_wrong on; reads for earlier steps (an update without a fight step at the start of the re-run
 * reads the last final step) stay right, as online, where only steps not yet final are predicted. Applied
 * to those too, the soak itself spoiled the save of the step it went back to (2026-11-02). */
static uint32_t s_soak_wrong;

/* RECOMP_ROLLBACK_SOAK_STICK=1 (build 117): in every re-run the sticks are others of the same class
 * (netfeel_left_class and netfeel_right_class), drawn anew: the steps must come out as in the first pass, or the
 * rule that leaves such guesses alone is wrong. The exact angle (a throw let go) gets the first pass's stick back,
 * as online the step then runs again on the real entry; =2 leaves it out, to see that this one does matter;
 * =3 swaps for a stick of any class, to see that the comparison finds it. */
static int soak_stick(void)
{
    static int v = -1;
    if (v < 0) v = getenv("RECOMP_ROLLBACK_SOAK_STICK") ? atoi(getenv("RECOMP_ROLLBACK_SOAK_STICK")) : 0;
    return v;
}

static unsigned s_stick_swaps, s_stick_angles, s_stick_angles_again;
static uint32_t s_soak_read[MAXP];      /* the step of the fighter's last pad read, as N.read_step */
static uint32_t s_soak_angle_step;      /* the step of the last exact angle read in a first pass: gone back over for sure */

static void soak_stick_swap(uint32_t at, int left)
{
    static uint32_t rnd = 0x2545F491u;
    float x = MEMF(at), y = MEMF(at + 4u), nx, ny;
    int c = left ? netfeel_left_class(x, y) : netfeel_right_class(x, y), tries;
    if (c < 0 || (!left && c == 8)) return;
    for (tries = 0; tries < 4000; tries++) {
        rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5;
        nx = (float)((double)(rnd & 0xFFFFu) / 32767.5 - 1.0);
        ny = (float)((double)(rnd >> 16) / 32767.5 - 1.0);
        if (soak_stick() != 3 && (left ? netfeel_left_class(nx, ny) : netfeel_right_class(nx, ny)) != c) continue;
        MEMF(at) = nx;
        MEMF(at + 4u) = ny;
        s_stick_swaps++;
        return;
    }
}

static void soak_stick_angle(uint32_t actor, uint32_t slot)
{
    uint32_t k = s_soak_read[slot] % SOAK_PAD_RING;
    if (!soak_depth() || !N.rb_on || !soak_stick()) return;
    s_stick_angles++;
    if (!N.resim) { s_soak_angle_step = s_soak_read[slot] + 1; return; }
    s_stick_angles_again++;
    if (soak_stick() == 2 || s_soak_pad_tag[k][slot] != s_soak_read[slot] + 1) return;
    MEM32(actor + 0x9FCu) = s_soak_pad[k][slot][2];
    MEM32(actor + 0xA00u) = s_soak_pad[k][slot][3] ^ 0x80000000u;       /* sub_001BAA00 keeps -Y */
}

static void soak_pad(uint32_t actor)
{
    uint32_t slot, base, k, i;
    if (actor < ACTORS || (actor - ACTORS) % STRIDE) return;
    slot = (actor - ACTORS) / STRIDE;
    if (slot >= MAXP || !(base = pad_row(slot))) return;
    k = N.step % SOAK_PAD_RING;
    s_soak_read[slot] = N.step;
    if (!N.resim) {
        for (i = 0; i < 8; i++) s_soak_pad[k][slot][i] = MEM32(base + i * 4u);
        s_soak_pad_tag[k][slot] = N.step + 1;
    } else if (s_soak_pad_tag[k][slot] == N.step + 1) {
        for (i = 0; i < 8; i++) MEM32(base + i * 4u) = s_soak_pad[k][slot][i];
        /* a wrong prediction: the buttons of 23 steps earlier (another press, another stick) */
        if (s_soak_wrong && N.step >= s_soak_wrong && s_soak_pad_tag[(N.step + SOAK_PAD_RING - 23) % SOAK_PAD_RING][slot] == N.step + 1 - 23)
            for (i = 0; i < 7; i++) MEM32(base + i * 4u) = s_soak_pad[(N.step + SOAK_PAD_RING - 23) % SOAK_PAD_RING][slot][i];
        if (soak_stick()) {
            soak_stick_swap(base + 8u, 1);
            soak_stick_swap(base + 16u, 0);
        }
    }
}

/* The step of the fight a pad read belongs to, counted from its first step: in a lockstep or rollback
 * fight (and the rollback soak) the agreed step, which rollback's re-runs repeat; otherwise this PC's
 * own count. */
static uint32_t round_step(void)
{
    return N.lockstep || soak_depth() ? N.step : start_countdown_offline_step();
}

/* build 81: an online fight (lockstep or rollback, a spectator's, the rollback soak) always has the start
 * countdown, whatever [gameplay] offline_countdown says, so every PC holds the same steps */
static int fight_online(void)
{
    return N.lockstep || soak_depth();
}

int netplay_countdown_active(void) { return start_countdown_active(fight_online()); }

/* Build 121: whether the next fight step would stand still for another player's entry (netplay_on_step's wait, the same
 * entries). Asked before a frame runs a second step (sub_000D75E0, src/recomp_manual.c). */
int netplay_step_would_wait(void)
{
    uint32_t s = N.step + 1, need;
    int i, wait = 0;
    if (!N.lockstep || N.watching || N.resim || !N.fighting_seen || MEM32(G_MATCH_PHASE) != 1u) return 0;
    need = N.predicting ? (s > RB_AHEAD ? s - RB_AHEAD : 0) : s;
    if (need <= (uint32_t)N.delay) return 0;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.players && i < MAXP; i++)
        if (i != N.pos && !entry_known(i, need)) wait = 1;
    LeaveCriticalSection(&g_cs);
    g_fight_waits.late += wait;
    return wait;
}

/* Build 117: each switch on its own, an environment variable (tests) over settings.ini's [online] line. */
static int feel_switch(const char *env, const char *key)
{
    const char *v = getenv(env);
    int on = v && *v ? *v != '0' : recomp_settings_get("online", key, 1) != 0;
    fprintf(stderr, "[ROLLBACK] %s %s ([online] %s)\n", key, on ? "on" : "off", key);
    return on;
}

/* Build 117: evens the PCs out (netplay_feel_rules.h, NetSync), once per step right after this step's own entry
 * went out. The PC that is ahead of the player furthest behind lets a tick of its 60 Hz clock go by now and then
 * (defjam_frame_clock_give_back): one picture stays up for another 1/60 s, the next step runs that much later, and
 * nothing of a step changes. Only while this PC predicts in a running fight: not in lockstep (the waits keep those
 * together), not from the decision on, not for a spectator. A player with a build before 109 says nothing about
 * what it holds: then not at all. */
extern void defjam_frame_clock_give_back(void);     /* src/recomp_manual.c */
static void sync_step(void)
{
    static int on = -1;
    double ahead = 0.0;
    int i, have = 0;
    if (on < 0) on = feel_switch("RECOMP_NETPLAY_TIME_SYNC", "time_sync");
    {   /* tests: RECOMP_TEST_NET_STALL=<step>,<ms>[,<every>]: this copy stands still for that long at that step (and
         * every so many steps again), a PC that loses time to the other one */
        static int at = -1, ms, every;
        if (at < 0) {
            at = 0;
            if (getenv("RECOMP_TEST_NET_STALL")) sscanf(getenv("RECOMP_TEST_NET_STALL"), "%d,%d,%d", &at, &ms, &every);
        }
        if (at > 0 && N.step >= (uint32_t)at && (N.step == (uint32_t)at || (every > 0 && (N.step - (uint32_t)at) % (uint32_t)every == 0)))
            Sleep((DWORD)ms);
    }
    if (!N.predicting || N.resim || N.watching || N.rb_decided_step || MEM32(G_MATCH_PHASE) != 1u) {
        netsync_reset(&g_sync);
        return;
    }
    EnterCriticalSection(&g_cs);
    for (i = 0; i < N.players && i < MAXP; i++) {
        double a;
        if (i == N.pos || (N.gone_mask >> i & 1) || g_sync_match[i] != N.match) continue;
        a = netfeel_ahead(N.local_last, g_sync_last[i], g_sync_last[i], g_sync_ack[i]);
        if (!have || a > ahead) ahead = a;
        have = 1;
    }
    LeaveCriticalSection(&g_cs);
    if (have) {
        if (!N.rbm.ahead_n || ahead < N.rbm.ahead_min) N.rbm.ahead_min = ahead;
        if (!N.rbm.ahead_n || ahead > N.rbm.ahead_max) N.rbm.ahead_max = ahead;
        N.rbm.ahead_sum += ahead;
        N.rbm.ahead_n++;
    }
    if (on && netsync_step(&g_sync, have, ahead)) {
        N.rbm.given++;
        defjam_frame_clock_give_back();
    }
}

/* Build 117: sub_001DB1B0 is about to read the exact angle of this fighter's left stick (a throw let go; the only
 * place that does). A step that did so on a guess is wrong with any other angle. */
void netplay_on_stick_angle(uint32_t actor)
{
    uint32_t slot = (actor - ACTORS) / STRIDE, k;
    if (actor < ACTORS || (actor - ACTORS) % STRIDE || slot >= MAXP) return;
    if (!N.lockstep) { soak_stick_angle(actor, slot); return; }
    if (N.eight) {
        if (cpu_slot((int)slot)) return;
        slot = (uint32_t)fpos((int)slot);       /* the records are by position */
    }
    /* the record of the read the raw stick came from, whether or not the step count has moved on since */
    k = N.read_step[slot] % RING;
    if (N.used_tag[slot][k] != N.read_step[slot] + 1) return;
    N.used_exact[slot][k] = 1;
    if (N.used_pred[slot][k]) N.rbm.exact++;
}

/* Build 117: whether step record k of player i, run on a guess, needs no second run though the real entry is
 * another one: the difference cannot have changed anything (netfeel_same_input). Under g_cs. */
static int guess_good_enough(int i, uint32_t k)
{
    static int on = -1;
    if (on < 0) on = feel_switch("RECOMP_ROLLBACK_STICK_CLASS", "stick_class");
    return on && !N.used_mixed[i][k] && netfeel_same_input(N.used[i][k], N.in[i][k], N.used_exact[i][k]);
}

static void pad_read_body(uint32_t actor);
void netplay_on_pad_read(uint32_t actor)
{
    pad_read_body(actor);
    /* build 77: the start countdown holds every fighter at rest once the entry is in place, by the
     * step number every PC shares (start_countdown.h) */
    start_countdown_hold(actor, round_step(), fight_online());
}

/* 8-way, a player of fighter slots 4..7: this update's poll of its pad, from the row of the port it is on. That row is
 * another player's fighter's, whose entry goes over it when it reads, so the poll is taken at the update's first read. */
static void eight_port_poll(void)
{
    uint32_t row;
    int i;
    if (N.resim || N.watching || N.pos < 0 || fslot(N.pos) < 4) return;
    row = PAD_TABLE + (uint32_t)local_port() * 0x20u;
    if (MEM32(row + 28) == MARK) return;
    for (i = 0; i < ENTRY; i++) N.port_poll[i] = MEM8(row + (uint32_t)i);
    MEM32(row + 28) = MARK;
}

static void pad_read_body(uint32_t actor)
{
    uint32_t slot, base, s;
    int i;
    uint8_t entry[ENTRY];
    if (!N.lockstep) {
        if (soak_depth() && N.rb_on) soak_pad(actor);
        return;
    }
    if (actor < ACTORS || (actor - ACTORS) % STRIDE) return;
    slot = (actor - ACTORS) / STRIDE;
    if (N.eight) eight_port_poll();
    if (slot >= MAXP || cpu_slot((int)slot) || !(base = pad_row(slot))) return;
    slot = (uint32_t)fpos((int)slot);       /* the player's position from here on; base is its fighter's row */
    /* This PC's player: a fresh poll (no marker) is the input to send next. */
    if ((int)slot == N.pos && MEM32(base + 28) != MARK && !N.resim) {
        int own = fslot(N.pos) < 4;
        for (i = 0; i < 7 && !own; i++) own = MEM32(base + (uint32_t)i * 4u) != 0;     /* slots 4..: a test's own write */
        EnterCriticalSection(&g_cs);
        for (i = 0; i < ENTRY; i++) N.latest_local[i] = own ? MEM8(base + (uint32_t)i) : N.port_poll[i];
        N.latest_local[28] = N.latest_local[29] = N.latest_local[30] = N.latest_local[31] = 0;
        LeaveCriticalSection(&g_cs);
        commit_local(N.step + (uint32_t)N.delay);      /* this step's poll: delay steps on, not one more */
        sync_step();
    }
    s = N.step;
    N.read_step[slot] = s;
    memset(entry, 0, sizeof(entry));
    if (s > (uint32_t)N.delay) {
        uint32_t k = s % RING;
        int predicted = 0;
        EnterCriticalSection(&g_cs);
        if (N.watching)
            spec_entry((int)slot, s, entry);    /* spectator mode: the whole match is kept */
        else if (entry_known((int)slot, s))
            memcpy(entry, N.in[slot][k], ENTRY);
        else if (N.predicting || N.resim) {     /* not here yet: that player's last entry */
            uint32_t t;
            predicted = 1;
            for (t = s - 1; t > (uint32_t)N.delay && t + 64 > s; t--)
                if (N.in_tag[slot][t % RING] == t + 1 && N.in_match[slot][t % RING] == N.match) {
                    memcpy(entry, N.in[slot][t % RING], ENTRY);
                    break;
                }
            /* Build 78: the poll-edge word (+4, the buttons pressed at that poll) is guessed 0: a held button goes
             * on being held, no new press. Repeating it (builds 17-77) guessed the press again on every step after
             * it, wrong each time, so every press cost a second rollback one step later (relay replays: 55 edge
             * words per 1000 steps, rollback-high-ping-study.md 3g). A guess never reaches a final step: a step
             * that ran on one is compared with the real entry byte for byte and run again when they differ, so
             * the rule cannot part the PCs. RECOMP_ROLLBACK_PREDICT=repeat (tests): the old guess. */
            if (!predict_repeat_edge()) memset(entry + 4, 0, 4);
        }
        if ((int)slot != N.pos) N.step_reads[k]++;
        if ((int)slot != N.pos && !N.watching) {
            /* A step can read its pads more than once: updates that run no fight step (slow motion, moves
             * that stop the steps) read the entries of the step still current. If one of those reads ran
             * on a prediction and a later one on the entry that had arrived meanwhile, the record said
             * "real" and the step that had used the prediction was never run again: the PCs parted by a
             * few thousandths in the fighters' positions (two-copy runs, 2026-11-02, steps 10 200 and
             * 37 440). So a prediction, once used in a step, stays recorded until a re-run reads it anew
             * (rollback_to clears the records), and two different predictions in one step count as wrong. */
            if (N.used_tag[slot][k] == s + 1 && N.used_pred[slot][k]) {
                if (predicted && memcmp(N.used[slot][k], entry, ENTRY)) N.used_mixed[slot][k] = 1;
                if (!predicted) {
                    static unsigned told;
                    if (told++ < 20)
                        fprintf(stderr, "[ROLLBACK] step %u read slot %u's prediction, then its entry, in one step: "
                                "kept as predicted\n", s, slot);
                }
            } else {
                memcpy(N.used[slot][k], entry, ENTRY);
                N.used_tag[slot][k] = s + 1;
                N.used_pred[slot][k] = (uint8_t)predicted;
                N.used_mixed[slot][k] = N.used_exact[slot][k] = 0;
            }
        }
        LeaveCriticalSection(&g_cs);
    }
    {   /* RECOMP_NETPLAY_PADLOG=n: the first n reads, polled and injected, with the slot's bindings */
        static int budget = -1;
        if (budget < 0) budget = getenv("RECOMP_NETPLAY_PADLOG") ? atoi(getenv("RECOMP_NETPLAY_PADLOG")) : 0;
        if (budget > 0 && (s % 30 == 5 || s < 8)) {
            uint32_t bind = 0x003B90C8u + (slot & 3u) * 0x18u;
            budget--;
            fprintf(stderr, "[PADLOG] step %u slot %u polled %08X %08X %08X w7 %08X | injected %08X %08X %08X | "
                    "mask %08X bind %08X %08X %08X %08X %08X %08X\n", s, slot,
                    MEM32(base), MEM32(base + 4), MEM32(base + 8), MEM32(base + 28),
                    get32(entry), get32(entry + 4), get32(entry + 8), MEM32(0x003B8FC8u + (slot & 3u) * 4u),
                    MEM32(bind), MEM32(bind + 4), MEM32(bind + 8), MEM32(bind + 12), MEM32(bind + 16), MEM32(bind + 20));
        }
    }
    for (i = 0; i < 7; i++)
        MEM32(base + (uint32_t)i * 4) = get32(entry + i * 4);
    MEM32(base + 28) = MARK;
}

/* ---- rollback ---------------------------------------------------------------------------
 *
 * At the start of every game update (the main loop's dt read, src/recomp_manual.c) the state is
 * saved for the step about to run. When an entry arrives that differs from the prediction a step
 * ran with, the save from before that step is loaded and the updates since are run again here,
 * the way the main loop runs them (sub_00011CD0: input, the screen manager, the event manager and
 * its snapshot, the render subsystem's tick), with the sound engine's commands silenced. */
extern void sub_000DD930(void);     /* the input subsystem's update: ecx = it, dt */
extern void sub_00077040(void);     /* the screen manager's update: ecx = it, dt; al = go on */
extern void sub_000BD860(void);     /* the event manager: ecx = it */
extern void sub_000BDF40(void);     /* its copy of the public buffers: ecx = it */
extern void sub_0001A240(void);     /* the render subsystem's per-update tick: ecx = it, dt */
extern void sub_00137010(void);     /* the sound engine's command call */
#define DT_BITS 0x3C888889u         /* 1/60, the constant every update gets */

void netplay_sound_command(void)
{
    if (N.resim) { g_eax = 0; g_esp += 4; return; }     /* cdecl: the caller pops the arguments */
    if (N.rb_on && rollback_sound_command_dead(g_esp)) { g_eax = 0; g_esp += 4; return; }
    rollback_sound_context(1);
    sub_00137010();
    rollback_sound_context(0);
}

/* The audio subsystem's message-bus handlers (rollback-step-structure.md 2.1): while steps run
 * again they do nothing, so the game's sound state stays what the sound engine was told. cdecl. */
/* 00034FD0 (the current-ambience object at [0x33EBC4]: stops and frees it, makes a new 0x24 one in
 * the arena and hands it to the engine) and 000379E0 were missing from the list taken from the
 * subscription call sites: run again in re-runs they rebuilt engine objects on payloads a load had
 * brought back, and a normal update after them walked junk in the engine's lists (sub_0013A750 from
 * sub_0013A430 <- sub_00034FD0, sub_0013A270, fault values like C9742400 = -1e6f; two-copy runs at
 * venue 24, 2026-11-02; hoodiebatman's F9 3ee301 and the build-28 7b829d are this class). The bus
 * audit below names 20 more of the audio code's handlers on the bus (F0000000/01/0A-0F/24/27-2E,
 * F1000003/05-07/0C, logs/dj/20261102-173220-online); silencing all of them as well made both PCs
 * leave each other after the knockout ("the match is decided and player N went on ahead", the
 * rematches then offline; -173704-online): some of them feed the fight's end sequence. Not silenced. */
#define SOUND_HANDLERS(X) X(00034A60) X(00038440) X(00035250) X(00035670) X(00035890)                           X(00035970) X(00035A20) X(00035AE0) X(00038620) X(00038760) X(00034FD0) X(000379E0)
#define SOUND_WRAP(a) extern void sub_##a(void);     static void snd_##a(void) { if (N.resim) { g_eax = 0; g_esp += 4; return; } sub_##a(); }
SOUND_HANDLERS(SOUND_WRAP)

/* Build 122: BLAZIN' and the sound (player report, 2026-12-19: "when someone activates blazin it goes silent"). The fight
 * tells the audio code three things a press starts at once: F1000000 (slot) a fighter goes BLAZIN' (sub_00038620: the
 * cry, the BLAZIN' mix and music), F1000001 (slot) it is over (sub_00035670: the music comes back), F1000004 (slot, on)
 * the meter is full or no longer (sub_00035AE0). The other player's press always arrives late with rollback, so the step
 * it starts in is mostly a re-run, where those handlers do nothing: the start was never heard, and an end that fell in
 * a re-run left the BLAZIN' mix on. The handlers keep a flag per fighter (0x3403BB active, 0x3403BA ready, 0x64 apart;
 * never rolled back) and do nothing when it already says so, and the fighter's record has the truth (+0x93E bit 1
 * active, bit 0 ready; both are written in the function that tells). So after the re-runs, between two updates, a flag
 * that differs from the record gets the message it missed. Only the sound side is touched: the same code a PC without a
 * re-run ran in the step itself. RECOMP_ROLLBACK_BLAZIN_SYNC=0 (tests): off. */
#define SND_BLAZIN_READY  0x003403BAu
#define SND_BLAZIN_ACTIVE 0x003403BBu
#define SND_FIGHTER       0x64u
static unsigned g_blazin_synced;
static void blazin_sound_tell(void (*handler)(void), uint32_t msg, uint32_t slot, uint32_t on)
{
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    uint32_t args[2], at = (g_esp - 0x20u) & ~3u, keep[2];
    double fp[8];
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    memcpy(fp, g_fp_stack, sizeof(fp));
    keep[0] = MEM32(at); keep[1] = MEM32(at + 4u);
    MEM32(at) = slot;                   /* the message's record: the slot, then the flag byte */
    MEM32(at + 4u) = on;
    args[0] = msg;
    args[1] = at;
    g_esp = at;                         /* guest_call goes below it */
    guest_call(handler, 0, 2, args);
    MEM32(at) = keep[0]; MEM32(at + 4u) = keep[1];
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
}

static void blazin_sound_sync(void)
{
    static int on = -1;
    uint32_t slot;
    if (on < 0) on = !(getenv("RECOMP_ROLLBACK_BLAZIN_SYNC") && *getenv("RECOMP_ROLLBACK_BLAZIN_SYNC") == '0');
    if (MEM32(G_MATCH_PHASE) != 1u) return;
    for (slot = 0; slot < (uint32_t)N.fighters && slot < 4u; slot++) {     /* the sound code has the game's four */
        uint8_t state = MEM8(ACTORS + slot * STRIDE + 0x93Eu);
        uint32_t f = slot * SND_FIGHTER;
        int active = (state & 2u) != 0, ready = (state & 3u) != 0;
        if ((MEM8(SND_BLAZIN_ACTIVE + f) != 0) != active) {
            if (g_blazin_synced++ < 40)
                fprintf(stderr, "[ROLLBACK] step %u: fighter %u's BLAZIN' %s was in a re-run: the sound is told now%s\n", N.step,
                        slot, active ? "start" : "end", on ? "" : " (off: not told)");
            if (on) blazin_sound_tell(active ? sub_00038620 : sub_00035670, active ? 0xF1000000u : 0xF1000001u, slot, 0);
        }
        if ((MEM8(SND_BLAZIN_READY + f) != 0) != ready) {
            if (g_blazin_synced++ < 40)
                fprintf(stderr, "[ROLLBACK] step %u: fighter %u's BLAZIN' meter %s was in a re-run: the sound is told now%s\n",
                        N.step, slot, ready ? "full" : "gone", on ? "" : " (off: not told)");
            if (on) blazin_sound_tell(sub_00035AE0, 0xF1000004u, slot, (uint32_t)ready);
        }
    }
}

/* Once per process, at the first rollback fight: every message-bus handler in the audio code
 * (0x30000..0x3E200) that is not silenced in re-runs (rollback-step-structure.md 2.1: entries at
 * [0x39E84C], [0x39E844] of them, [0x39E850] apart; +4 the message, +8 the handler count, +0xC on the
 * handlers). Each one named here runs again in re-runs. */
static void bus_audit(void)
{
    static int done;
    uint32_t n = MEM32(0x0039E844u), arr = MEM32(0x0039E84Cu), stride = MEM32(0x0039E850u), i, k, told = 0;
    if (done++ || !arr || !stride || n > 512) return;
    for (i = 0; i < n; i++) {
        uint32_t e = arr + i * stride, cnt = MEM32(e + 8u);
        if (!MEM8(e) || cnt > 32) continue;
        for (k = 0; k < cnt; k++) {
            uint32_t h = MEM32(e + 0xCu + 4u * k);
            int known = 0;
#define SOUND_KNOWN(a) if (h == 0x##a##u) known = 1;
            SOUND_HANDLERS(SOUND_KNOWN)
#undef SOUND_KNOWN
            if (h >= 0x00030000u && h < 0x0003E200u && !known && told++ < 24)
                fprintf(stderr, "[ROLLBACK] bus handler %08X of the audio code (message %08X) runs in re-runs\n", h,
                        MEM32(e + 4u));
        }
    }
    fprintf(stderr, "[ROLLBACK] message bus: %u entries, %u audio handlers not silenced in re-runs\n", n, told);
}

/* The weapon manager (CLogic+0x2C9E4 = 0x376144, 16 slots of 0xD0; docs/research/weapon-position-timing.md):
 * its update (vtable+8, called once per game update through the task list, so recomp_lookup_manual
 * hands it out through netplay_sound_handler) moves the weapons lying in the arena. While a room's match
 * loads, the game updates at each PC's own pace, so the weapons had settled differently by the first
 * fight step (four-copy Team test, 2026-10-26: their matrices differed at step 1, the fighters at step
 * 2). In a lockstep room match the update waits for the first fight step; from then on it runs once a
 * step on every PC. */
extern void sub_000BCC50(void);
static unsigned g_weapon_waits;

/* Build 112: the slots in use only (type +4 not -1). A slot the game gave back keeps the words of its last weapon (the
 * round-end reset sub_000BC060 frees, it does not clear), and a rematch, which does not load the venue again, starts
 * with them: the two PCs' left-over words differed while every slot was free (online --matches 3 --rematch, m2
 * desync at step 60, release/112 20261125-222841). Nothing reads a free slot's words; a new weapon sets them. */
static uint32_t weapon_hash(void)
{
    uint32_t h = 2166136261u, slot, k;
    for (slot = 0; slot < 16; slot++) {
        uint32_t obj = WEAPON_MANAGER + slot * 0xD0u + 0xCu;
        if (MEM32(obj + 4u) == 0xFFFFFFFFu) continue;
        for (k = 0; k < 16; k++) h = (h ^ MEM32(obj + 4u * k)) * 16777619u;
    }
    return h;
}

/* Build 112: a weapon a spectator holds follows the spectator's hand (joint 0xA of the member's model: sub_000BAF90 ->
 * sub_000445C0 -> sub_000261B0 reads the joint matrices of the model's controller at +0x140), and it is placed by the
 * member's "on screen" byte (animation object +0x42). All of it comes from the crowd's draw: sub_00084B40 tests the camera
 * (sub_000849C0 writes +0x42) and only for a member on screen samples the pose (sub_000230A0, then sub_000252A0), and
 * sub_000838E0 then gives the model its size (sub_00024C20, model +0x2E0: one PC still had the load's 1.04 where the
 * other had crowd_reset's 1.0, floor 32 step 992, both without re-runs). So the
 * weapon's matrix depended on the frames drawn and on the camera: a rollback re-run draws nothing and read the pose
 * the last drawn frame left (floor 34, step 957: the first held matrix differed in the third digit after 380 re-run
 * steps on one PC), and when such a weapon is tossed the fight's weapon entry takes that matrix (sub_000BBF30). In an
 * online fight every PC now poses each spectator that holds a weapon right before the manager's update, from the clip
 * time the crowd update set, and the update sees the member on screen; the byte goes back afterwards for the draw.
 * RECOMP_NETPLAY_CROWD_HOLD=game (tests): as the game. */
extern void sub_00044210(void);
extern void sub_000230A0(void);
extern void sub_000252A0(void);
extern void sub_00024C20(void);
#define CROWD_HOLD_MAX 16
static int crowd_hold_in_step(void)
{
    static int on = -1;
    if (on < 0) on = !(getenv("RECOMP_NETPLAY_CROWD_HOLD") && !strcmp(getenv("RECOMP_NETPLAY_CROWD_HOLD"), "game"));
    return on;
}

/* poses the holders; returns how many on-screen bytes it set (their objects and old bytes in anim/was) */
static int crowd_hold_pose(uint32_t *anim, uint8_t *was)
{
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    uint32_t recs = MEM32(0x003494E4u), count = MEM32(0x003494E0u), slot, arg;
    double fp[8];
    int fp_top = g_fp_top, n = 0, k;
    uint16_t fp_cw = g_fp_control_word;
    if (!recs || !count || count > 256u) return 0;
    memcpy(fp, g_fp_stack, sizeof(fp));
    for (slot = 0; slot < 16u; slot++) {
        uint32_t obj = WEAPON_MANAGER + slot * 0xD0u + 0xCu, owner = MEM32(obj + 8u), a, model;
        if (MEM32(obj + 4u) == 0xFFFFFFFFu || owner < 4u || owner - 4u >= count) continue;  /* empty, or not a spectator's */
        if (N.eight && eightway_holds_weapon(obj)) continue;    /* 8-way: fighters 5.. */
        arg = MEM32(recs + (owner - 4u) * 0x34u + 0x2Cu);     /* the member's index, as sub_000BAF90 reads it */
        guest_call(sub_00044210, 0, 1, &arg);
        a = g_eax;
        if (a < GUEST_WINDOW_LO || a >= GUEST_WINDOW_HI) continue;
        model = MEM32(a + 0xCu);
        if (model < GUEST_WINDOW_LO || model >= GUEST_WINDOW_HI) continue;
        for (k = 0; k < n && anim[k] != a; k++) {}
        if (k < n) continue;                                  /* two weapons in one hand: posed once */
        {   /* the size the draw gives the model (sub_000838E0: sub_00024C20 with A+0x3C = member+0x11C, for a member on
             * screen only), so the hand is where the size crowd_reset set puts it on every PC */
            uint32_t size[3];
            size[0] = size[1] = size[2] = MEM32(a + 0x3Cu);
            guest_call(sub_00024C20, model, 3, size);
        }
        guest_call(sub_000230A0, model + 0x140u, 0, NULL);
        guest_call(sub_000252A0, model, 0, NULL);
        if (n < CROWD_HOLD_MAX) {
            anim[n] = a;
            was[n] = MEM8(a + 0x42u);
            MEM8(a + 0x42u) = 1;
            n++;
        }
    }
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
    return n;
}

static int weapon_steps_only(void)
{
    static int on = -1;
    if (on < 0) on = !(getenv("RECOMP_NETPLAY_WEAPON_UPDATES") && !strcmp(getenv("RECOMP_NETPLAY_WEAPON_UPDATES"), "all"));
    return on;
}

static void weapon_update(void)
{
    uint32_t anim[CROWD_HOLD_MAX];
    uint8_t was[CROWD_HOLD_MAX];
    int held = 0, k;
    if (N.lockstep && N.lobby && N.match_live && (!N.match_seen || N.step == 0)) {
        g_weapon_waits++;
        g_esp += 8;                 /* thiscall, ret 4: the dt argument and the return address */
        return;
    }
    /* Build 112: in a room's match the manager moves the weapons only in a game update that ran a fight step, so once
     * per step on every PC. The updates without one ran at each PC's own pace: the results after a fight (a floor's
     * weapons went into the next Team Tower floor apart: step 1 of floor 31 differed after a clean floor 30, desync at
     * step 60) and the fight's own pauses. RECOMP_NETPLAY_WEAPON_UPDATES=all (tests, every copy): every update. */
    if (!g_stepped && !N.resim) g_fight_waits.idle++;   /* the fight's pacing: the game goes on, the fight does not */
    if (N.lobby && !g_stepped && weapon_steps_only()) {
        g_weapon_idle++;
        g_esp += 8;
        return;
    }
    if (N.lockstep && N.match_live && crowd_hold_in_step()) held = crowd_hold_pose(anim, was);
    sub_000BCC50();
    for (k = 0; k < held; k++) MEM8(anim[k] + 0x42u) = was[k];
}

/* EAGL's dynamic vertex buffers. A draw command of a render method (the interpreter's cursor,
 * [0x3A597C]) that copies its vertices each frame (sub_001189B0) keeps a buffer object at +0x10
 * (0x30 bytes: the current D3D buffer, three D3D buffers in turn, their size), its size in vertices
 * at +0x14 and the source at +0x18. The object comes from EAGL's allocation callback (sub_00029800,
 * [0x2E3988]) when the command first draws or needs more room, and goes back through its free
 * callback (sub_00029840, [0x2E398C]); its D3D buffers live in the XAPI heap and contiguous memory.
 * Drawing happens only in normal updates, never in the steps a rollback runs again, so all of this
 * follows the device, not the fight. Left to the saves (rollback-plan-2026-11.md, fifth round): a
 * load to before a command's first draw gave it "no buffer" again, the next frame made another
 * object and three more D3D buffers in the heap block the load had freed again, and within a few
 * loads the heap's free list held junk (allocations at 80F92F00, 00FA1270, 01080001) and a frame
 * copied its vertices through it (sub_001ED010 from sub_001189B0+0x116; every created-fighter soak
 * at step 1698, where the beaten fighter's low-health HUD first shows). In a rollback fight the
 * objects now come from the arena, which no load touches, and after every load each command keeps
 * the words it had before it (when the load gave it "no buffer" or one of the objects made here). */
extern void sub_00029800(void);
extern void sub_00029840(void);
#define DYNVB_CMDS 256
#define DYNVB_OBJS 8
static struct { uint32_t cmd, obj[DYNVB_OBJS], nobj, live[3]; } g_dynvb[DYNVB_CMDS];
static unsigned g_dynvb_fixed, g_dynvb_full;

static int dynvb_draw_call(uint32_t ret)
{
    return N.rb_on && !N.resim && rollback_on_game_thread() && (ret == 0x00118A29u || ret == 0x00118A52u || ret == 0x00118A04u);
}

static int dynvb_find(uint32_t cmd, int add)
{
    unsigned k;
    for (k = 0; k < g_ndynvb && g_dynvb[k].cmd != cmd; k++) {}
    if (k < g_ndynvb) return (int)k;
    if (!add) return -1;
    if (g_ndynvb == DYNVB_CMDS) {
        if (!g_dynvb_full++) fprintf(stderr, "[ROLLBACK] more than %d draw commands with dynamic vertex buffers\n", DYNVB_CMDS);
        return -1;
    }
    g_dynvb[g_ndynvb].cmd = cmd;
    g_dynvb[g_ndynvb].nobj = 0;
    return (int)g_ndynvb++;
}

/* cdecl (size, flags) */
static void eagl_alloc_hook(void)
{
    uint32_t ret = MEM32(g_esp), a, cmd;
    int k;
    if (!dynvb_draw_call(ret)) { sub_00029800(); return; }
    cmd = MEM32(0x003A597Cu);
    k = dynvb_find(cmd, 1);
    a = k >= 0 ? rollback_live_alloc(MEM32(g_esp + 4u)) : 0;
    if (!a) { sub_00029800(); return; }
    g_dynvb[k].obj[g_dynvb[k].nobj++ % DYNVB_OBJS] = a;
    g_eax = a;
    g_esp += 4;                 /* ret */
}

/* cdecl (block). Any caller: the render method's own teardown at the match's end frees these too. */
static void eagl_free_hook(void)
{
    if (rollback_live_free(MEM32(g_esp + 4u))) { g_esp += 4; return; }     /* an arena block (made above) */
    sub_00029840();
}

static void dynvb_before_load(void)
{
    unsigned k;
    for (k = 0; k < g_ndynvb; k++) {
        g_dynvb[k].live[0] = MEM32(g_dynvb[k].cmd + 0x10u);
        g_dynvb[k].live[1] = MEM32(g_dynvb[k].cmd + 0x14u);
        g_dynvb[k].live[2] = MEM32(g_dynvb[k].cmd + 0x18u);
    }
}

static void dynvb_after_load(void)
{
    unsigned k, j, n;
    for (k = 0; k < g_ndynvb; k++) {
        uint32_t now = MEM32(g_dynvb[k].cmd + 0x10u), was = g_dynvb[k].live[0];
        int ours = now == 0 || now == 0xFFFFFFFFu, live = was == 0 || was == 0xFFFFFFFFu;
        if (now == was) continue;
        n = g_dynvb[k].nobj < DYNVB_OBJS ? g_dynvb[k].nobj : DYNVB_OBJS;
        for (j = 0; j < n; j++) {
            if (g_dynvb[k].obj[j] == now) ours = 1;
            if (g_dynvb[k].obj[j] == was) live = 1;
        }
        /* both sides must be this command's: the load gave it "no buffer" or an object made here, and
         * before the load it held one (not a block given back since, filled with 0D0D0D0D) */
        if (!ours || !live) continue;
        MEM32(g_dynvb[k].cmd + 0x10u) = g_dynvb[k].live[0];
        MEM32(g_dynvb[k].cmd + 0x14u) = g_dynvb[k].live[1];
        MEM32(g_dynvb[k].cmd + 0x18u) = g_dynvb[k].live[2];
        if (g_dynvb_fixed++ < 4)
            fprintf(stderr, "[ROLLBACK] draw command %08X: kept its vertex buffer object %08X over the loaded %08X\n",
                    g_dynvb[k].cmd, g_dynvb[k].live[0], now);
    }
}

void *netplay_sound_handler(uint32_t va)
{
    if (va == 0x000BCC50u) return (void *)weapon_update;
    if (va == 0x00029840u) return (void *)eagl_free_hook;     /* EAGL's free callback ([0x2E398C]) */
    if (va == 0x00029800u) return (void *)eagl_alloc_hook;    /* EAGL's allocation callback ([0x2E3988]) */
#define SOUND_CASE(a) if (va == 0x##a##u) return (void *)snd_##a;
    SOUND_HANDLERS(SOUND_CASE)
    return NULL;
}

static uint32_t g_last_rb_target, g_last_rb_from;

/* For other diagnostics (the crowd guard in recomp_manual.c): where the fight and its rollback are. */
int netplay_rollback_brief(char *out, int size)
{
    if (!N.lockstep) return snprintf(out, (size_t)size, "not in an online fight (update %u)", N.updates);
    return snprintf(out, (size_t)size, "step %u, final %u, update %u, rollback %s, %u rollbacks (deepest %u, the last back to %u from %u)%s",
                    N.step, N.final_step, N.updates, N.rb_on ? "on" : "off", N.rb_count, N.rb_deepest,
                    g_last_rb_target, g_last_rb_from, N.resim ? ", running steps again" : "");
}

static void rollback_crash_state(void)
{
    fprintf(stderr, "[ROLLBACK] at the crash: %s, step %u, final %u, update %u, %u rollbacks, the last back to %u from %u, thread %lu%s\n",
            N.resim ? "running steps again" : "a normal update", N.step, N.final_step, N.updates, N.rb_count,
            g_last_rb_target, g_last_rb_from, (unsigned long)GetCurrentThreadId(), N.predicting ? ", predicting" : "");
    /* The counts above are the process's (B7); a crash in a lockstep match after rollback matches still showed
     * the last rollback match's (F9 9aafd3: "694 rollbacks, the last back to 3041" at step 0 of a lockstep match). */
    fprintf(stderr, "[ROLLBACK] this match: %s, %u rollbacks, deepest %u, first prediction at step %u%s\n",
            N.rb_match ? "rollback" : "lockstep", N.rbm.count, N.rbm.deepest, N.rbm.first_pred,
            N.rb_match ? "" : " (the lines above and below are left from an earlier match)");
    rollback_crash_objects();   /* the registers' objects: vtable, +0xC, +0x10, their pages, made in a re-run? */
    {   /* EAGL's render-method interpreter: the draw command (0x3A597C) and its dynamic vertex buffer
         * (+0x10 the buffer object, +0x14 its size, +0x18 the source), a crash in sub_001189B0's copy */
        uint32_t cmd = MEM32(0x003A597Cu), par = MEM32(0x003A5978u), heap_lo, heap_hi, k;
        rollback_heap_range(&heap_lo, &heap_hi);
        fprintf(stderr, "[ROLLBACK]   draw command %08X (%s), parameters %08X, [3A5984] %08X, [3A5988] %08X\n", cmd,
                rollback_page_state(cmd), par, MEM32(0x003A5984u), MEM32(0x003A5988u));
        if (cmd >= heap_lo && cmd < heap_hi) {
            uint32_t vb = MEM32(cmd + 0x10u);
            fprintf(stderr, "[ROLLBACK]     +08 %08X +0C %08X +10 %08X (%s) +14 %08X +18 %08X\n", MEM32(cmd + 8u),
                    MEM32(cmd + 0xCu), vb, rollback_page_state(vb), MEM32(cmd + 0x14u), MEM32(cmd + 0x18u));
            if ((vb >= heap_lo && vb < heap_hi) || (vb >= 0x00010000u && vb < 0x04000000u))
                for (k = 0; k < 0x30u; k += 4) {
                    uint32_t v = MEM32(vb + k);
                    fprintf(stderr, "[ROLLBACK]       buffer +%02X = %08X (%s)%s", k, v, rollback_page_state(v),
                            (v >= 0x00010000u && v < 0x04000000u) || (v >= heap_lo && v < heap_hi) ? "" : "\n");
                    if ((v >= 0x00010000u && v < 0x04000000u) || (v >= heap_lo && v < heap_hi))
                        fprintf(stderr, ": %08X %08X %08X %08X\n", MEM32(v), MEM32(v + 4u), MEM32(v + 8u), MEM32(v + 0xCu));
                }
        }
    }
    {   /* EAGL's loaded objects (list head 0x3A52A8, next at +0, previous at +4: the insert at 0x10A3DD
         * stores the old head at +0 of the new one): which one is bad, and its page */
        uint32_t o = MEM32(0x003A52A8u), heap_lo, heap_hi;
        int k;
        rollback_heap_range(&heap_lo, &heap_hi);
        for (k = 0; k < 48 && o; k++) {
            int sane = o >= heap_lo && o < heap_hi;
            fprintf(stderr, "[ROLLBACK]   loaded object %08X (%s)%s\n", o, rollback_page_state(o), sane ? "" : " NOT A HEAP ADDRESS");
            if (!sane) break;
            {   /* dlsym's pointers: +8 string table, +0x10 symbol count, +0x14 symbol table, +0x420 chain, +0x424 flags */
                static const uint32_t off[] = { 8u, 0x10u, 0x14u, 0x18u, 0x1Cu, 0x420u, 0x424u, 0x42Cu };
                unsigned j;
                for (j = 0; j < sizeof(off) / sizeof(off[0]); j++) {
                    uint32_t v = MEM32(o + off[j]);
                    fprintf(stderr, "[ROLLBACK]     +%03X = %08X (%s)\n", off[j], v, rollback_page_state(v));
                }
            }
            o = MEM32(o);
        }
    }
    rollback_arena_history();
    fflush(stderr);
}

static void snap_save(void)
{
    uint32_t step = N.step + 1;
    int slot = (int)(step % ROLLBACK_SLOTS);
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    /* Every save without device bindings, also the saves inside a re-run and the first one after it:
     * a created fighter's pose pass (cp_pose_in_step, which runs in re-runs since build 45) binds the
     * model's textures and palettes, netplay_on_update's unbind does not run between re-run updates,
     * and the saves took the device's references with them. The owner's created-fighter rollback match
     * (2026-11-02, 109 ms): "a save with 4 device binding(s) ... running steps again", then textures
     * and palettes bound without their reference (counts wrapping: black and white flicker), and a
     * crash 6 s after the knockout (F9 03ccd0). */
    rollback_unbind_textures();
    {   /* a save while the device holds a texture or palette: a load back to it leaves a count short */
        int b = rollback_device_bindings();
        static unsigned told;
        if (b && told++ < 8)
            fprintf(stderr, "[ROLLBACK] a save with %d device binding(s): step %u, phase %u%s\n", b, step,
                    MEM32(G_MATCH_PHASE), N.resim ? ", running steps again" : "");
    }
    if (rollback_save(slot)) { N.snap[slot].valid = 0; return; }
    N.snap[slot].valid = 1;
    N.snap[slot].step = step;
    N.snap[slot].update = N.updates;
    N.snap[slot].test_step = defjam_test_current_step();
    memcpy(N.snap[slot].crowd_gen, g_crowd_gen, sizeof(g_crowd_gen));
    N.snap[slot].crowd_gen_on = g_crowd_gen_on;
    ow_state_save(N.snap[slot].ow);
    towers_online_state_save(N.snap[slot].tw);
    illegal_tech_state_save(N.snap[slot].it);
    EnterCriticalSection(&g_cs);
    memcpy(N.snap[slot].seeds, N.seeds, sizeof(N.snap[slot].seeds));
    LeaveCriticalSection(&g_cs);
    QueryPerformanceCounter(&t1);
    if (N.resim) {
        N.rbm.ms_save += qpc_ms(t0, t1);
    } else {
        double ms = qpc_ms(t0, t1);
        N.rbb_ms += ms;                     /* rb_budget_tick: a re-run's saves count with its rollback */
        N.rbm.saves++;
        N.rbm.ms_saves += ms;
        if (ms > N.rbm.ms_save_max) N.rbm.ms_save_max = ms;
    }
}

static void rollback_to(uint32_t f)
{
    int slot = (int)(f % ROLLBACK_SLOTS);
    uint32_t n, j;
    /* the objects the main loop updates, from the game's registry (sub_00012CF0 reads 0x2FB148[slot]) */
    uint32_t input = MEM32(0x002FB148u + 0x19u * 4u), machine = MEM32(0x002FB148u + 0x17u * 4u);
    uint32_t em = MEM32(0x002FB148u + 0x1Eu * 4u), render = MEM32(0x002FB148u + 4u * 4u);
    uint32_t dt = DT_BITS, depth = N.step + 1 - f;
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    double fp[8];
    int fp_top = g_fp_top;
    uint16_t fp_cw = g_fp_control_word;
    LARGE_INTEGER freq, t0, t1;
    double ms;
    unsigned loads_before;
    float snap_x[MAXP], snap_z[MAXP];   /* build 78: the fighters' X/Z as predicted, for the snap's size */
    int snap_n = N.fighters < MAXP ? N.fighters : MAXP, q;
    if (!N.snap[slot].valid || N.snap[slot].step != f || N.updates < N.snap[slot].update ||
        N.updates - N.snap[slot].update > ROLLBACK_HOLD_SAVES) {
        if (N.rb_failed++ < 5)
            fprintf(stderr, "[ROLLBACK] no save state for step %u (now %u): this match may go out of sync\n", f, N.step);
        N.final_step = f;
        return;
    }
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    for (q = 0; q < snap_n; q++) {
        snap_x[q] = MEMF(ACTORS + (uint32_t)q * STRIDE + 0x44u);
        snap_z[q] = MEMF(ACTORS + (uint32_t)q * STRIDE + 0x4Cu);
    }
    memcpy(fp, g_fp_stack, sizeof(fp));
    n = N.updates - N.snap[slot].update;
    g_last_rb_target = f;
    g_last_rb_from = N.step;
    rollback_crash_cb = rollback_crash_state;
    loads_before = rollback_dynamic_loads();
    rollback_unbind_textures();     /* a re-run just before (the soak's passes) may have bound some */
    dynvb_before_load();
    if (rollback_load(slot)) {      /* not loaded (too old for the held frees): as with no save */
        if (N.rb_failed++ < 5)
            fprintf(stderr, "[ROLLBACK] the save for step %u could not be loaded (now %u): this match may go out of sync\n",
                    f, N.step);
        N.final_step = f;
        return;
    }
    dynvb_after_load();         /* EAGL's dynamic vertex buffers follow the device, not the fight */
    QueryPerformanceCounter(&t1);
    N.rbm.ms_load += qpc_ms(t0, t1);
    rollback_check_tables("right after a load");
    {   /* the steps run again record anew which entries they read (netplay_on_pad_read) */
        uint32_t t;
        int i;
        EnterCriticalSection(&g_cs);
        for (t = f - 1; t <= N.step + 1 && t + RING > N.step; t++)
            for (i = 0; i < MAXP; i++) N.used_tag[i][t % RING] = 0;
        LeaveCriticalSection(&g_cs);
    }
    if (N.rb_decided_step && f > N.rb_decided_step) {
        static unsigned told;
        if (told++ < 20)
            fprintf(stderr, "[ROLLBACK] a load after the decision: decided at step %u, back to %u (now %u, final %u)\n",
                    N.rb_decided_step, f, N.step, N.final_step);
    }
    if (N.rb_decided_step && f <= N.rb_decided_step) {      /* seen again after the re-run */
        static unsigned told;
        if (told++ < 20)
            fprintf(stderr, "[ROLLBACK] a load back across the decision: decided at step %u, back to %u (now %u, final %u)\n",
                    N.rb_decided_step, f, N.step, N.final_step);
        N.rb_decided_step = 0;
    }
    N.step = f - 1;
    N.updates = N.snap[slot].update;
    defjam_test_set_step(N.snap[slot].test_step);
    memcpy(g_crowd_gen, N.snap[slot].crowd_gen, sizeof(g_crowd_gen));
    g_crowd_gen_on = N.snap[slot].crowd_gen_on;
    ow_state_load(N.snap[slot].ow);
    towers_online_state_load(N.snap[slot].tw);
    illegal_tech_state_load(N.snap[slot].it);
    EnterCriticalSection(&g_cs);
    memcpy(N.seeds, N.snap[slot].seeds, sizeof(N.snap[slot].seeds));
    LeaveCriticalSection(&g_cs);
    N.resim = 1;
    rollback_set_resim(1);
    for (j = 0; j < n; j++) {
        /* not the save gone back to: an update without a fight step at the start of the re-run would
         * save it again, one update later (equivalent, but every later load of it then starts there) */
        if (j && N.step + 1 != f && !s_soak_wrong) snap_save();     /* tests: the wrong pass keeps none */
        g_stepped = 0;
        guest_call(sub_000DD930, input, 1, &dt);
        guest_call(sub_00077040, machine, 1, &dt);
        if (g_eax & 0xFFu) {
            guest_call(sub_000BD860, em, 0, NULL);
            guest_call(sub_000BDF40, em, 0, NULL);
            guest_call(sub_0001A240, render, 1, &dt);
        }
        N.updates++;
    }
    N.resim = 0;
    rollback_set_resim(0);
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_top = fp_top;
    g_fp_control_word = fp_cw;
    QueryPerformanceCounter(&t1);
    ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    N.rb_count++;
    N.rb_steps += depth;
    if (depth > N.rb_deepest) N.rb_deepest = depth;
    if (ms > N.rb_ms_max) N.rb_ms_max = ms;
    N.rbm.count++;
    N.rbm.steps += depth;
    if (depth > N.rbm.deepest) N.rbm.deepest = depth;
    N.rbm.depth[depth < 10 ? depth : 10]++;
    {   /* the snap: how far the corrected state put a fighter from where the prediction had it (X/Z) */
        double big = 0.0;
        for (q = 0; q < snap_n; q++) {
            double dx = (double)MEMF(ACTORS + (uint32_t)q * STRIDE + 0x44u) - snap_x[q];
            double dz = (double)MEMF(ACTORS + (uint32_t)q * STRIDE + 0x4Cu) - snap_z[q];
            double d = sqrt(dx * dx + dz * dz);
            if (d == d && d < 1e6 && d > big) big = d;
        }
        N.rbm.snap_sum += big;
        if (big > N.rbm.snap_max) N.rbm.snap_max = big;
        N.rbm.snaps++;
    }
    if (ms > N.rbm.ms_max) N.rbm.ms_max = ms;
    N.rbm.ms_total += ms;
    N.rbb_ms += ms;         /* rb_budget_tick */
    N.rbb_depth += depth;
    N.rbb_count++;
    if (ms > 30.0) {        /* a stutter: say how deep, and whether models were loaded in it */
        static unsigned told;
        N.rbm.slow++;
        if (told++ < 60)
            fprintf(stderr, "[ROLLBACK] slow: back %u step(s) in %.1f ms, %u model load(s) in it, step %u\n",
                    depth, ms, rollback_dynamic_loads() - loads_before, f);
    }
    N.rb_ms_total += ms;
    if (N.rb_count <= 10 || N.rbm.count <= 3 || N.rb_count % 200 == 0)
        fprintf(stderr, "[ROLLBACK] #%u: back to step %u, %u updates again in %.2f ms (now at step %u)\n",
                N.rb_count, f, n, ms, N.step);
}

/* Spectator mode (build 47), once per game update between two updates, on the game thread.
 *
 * Leaving the fight (spec_quit: START stopped the watching, or the feed stopped) goes the way the
 * pause menu's QUIT goes: its button handler (sub_000CD0D0, the Battle screen's menu at +0x2C) on the
 * confirm page with Yes closes the menu, posts the resume message when the sound is paused, sets
 * the run module's quit (GS +0x338, +0x394) and asks for screen 9, the match-type screen, whose
 * GetScreenInfo(battle/cmtype) brings this PC back to the room (netplay_on_main_menu). Before, the
 * notice said "START, then Quit": the pause menu never opened, as a spectator's pad sits on a port no
 * fighter uses (player report, build 46).
 *
 * On the Rematch menu (spec_menu) it waits for the players: every one of them chose Rematch (their
 * P_REMATCH, which relays of build 47 pass to the watchers; or their rematch's entries already
 * arrive): the same Game.Rematch() call as the menu's, and the rematch is watched like the match; one
 * went back to the room, or the room is back in its lobby, or START: No, and the summary's taps lead
 * back to the room. */
#define SPEC_MENU_LIMIT_MS 180000u      /* the players never chose (the relay ends the match after 60 s) */
#define BATTLE_SCREEN_VTABLE 0x0029D5E4u
extern void sub_000CD0D0(void);         /* the pause menu's button handler: ecx = menu; mask, sound, resume, close */
static int spec_quit_fight(const char *who)
{
    uint32_t mgr = MEM32(0x002FB148u + 0x17u * 4u), gs = MEM32(0x002FB148u + 0x18u * 4u), screen, menu;
    uint32_t args[4];
    if (mgr < 0x10000u || MEM32(mgr + 0x24u) != 0) return 0;      /* a screen loads: later */
    screen = MEM32(mgr + 0x18u);
    if (screen < 0x10000u || MEM32(screen) != BATTLE_SCREEN_VTABLE || gs < 0x10000u || MEM32(gs + 0x344u) != 1u ||
        !MEM32(gs + 0x38Cu) || (menu = MEM32(screen + 0x2Cu)) < 0x10000u)
        return -1;
    MEM32(menu + 0x24u) = 4u;           /* the confirm page, Yes chosen */
    MEM8(menu + 0x20u) = 1u;
    args[0] = 0x10u;                    /* A */
    args[1] = 0;                        /* no click */
    args[2] = MEM8(0x00340348u) ? 1u : 0u;      /* the resume message, only when the sound is paused */
    args[3] = 0;
    {   /* this runs at an update's start (an _enter hook): every register goes back as it was */
        uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
        double fp[8];
        int fp_top = g_fp_top;
        uint16_t fp_cw = g_fp_control_word;
        memcpy(fp, g_fp_stack, sizeof(fp));
        guest_call(sub_000CD0D0, menu, 4, args);
        g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
        memcpy(g_fp_stack, fp, sizeof(fp));
        g_fp_top = fp_top;
        g_fp_control_word = fp_cw;
    }
    fprintf(stderr, "[NETPLAY] %s: left the fight for the room (the pause menu's Quit; screen %08X, menu %08X)\n",
            who, screen, menu);
    return 1;
}

#include "netplay_late_watch.h"
#include "netplay_leave_fight.h"

/* The front end's memory-card save manager (sub_000D2ED0 pumps it every frame): MemCard.Save
 * (sub_00052B60) queues its entries (count 0x39FCFA, state 0x39FD00 nonzero while they are written),
 * and the end of the queue (sub_000D1620) zeroes both and calls the menu's
 * "_level0._root.MCOPComplete" through sub_00144F20. A spectator's rematch started while that save
 * still ran (the players had chosen before the reward screen's save began): the save finished in the
 * rematch's intro and its MCOPComplete call reached a menu whose heap (0x3452A8) was gone, a null
 * allocator and then the crash in sub_00142D20 (F9 fe1b81, build 53). On a player's PC the Rematch
 * menu only comes after the save, so only the automatic calls wait for it. */
static int memcard_save_busy(void)
{
    return MEM8(0x0039FCFAu) != 0 || MEM32(0x0039FD00u) != 0;
}

static void spec_tick(void)
{
    static unsigned tries;
    if (!N.lobby || !N.watching) { tries = 0; return; }
    if (N.spec_quit) {
        int r = spec_quit_fight("watching");
        if (r > 0) N.hill_quit_at = GetTickCount64();      /* build 70: hill_leave_tick does not quit it again */
        if (r > 0 || (r < 0 && ++tries > 600)) {
            if (r < 0) fprintf(stderr, "[NETPLAY] watching: the fight screen is not up; the game goes on by itself\n");
            N.spec_quit = 0;
            tries = 0;
        }
        return;
    }
    if (!N.spec_menu || N.spec_leave) return;
    {   /* the save's end, once per menu (what the rematch below waits for) */
        static ULONGLONG menu_seen;
        static int was_busy;
        int busy = memcard_save_busy();
        if (menu_seen != N.spec_menu) { menu_seen = N.spec_menu; was_busy = -1; }
        if (busy != was_busy) {
            if (was_busy >= 0 || busy)
                fprintf(stderr, "[NETPLAY] watching: the reward screen's save %s (%llu ms after it began)\n",
                        busy ? "runs" : "finished", (unsigned long long)(GetTickCount64() - N.spec_menu));
            was_busy = busy;
        }
    }
    {
        uint32_t after = N.match_count, next = mix32(N.session ^ ((after + 1u) * 0x9E3779B9u)), sm;
        int i, all = N.players > 0, gone = -1, started = 0;
        const char *why = NULL;
        EnterCriticalSection(&g_cs);
        for (i = 0; i < N.players && i < MAXP; i++) {
            if (N.rematch_want[i] == REMATCH_NO) gone = i;
            if (N.rematch_want[i] != after) all = 0;
            if (g_steps_match[i] == next) started = 1;
        }
        LeaveCriticalSection(&g_cs);
        if (gone >= 0) why = "a player went back to the room";
        else if (N.hill_watch) why = "a hill fight has no rematch";
        else if (!SPECTATOR_HERE()) why = "the room is gone";
        else if (N.roomv.phase != 2) why = "the room is back in its lobby";
        else if (spec_stop_pressed()) why = "START";
        else if (GetTickCount64() - N.spec_menu > SPEC_MENU_LIMIT_MS) why = "the players never chose";
        if (why) {
            fprintf(stderr, "[NETPLAY] watching: no rematch (%s); back to the room\n", why);
            N.spec_leave = 1;
            N.toast_until = 0;
            return;
        }
        if (!all && !started) return;
        sm = MEM32(0x002FB148u + 0x17u * 4u);
        if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) return;     /* a screen loads: later */
        if (memcard_save_busy()) {      /* the reward screen's save still runs: later */
            static uint32_t told;
            if (told != N.match_count) {
                told = N.match_count;
                fprintf(stderr, "[NETPLAY] watching: the rematch waits for the reward screen's save to finish\n");
            }
            return;
        }
        fprintf(stderr, "[NETPLAY] watching: the players chose a rematch (%s); watching it\n",
                all ? "every player chose it" : "its entries arrive");
        N.spec_menu = N.spec_results = 0;
        N.spec_rematch = 1;
        N.toast_until = 0;
        N.spec_start_down = 1;
        netplay_spectate_stop_clear();
        InterlockedExchange(&N.lockstep, 1);     /* netplay_on_match_start counts the rematch as the players do */
        defjam_menu_call("Game.Rematch()");
        N.spec_rematch = 0;
    }
}

/* Build 70: a watched hill fight is left for the hill screen (hill_leave): this PC is called for the next
 * fight, the fight is over (its summary came), START, its feed stopped, or the next fight's START or WATCH
 * came meanwhile (set up once the game is back in the menus, netplay_on_main_menu). In the fight: the pause
 * menu's Quit, as a spectator leaves (spec_quit_fight; under the knockout's scene, where it cannot, the game
 * goes on to the summary). On the summary: Game.Quit(), as a fighter's game is taken off its results
 * (hill_results_tick), a second after it came and again every 5 s while the game is not back. Never while a
 * screen loads or the memory card saves. The fighters never know: nothing of this goes out. */
static void hill_stop_watching(const char *why)
{
    N.hill_skip_seed = N.start_seed;    /* a WATCH again (a VOTE's answer) does not bring it back */
    if (!strcmp(why, "START")) {
        /* build 73: the room screen (its line, LEAVE ROOM) for the rest of this fight, not the watching
         * screen; START held on from this press leaves the room (hill_room_tick) */
        N.hill_start_seed = N.start_seed;
        N.hill_start_since = GetTickCount64();
        N.hill_start_long = 0;
        N.hill_start_was = 1;
    }
    if (!N.hill_leave) {
        N.hill_leave = 1;
        N.hill_leave_at = GetTickCount64();
        N.hill_leave_why = why;
    }
}

static void hill_leave_tick(void)
{
    static unsigned tries;
    static const char *told;
    const char *wait = NULL;
    ULONGLONG now;
    uint32_t sm;
    if (!N.hill_leave || !N.lobby) { tries = 0; told = NULL; return; }
    now = GetTickCount64();
    if (N.spec_quit) {                  /* spec_tick leaves the fight first; with the next fight's START set up */
        if (N.watching) return;         /* (no longer watching) this tick does it */
        N.spec_quit = 0;
    }
    sm = MEM32(0x002FB148u + 0x17u * 4u);
    if (!N.spec_results) {
        /* in the fight, or its knockout's scene: the pause menu's Quit once it can (spec_quit_fight checks the
         * screen itself), else the summary. Still loading the watched fight: it first (with a deferred START
         * the session is the next fight's already) */
        int r;
        if (N.lockstep) {
            InterlockedExchange(&N.lockstep, 0);
            SetEvent(N.arrived);
        }
        if (!N.start_deferred && N.watching && N.match_live && !N.match_seen) wait = "the fight still loads";
        else if (N.hill_quit_at) wait = "the fight is quit; the menus come";
        else if (tries >= 600 && ++tries % 60) wait = "the fight screen does not take the Quit yet";     /* asked again each second */
        else {
            r = spec_quit_fight("watching the hill");
            if (r > 0) { tries = 0; N.hill_quit_at = now; }
            else if (r < 0 && tries < 600 && ++tries == 600)
                fprintf(stderr, "[NETPLAY] watching: the fight screen does not take the Quit; asked again until it does, or the summary\n");
            else if (r == 0) wait = "a screen loads";
        }
    } else if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) {
        wait = "a screen loads";
    } else if (memcard_save_busy() && now - N.spec_results < 3000) {
        /* only a short while: in the build 71 turf run its flags stayed set on a watcher's summary and the
         * copy never left it (logs/dj/20261110-063902-turf copy 3); a fighter's results are left the same way
         * without this wait (hill_results_tick) */
        wait = "the memory card saves";
    } else if (now - N.spec_results >= 1000 && !(N.hill_quit_at && now - N.hill_quit_at < 5000)) {
        tries = 0;
        N.hill_quit_at = now;
        fprintf(stderr, "[NETPLAY] watching: leaving the hill fight's summary (%s, %.1f s after the leave began): Game.Quit()\n",
                N.hill_leave_why ? N.hill_leave_why : "?", (now - N.hill_leave_at) / 1000.0);
        defjam_menu_call("Game.Quit()");
    }
    if (wait && wait != told)
        fprintf(stderr, "[NETPLAY] watching: leaving the hill fight (%s): %s\n", N.hill_leave_why ? N.hill_leave_why : "?", wait);
    told = wait ? wait : told;
}

/* ---- build 73: the room menu between hill fights (a player report: "ffa rotation bugged we cant backout to
 * choose characters it keeps continuing without the button to leave", builds 71/72) ----
 *
 * In an FFA rotation room of up to four every player fights every fight, and each was called for the next one on
 * the last one's results, readied there at once, and taken from them (by a press, or the 15-20 s cap) straight
 * into the next fight: the room screen, with CHOOSE FIGHTER and LEAVE ROOM, never came. Now the call on the
 * results readies the player only HILL_AUTOREADY_MS later (hill_autoready_tick), so a player who leaves the
 * results first reaches the room screen ("YOU'RE UP": A ready, X CHOOSE FIGHTER, B LEAVE ROOM), and on the
 * results themselves (online_screen.cpp hill_results_strip, drawn from netplay_hill_menu) START goes there at
 * once and START held leaves the room; on a watched fight START goes to the room screen (as before) and held
 * leaves the room. A pick the room could not take (this PC fought) counts from its next fight (hill_pick_tick). */


int pc_ui_button_icons(void);       /* pc_ui.h: 2, PlayStation button names */

/* START on this PC's own controller, now. */
static int hill_start_down(void)
{
    XBOX_INPUT_STATE st;
    memset(&st, 0, sizeof(st));
    return xbox_HostInputGetLocalState(&st) == ERROR_SUCCESS && (st.Gamepad.wButtons & 0x0010) != 0;
}

/* This PC's game on its own hill fight's results (not a crew battle), from the summary on. */
static int hill_on_own_results(void)
{
    return HILL_MENU_ROOM() && N.koth_results && (!N.watching || N.start_deferred) && N.hill_summary;
}

/* Takes this PC's game off its own hill fight's results as the results cap does (hill_results_tick): on the
 * Rematch menu as Rematch does there (the hill's No path), elsewhere Game.Quit(). 0: a screen loads, later. */
static int hill_results_off(const char *why)
{
    uint32_t sm = MEM32(0x002FB148u + 0x17u * 4u);
    if (sm >= 0x10000u && MEM32(sm + 0x24u) != 0) return 0;
    if (N.hill_menu == 1 && !N.koth_quit) {
        fprintf(stderr, "[NETPLAY] hill: off the results' Rematch menu (%s)\n", why);
        defjam_menu_call("Game.Rematch()");
    } else {
        fprintf(stderr, "[NETPLAY] hill: off the results (%s): Game.Quit()\n", why);
        rollback_off_leaving(why);
        defjam_menu_call("Game.Quit()");
    }
    return 1;
}

/* START on this PC's results: the room screen now, or (its next fight set already) after that fight. */
static void hill_room_request(const char *why)
{
    ULONGLONG now = GetTickCount64();
    int state, fighter, own_set;
    EnterCriticalSection(&g_cs);
    state = hill_my_state();
    fighter = koth_ready_fighter();
    own_set = N.start_deferred && !N.watching;
    if (own_set) {
        N.hill_room_next = 1;
    } else {
        N.hill_room_req = 1;
        N.hill_room_at = now;
        /* the ready time's end but the margin (the room screen's A, or this, readies it) */
        if (N.koth_call_end > now + HILL_AUTOREADY_MARGIN_MS && (N.koth_auto_at || state == NETLINE_READY))
            N.koth_auto_at = N.koth_call_end - HILL_AUTOREADY_MARGIN_MS;
    }
    LeaveCriticalSection(&g_cs);
    if (own_set) {
        fprintf(stderr, "[NETPLAY] hill: %s, but this PC's next fight is set already: the room screen after it\n", why);
        toast(8000, "Your next fight is already set: the room menu comes after it. Hold %s to leave the room.",
              pc_ui_button_icons() == 2 ? "OPTIONS" : "START");
        return;
    }
    if (state == NETLINE_READY) {   /* readied by itself already, no START yet: the room screen readies it */
        fprintf(stderr, "[NETPLAY] hill: not ready any more (the room screen readies it, or the ready time's end)\n");
        netplay_lobby_ready(0, fighter);
    }
    fprintf(stderr, "[NETPLAY] hill: %s: to the room screen (line state %d%s)\n", why, state,
            N.watching ? "; the next fight's WATCH is not run" : "");
    toast(8000, "To the room: CHOOSE FIGHTER or LEAVE ROOM there.");
    g_hill_room_quit_at = hill_results_off("the room screen asked for") ? now : 0;
}

/* START held: this PC leaves the room, from its results or a watched fight. */
static void hill_leave_room(const char *why)
{
    int deferred = (int)InterlockedExchange(&N.start_deferred, 0), results = N.koth_results;
    fprintf(stderr, "[NETPLAY] hill: leaving the room (%s)%s\n", why, deferred ? "; the next fight set meanwhile is not set up" : "");
    N.koth_auto_at = 0;
    N.hill_room_req = N.hill_room_next = 0;
    N.hill_start_since = 0;
    if (results && (deferred || N.match_live)) end_hub_match("You left the room.");     /* its OVER still in the room */
    else if (deferred) g_hill_left_deferred = 1;    /* a watched fight still being left: ended in the menus */
    netplay_lobby_leave();
    toast(6000, "You left the room.");
    if (results && !N.hill_leave && hill_results_off("the room left")) g_hill_room_quit_at = GetTickCount64();
}

/* ---- build 76: every hill fight ends on the room screen (player reports, 2026-11-11: "both people can change
 * their character and the match dont start till u all ready up"; a king could change fighter after a win only
 * when its challenger was slow to ready) ----
 *
 * With a relay that answers CAPS_HILL_READYUP, in King of the Hill and FFA rotation rooms (not crew battles) this
 * PC never readies itself: the call on its results (build 73 readied it HILL_AUTOREADY_MS later) waits for READY
 * on the room screen ("YOU'RE UP": A ready, X CHOOSE FIGHTER), and the next fight starts only when every called
 * player pressed it there. Its results leave by themselves for the room screen HILL_CAP_MS (15-20 s, as the cap
 * did for a set next fight) after its fight was decided, sooner when it is called and the call would leave less
 * than HILL_ROOM_PICK_MS on the room screen. The relay's call after a fight lasts at least KothAfterFight (50 s)
 * from the fight's end, so the king keeps the crown while its results are up; not ready on the room screen in
 * time, it is skipped as any called player (to the back; two skips: away). An older relay (no bit): build 73's
 * way, unchanged. A WATCH that came while on the results (start_deferred) keeps the results cap's way
 * (hill_results_tick), as does START on the results (hill_room_req). Nothing here touches a fight. */

/* With g_cs held: the ms until this PC's results leave by themselves for the room screen (0: due), -1: not. */
static int hill_readyup_left(ULONGLONG now)
{
    ULONGLONG due;
    if (!READYUP_HERE() || !hill_on_own_results() || N.start_deferred || N.hill_room_req || N.hill_room_next ||
        !N.hill_decided_at)
        return -1;
    due = N.hill_decided_at + HILL_CAP_MS();
    if (N.koth_call_end && N.roomv.hill.valid && N.roomv.hill.phase == NETHILL_CALLING &&
        N.roomv.hill.fights == N.koth_auto_fights && hill_my_state() == NETLINE_CALLED) {
        ULONGLONG pick = N.koth_call_end > HILL_ROOM_PICK_MS ? N.koth_call_end - HILL_ROOM_PICK_MS : 0;
        if (pick < due) due = pick;
    }
    return due > now ? (int)(due - now) : 0;
}

/* Once per game update (hill_room_tick): takes this PC's game off its results for the room screen when due,
 * again every 5 s while it is not back (never while a screen loads: hill_results_off). */
static void hill_readyup_tick(ULONGLONG now)
{
    static ULONGLONG tried;
    static int told_for;
    int left, called;
    EnterCriticalSection(&g_cs);
    left = hill_readyup_left(now);
    called = left >= 0 && hill_my_state() == NETLINE_CALLED;
    LeaveCriticalSection(&g_cs);
    if (left != 0 || (tried && now - tried < 5000)) return;
    if (!hill_results_off(called ? "the results' time is up: called, to the room screen to get ready"
                                 : "the results' time is up: to the room screen"))
        return;
    tried = now;
    if (told_for != (int)N.koth_fights + 1) {
        told_for = (int)N.koth_fights + 1;
        if (called)
            toast(8000, "YOU'RE UP: the next fight waits for you. CHOOSE FIGHTER or press %s to ready.",
                  pc_ui_button_icons() == 2 ? "CROSS" : "A");
        else
            toast(6000, "Back to the room: CHOOSE FIGHTER or LEAVE ROOM there.");
    }
}

/* Tests: RECOMP_TEST_HILL_ROOM=<k> taps START on the results of this PC's k-th own hill fight, and
 * RECOMP_TEST_HILL_LEAVE=<k> holds it there (leaves the room), 1.5 s after the summary came (the test copies'
 * pads cannot press START at a given moment). */
static int hill_test_due(const char *name, int fights, ULONGLONG summary_at)
{
    const char *e = getenv(name);
    return e && *e && atoi(e) == fights && summary_at && GetTickCount64() - summary_at >= 1500;
}

/* Once per game update (netplay_rematch_tick). */
static void hill_room_tick(void)
{
    static int own_fights, done_room, done_leave, active_before;
    static ULONGLONG counted_at, summary_at;
    ULONGLONG now = GetTickCount64();
    int results = hill_on_own_results(), down, watch_hold;
    if (results && N.hill_decided_at != counted_at) { counted_at = N.hill_decided_at; own_fights++; }
    if (!results) summary_at = 0;
    else if (!summary_at) summary_at = now;
    /* START: a tap on the results asks for the room screen; held there, or on from the press that left a watched
     * fight, it leaves the room */
    watch_hold = !results && N.hill_start_seed && N.hill_start_since && N.lobby && N.roomv.in_room;
    if (!results && !watch_hold) {
        active_before = 0;
        N.hill_start_since = 0;
        if (!N.hill_room_req) return;
        down = 0;
    } else {
        down = hill_start_down();
        if (!active_before && results) N.hill_start_was = down;    /* a START held from before is no press */
        active_before = 1;
    }
    if (results || watch_hold) {
        if (down && !N.hill_start_was) { N.hill_start_since = now; N.hill_start_long = 0; }
        if (!down && N.hill_start_was && N.hill_start_since && !N.hill_start_long && results && !N.hill_room_req)
            hill_room_request("START on the results");
        if (down && N.hill_start_since && !N.hill_start_long && now - N.hill_start_since >= HILL_HOLD_LEAVE_MS) {
            N.hill_start_long = 1;
            N.hill_start_was = down;
            hill_leave_room(results ? "START held on the results" : "START held from the watched fight");
            return;
        }
        if (!down) N.hill_start_since = 0;
    } else if (!down) {
        N.hill_start_since = 0;
    }
    N.hill_start_was = down;
    if (results && !done_leave && hill_test_due("RECOMP_TEST_HILL_LEAVE", own_fights, summary_at)) {
        done_leave = 1;
        fprintf(stderr, "[NETPLAY] tests: START held on the results of this PC's fight %d (RECOMP_TEST_HILL_LEAVE)\n", own_fights);
        hill_leave_room("START held on the results");
        return;
    }
    if (results && !done_room && !N.hill_room_req && hill_test_due("RECOMP_TEST_HILL_ROOM", own_fights, summary_at)) {
        done_room = 1;
        fprintf(stderr, "[NETPLAY] tests: START on the results of this PC's fight %d (RECOMP_TEST_HILL_ROOM)\n", own_fights);
        hill_room_request("START on the results");
    }
    /* asked for after the fight that was set: now, on that fight's results, once the next one is not set too */
    if (results && N.hill_room_next && !N.start_deferred && N.roomv.hill.fights != N.koth_fights) {
        N.hill_room_next = 0;
        hill_room_request("the room screen asked for during the last results");
    }
    /* the way off the results for the room screen, again every 5 s while the game is not back */
    if (N.hill_room_req && N.koth_results && N.hill_summary && now - g_hill_room_quit_at >= 5000 &&
        hill_results_off("the room screen asked for"))
        g_hill_room_quit_at = now;
    hill_readyup_tick(now);
}

/* A player's fight that went out of sync and that the other players left (the wait in netplay_on_step):
 * the same way back to the room as a spectator's, once the fight screen is up; end_hub_match then says
 * No to a rematch, so a player who waits on the results is told to choose No and come back too. */
static void desync_quit_tick(void)
{
    static unsigned tries;
    int r;
    if (!N.desync_quit) { tries = 0; g_quit_why = NULL; return; }
    if (!N.lobby || N.watching || !N.match_live) { N.desync_quit = 0; tries = 0; g_quit_why = NULL; return; }
    r = spec_quit_fight(g_quit_why ? g_quit_why : "out of sync");     /* build 110: or the fight resume's START */
    if (r > 0 || (r < 0 && ++tries > 600)) {
        if (r < 0) fprintf(stderr, "[NETPLAY] out of sync: the fight screen is not up; the game goes on by itself\n");
        N.desync_quit = 0;
        tries = 0;
    }
}

/* The per-match fallback for a PC that cannot keep up with rollback (build 52), once per update while
 * rollback is on and the fight runs: the time this PC spends on rollback (normal updates' saves, and each
 * rollback's load, re-run steps and their saves) against the wall time, over windows of
 * RB_BUDGET_WINDOW_MS. RB_BUDGET_WINDOWS windows in a row at RB_BUDGET_PERCENT or more: this PC stops
 * predicting, and netplay_on_update turns rollback off once every step ran on the real entries. Only
 * this PC: the other PCs keep rolling back (rollback is local, the delay stays the agreed one), so the
 * match stays in sync; this PC waits for the other's entries as in lockstep. Its START's rematches too. */
static void rb_budget_tick(void)
{
    static int percent = -1;
    ULONGLONG now = GetTickCount64(), span;
    double share;
    if (percent < 0) {
        const char *v = getenv("RECOMP_ROLLBACK_BUDGET");
        percent = v && *v ? atoi(v) : RB_BUDGET_PERCENT;
        if (percent < 0) percent = 0;
    }
    if (!percent || N.rb_slow_off || !N.lockstep || N.watching || MEM32(G_MATCH_PHASE) != 1u) {
        N.rbb_start = 0;    /* outside a fight (the lead-in loads, the results) nothing is counted */
        return;
    }
    if (!N.rbb_start) {
        N.rbb_start = now;
        N.rbb_ms = 0;
        N.rbb_updates = N.rbb_depth = N.rbb_count = 0;
        N.rbb_adv_sum = 0;
        N.rbb_adv_n = 0;
        return;
    }
    N.rbb_updates++;
    if (N.rb_on && !N.resim) {
        /* Build 78: the frame advantage (rollback-high-ping-study.md 3e): this PC's step less the furthest-behind
         * player's, whose step is the newest entry it sent (committed delay steps ahead) less the delay, plus the
         * path in steps it took to come. About 0 when both run alike; a PC that fell behind makes the others roll
         * back deeper. */
        int i, have = 0;
        double worst = 0, lf = path_ping_ms() * 0.06;   /* the path in steps (ms / 16.67), not rounded */
        for (i = 0; i < N.players && i < MAXP; i++) {
            double adv;
            if (i == N.pos || g_steps_match[i] != N.match || !g_steps_last[i]) continue;
            adv = (double)N.step - ((double)g_steps_last[i] - N.delay + lf);
            if (!have || adv > worst) worst = adv;
            have = 1;
        }
        if (have) { N.rbb_adv_sum += worst; N.rbb_adv_n++; }
    }
    span = now - N.rbb_start;
    if (span < RB_BUDGET_WINDOW_MS) return;
    if (N.rbb_adv_n && N.rbm.on) {
        static int advlog = -1;
        double avg = N.rbb_adv_sum / N.rbb_adv_n;
        if (advlog < 0) advlog = getenv("RECOMP_ROLLBACK_ADVLOG") != NULL;
        if (!N.rbm.adv_windows || avg < N.rbm.adv_min) N.rbm.adv_min = avg;
        if (!N.rbm.adv_windows || avg > N.rbm.adv_max) N.rbm.adv_max = avg;
        N.rbm.adv_sum += avg;
        N.rbm.adv_windows++;
        if (advlog) fprintf(stderr, "[ROLLBACK] frame advantage %.2f steps over %llu ms (step %u)\n", avg,
                            (unsigned long long)span, N.step);
    }
    share = N.rbb_ms * 100.0 / (double)span;
    if (share >= percent) {
        N.rbb_over++;
        fprintf(stderr, "[ROLLBACK] busy: %.0f%% of %llu ms on rollback (%u rollbacks, %.1f steps deep on average, %u "
                "updates), %u window(s) in a row, step %u\n", share, (unsigned long long)span, N.rbb_count,
                N.rbb_count ? (double)N.rbb_depth / N.rbb_count : 0.0, N.rbb_updates, N.rbb_over, N.step);
    } else {
        N.rbb_over = 0;
    }
    {   /* build 55: too many rollbacks, whatever they cost (RB_HEAVY_RERUN) */
        static double heavy = -1;
        double rerun = N.rbb_updates ? (double)N.rbb_depth / N.rbb_updates : 0.0;
        if (heavy < 0) {
            const char *v = getenv("RECOMP_ROLLBACK_HEAVY");
            heavy = v && *v ? atof(v) : RB_HEAVY_RERUN;
        }
        if (heavy > 0 && rerun >= heavy) {
            N.rbb_heavy++;
            fprintf(stderr, "[ROLLBACK] heavy: %.2f steps run again per update (%u rollbacks in %u updates, limit %.2f), "
                    "%u window(s) in a row, step %u\n", rerun, N.rbb_count, N.rbb_updates, heavy, N.rbb_heavy, N.step);
        } else {
            N.rbb_heavy = 0;
        }
        if (N.rbb_heavy >= RB_BUDGET_WINDOWS && N.rbb_over < RB_BUDGET_WINDOWS) {
            N.rb_slow_off = 1;
            N.chain_ask = 1;
            fprintf(stderr, "[NETPLAY] rollback fallback: too many rollbacks (%.2f steps run again per update, limit "
                    "%.2f): this PC waits for the other players' entries from step %u; the START's rematches play in "
                    "lockstep\n", rerun, heavy, N.step);
            toast(9000, "This match runs without rollback from here: the connection makes it roll back too often.");
        }
    }
    if (N.rbb_over >= RB_BUDGET_WINDOWS) {
        N.rb_slow_off = 1;
        N.chain_ask = 1;
        fprintf(stderr, "[NETPLAY] rollback fallback: this PC cannot keep up with rollback (%.0f%% of the time on it, "
                "limit %d%%): it waits for the other players' entries from step %u until the next START\n", share,
                percent, N.step);
        toast(9000, "This match runs without rollback from here: this PC can't keep up with it.");
    }
    N.rbb_start = now;
    N.rbb_ms = 0;
    N.rbb_updates = N.rbb_depth = N.rbb_count = 0;
    N.rbb_adv_sum = 0;
    N.rbb_adv_n = 0;
}

/* Tests: RECOMP_TEST_UPDATE_BURN_MS=<ms> of work in every update of a fight, as on a slower CPU. */
static void test_burn(void)
{
    static int ms = -1;
    LARGE_INTEGER t0, t1;
    if (ms < 0) ms = getenv("RECOMP_TEST_UPDATE_BURN_MS") ? atoi(getenv("RECOMP_TEST_UPDATE_BURN_MS")) : 0;
    if (ms <= 0 || ms > 50 || MEM32(G_MATCH_PHASE) != 1u) return;
    QueryPerformanceCounter(&t0);
    do QueryPerformanceCounter(&t1); while (qpc_ms(t0, t1) < ms);
}

void netplay_on_update(void)
{
    uint32_t t, f = 0;
    int i, rb_stays;
    test_burn();
    g_stepped = 0;          /* weapon_update: until this update's fight step runs */
    rollback_check_tables(N.resim ? "a re-run update starts" : "an update starts");
    if (!N.resim) towers_on_update();   /* Towers (offline): the results' Rematch prompt answered by itself (towers.c) */
    if (!N.resim) rollback_watch_blazin();
    if (!N.resim) spec_tick();
    if (!N.resim) hill_leave_tick();
    /* Build 111: the match's decision also between fight steps (decision_check): the window finish and the other
     * endings that stop the fight steps at once. Then, on the results, a decisive record nobody reported (a ring
     * out: no decided phase, no match-over flag) by the fighters standing, as back in the menus, so a Rematch,
     * which starts the next match without the menus, does not drop it. Only once every step is final. */
    if (!N.resim && N.lockstep && N.lobby && N.match_live && !N.reported && !N.watching) {
        decision_check();
        if (!N.reported && N.on_results && N.match_seen && (!N.rb_on || (N.final_step >= N.step && !N.predicting)))
            report_missed_result();
    }
    /* A rollback match that went out of sync leaves for the room at once. Its desync can come from a
     * load that put the game's memory back only in part, and the fight then plays on that memory: F9
     * 0b7e16 (build 47) had one rollback in the whole fight (back to step 2861), the desync at step
     * 2880, and two crashes at step 3444; b379eb crashed 32 steps after its desync. The match no longer
     * counts. This PC goes on offline (it stops waiting for the other's steps) and leaves the way
     * f32d773 leaves when the other PC stops sending; the other PC sees the same checksums and leaves
     * too, or follows after DESYNC_WAIT_MS. A lockstep match plays on as before (its desyncs so far are
     * the game's own, on intact memory). */
    if (!N.resim && N.desync && N.rb_match && N.lockstep && !N.watching && N.lobby && N.match_live && !N.desync_quit) {
        fprintf(stderr, "[NETPLAY] out of sync since step %u in a rollback match: leaving the fight for the room\n",
                N.desync_step);
        InterlockedExchange(&N.lockstep, 0);
        N.desync_quit = 1;
        set_status("The games went out of sync; back to the room.");
        toast(10000, "The games went out of sync, so this match doesn't count. Back to the room.");
    }
    if (!N.resim) leave_tick();         /* leaving a fight for the room */
    if (!N.resim) desync_quit_tick();
    if (!N.resim) netplay_rematch_tick();
    intro_update();
    intro_variants();
    koth_check_result(0);       /* also between the fight's steps: an ending can stop them */
    if (!N.resim) spec_catch_up();      /* late watching: the steps this PC is behind */
    if (N.resim || !N.rb_on) return;
    /* before any save, load or the reference copy: the device holds no texture or palette. At every
     * update while rollback is on, not only in the phase "fighting": the lead-in before it (phase 0,
     * where the first predictions and loads come, steps 4..60) and a rematch, which starts with the
     * last match's phase 3, saved and loaded with the device holding the venue's palettes, and the
     * counts wrapped as before the fix (the black venue-24 scene of F9 09d35d: its first loads went
     * back to steps 57-59). RECOMP_ROLLBACK_UNBIND=fight (tests): only while fighting, as before. */
    {
        static int fight_only = -1;
        if (fight_only < 0) fight_only = getenv("RECOMP_ROLLBACK_UNBIND") && !strcmp(getenv("RECOMP_ROLLBACK_UNBIND"), "fight");
        if (!fight_only || MEM32(G_MATCH_PHASE) == 1u) rollback_unbind_textures();
    }
    /* The fight is decided and every step ran on the real entries, or the match went on offline:
     * no more rollback in this match (write tracking off, no saves on the results screen). */
    if (MEM32(G_MATCH_PHASE) == 1u) N.rb_fought = 1;   /* a rematch starts with the last match's phase */
    rb_budget_tick();
    {   /* tests: RECOMP_TEST_ROLLBACK_STAYS_ON: the check below never passes after the decision, as on
         * a PC whose last entries never came (launch night, "still in a fight" after Game.Quit()) */
        static int stays = -1;
        if (stays < 0) stays = getenv("RECOMP_TEST_ROLLBACK_STAYS_ON") != NULL;
        rb_stays = stays && N.lockstep && !N.desync && N.rb_fought && MEM32(G_MATCH_PHASE) >= 2u;
    }
    if (!rb_stays && ((!N.lockstep && !soak_depth()) ||
        (N.lockstep && N.rb_fought && MEM32(G_MATCH_PHASE) >= 2u && N.final_step >= N.step && !N.predicting) ||
        (N.lockstep && N.rb_decided_step && N.final_step >= N.rb_decided_step) ||
        (N.lockstep && N.desync && !N.predicting && N.final_step >= N.step))) {
        N.rb_on = 0;
        rollback_reset();
        if (N.lockstep && N.desync)
            fprintf(stderr, "[ROLLBACK] off for the rest of this match (step %u, %u rollbacks): out of sync since step %u\n",
                    N.step, N.rb_count, N.desync_step);
        else if (!N.lockstep)
            fprintf(stderr, "[ROLLBACK] off for the rest of this match (step %u, %u rollbacks this session): it went on offline\n",
                    N.step, N.rb_count);
        else    /* build 81: the normal end of every rollback fight, read as a fallback more than once (F9 8015d8) */
            fprintf(stderr, "[ROLLBACK] the match is decided and every step is final: rollback ends with it, as in every "
                    "fight, not a fallback (step %u, %u rollbacks this session)\n", N.step, N.rb_count);
        rbm_summary(!N.lockstep ? "went on offline" : N.desync ? "went out of sync" : "decided");
        return;
    }
    /* The match is decided, rollback is still on (the last entries never came) and the game loads its first menu screen: no
     * step after such an order may run again. Its request is outside the saves, and the read would end in memory a step back
     * has given back to the fight (rollback.c, loads_finish). The same as at Game.Quit(), only as early as it has to be. */
    if (!rb_stays && N.rb_fought && (N.rb_decided_step || MEM32(G_MATCH_PHASE) >= 2u) && rollback_screen_loads()) {
        rollback_off_leaving("a menu screen loads after the match");
        return;
    }
    if (N.rb_ref_due) {
        N.rb_ref_due = 0;
        if (rollback_reference()) { N.rb_on = 0; return; }
        N.updates = 0;
        memset(N.snap, 0, sizeof(N.snap));
    }
    rollback_discover(MEM32(G_MATCH_PHASE) == 1u ? 16 : 4);
    /* which steps ran on the real entries; the first that ran on a wrong prediction */
    EnterCriticalSection(&g_cs);
    for (t = N.final_step + 1; t <= N.step; t++) {
        uint32_t k = t % RING;
        int all = 1, wrong = 0;
        if (t > (uint32_t)N.delay)
            for (i = 0; i < N.players; i++) {
                if (i == N.pos) continue;
                if (!entry_known(i, t)) { all = 0; continue; }
                if (N.used_tag[i][k] == t + 1 && N.used_pred[i][k] &&
                    (N.used_mixed[i][k] || memcmp(N.used[i][k], N.in[i][k], ENTRY))) {
                    if (guess_good_enough(i, k)) {      /* told once: the step's record is the real entry from here on */
                        N.rbm.same++;
                        N.used_pred[i][k] = 0;
                        continue;
                    }
                    if (!wrong) rbm_note_wrong(i, k);   /* build 78: what the guess got wrong */
                    wrong = 1;
                }
            }
        if (wrong) { f = t; break; }
        if (!all) break;
        N.final_step = t;
        {   /* RECOMP_NETPLAY_FINALLOG=1 (tests): each step as it becomes final, with the fields its checksum covers
             * (as its last run started it), to find the first step two PCs part at by diffing their logs */
            static int finallog = -1;
            if (finallog < 0) finallog = getenv("RECOMP_NETPLAY_FINALLOG") != NULL;
            if (finallog && N.hash_tag[k] == t + 1) {
                char line[400];
                int n = snprintf(line, sizeof(line), "[FINAL] %08X %u runs %u reads %u pred %u%u |", N.match, t, N.step_runs[k],
                                 N.step_reads[k], N.used_pred[0][k], N.used_pred[1][k]), sl, fi;
                if (N.eight) n += snprintf(line + n, sizeof(line) - (size_t)n, " h %08X |", N.hash_at[k]);
                for (sl = 0; sl < 2; sl++)
                    for (fi = 0; fi < NETCHECK_FIELDS; fi++)
                        n += snprintf(line + n, sizeof(line) - (size_t)n, " %08X", N.hash_fields[k][sl][fi]);
                n += snprintf(line + n, sizeof(line) - (size_t)n, " | w %08X u %u", N.hash_weapons[k], N.step_upd[k]);
                fprintf(stderr, "%s\n", line);
            }
        }
    }
    LeaveCriticalSection(&g_cs);
    {   /* RECOMP_ROLLBACK_TEST_BACK=lo,hi[,depth[,every]] (tests): with the step in lo..hi, every update (or every
         * every-th) goes back depth steps (default 1) and runs them again on the same inputs, so that a rollback
         * crosses whatever happens in that window. 1500,7200,6,7: the subway train's start crossed now and then,
         * with no later load reaching back over it (docs/research/arena11-rollback-crash.md). */
        static int lo = -1, hi, depth = 1, every = 1;
        if (lo < 0) {
            const char *v = getenv("RECOMP_ROLLBACK_TEST_BACK");
            lo = 0;
            if (v) sscanf(v, "%d,%d,%d,%d", &lo, &hi, &depth, &every);
            if (depth < 1 || depth > 8) depth = 1;
            if (every < 1) every = 1;
        }
        if (!f && lo > depth && N.step >= (uint32_t)lo && N.step <= (uint32_t)hi && N.step % (uint32_t)every == 0)
            f = N.step - (uint32_t)depth;
    }
    if (f) rollback_to(f);
    /* The fallback for a PC too slow for rollback (rb_budget_tick): prediction stopped, so each step
     * waited for the real entries, and the loop above has just made every step up to this one final (a
     * wrong prediction from before put right first). Here, not with the checks above, which run before
     * that loop and see the newest step not yet final. From now on no saves either. */
    if (N.lockstep && N.rb_slow_off && !N.predicting && !f && N.final_step >= N.step) {
        N.rb_on = 0;
        rollback_reset();
        fprintf(stderr, "[ROLLBACK] off for the rest of this match (step %u, %u rollbacks): this PC cannot keep up with it\n",
                N.step, N.rb_count);
        rbm_summary("fell back to lockstep (this PC was too slow)");
        return;
    }
    if (!N.lockstep && soak_depth()) {      /* tests: go back and compare */
        static unsigned soaks, same, differ;
        long long t = defjam_test_current_step();
        int d = 2 + (int)((N.updates / 5) % (uint32_t)(soak_depth() - 1));
        int angle = s_soak_angle_step && N.step >= s_soak_angle_step + 1;   /* throws are rare: go back over each */
        if (angle) {
            if (N.step - s_soak_angle_step <= 3) d = (int)(N.step - s_soak_angle_step) + 3;
            s_soak_angle_step = 0;
        }
        if (t > 40 && N.step > (uint32_t)d + 2 && (angle || N.updates % 5 == 0)) {
            unsigned long long before[16];
            int k;
            static int twice = -1;      /* RECOMP_ROLLBACK_SOAK_TWICE=1: a second re-run, compared with the first */
            static int wrong = -1;      /* RECOMP_ROLLBACK_SOAK_WRONG=1: between them, one on wrong buttons */
            if (twice < 0) {
                wrong = getenv("RECOMP_ROLLBACK_SOAK_WRONG") != NULL;
                twice = wrong || getenv("RECOMP_ROLLBACK_SOAK_TWICE") != NULL;
            }
            /* the step gone back to, the same for every pass: a pass on wrong buttons can end at another
             * step (a move that stops the fight steps for a while), and the next pass must still go back
             * to this one to be compared (2026-11-02: the carrier report showed two different saves) */
            uint32_t f0 = N.step + 1 - (uint32_t)d;
            for (k = 0; k < d; k++) before[k] = defjam_test_step_hash(t - d + k);
            if (rollback_soak_diff_on() && !twice) rollback_soak_before();
            if (wrong && rollback_soak_diff_on()) rollback_soak_phase(1);
            rollback_to(f0);
            rollback_soak_phase(0);
            if (rollback_soak_diff_on() && !twice) rollback_soak_after(d, t, 0);
            if (twice) {
                /* Both re-runs draw nothing, so what the first pass's renders wrote is no difference here:
                 * a step or a word that differs between them is state the load did not put back, or a
                 * read of something host-timed (rollback-plan-2026-11.md step 3). */
                static unsigned twice_same, twice_differ;
                unsigned long long first[16];
                for (k = 0; k < d; k++) first[k] = defjam_test_step_hash(t - d + k);
                if (rollback_soak_diff_on()) rollback_soak_before();
                if (wrong) {    /* what a wrong prediction leaves behind that the load does not take back */
                    static int keep_sound = -1;
                    if (keep_sound < 0)
                        keep_sound = getenv("RECOMP_ROLLBACK_SOAK_WRONG") && !strcmp(getenv("RECOMP_ROLLBACK_SOAK_WRONG"), "keep-sound");
                    if (keep_sound) rollback_keep_sound_globals_once();
                    s_soak_wrong = N.step + 1 - (uint32_t)d;
                    rollback_to(f0);
                    s_soak_wrong = 0;
                }
                if (wrong && rollback_soak_diff_on()) rollback_soak_phase(3);
                rollback_to(f0);
                rollback_soak_phase(0);
                {
                    int differ_here = 0;
                    for (k = 0; k < d; k++) {
                        unsigned long long again = defjam_test_step_hash(t - d + k);
                        if (!first[k] || !again) continue;
                        if (first[k] == again) twice_same++;
                        else {
                            differ_here = 1;
                            if (twice_differ++ < 20)
                                fprintf(stderr, "[ROLLBACK] soak #%u: step %lld came out otherwise in the second re-run (back %d)\n",
                                        soaks + 1, t - d + k, d);
                        }
                    }
                    /* every saved word that differs, when a step did (the first such soaks) */
                    if (rollback_soak_diff_on()) rollback_soak_after(d, t, differ_here);
                    if (differ_here && wrong) rollback_soak_carriers(t);
                }
                if ((soaks + 1) % 100 == 0)
                    fprintf(stderr, "[ROLLBACK] soak, two re-runs: %u steps the same, %u otherwise\n", twice_same, twice_differ);
            }
            soaks++;
            for (k = 0; k < d; k++) {       /* k = 0: the state the load put back */
                unsigned long long after = defjam_test_step_hash(t - d + k);
                if (!before[k] || !after) continue;
                if (before[k] == after) same++;
                else if (differ++ < 20)
                    fprintf(stderr, "[ROLLBACK] soak #%u: step %lld came out otherwise after going back %d "
                            "(%016llX, first %016llX)\n", soaks, t - d + k, d, after, before[k]);
            }
            if (soaks % 100 == 0)
                fprintf(stderr, "[ROLLBACK] soak: %u times back, %u steps the same, %u otherwise; %u sticks swapped, %u exact "
                        "angles read, %u of them in a re-run\n", soaks, same, differ, s_stick_swaps, s_stick_angles, s_stick_angles_again);
        }
    }
    send_hashes(N.final_step + 1 < N.step ? N.final_step + 1 : N.step);
    blazin_sound_sync();
    snap_save();
    N.updates++;
    if (N.updates % 1800 == 0 && N.rb_count) {
        unsigned kb, changing, skipped;
        rollback_stats(&kb, &changing, &skipped);
        fprintf(stderr, "[ROLLBACK] %u rollbacks, %u steps run again, deepest %u, %.2f ms average, %.2f ms longest; "
                "save %u KB (%u heap pages change)\n", N.rb_count, N.rb_steps, N.rb_deepest,
                N.rb_ms_total / N.rb_count, N.rb_ms_max, kb, changing);
    }
}

void netplay_on_seed(uint32_t esp, int words, uint32_t which)
{
    int i, slot = -1;
    uint32_t count;
    if (!N.lockstep || N.seed_bypass) return;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < 32; i++)
        if (N.seeds[i].which == which || !N.seeds[i].which) { slot = i; break; }
    if (slot < 0) slot = (int)(which % 32);
    N.seeds[slot].which = which;
    count = N.seeds[slot].count++ + N.seed_base;
    LeaveCriticalSection(&g_cs);
    for (i = 0; i < words; i++) {
        uint32_t v = mix32(N.session ^ mix32(which * 0x9E3779B9u + count * 0x85EBCA6Bu + (uint32_t)i));
        if (i == 1) v |= 1;     /* an additive term stays odd */
        MEM32(esp + 4 + 4 * (uint32_t)i) = v;
    }
}

/* Discord's presence (netplay.h): the room match as START set it up. Reads only. */
int netplay_match_info(NetVersus *out)
{
    int i, live;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    if (!N.lobby || !out) return 0;
    EnterCriticalSection(&g_cs);
    live = N.match_live && !N.start_deferred && N.state == NETPLAY_CONNECTED;
    if (live) {
        memset(out, 0, sizeof(*out));
        out->count = N.report_m.count < 2 ? 2 : N.report_m.count > MAXP ? MAXP : N.report_m.count;
        for (i = 0; i < out->count; i++) {
            int slot;
            uint8_t ok[CP_REC_LEN];
            out->fighter[i] = N.report_m.fighter[i];
            out->cpu[i] = cpu_slot(i) || N.report_m.pad[i] < 0;
            out->ping[i] = -1;
            out->side[i] = side_of_slot(i);
            slot = out->cpu[i] ? -1 : N.start_slots[fpos(i)];
            if (!out->cpu[i]) snprintf(out->name[i], sizeof(out->name[i]), "%s", N.report_names[fpos(i)]);
            if (out->fighter[i] == CP_FIGHTER_ID && !out->cpu[i] && slot >= 0 && slot < ROOMSLOTS &&
                N.cp_start_crc[slot] && N.cp_have[slot] && cp_record_crc(N.cp_rec[slot]) == N.cp_start_crc[slot] &&
                cp_record_sanitize(N.cp_rec[slot], ok))
                cp_record_name(ok, out->cp_name[i], sizeof(out->cp_name[i]));
        }
        out->you = fslot(N.pos);
        out->type = N.report_m.type;
        out->venue = N.report_m.venue;
        out->room_mode = N.roomv.settings.mode;
        out->king = N.koth_match ? N.vs_king : -1;
        out->streak = N.vs_streak;
        snprintf(out->room, sizeof(out->room), "%s", N.roomv.settings.name);
        room_streak_key(out->room_key, (int)sizeof(out->room_key));
        out->ms = (int)(GetTickCount64() - N.start_tick);
        out->loaded = N.match_seen;
        out->alpha = 1.0f;
    }
    LeaveCriticalSection(&g_cs);
    return live;
}

#endif
