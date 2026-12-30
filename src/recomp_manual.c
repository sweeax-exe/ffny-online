/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * Common reasons to add manual overrides:
 *   - Trace a function to understand call flow (wrap the generated version)
 *   - Fix a function the lifter translated incorrectly
 *   - Stub out a function that crashes (return early, set eax to a safe value)
 *   - Redirect a function to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "hooks/fighter_moves.h"
#include "host.h"

/* The generated register model: MEM8/16/32, XBOX_PTR, and the guest registers
 * declared RECOMP_TLS. Declaring them here by hand instead would resolve to
 * the image's TLS template rather than the running thread's copy, so an
 * override would read zeroes for every register. */
#include "recomp/gen/recomp_types.h"
#include "hooks/guest_window.h"
#include "hooks/save_compat.h"
#include "hooks/pc_launcher_saves.h"
#include "hooks/test_observations.h"
#include "hooks/new_fighters.h"
#include "hooks/fighter_banks.h"
#include "hooks/pc_settings.h"
#include "recomp_settings.h"
#include "hooks/netplay.h"
#include "hooks/hang_watch.h"
#include "hooks/automatch.h"
#include "hooks/options_audio.h"
#include "hooks/custom_music.h"
#include "hooks/rollback.h"
#include "hooks/recorder.h"
#include "hooks/input_latency.h"
#include "hooks/input_consumption.h"
#include "hooks/input_late.h"
#include "hooks/frame_start.h"
#include "hooks/usb_cancel_rules.h"
#include "hooks/fe_inject.h"
#include "hooks/scene_launcher.h"
#include "hooks/dev_module.h"
#include "hooks/combo_log.h"
#include "hooks/memcard_fast.h"
#include "patches/picture.h"
#include "patches/cheats.h"
#include "patches/song_trace.h"     /* RECOMP_SONG_TRACE */
#include "patches/song_shuffle.h"   /* the shuffled playlist, evenly */
#include "patches/online_guard.h"   /* cheats refused while online */
#include "patches/menu_geometry.h"
#include "hooks/dynload_guard.h"
#include "patches/cinema_timing.h"

/* Crowd test controls (src/hooks/crowd_control.c, RECOMP_TEST_CROWD; off unless set). */
void defjam_crowd_match_start(void);
void defjam_crowd_update(void);
void defjam_crowd_seed(uint32_t generator, uint32_t stack);
void defjam_crowd_step(void);

/* Read-only probes use the lifter's universal entry hooks. They do not alter
 * guest registers, stack, memory or the generated body. Off in normal play. */
void sub_001A4A30_enter(void) { defjam_test_update(); }
void ow_hit(uint32_t attacker, uint32_t defender);         /* Big Arena knockout credit (openworld.c) */
void ow_health_change(void);                                /* Big Arena respawn protection (openworld.c) */
void sub_001A5DD0_enter(void)
{
    ow_hit(MEM32(g_esp + 4), MEM32(g_esp + 8));
    if (defjam_test_observations_enabled())
        defjam_test_hit(MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp));
}
void sub_001A50B0_enter(void)
{
    if (defjam_test_observations_enabled())
        defjam_test_health_begin(MEM32(g_esp + 4), MEM32(g_esp));
    if (!ffny_online_locked())
        cheats_health_change(); /* [cheats] infinite_health, no_regen (src/patches/cheats.c); never online */
    ow_health_change();
}
/* New items (src/hooks/item_ext.h): items beyond the dump's database keep the profile's item-state layout as
 * retail has it. sub_000148B0 lays a profile slot's six state arrays out from the containers' item counts
 * (thiscall (slot), args (slot index, database, containers), ret 0xC): afterwards the pointers are laid out
 * again from the dump's counts. sub_000168E0 is the containers' "every item to one state" (vtable +0x14, also
 * called directly): it stops at the retail items. The other container methods come through
 * recomp_lookup_manual (item_ext_lookup). */
#include "hooks/item_ext.h"
#include "hooks/speech_files.h"
extern void sub_000148B0_gen(void);
void sub_000148B0(void)
{
    uint32_t slot = g_ecx, index = MEM32(g_esp + 4), containers = MEM32(g_esp + 0xC);
    sub_000148B0_gen();
    item_ext_layout(slot, index, containers);
}
extern void sub_000168E0_gen(void);
void sub_000168E0(void)
{
    if (!item_ext_set_all())
        sub_000168E0_gen();
}
void ow_roam_input(uint32_t rec);     /* Run the Streets free roam: the target cache and inputs (openworld.c) */
void ow_roam_walk(void);              /* Run the Streets free roam: the walking speed (openworld.c) */
/* sub_001BA800 (the input history) runs for each fighter right after sub_001A4A30 cached its target's angle and
 * distance (+0x838/+0x834) and before the state handlers; sub_001CAC40 is the walker (record, held bits, speed). */
void sub_001BA800_enter(void) { ow_roam_input(MEM32(g_esp + 4)); }
void sub_001CAC40_enter(void) { ow_roam_walk(); }
/* The fight HUD's clock, top centre (thiscall (hud), no stack arguments; called by the HUD's update sub_000B5710
 * only): it writes the match's minutes and seconds (0x3BE0EC / 0x3BE0F0, counting up; "5:00 minus them" in the
 * game's timed matches) at the hud.xsh locator text_time (+0x5FC / +0x600) and runs the flash of its last seconds.
 * Build 87: a Run the Streets fight leaves it out, because the score plate's round clock counts down to the
 * room's time limit (fight_hud_ui.inc) and two clocks running opposite ways confused the first testers. Every other
 * fight draws it as before. RECOMP_RTS_GAME_CLOCK=1 keeps it (tests). */
int ow_rts_active(void);
extern void sub_000B54E0_gen(void);
void sub_000B54E0(void)
{
    static int keep = -1;
    if (keep < 0) keep = getenv("RECOMP_RTS_GAME_CLOCK") != NULL;
    if (!keep && ow_rts_active()) { g_esp += 4; return; }
    sub_000B54E0_gen();
}
/* Build 99, recording mode (src/hooks/recording_mode.h): the fight HUD's per-frame draw (thiscall (hud), no
 * stack arguments; called from the fight modes' render, sub_000796A0 at 0x797FA and two other modes). It draws
 * each fighter's panel (bars, name, combo and points texts, sub_000B2350), the centre lettering (KO, FIGHT;
 * 0x39C1E0, sub_000B3C30) and the clock (sub_000B54E0) when the HUD's show byte 0x39C1D8 and hud+0x61C are
 * set; 0x39C1D8 has no other reader. The HUD's update (sub_000B5710) and the step run as before: only the
 * picture changes, so online matches stay in step (the render already runs a different number of times on
 * each PC). */
#include "hooks/recording_mode.h"
#include "hooks/eightway_hud.h"
#include "hooks/eightway_summary.h"
extern void sub_000B5AD0_gen(void);
void sub_000B5AD0(void)
{
    if (recording_mode_on()) { g_esp += 4; return; }
    if (eightway_hud_draw(g_ecx)) { g_esp += 4; return; }
    sub_000B5AD0_gen();
}
/* 8-way: the fight HUD with more than 4 fighters, 8 of the game's own panels, smaller (src/hooks/eightway_hud.c).
 * With 2 to 4 fighters all of these are the game's own code. */
extern void sub_000B5710_gen(void);     /* the HUD's update (thiscall (hud)) */
void sub_000B5710(void)
{
    if (eightway_hud_update(g_ecx)) { g_esp += 4; return; }
    sub_000B5710_gen();
}
void sub_000B54A0_enter(void) { eightway_hud_reset(); }                     /* a new round */
void sub_000B5C20_enter(void) { eightway_hud_reset(); }                     /* the HUD ends */
void sub_000B38D0_enter(void) { eightway_hud_corner_word(); }               /* "KO" beside a panel */
void sub_000B1540_enter(void) { eightway_hud_panel(); }                     /* a panel is started */
void sub_0002E2F0_enter(void) { eightway_hud_vertex(); }                    /* a corner of a quad */
extern void sub_000B08C0_gen(void);
void sub_000B08C0(void) { eightway_hud_text(sub_000B08C0_gen); }            /* a HUD text */
void sub_000B4CF0_enter(void) { eightway_hud_event(EWH_BLAZIN_ON); }
void sub_000B4D40_enter(void) { eightway_hud_event(EWH_BLAZIN_OFF); }
void sub_000B4DF0_enter(void) { eightway_hud_event(EWH_MOMENTUM); }
/* Build 113, damage faces of HD fighter textures (community skins and new fighters). As health drops the game
 * draws a bruised head (the shape brNN of the fighter's .xsh) into its main texture: sub_000A4740 reads the
 * shape's 0x7C hotspot (sub_001DF775) and calls this function (cdecl: target, shape, x, y), which draws the shape
 * at (x, y) to (x + width, y + height) in texels. Every stock brNN is 256x256 at (256, 0), the top right quarter
 * of a 512x512 texture. FFNY Studio's HD packs scale the main texture and the bruised heads by 2 or 4 but keep
 * the hotspot (256, 0), so the 512 (1024) head was drawn into the top middle of the 1024 (2048) texture, over the
 * body and the top of the head (Discord, Nov 26: dark body, "the face on top of his head" once hit). A brNN of
 * N x N texels (N a multiple of 256 above 256) with the stock hotspot goes to (N, 0), the same quarter scaled.
 * Picture only: the texture is never read by the fight. RECOMP_SKIN_DAMAGE_FIX=0 draws it as before (tests). */
extern void sub_000A46C0_gen(void);
static int shape_is_bruise(uint32_t shape)
{
    uint32_t rec = shape;
    int i;
    for (i = 0; i < 16; i++) {                       /* the shape's attachments, as sub_001DF775 walks them */
        uint32_t head = MEM32(rec);
        int32_t next = (int32_t)head >> 8;
        if ((head & 0xFF) == 0x70)                   /* its name */
            return MEM8(rec + 4) == 'b' && MEM8(rec + 5) == 'r' && MEM8(rec + 6) >= '0' && MEM8(rec + 6) <= '9'
                && MEM8(rec + 7) >= '0' && MEM8(rec + 7) <= '9';
        if (next <= 0) return 0;
        rec += (uint32_t)next;
    }
    return 0;
}
void sub_000A46C0(void)
{
    static int fix = -1;
    uint32_t shape = MEM32(g_esp + 8);
    if (fix < 0) { const char *v = getenv("RECOMP_SKIN_DAMAGE_FIX"); fix = !(v && v[0] == '0'); }
    if (shape && MEM32(g_esp + 0xC) == 256 && MEM32(g_esp + 0x10) == 0) {
        int32_t w = SMEM16(shape + 4), h = SMEM16(shape + 6);
        if (w > 256 && w == h && w % 256 == 0 && shape_is_bruise(shape)) {
            static uint32_t logged;
            if (logged != shape) {
                logged = shape;
                fprintf(stderr, "[SKINDMG] bruised head %dx%d at (256,0) %s\n", (int)w, (int)h,
                        fix ? "drawn at its scaled place" : "drawn as before (RECOMP_SKIN_DAMAGE_FIX=0)");
            }
            if (fix) MEM32(g_esp + 0xC) = (uint32_t)w;  /* the x argument on the caller's stack, as if the hotspot said so */
        }
    }
    sub_000A46C0_gen();
}
/* Build 99, [gameplay] slow_motion (recording_mode.h): the fight's per-step time scale. sub_001A4900 (cdecl,
 * one float: the match scale CLogic+4 = 0x349764, which the camera director sub_000AC1F0 lowers for big hits
 * and Blazin moves) stores it as 0x3B8F2C, multiplied by the knockout ramp (0x2F0580..88) while bit 0x04 of
 * 0x3B9054 is set. 98 functions read 0x3B8F2C (animation, timers, regeneration, the round clock), so it is
 * simulation, not only the camera. Off and offline: a slow value (0 < v < 1) becomes 1 before and after; the
 * pause (0) stays. Online it is always the game's own. */
extern void sub_001A4900_gen(void);
void sub_001A4900(void)
{
    int allowed = recording_slow_motion_allowed_now();
    if (!allowed) MEMF(g_esp + 4) = recording_slow_motion_scale(MEMF(g_esp + 4), 0);
    sub_001A4900_gen();
    if (!allowed) MEMF(0x3B8F2C) = recording_slow_motion_scale(MEMF(0x3B8F2C), 0);
}
void sub_001A6870_enter(void)
{
    if (defjam_test_observations_enabled())
        defjam_test_health_notify(MEM32(g_esp + 4), MEM32(g_esp + 8));
}
/* Widescreen: a fight HUD is up (src/patches/widescreen.c). The four fighter
 * slots the fight camera reads (0x340D70, stride 0xC8; a slot counts when set
 * and bit 3 of +0xC0 is clear): with 3 or 4 fighters the HUD has bottom rows. */
static int s_ws_hud_live;      /* the simulation step ran since the match last left a fighting state */
static void ws_hud_heartbeat(void)
{
    extern void nv2a_ws_hud_heartbeat(int bottom_rows);
    uint32_t i, fighters = 0;
    for (i = 0; i < 4; i++)
        if (MEM32(0x340D70 + i * 0xC8) != 0 && (MEM8(0x340D70 + i * 0xC8 + 0xC0) & 8) == 0)
            fighters++;
    nv2a_ws_hud_heartbeat(fighters >= 3);
}
/* Match telemetry (src/hooks/test_telemetry.c): the fight's simulation step,
 * match set-up, the result recorder and the random number generator's seeding.
 * Read-only, except that RECOMP_TEST_RNG_SEED replaces the seed argument. */
/* Online play (src/hooks/netplay.c) uses the same points: it counts the steps, and in a
 * session it replaces every seed with one both PCs derive from the session. */
void eightway_step(void);
void sub_00087700_enter(void)
{
    eightway_step();
    defjam_crowd_step();
    defjam_test_step();
    netplay_on_step();
    if (combo_log_on()) combo_log_step();
    fighter_moves_step();       /* RECOMP_MOVES_TRACE and the tests' position help only */
    s_ws_hud_live = 1;
    ws_hud_heartbeat();
    if (!ffny_online_locked())
        cheats_fight_step();    /* [cheats] fight cheats (src/patches/cheats.c); never online */
}
/* Open-world phase 0 (src/hooks/openworld.c, RECOMP_OW_*; each wrapper only calls the generated body
 * unless its switch is set): the fight step and the collision sweep timed, the plane test counted,
 * and the camera wrapper followed by the host-side follow camera. */
void ow_step(void (*gen)(void));
void ow_sweep(void (*gen)(void));
void ow_plane_test(void (*gen)(void));
void ow_camera(void (*gen)(void));
extern void sub_00087700_gen(void);
void sub_00087700(void) { ow_step(sub_00087700_gen); }
extern void sub_001AC490_gen(void);
void sub_001AC490(void) { ow_sweep(sub_001AC490_gen); }
extern void sub_001ABFA0_gen(void);
void sub_001ABFA0(void) { ow_plane_test(sub_001ABFA0_gen); }
extern void sub_000AC590_gen(void);
void sub_000AC590(void) { ow_camera(sub_000AC590_gen); }
/* Big Arena (src/hooks/openworld.c): the match-end decision (sub_001A6750, no arguments, eax = 1 when the match is
 * over) keeps a free-for-all going until the score or time limit, and the result recorder (sub_001A6A80, cdecl
 * winners, losers, code) records no knockout of a fighter that comes back. Both call the generated body unchanged
 * when the mode is off. */
void ow_match_end_check(void (*gen)(void));
void ow_result_record(void (*gen)(void));
extern void sub_001A6750_gen(void);
extern void sub_001A6750_8w(void);
void sub_001A6750(void) { ow_match_end_check(sub_001A6750_8w); }
extern void sub_001A6A80_gen(void);
extern void sub_001A6A80_8w(void);
void sub_001A6A80(void) { ow_result_record(sub_001A6A80_8w); }
/* The match's update (thiscall; the match at 0x349760, its state at +0x2D820).
 * Only states 5 and 8 run the simulation step above; any other state (intro,
 * special-move camera, match end) ends the live HUD. */
void ow_match_update(uint32_t match);
void sub_0008BE60_enter(void)
{
    uint32_t state = MEM32(g_ecx + 0x2D820);
    ow_match_update(g_ecx);
    if (state != 5 && state != 8)
        s_ws_hud_live = 0;
}
/* A fight mode's per-frame tick: 0x79B60 in Battle (measured), 0x7A8F0 the other
 * mode built the same way (same match update and HUD calls; no route reaches it).
 * While the pause menu is open it skips the match update, so the step stops, but
 * it keeps running and the HUD stays on screen. Keep the widescreen HUD anchored
 * through a pause that began in a live fight (issue #95); otherwise no change. */
void sub_00079B60_enter(void) { if (s_ws_hud_live) ws_hud_heartbeat(); }
void sub_0007A8F0_enter(void) { if (s_ws_hud_live) ws_hud_heartbeat(); }
static void crowd_guard_match_start(void);
void ow_match_start(void);
void integrity_fight_setup(void);  /* src/hooks/integrity.c */
void eightway_fight_setup(void);   /* 8-way (src/hooks/eightway.c) */
void sub_001A4D90_enter(void)
{
    integrity_fight_setup();    /* what the set-up writes is no change from outside */
    eightway_fight_setup();     /* 8-way: slots 4.. as copies of the filled slots, CPU */
    new_fighters_fight_setup();     /* a new fighter's style combination (src/hooks/new_fighters.c) */
    defjam_test_match_start();
    defjam_crowd_match_start();
    netplay_on_match_start();
    ow_match_start();           /* Big Arena (src/hooks/openworld.c): scores, spawns, the mode for this fight */
    crowd_guard_match_start();
    cheats_match_start();       /* [cheats] (src/patches/cheats.c): a step count and logs only */
    if (combo_log_on()) combo_log_match_start();
}
/* The fight's Blazins (sub_001A4D90 tail-jumps here once the records spawned): a new fighter on its template's
 * moves gets its own four Blazins in its record before the body registers them (src/hooks/new_fighters.c). */
void sub_001A8180_enter(void) { new_fighters_blazins(); }
/* The loader of a slot's animation bank (thiscall: slot, bank number; the fight's set-up calls it once per slot):
 * a community fighter with moves of its own gets its own bank (src/hooks/fighter_moves.c). */
extern void sub_000A02E0_gen(void);
void sub_000A02E0(void) { fighter_moves_bank_load(sub_000A02E0_gen); }
/* The match's speech set-up queues each slot's voice banks here (from sub_0003E170 once its per-slot speech rows
 * are written, and from 0x3DE08 / 0x3E0AD): a new fighter's own voice number goes into its row first, so the
 * banks, the intro and the extro are its own (src/hooks/new_fighters.c, fighter_voice.h). Audio only. */
void sub_0003DB00_enter(void) { new_fighters_voice(); }
/* sub_0003E170 (cdecl (match set-up), returns al): the speech set-up itself. On a Rematch it writes the rows again
 * with the stock voices and keeps the loaded banks, with no sub_0003DB00: the own voices go back in after it. */
extern void sub_0003E170_gen(void);
extern void sub_0003E170_8w(void);
void sub_0003E170(void)
{
    new_fighters_voice_setup(0);
    sub_0003E170_8w();
    new_fighters_voice_setup(1);
}
/* sub_0001D1F0 (cdecl (player, stream in memory, ..), returns al): a speech line plays, one from the audio code's work
 * buffer only when it is whole (src/hooks/speech_files.c). 1 as for a player that is not open: the callers go on. */
extern void sub_0001D1F0_gen(void);
void sub_0001D1F0(void)
{
    if (!speech_may_play(MEM32(g_esp + 8u))) { g_eax = 1; g_esp += 4; return; }
    sub_0001D1F0_gen();
}
/* A bank line's place in its .dat (cdecl: bank header, entry index, out offset, out size): which line of which
 * voice plays (RECOMP_SPEECH_LOG=1; always for a new fighter's own voice). */
void sub_001393F0_enter(void) { new_fighters_speech_line(MEM32(g_esp + 4), MEM32(g_esp + 8)); }
/* Combo log (RECOMP_COMBO_LOG=1, src/hooks/combo_log.c): one hit, cdecl (attacker, defender,
 * hit flags) at g_esp+4/+8/+12, before the body copies the move to the defender's +0xFB8. */
void sub_001C6CD0_enter(void)
{
    if (combo_log_on()) combo_log_hit(MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12));
}
/* Widescreen song notification (src/patches/widescreen.c, issue #118): the APT
 * movie loader (archive, name, &apt, &const), and the next step of the load,
 * which its only caller runs straight after it with the .apt data as its second
 * stack argument. */
void ws_apt_load_begin(uint32_t name);
void ws_apt_load_done(uint32_t apt);
void sub_001810B0_enter(void) { ws_apt_load_begin(MEM32(g_esp + 8)); eightway_summary_load(MEM32(g_esp + 8)); fighter_banks_movie_load(g_esp + 8); }
/* The APT loader's step (no arguments, once a frame from sub_00068D90): starts the next queued movie file or hands a
 * loaded one over. It rests while a MORE pick waits for its community window. */
extern void sub_00181D20_gen(void);
void sub_00181D20(void)
{
    if (fighter_banks_window_holds()) { g_eax = 0; g_esp += 4; return; }
    sub_00181D20_gen();
}
/* The asynchronous file open (cdecl: path, flags); from the APT loader's queue (sub_00181BF0) it opens a picture's .big. */
void sub_001E6690_enter(void) { if (MEM32(g_esp) == 0x00181CF5u) fighter_banks_picture_file(g_esp + 4); }
void sub_00056F50_enter(void) { ws_apt_load_done(MEM32(g_esp + 8)); eightway_summary_loaded(MEM32(g_esp + 8)); }
/* DynamicLoader's ELF parser: the input descriptor's +0x10 is the raw header,
 * still before section fixup, relocation and vertex-buffer upload. */
/* The two dlopen + Resolve constructors (sub_0010B3E0, sub_0010B430): the address their caller left,
 * from the return address of their dlopen or Resolve call; 0 for another caller (CModel). */
static uint32_t dynload_outer(uint32_t esp)
{
    switch (MEM32(esp)) {
    case 0x0010B41Cu: return MEM32(esp + 0xC);  /* sub_0010B3E0's dlopen: arg, esi */
    case 0x0010B423u: return MEM32(esp + 8);    /* sub_0010B3E0's Resolve: esi */
    case 0x0010B471u: return MEM32(esp + 0x10); /* sub_0010B430's dlopen: arg, esi, ebx */
    case 0x0010B47Eu: return MEM32(esp + 0xC);  /* sub_0010B430's Resolve: esi, ebx */
    default: return 0;
    }
}
void sub_00109F80_enter(void)
{
    dynload_guard_image(g_ecx, MEM32(g_esp), dynload_outer(g_esp));
    rollback_loader_parse(g_ecx);
    menu_geometry_register(MEM32(g_ecx + 0x10));
}

/* ---- Story shops: no LOADING frame on an item change (issue #119) ------
 *
 * Changing an item in a shop, the Sketch Artist or the wardrobe ends with
 * CreatePlayer.ForceUpdate, whose callback (guest 0x0004A1A0) reconciles the
 * created player's parts and loads what changed. The part loaders
 * (0x000992E0, 0x0009A050, 0x0009AB90) announce a blocking load with event
 * 0xF0000038, and the observer registered for it (0x0005AF80) clears the frame,
 * draws the LOADING caption at the lower right, presents it and returns. On
 * the console the load came off the disc and the card was the feedback for
 * it; here it takes a few dozen milliseconds, so every item change flashes one
 * black LOADING frame over the 4:3 picture before the preview comes back.
 *
 * Within a ForceUpdate -- from its callback's entry until the game presents
 * its next ordinary frame -- the LOADING frame is skipped, so the preview
 * stays on screen until the new item is ready. The load, the event and its
 * other observers are untouched, and every other load keeps its card.
 * RECOMP_SHOP_LOADING_CARD=1 restores the card. */
static uint32_t s_presents;                     /* frames the game has presented */
static uint32_t s_refresh_at = 0xFFFFFFFFu;     /* s_presents when a ForceUpdate began */
void sub_00018DF0_enter(void) { s_presents++; }
void sub_0004A1A0_enter(void) { s_refresh_at = s_presents; }
extern void sub_0005AF80_gen(void);
void sub_0005AF80(void)
{
    static int keep = -1;
    if (keep < 0) {
        const char *e = getenv("RECOMP_SHOP_LOADING_CARD");
        keep = e && *e == '1';
    }
    if (!keep && s_refresh_at == s_presents) {
        static unsigned skipped;
        if (++skipped <= 4 || (skipped & (skipped - 1)) == 0)
            fprintf(stderr, "[SHOP] item refresh: LOADING frame skipped (%u so far)\n", skipped);
        g_esp += 4;     /* cdecl observer: consume the return address; the dispatcher pops its two args */
        return;
    }
    sub_0005AF80_gen();
}
/* The unlocked-fighter and unlocked-venue sets of the game's global record (sub_000144B0 lays them out at
 * record + 0x1C and + 0x08 as {capacity, count, pointer to the saved count, pointer to the ids}: 80 fighters,
 * ids at + 0x12E0; 30 venues, ids at + 0x1268) have no room check. The insert (sub_00016810, thiscall, one
 * argument: a pointer to the id) adds one id past the count whatever the capacity, and the developers' unlock
 * routine sub_000158F0 ([debug] unlock_all, RECOMP_UNLOCK_ALL) inserts every row of the Character and Venue
 * tables, run again on every screen change. The stock game has 75 fighters and 24 venues; each new fighter is
 * one more Character row, so with more than five (build 83: six community fighters, 81 rows) the 81st id went
 * over the song store's buffers right after the fighter ids (record + 0x1420: song states, then keys, the
 * order counter and the item containers at + 0x14E4), which the song code wrote back, so the next run found the
 * id missing and inserted it again one slot further: corrupted songs and heap, a crash under
 * Audio.PlayMusic at the main menu or a hang while a fight loads (2026-11-15, docs/research/new-fighters.md).
 * An insert into a full set is refused here: the id stays out (a new fighter does not need it, its select
 * cell answers LOCK=1 itself, new_fighters.c), nothing past the set is written. Every caller (the unlock
 * routine, the story's rewards sub_00015B80, BuyCharacter, BuyVenue) uses these two sets. */
static void id_set_full(uint32_t set, uint32_t id)
{
    static unsigned refused;
    refused++;
    if (refused <= 4 || (refused & (refused - 1)) == 0)
        fprintf(stderr, "[SETS] the set at %08X holds %u of %u ids: id %08X left out (%u so far)\n", set,
                MEM32(set + 4), MEM32(set), id, refused);
}
/* A full fighter set with a new fighter's id in it (unlock_all, or a story reward, put every Character row in,
 * new fighters' rows too): a stock fighter's id takes that place, since the new fighter does not need it. Else a
 * stock fighter bought in Unlock Rewards would cost its points and stay locked. 1 when a place was made. */
static int id_set_make_room(uint32_t set, uint32_t id)
{
    uint32_t count = MEM32(set + 4), ids = MEM32(set + 0xC), saved = MEM32(set + 8), i, j;
    if (id >> 24 != 7u || new_fighter_row(id & 0x7FFFFFu) || !ids || count > MEM32(set))
        return 0;
    for (i = count; i-- > 0;) {
        uint32_t v = MEM32(ids + 4 * i);
        if (v >> 24 != 7u || !new_fighter_row(v & 0x7FFFFFu))
            continue;
        for (j = i; j + 1 < count; j++)
            MEM32(ids + 4 * j) = MEM32(ids + 4 * (j + 1));
        MEM32(ids + 4 * (count - 1)) = 0xFFFFFFFFu;
        MEM32(set + 4) = count - 1;
        if (saved)
            MEM32(saved) = count - 1;
        fprintf(stderr, "[SETS] the fighter set was full: new fighter id %08X made room for %08X\n", v, id);
        return 1;
    }
    return 0;
}
extern void sub_00016810_gen(void);
void sub_00016810(void)
{
    uint32_t set = g_ecx;
    if (MEM32(set + 4) >= MEM32(set) && !id_set_make_room(set, MEM32(MEM32(g_esp + 4)))) {
        id_set_full(set, MEM32(MEM32(g_esp + 4)));
        g_esp += 8;     /* ret 4: the return address and the id pointer */
        return;
    }
    sub_00016810_gen();
}
/* The database's record lookup (sub_000BE760: thiscall on the database, (out, item ID, 0), ret 12; out[0] the
 * record, out[1] the database, out[2] its type): a bank row of a slot bound to a community fighter beyond the
 * places answers with that fighter's record (unindexed in the same database), so everything the match reads from
 * the row is the fighter's (src/hooks/fighter_bank_hooks.c; Vlad's participant window does the same). */
extern void sub_000BE760_gen(void);
void sub_000BE760(void)
{
    uint32_t database = g_ecx, output = MEM32(g_esp + 4), caller = MEM32(g_esp), record, bound;
    sub_000BE760_gen();
    if (output < 0x10000u) return;
    record = MEM32(output);
    bound = fighter_banks_record(database, record, caller);
    if (bound != record) MEM32(output) = bound;
}
/* The load (sub_00014540, thiscall on the record, ret 4) copies the saved record (record + 0x4C .. + 0x14DC)
 * back over the live one, the saved counts and the song store's buffers included. A save written while the
 * sets ran over (build 83 with unlock_all and six or more new fighters) brings the damage back at every start,
 * with or without the packs: a count above the capacity, so every later unlock run wrote further past the
 * set, and song states and keys that are fighter ids or junk, which the playlist builders (sub_00020C40,
 * sub_00020D70) turn into name pointers of -1 that sub_0003CFF0 reads and sub_0003DA40 frees: the crash
 * under Audio.PlayMusic at the main menu (RIP in sub_0003CFF0 or sub_001E9F90, 2026-11-15). So after the load:
 *   - a count above the capacity is taken down to it (the saved count too);
 *   - a fighter set a venue overflow reached (venue ids at its start) keeps only the ids of its own table;
 *   - the song store (sub_00013340 builds it at record + 0x30 from the Song table: states record + 0x1420,
 *     keys + 0x1444, 36 of each, the order counter + 0x14D4) gets back the keys it had before the load when a
 *     saved key is none of them, and every song starts again as never arranged (state 0: the game arranges it
 *     itself, on) when the keys were damaged or the fighter set had run over its states. A sound save is left
 *     as it is. */
#define REC_VENUES 0x08u
#define REC_FIGHTERS 0x1Cu
#define REC_SONG_STATES 0x1420u
#define REC_SONG_KEYS 0x1444u
#define REC_SONG_NEXT 0x14D4u
#define SONG_SLOTS 36u
static int id_set_clamp(uint32_t set, const char *what)
{
    uint32_t cap = MEM32(set), count = MEM32(set + 4), saved = MEM32(set + 8);
    if (!cap || count <= cap)
        return 0;
    fprintf(stderr, "[SETS] the save says %u unlocked %s, the game holds %u: taken down to %u\n", count, what, cap,
            cap);
    MEM32(set + 4) = cap;
    if (saved)
        MEM32(saved) = cap;
    return 1;
}
/* Keeps the ids of the set's most common table (id >> 24), sorted as sub_00017000 searches them. */
static void id_set_own_table(uint32_t set)
{
    uint32_t count = MEM32(set + 4), ids = MEM32(set + 0xC), saved = MEM32(set + 8), kept = 0, i, j;
    unsigned seen[256] = {0}, best = 0;
    if (!ids || !count || count > MEM32(set))
        return;
    for (i = 0; i < count; i++)
        seen[MEM32(ids + 4 * i) >> 24]++;
    for (i = 1; i < 256; i++)
        if (seen[i] > seen[best])
            best = i;
    for (i = 0; i < count; i++) {
        uint32_t id = MEM32(ids + 4 * i);
        if (id >> 24 != best)
            continue;
        for (j = kept; j > 0 && (MEM32(ids + 4 * (j - 1)) & 0xFF7FFFFFu) > (id & 0xFF7FFFFFu); j--)
            MEM32(ids + 4 * j) = MEM32(ids + 4 * (j - 1));
        MEM32(ids + 4 * j) = id;
        kept++;
    }
    if (kept == count)
        return;
    for (i = kept; i < count; i++)
        MEM32(ids + 4 * i) = 0xFFFFFFFFu;
    fprintf(stderr, "[SETS] %u id(s) of another table left the fighter set (%u kept)\n", count - kept, kept);
    MEM32(set + 4) = kept;
    if (saved)
        MEM32(saved) = kept;
}
extern void sub_00014540_gen(void);
void sub_00014540(void)
{
    uint32_t record = g_ecx, keys[SONG_SLOTS], i, j, bad = 0, have = 0;
    int fighters_over, venues_over;
    for (i = 0; i < SONG_SLOTS; i++) {
        keys[i] = MEM32(record + REC_SONG_KEYS + 4 * i);
        have += keys[i] != 0xFFFFFFFFu;
    }
    sub_00014540_gen();
    fprintf(stderr, "[SETS] save loaded: %u of %u fighters, %u of %u venues unlocked; %u song key(s) before\n",
            MEM32(record + REC_FIGHTERS + 4), MEM32(record + REC_FIGHTERS), MEM32(record + REC_VENUES + 4),
            MEM32(record + REC_VENUES), have);
    fighters_over = id_set_clamp(record + REC_FIGHTERS, "fighters");
    venues_over = id_set_clamp(record + REC_VENUES, "venues");
    if (venues_over)
        id_set_own_table(record + REC_FIGHTERS);
    for (i = 0; have && i < SONG_SLOTS; i++) {
        uint32_t k = MEM32(record + REC_SONG_KEYS + 4 * i);
        int known = k == 0xFFFFFFFFu;
        for (j = 0; j < SONG_SLOTS && !known; j++)
            known = keys[j] == k;
        bad += !known;
    }
    if (bad || fighters_over) {
        if (bad)
            for (i = 0; i < SONG_SLOTS; i++)
                MEM32(record + REC_SONG_KEYS + 4 * i) = keys[i];
        for (i = 0; i < SONG_SLOTS; i++)
            MEM8(record + REC_SONG_STATES + i) = 0;
        MEM32(record + REC_SONG_NEXT) = 0;
        fprintf(stderr, "[SETS] the save's song list was damaged (%u unknown key(s)%s): every song starts again "
                        "as never arranged\n", bad, fighters_over ? ", fighter ids over its states" : "");
    }
}
/* The shuffled music playlist builder (thiscall on the profile's song store, (names[] out, count* out),
 * ret 8; the menus' sub_0003DA40 and sub_0003DF9C, the fights' sub_0001F7E0). Its collision rule (the lowest
 * free slot) puts songs from the first half of the Song table at the front of the list nearly every time, so
 * late songs such as "Get It Now" almost never played (retail bug, 2026-11-16 report). The game's builder
 * runs as it is; its list is then reordered evenly on the host: src/patches/song_shuffle.c. */
extern void sub_00020D70_gen(void);
void sub_00020D70(void)
{
    uint32_t names = MEM32(g_esp + 4), count_ptr = MEM32(g_esp + 8);
    sub_00020D70_gen();
    song_shuffle_after_build(names, count_ptr);
}
/* The audio subsystem's per-frame update (cdecl (frame), called directly by every screen's update:
 * sub_00079B60 and five others). It walks the game's cue queue and voices (sub_0003D560 ->
 * sub_0003C320, sub_00036FB0, sub_00030AC0, sub_0001D030) and calls into the sound engine directly
 * (sub_0013A9E0, sub_0013AAF0, sub_0011E260), past the silenced command and bus handlers. Rollback's
 * re-runs ran it too: with handles a load had brought back it wrote into engine objects in the audio
 * arena that the engine had since freed or handed out again (RECOMP_ROLLBACK_ARENA_WATCH caught
 * 15 call chains in the first minute of a wrong-prediction soak), and the mixer then crashed in
 * sub_0011D480 on a junk table pointer. Sound is not rolled back: while steps run again the update is
 * left out, as the commands are. RECOMP_ROLLBACK_AUDIO_RERUN=1 runs it as before (tests). */
static int audio_rerun_skip(void)
{
    static int keep = -1;
    if (keep < 0) keep = getenv("RECOMP_ROLLBACK_AUDIO_RERUN") != NULL;
    return !keep && netplay_rerunning() && rollback_on_game_thread();
}
extern void sub_0003D960_gen(void);
void sub_0003D960(void)
{
    if (audio_rerun_skip()) {
        g_esp += 4;     /* cdecl: the return address; the caller pops its argument */
        return;
    }
    sub_0003D960_gen();
}
/* The same for the two other ways in the watch found: the AEMS stream calls of sub_0003A340 (from the
 * audio code's message handlers, sub_0003A560 / 3B6A0 / 3B810 / 3B900, reached from the screen
 * update through a bus event, sub_000CF6B0 -> sub_000BD720), and the engine's stream call
 * sub_0011F5F0 that game objects make directly (sub_000BF8F0, like sub_0011F0D0 below). Both cdecl,
 * plain ret; 0 for the caller, as the silenced commands give. */
extern void sub_0003A340_gen(void);
void sub_0003A340(void)
{
    if (audio_rerun_skip()) { g_eax = 0; g_esp += 4; return; }
    sub_0003A340_gen();
}
/* sub_000388B0 (cdecl (value), plain ret): the audio subsystem's pitch/slow-motion effect. Its record (an
 * arena block) is [0x3407DC] and its last value [0x340344], both in the sound globals a re-run puts back
 * when it ends (rollback_set_resim). The subway's train (venue 11, sub_001A94B0 -> sub_0008F990) calls it
 * every update. A re-run that started before the train's start ran the waiting steps' 1.5 with the record
 * of "now" and freed it; the re-run's end put the pointer back, the held free was given back
 * ROLLBACK_HOLD_SAVES later, and the normal updates went on writing into the block and calling the engine
 * on it (F9 6c6e15: recomp_icall_not_code from 0x13A4A8; the null call from 0x13A4A8 in venue-11 runs).
 * Left out in re-runs, as the audio update is. docs/research/arena11-rollback-crash.md. */
extern void sub_000388B0_gen(void);
void sub_000388B0(void)
{
    static int rerun = -1;      /* tests: RECOMP_ROLLBACK_TEST_PITCH_RERUN=1 runs it in re-runs, as before */
    if (rerun < 0) rerun = getenv("RECOMP_ROLLBACK_TEST_PITCH_RERUN") != NULL;
    if (!rerun && audio_rerun_skip()) { g_esp += 4; return; }     /* cdecl: the caller pops the value */
    sub_000388B0_gen();
}
extern void sub_0011F5F0_gen(void);
void sub_0011F5F0(void)
{
    if (audio_rerun_skip()) { g_eax = 0; g_esp += 4; return; }
    sub_0011F5F0_gen();
}
/* The crowd member's near-camera fade (thiscall, ecx = the member's animation object). Close to
 * the camera the game fades a spectator out but keeps it at alpha 0.2 at least (writes 0x3E4CCCCD,
 * 0.2f, to +0x48), so it stays faintly see-through in front of the fight. [display] crowd_near =
 * hide (RECOMP_CROWD_NEAR=hide) writes 0 there instead, and the alpha test drops the member. The
 * alpha is read by the renderers only: not by the crowd's update, the records or anything the
 * online checksums cover; the return value (+0x42, on screen) is the game's own. */
extern void sub_000849C0_gen(void);
void sub_000849C0(void)
{
    static int hide = -1;
    static unsigned asked;
    uint32_t member = g_ecx;
    if (hide < 0 || (++asked & 1023u) == 0) {     /* the setting applies as it changes */
        int was = hide;
        hide = recomp_settings_get("display", "crowd_near", 0) == 1;
        if (hide != was)
            fprintf(stderr, "[CROWD] near-camera spectators: %s\n", hide ? "hidden" : "faded (original)");
    }
    sub_000849C0_gen();
    if (hide && MEM32(member + 0x48u) == 0x3E4CCCCDu) {
        static unsigned hidden;
        MEM32(member + 0x48u) = 0;
        if (++hidden == 1 || hidden == 1000)
            fprintf(stderr, "[CROWD] near-camera spectator hidden (%u so far)\n", hidden);
    }
}
/* XInputSetState (stdcall: handle, feedback; ret 8). The XDK's rule is that a feedback block is
 * not sent again while its last request is pending (status ERROR_IO_PENDING, 0x3E5), and the
 * driver does not check: the same request block (feedback + 0x10) goes into its queue a second
 * time. The title's own pad-poll path checks (sub_001EBB50), but the rumble stop of every
 * controller object (sub_000DC9C0) does not, and the battle setup runs it twice in a row: the
 * match-type screen's Game.ResetMatchData() and then the online match setup's own, a millisecond
 * apart, for all four ports. On the console the first SET_REPORT has finished by then; here the
 * USB model completes it a few milliseconds later, so the second call queued a request that was
 * still queued. Now and then that left the request linked to itself in the driver's waiting list
 * (+0x41C, linked through +0x24), and the USB deferred routine (sub_00285078) sent it again
 * forever on the timer thread: no more GPU interrupts, Direct3D waiting on its fence for good, a
 * copy that froze as an online fight loaded (build 38 tests, 2026-11-01; [OHCI0] "interrupts
 * masked for 2 s" is the sign).
 * So a call whose block is still pending first waits for it (normally a few ms; DPCs run on the
 * timer thread meanwhile), and is dropped if it is still pending after 200 ms or this thread is at
 * DISPATCH_LEVEL (it would hold the lock the completion needs). The block keeps the newest motor
 * speeds either way: the callers write them in before the call. */
extern void sub_0027E0E8_gen(void);
extern int xbox_IrqlPreemptible(void);
#define XINPUT_PENDING 0x3E5u
void sub_0027E0E8(void)
{
    uint32_t feedback = MEM32(g_esp + 8);
    if (feedback && MEM32(feedback) == XINPUT_PENDING) {
        static unsigned waited, dropped;
        static uint64_t longest;
        uint64_t t0 = GetTickCount64(), took;
        if (xbox_IrqlPreemptible())
            while (MEM32(feedback) == XINPUT_PENDING && GetTickCount64() - t0 < 200) Sleep(1);
        took = GetTickCount64() - t0;
        if (MEM32(feedback) == XINPUT_PENDING) {
            if (++dropped <= 8)
                fprintf(stderr, "[PAD] rumble request at 0x%08X dropped: the last one is still pending after %llu ms\n",
                        feedback, (unsigned long long)took);
            g_eax = XINPUT_PENDING;
            g_esp += 12;        /* stdcall: the return address and the two arguments */
            return;
        }
        waited++;
        if (took > longest || waited <= 4) {
            if (took > longest) longest = took;
            fprintf(stderr, "[PAD] rumble request at 0x%08X waited %llu ms for the last one (%u waits, longest %llu ms)\n",
                    feedback, (unsigned long long)took, waited, (unsigned long long)longest);
        }
    }
    sub_0027E0E8_gen();
}
void sub_001BC690_enter(void) { defjam_test_rng(g_esp); netplay_on_seed(g_esp, 2, 0x1BC690u); }
void sub_001AD220_enter(void) { defjam_test_ai_seed(g_esp); netplay_on_seed(g_esp, 1, 0x1AD220u); }
/* The seeding routine every generator of this kind goes through (thiscall). */
void sub_000AA0D0_enter(void)
{
    defjam_test_generator_seed(g_ecx, g_esp);
    defjam_crowd_seed(g_ecx, g_esp);
    netplay_on_seed(g_esp, 2, g_ecx);
}
void eightway_ai_skill(void);
void sub_000C8820_enter(void) { defjam_test_logic_seed(g_ecx, g_esp); eightway_ai_skill(); }
/* Every draw (RECOMP_TEST_DRAWS): the C runtime's rand, the match generator, and the two
 * wrappers the object-form generators are drawn through; then the background crowd's update. */
void sub_00200820_enter(void) { defjam_test_draw(1, MEM32(g_esp)); }
void sub_001BC6E0_enter(void) { defjam_test_draw(2, MEM32(g_esp)); }
void sub_000AA300_enter(void) { defjam_test_draw(g_ecx, MEM32(g_esp)); }
void sub_000AA340_enter(void) { defjam_test_draw(g_ecx, MEM32(g_esp)); }
/* The background crowd (CInstanceCrowd, model icrowd01.o) cannot run off its model
 * (docs/research/setstreamsource-crash.md). Its render entry turns the accumulated time at +0x13C
 * into whole 1/60 s frames (sub_000DB730) and advances each spectator's 16-bit frame number in the
 * instance-state table (+0x124, 4 bytes each, frame at +2; +0x11C entries) with sub_000DB660, which
 * is bounded only for small steps: one advance of about 140 frames or more stores a frame past the
 * idle (+0x134) plus excited (+0x138) clips, the stream opcode then reads a "vertex buffer" past the
 * model's 383 descriptors, and SetStreamSource (sub_0021BB10) faults on text from the model's tail
 * (players' reports with rollback on). So, before the body: the time is capped at 0.1 s (6 frames,
 * the clamped advance cannot overshoot) and a frame outside the clips is put back into the idle clip.
 * Logged the first time per match with what it found, and as totals. */
#define CROWD_ACC_MAX   0.1f        /* s: 6 frames */
#define CROWD_ACC_LOUD  0.25f       /* s: more than any rollback re-runs (RB_AHEAD + delay steps) */
#define CROWD_FRAMES    383         /* stream-0 descriptors in icrowd01.o */
static struct {
    unsigned match, seen_match, told_match, renders, fired, fired_total, clamps, loud, repairs;
    float acc_max;
    int frame_max;
} s_cg;

static int crowd_guest_ok(uint32_t a, uint32_t len) { return a >= GUEST_WINDOW_LO && a + len >= a && a + len <= GUEST_WINDOW_HI; }

static void crowd_guard_match_start(void)
{
    if (s_cg.renders)
        fprintf(stderr, "[CROWD] the last match: %u background crowd renders, the guard fired %u times (%u repaired "
                "frames, %u times over %.2f s), %u small time clamps; largest time %.3f s, largest frame %d\n",
                s_cg.renders, s_cg.fired, s_cg.repairs, s_cg.loud, (double)CROWD_ACC_LOUD, s_cg.clamps,
                (double)s_cg.acc_max, s_cg.frame_max);
    s_cg.match++;
    s_cg.renders = s_cg.fired = s_cg.clamps = s_cg.loud = s_cg.repairs = 0;
    s_cg.acc_max = 0.0f;
    s_cg.frame_max = 0;
}

static void crowd_guard(uint32_t crowd)
{
    uint32_t n, states, i, bad_at = 0;
    int32_t idle, excited, hi, bad_frame = 0, top = -1;
    unsigned bad = 0;
    float acc, acc_was;
    int loud = 0;
    if (!crowd_guest_ok(crowd, 0x148u) || MEM32(crowd) != 0x002B4760u) return;    /* the class's vtable */
    n = MEM32(crowd + 0x11Cu);
    states = MEM32(crowd + 0x124u);
    idle = (int32_t)MEM32(crowd + 0x134u);
    excited = (int32_t)MEM32(crowd + 0x138u);
    if (!n || n > 4096u || !crowd_guest_ok(states, n * 4u)) return;
    {   /* Tests: RECOMP_TEST_CROWD_TIME=<s> adds that much time every 600th render (the failure on demand);
         * RECOMP_CROWD_GUARD=off leaves the crowd as the game has it. */
        static int off = -1, every;
        static float extra;
        if (off < 0) {
            const char *v = getenv("RECOMP_TEST_CROWD_TIME");
            off = getenv("RECOMP_CROWD_GUARD") && !strcmp(getenv("RECOMP_CROWD_GUARD"), "off");
            extra = v ? (float)atof(v) : 0.0f;
        }
        if (extra > 0.0f && ++every % 600 == 0) {
            MEMF(crowd + 0x13Cu) = MEMF(crowd + 0x13Cu) + extra;
            fprintf(stderr, "[CROWD] test: %.2f s added to the background crowd's time\n", (double)extra);
        }
        if (off) return;
    }
    /* The clips' range; a crowd whose own numbers are off is kept inside the model and to frame 0. */
    hi = idle > 0 && excited >= 0 && idle + excited <= CROWD_FRAMES ? idle + excited : CROWD_FRAMES;
    s_cg.renders++;
    if (s_cg.seen_match != s_cg.match + 1u) {
        s_cg.seen_match = s_cg.match + 1u;
        fprintf(stderr, "[CROWD] background crowd %08X: %u spectators, clips %d+%d, guarded\n", crowd, n, idle, excited);
    }
    acc = acc_was = MEMF(crowd + 0x13Cu);
    if (acc_was > s_cg.acc_max) s_cg.acc_max = acc_was;
    if (!(acc <= CROWD_ACC_MAX)) {                       /* also NaN */
        acc = acc_was != acc_was ? 0.0f : CROWD_ACC_MAX;
        MEMF(crowd + 0x13Cu) = acc;
        if (!(acc_was <= CROWD_ACC_LOUD)) loud = 1; else s_cg.clamps++;
    }
    for (i = 0; i < n; i++) {
        int32_t f = (int32_t)SMEM16(states + i * 4u + 2u);
        if (f > top) top = f;
        if (f >= 0 && f < hi) continue;
        if (!bad) { bad_at = i; bad_frame = f; }
        bad++;
        MEM16(states + i * 4u + 2u) = (uint16_t)(idle > 0 && idle <= hi ? ((f % idle) + idle) % idle : 0);
    }
    if (top > s_cg.frame_max) s_cg.frame_max = top;
    if (!loud && !bad) return;
    s_cg.fired++;
    s_cg.fired_total++;
    s_cg.repairs += bad;
    if (loud) s_cg.loud++;
    if (s_cg.told_match != s_cg.match + 1u) {
        char rb[200];
        s_cg.told_match = s_cg.match + 1u;
        netplay_rollback_brief(rb, (int)sizeof(rb));
        fprintf(stderr, "[CROWD] background crowd %08X: time %.3f s (%.0f frames)%s, %u of %u frames outside 0..%d "
                "(the first: spectator %u at %d, largest %d), clips %d+%d, percent %d; state table %08X (%s), "
                "time word (%s); %s\n",
                crowd, (double)acc_was, (double)acc_was * 60.0, loud ? ", capped" : "", bad, n, hi - 1, bad_at, bad_frame, top, idle, excited,
                (int32_t)MEM32(crowd + 0x140u), states, rollback_page_state(states + bad_at * 4u),
                rollback_page_state(crowd + 0x13Cu), rb);
    } else if ((s_cg.fired_total & (s_cg.fired_total - 1u)) == 0) {      /* 2, 4, 8, ...: the totals */
        fprintf(stderr, "[CROWD] the background crowd guard has fired %u times (%u this match: %u repaired frames, "
                "%u times over %.2f s; largest time %.3f s)\n", s_cg.fired_total, s_cg.fired, s_cg.repairs, s_cg.loud,
                (double)CROWD_ACC_LOUD, (double)s_cg.acc_max);
    }
}

void sub_000DB870_enter(void) { defjam_test_crowd_update(); defjam_crowd_update(); crowd_guard(g_ecx); }
/* The per-fighter pad reader: RECOMP_TEST_INPUT replaces what it is about to read, and so
 * does online play, with the entry both PCs agreed on for this step. */
void ow_pad_read(uint32_t actor);     /* Big Arena "behind" camera: the stick turned by the camera (openworld.c) */
void ow_pad_hold(uint32_t actor);     /* Big Arena TIME!: every fighter at rest while TIME! and the winner show (openworld.c) */
void sub_001BAA00_enter(void) { defjam_test_input(MEM32(g_esp + 4)); ow_pad_read(MEM32(g_esp + 4)); netplay_on_pad_read(MEM32(g_esp + 4)); ow_pad_hold(MEM32(g_esp + 4)); }
/* Rollback (src/hooks/rollback.c). The main loop's dt read is the first call of every game
 * update, so its entry is the clean point between two updates: save, load and re-run there.
 * The audio subsystem's start-up brackets the memory the sound engine and its mixer thread
 * own, which a load must leave alone (sub_00012CC0, the registry store, follows it). */
void sub_0002C530_enter(void)
{
    hang_watch_note_update();
    netplay_on_update();
    /* Custom music (custom_music.h): silences or restores the game's own music at this clean point. */
    custom_music_on_update(netplay_rerunning(), netplay_in_fight());
}
void sub_0003C6E0_enter(void) { rollback_audio_init_begin(); }
void sub_00012CC0_enter(void) { rollback_audio_init_end(); }
/* EAGL's DynamicLoader::Resolve: a model, weapon or render object is linked in (rollback.c logs it in
 * fights). Checked first (dynload_guard.c): a damaged object (report 5519e0: relocations of text, a
 * callback of 0xF68) is taken back as a failed dlopen, so Resolve returns at once instead of reading
 * garbage; the [DYNLOAD] line names the caller and the image. */
void sub_0010AC20_enter(void)
{
    dynload_guard_check(g_ecx, MEM32(g_esp), dynload_outer(g_esp));
    rollback_note_dynamic_load(MEM32(g_esp), g_ecx);
}

/* The music director's stream (re)opens and flushes, and the stream layer's flush (docs/research/
 * stream-table-crash.md 8): whether rollback's re-run steps reach them. Logged with the re-run flag. */
static void music_trace(const char *what)
{
    static unsigned told, rerun;
    int r = netplay_rerunning();
    if (r) rerun++;
    if (told < 60 || (r && rerun <= 20)) {
        told++;
        fprintf(stderr, "[MUSIC] %s (%sfrom %08X)\n", what, r ? "RE-RUN STEP, " : "", MEM32(g_esp));
    }
}
void sub_0003BE50_enter(void) { music_trace("the director rebuilds the stream (sub_0003BE50)"); custom_music_track_change(netplay_rerunning()); }
void sub_0001D5B0_enter(void) { music_trace("AEMS stream open (sub_0001D5B0)"); custom_music_stream_open(netplay_rerunning()); }
void sub_0001D7C0_enter(void) { music_trace("AEMS stream stop (sub_0001D7C0)"); custom_music_stream_stop(netplay_rerunning()); }
void sub_001E8600_enter(void) { music_trace("a stream ring flushed (sub_001E8600)"); }


/* The lifted body below uses the generated code's register names. */
extern void sub_001ECF40(void);     /* fills a new block */
extern void sub_001E9E90(void);     /* the pool allocator */
#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define esp g_esp
#define ebx g_ebx
#define esi g_esi
#define edi g_edi
/**
 * sub_00029500
 * Original: 0x00029500 - 0x000295A6 (166 bytes, 68 insns)
 * CC: cdecl (tag, size, flags), returns the block
 *
 * The game's allocator, kept as the lifter wrote it, with one test in front: a block the game's
 * audio code asks for (the sound engine's AEMS layer 0x1C000.., the audio subsystem 0x30000..,
 * the engine 0x11C000..) comes from rollback.c's arena outside the heap, so a rollback, which puts
 * the heap back, never touches what the sound side still holds.
 */
static void sub_00029500_body(void)
{
    uint32_t ebp = 0;
    ebp = g_ebp;  /* frameless: caller's frame */
    int _flags = 0, _sf = 0, _of = 0, _pf = 0;
    unsigned _fv = 0; /* dynamic ZF/SF/OF/PF validity */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    ebp = g_seh_ebp; /* fpo_leaf: inherit caller's frame */

loc_00029500: ;
    PUSH32(esp, ebx);
    ebx = MEM32(esp + 0x10);
    PUSH32(esp, ebp);
    eax = 4;
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(HI8(ebx)) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), HI8(ebx) (8-bit) */
    { uint32_t _r = (_fa & _fb) & 0xFFu; _flags = (_r == 0); _sf = ((_r & 0x80u) != 0); _of = 0; _pf = RECOMP_PARITY8(_r); _fv = 15; }
    PUSH32(esp, esi);
    PUSH32(esp, edi);
    if (((_fv & 1u) == 1u && (_flags))) goto loc_00029516; /* je: published flags */

loc_00029511: ;
    eax = 0x80;

loc_00029516: ;
    ebp = MEM32(esp + 0x18);
    edx = ebx;
    edx = edx & 0x80000000u;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* and result */ _flags = (_fa == 0); _sf = (_fas < 0); _of = 0; _pf = RECOMP_PARITY8(_fa); _fv = 15;
    MEM32(esp + 0x1C) = edx;
    if (((_fv & 1u) == 1u && (!_flags))) goto loc_0002956C; /* jne: published flags */

loc_00029528: ;
    ecx = MEM32(0x33DB54);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, 0 (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_EQ(_fa, _fb)) goto loc_0002956C; /* je: equal / zero */

loc_00029532: ;
    _fa = (uint32_t)(ebp) & 0xFFFFFFFFu; _fb = (uint32_t)(0x400) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ebp, 0x400 (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_G(_fas, _fbs)) goto loc_0002956C; /* jg: greater (signed >) */

loc_0002953A: ;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0x80) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0x80 (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_G(_fas, _fbs)) goto loc_0002956C; /* jg: greater (signed >) */

loc_00029541: ;
    _fa = (uint32_t)(ebp) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ebp, eax (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    edi = ebp;
    if (((_fv & 6u) == 6u && (_sf == _of))) goto loc_00029549; /* jge: published flags */

loc_00029547: ;
    edi = eax;

loc_00029549: ;
    eax = MEM32(ecx);
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, edi);
    { uint32_t _icall_target = MEM32(eax + 4); PUSH32(esp, 0x0002954Fu); RECOMP_ICALL_SAFE_AT(_icall_target, _icall_esp, 0x0002954Cu); } /* indirect call */
    }

loc_0002954F: ;
    esi = eax;
    _fa = (uint32_t)(esi) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp esi, 0 (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_EQ(_fa, _fb)) goto loc_00029568; /* je: equal / zero */

loc_00029555: ;
    PUSH32(esp, edi);
    PUSH32(esp, 0);
    PUSH32(esp, esi);
    PUSH32(esp, 0x0002955Eu); RECOMP_ABI_CALL(0x001ECF40u, sub_001ECF40); /* call 0x001ECF40 */

loc_0002955E: ;
    _fb = (uint32_t)(0xC) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    esp = esp + 0xC;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    POP32(esp, edi);
    eax = esi;
    POP32(esp, esi);
    POP32(esp, ebp);
    POP32(esp, ebx);
    esp += 4; return; /* ret */

loc_00029568: ;
    edx = MEM32(esp + 0x1C);

loc_0002956C: ;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp edx, 0 (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_NE(_fa, _fb)) goto loc_00029578; /* jne: not equal / not zero */

loc_00029570: ;
    ebx = ebx | MEM32(0x3C9138);
    _fa = (uint32_t)(ebx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* or result */ _flags = (_fa == 0); _sf = (_fas < 0); _of = 0; _pf = RECOMP_PARITY8(_fa); _fv = 15;
    goto loc_0002957E;

loc_00029578: ;
    ebx = ebx ^ 0x80000000u;
    _fa = (uint32_t)(ebx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* xor result */ _flags = (_fa == 0); _sf = (_fas < 0); _of = 0; _pf = RECOMP_PARITY8(_fa); _fv = 15;

loc_0002957E: ;
    ecx = MEM32(esp + 0x14);
    PUSH32(esp, ebx);
    PUSH32(esp, ebp);
    PUSH32(esp, ecx);
    PUSH32(esp, 0x0002958Au); RECOMP_ABI_CALL(0x001E9E90u, sub_001E9E90); /* call 0x001E9E90 */

loc_0002958A: ;
    esi = eax;
    _fb = (uint32_t)(0xC) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    esp = esp + 0xC;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    _fa = (uint32_t)(esi) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp esi, 0 (32-bit) */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_EQ(_fa, _fb)) goto loc_0002959F; /* je: equal / zero */

loc_00029593: ;
    PUSH32(esp, ebp);
    PUSH32(esp, 0);
    PUSH32(esp, esi);
    PUSH32(esp, 0x0002959Cu); RECOMP_ABI_CALL(0x001ECF40u, sub_001ECF40); /* call 0x001ECF40 */

loc_0002959C: ;
    _fb = (uint32_t)(0xC) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    esp = esp + 0xC;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }

loc_0002959F: ;
    POP32(esp, edi);
    eax = esi;
    POP32(esp, esi);
    POP32(esp, ebp);
    POP32(esp, ebx);
    esp += 4; return; /* ret */

}

void sub_00029500(void)
{
    uint32_t caller = MEM32(g_esp), size = MEM32(g_esp + 8u);
    if (rollback_route_alloc()) return;
    sub_00029500_body();
    rollback_check_alloc(caller, size, g_eax);     /* tests: a block over a live loader's tables */
}
/**
 * sub_0011F0D0
 * Original: 0x0011F0D0 (cdecl (channel), the sound engine's stream channel stop: its ring flushed by sub_001E8600)
 *
 * Game objects call it directly (sub_000C0480, sub_000C04E0, sub_000BF8F0, ...), so rollback's re-run
 * steps flushed the music's ring about 20 times a match while the engine's player went on with it, and
 * the music director later crashed on a chunk already gone (sub_001317C0, five-match run 2026-10-25;
 * docs/research/stream-table-crash.md). In re-run steps on the game thread it does nothing: the sound
 * side is never rolled back, as with the engine's commands (netplay_sound_command). Kept as lifted below.
 */
extern void sub_0011FCE0(void);
extern void sub_0011FD00(void);
extern void sub_00122ED0(void);
extern void sub_00126370(void);
extern void sub_001263E0(void);
extern void sub_00126440(void);
extern void sub_00126970(void);
extern void sub_001E8600(void);
static void sub_0011F0D0_body(void)
{
    uint32_t ebp = 0;
    ebp = g_ebp;  /* frameless: caller's frame */
    int _flags = 0, _sf = 0, _of = 0, _pf = 0;
    unsigned _fv = 0; /* dynamic ZF/SF/OF/PF validity */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    int _cf = 0; /* carry flag */
    ebp = g_seh_ebp; /* fpo_leaf: inherit caller's frame */

loc_0011F0D0: ;
    PUSH32(esp, esi);
    PUSH32(esp, 0x0011F0D6u); RECOMP_ABI_CALL(0x0011FCE0u, sub_0011FCE0); /* call 0x0011FCE0 */

loc_0011F0D6: ;
    ecx = ZX8(MEM8(0x3A9386));
    eax = MEM32(esp + 8);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ecx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ecx (32-bit) */
    _cf = (int)(_fa < _fb);
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_GE(_fas, _fbs)) goto loc_0011F0F4; /* jge: greater or equal (signed >=) */

loc_0011F0E5: ;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_L(_fas, _fbs)) goto loc_0011F0F4; /* jl: less (signed <) */

loc_0011F0E9: ;
    esi = MEM32(eax * 4 + 0x3A92A0);
    _fa = (uint32_t)(esi) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp esi, 0 (32-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_NE(_fa, _fb)) goto loc_0011F100; /* jne: not equal / not zero */

loc_0011F0F4: ;
    PUSH32(esp, 0x0011F0F9u); RECOMP_ABI_CALL(0x0011FD00u, sub_0011FD00); /* call 0x0011FD00 */

loc_0011F0F9: ;
    eax = 0xFFFFFFF8u;
    POP32(esp, esi);
    esp += 4; return; /* ret */

loc_0011F100: ;
    eax = MEM32(esi + 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_L(_fas, _fbs)) goto loc_0011F113; /* jl: less (signed <) */

loc_0011F107: ;
    edx = MEM32(esi + 8);
    PUSH32(esp, edx);
    PUSH32(esp, 0x0011F110u); RECOMP_ABI_CALL(0x00126370u, sub_00126370); /* call 0x00126370 */

loc_0011F110: ;
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esp) + (uint64_t)(4)) >> 32) & 1);
    esp = esp + 4;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }

loc_0011F113: ;
    MEM32(esi + 4) = 0xFFFFFFFFu;
    SET_LO8(eax, MEM8(esi + 0x11));
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFu; _flags = (_r == 0); _sf = ((_r & 0x80u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_NE(_fa, _fb)) goto loc_0011F12C; /* jne: not equal / not zero */

loc_0011F121: ;
    eax = MEM32(esi);
    PUSH32(esp, eax);
    PUSH32(esp, 0x0011F129u); RECOMP_ABI_CALL(0x001E8600u, sub_001E8600); /* call 0x001E8600 */

loc_0011F129: ;
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esp) + (uint64_t)(4)) >> 32) & 1);
    esp = esp + 4;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }

loc_0011F12C: ;
    eax = MEM32(esi + 0x9C);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    PUSH32(esp, ebp);
    ebp = esi + 0x9C;
    PUSH32(esp, edi);
    if (((_fv & 1u) == 1u && (_flags))) goto loc_0011F15F; /* je: published flags */

loc_0011F13E: ;
    SET_LO8(eax, MEM8(esi + 0x1A));
    _cf = 0; /* xor clears CF */
    edi = 0; /* xor self */
    _fa = (uint32_t)(edi) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* xor result */ _flags = (_fa == 0); _sf = (_fas < 0); _of = 0; _pf = RECOMP_PARITY8(_fa); _fv = 15;
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(0) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* cmp LO8(eax), 0 (8-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFu; _flags = (_r == 0); _sf = ((_r & 0x80u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_BE(_fa, _fb)) goto loc_0011F15F; /* jbe: below or equal (unsigned <=) */

loc_0011F147: ;
    ecx = MEM32(ebp);
    PUSH32(esp, ecx);
    PUSH32(esp, 0x0011F150u); RECOMP_ABI_CALL(0x00122ED0u, sub_00122ED0); /* call 0x00122ED0 */

loc_0011F150: ;
    edx = ZX8(MEM8(esi + 0x1A));
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esp) + (uint64_t)(4)) >> 32) & 1);
    esp = esp + 4;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    edi++;
    _fa = (uint32_t)(edi) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fb = (_fa == 0x80000000u); /* inc result/SF/OF; CF unchanged */
    _flags = (_fa == 0); _sf = (_fas < 0); _of = (_fb != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15;
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(ebp) + (uint64_t)(4)) >> 32) & 1);
    ebp = ebp + 4;
    _fa = (uint32_t)(ebp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    _fa = (uint32_t)(edi) & 0xFFFFFFFFu; _fb = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp edi, edx (32-bit) */
    _cf = (int)(_fa < _fb);
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_L(_fas, _fbs)) goto loc_0011F147; /* jl: less (signed <) */

loc_0011F15F: ;
    edi = esi + 0x11C;

loc_0011F165: ;
    PUSH32(esp, edi);
    PUSH32(esp, 0x0011F16Bu); RECOMP_ABI_CALL(0x00126440u, sub_00126440); /* call 0x00126440 */

loc_0011F16B: ;
    _fb = (uint32_t)(4) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esp) + (uint64_t)(4)) >> 32) & 1);
    esp = esp + 4;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(0) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, 0 (32-bit) */
    _cf = 0; /* nothing borrows from zero */
    { uint32_t _r = (_fa - _fb) & 0xFFFFFFFFu; _flags = (_r == 0); _sf = ((_r & 0x80000000u) != 0); _of = (((_fa ^ _fb) & (_fa ^ _r) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_r); _fv = 15; }
    if (CMP_EQ(_fa, _fb)) goto loc_0011F184; /* je: equal / zero */

loc_0011F172: ;
    PUSH32(esp, eax);
    eax = esi + 0x128;
    PUSH32(esp, eax);
    PUSH32(esp, 0x0011F17Fu); RECOMP_ABI_CALL(0x001263E0u, sub_001263E0); /* call 0x001263E0 */

loc_0011F17F: ;
    _fb = (uint32_t)(8) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esp) + (uint64_t)(8)) >> 32) & 1);
    esp = esp + 8;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    goto loc_0011F165;

loc_0011F184: ;
    ecx = esi + 0x14;
    PUSH32(esp, 4);
    PUSH32(esp, ecx);
    MEM32(esi + 0x134) = 0;
    MEM8(esi + 0x10) = 0;
    PUSH32(esp, 0x0011F19Du); RECOMP_ABI_CALL(0x00126970u, sub_00126970); /* call 0x00126970 */

loc_0011F19D: ;
    edx = esi + 0x18;
    PUSH32(esp, 4);
    PUSH32(esp, edx);
    PUSH32(esp, 0x0011F1A8u); RECOMP_ABI_CALL(0x00126970u, sub_00126970); /* call 0x00126970 */

loc_0011F1A8: ;
    eax = esi + 0x1C;
    PUSH32(esp, 0x68);
    PUSH32(esp, eax);
    PUSH32(esp, 0x0011F1B3u); RECOMP_ABI_CALL(0x00126970u, sub_00126970); /* call 0x00126970 */

loc_0011F1B3: ;
    PUSH32(esp, 0x68);
    _fb = (uint32_t)(0x84) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esi) + (uint64_t)(0x84)) >> 32) & 1);
    esi = esi + 0x84;
    _fa = (uint32_t)(esi) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    PUSH32(esp, esi);
    PUSH32(esp, 0x0011F1C1u); RECOMP_ABI_CALL(0x00126970u, sub_00126970); /* call 0x00126970 */

loc_0011F1C1: ;
    _fb = (uint32_t)(0x20) & 0xFFFFFFFFu; _fbs = (int32_t)(int32_t)(_fb); /* add source, before the write */
    _cf = (int)((((uint64_t)(esp) + (uint64_t)(0x20)) >> 32) & 1);
    esp = esp + 0x20;
    _fa = (uint32_t)(esp) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* add result */ _flags = (_fa == 0); _sf = (_fas < 0); { uint32_t _a = (_fa - _fb) & 0xFFFFFFFFu; _of = ((~(_a ^ _fb) & (_a ^ _fa) & 0x80000000u) != 0); _pf = RECOMP_PARITY8(_fa); _fv = 15; }
    PUSH32(esp, 0x0011F1C9u); RECOMP_ABI_CALL(0x0011FD00u, sub_0011FD00); /* call 0x0011FD00 */

loc_0011F1C9: ;
    POP32(esp, edi);
    POP32(esp, ebp);
    _cf = 0; /* xor clears CF */
    eax = 0; /* xor self */
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* xor result */ _flags = (_fa == 0); _sf = (_fas < 0); _of = 0; _pf = RECOMP_PARITY8(_fa); _fv = 15;
    POP32(esp, esi);
    esp += 4; return; /* ret */

}

void sub_0011F0D0(void)
{
    if (netplay_rerunning() && rollback_on_game_thread()) {
        static unsigned told;
        if (told++ < 5) fprintf(stderr, "[ROLLBACK] a stream stop in a re-run step: skipped\n");
        eax = 0;
        esp += 4;       /* ret */
        return;
    }
    sub_0011F0D0_body();
}

#undef eax
#undef ecx
#undef edx
#undef esp
#undef ebx
#undef esi
#undef edi

/* The music ring's refill (docs/research/music-ring-mixer.md). The menu music
 * plays from a 50 ms looping DirectSound ring (2,400 frames, [0x3A965C]); a
 * time-critical thread wakes 100 times a second, reads the write cursor and
 * fills to 20 ms past it ([0x3A9660] = 960 frames). On the console the voice
 * processor reads 32 frames at a time, so those 20 ms are all slack. Here it
 * reads a 256-frame period at once plus a resampler's look-ahead, and the
 * refill waits on the engine lock first; the slack left was 16 to 21 ms, a
 * late refill about once a second let playback lap the writer and play a
 * stretch of the previous lap -- the crackling in the music. Each refill makes
 * sure the lead is 35 ms. The fill still stops far short of a lap
 * (1,680 + 32 < 2,400), so nothing unplayed is overwritten; the cost is 15 ms
 * more latency on the music alone. RECOMP_MUSIC_LEAD_MS (20..40) overrides it;
 * 20 is the title's own value. */
void sub_001241A0_enter(void)
{
    static uint32_t lead;
    if (!lead) {
        const char *e = getenv("RECOMP_MUSIC_LEAD_MS");
        int ms = e && *e ? atoi(e) : 35;
        if (ms < 20) ms = 20;
        if (ms > 40) ms = 40;
        lead = (uint32_t)(48 * ms);
    }
    if (MEM32(0x3A965C) == 2400 && MEM32(0x3A9660) == 960)
        MEM32(0x3A9660) = lead;
}
/* Story scenes (src/hooks/scene_launcher.c): the scene loader names every scene it loads, and
 * the mode system's update plays one on request (RECOMP_SCENE, the overlay) through the game's
 * own developer cinema mode. */
void sub_00073FD0_enter(void) { scene_launcher_loader_enter(); }
void sub_0002DFF0_enter(void) { scene_launcher_mode_enter(); }
/* The developer run module, rebuilt from the host (src/hooks/dev_module.c): the manager's tick
 * queues it on request; its methods are traced. RECOMP_DEV_MODULE; off unless set. */
static void screen_swap_guard(void);    /* below: a swap with no screen loaded */
void sub_00077040_enter(void)
{
    screen_swap_guard();
    dev_module_manager_enter();
    song_trace_tick();          /* RECOMP_SONG_TRACE only: src/patches/song_trace.c */
    if (!ffny_online_locked())
        cheats_game_tick();     /* Story cheats, src/patches/cheats.c; never online */
}
void sub_00077C40_enter(void) { dev_module_trace(1); }
void sub_00077A40_enter(void) { dev_module_trace(3); }
void sub_00077B20_enter(void) { dev_module_trace(4); }

/* v0.16 direct callers reach this wrapper too; retain the generated renderer.
 * No guest registers or return/stack words are changed by the wrapper itself. */
extern void sub_000766B0_gen(void);
void sub_000766B0(void) { defjam_cinema_render(sub_000766B0_gen); }
void sub_00077DD0_enter(void) { dev_module_trace(7); }
/* Observe both sides of the calibrated fighter pad-consumption routine.
 * v0.16's manual dispatch sends direct calls through this wrapper too. */
extern void sub_001BAA00_gen(void);
extern void sub_001BAA00_8w(void);
void sub_001BAA00(void)
{
    uint32_t actor = MEM32(g_esp + 4);
    sub_001BAA00_8w();
    defjam_input_latency_actor(actor, 1);
}
extern void sub_0027E075_gen(void);
/* The main menu's EXIT (src/hooks/online_screen.cpp): there the pad's BACK (VIEW) opens the quit
 * prompt, so the title must not read it (its menu would go to the title screen, as on B). */
extern int pc_ui_menu_eats_back(void);
extern void pc_ui_menu_back_pressed(void);
/* A press the title saw (BACK set where its last read of that pad had it clear) is also handed to the
 * overlay, which samples the pads only once a frame and missed short presses in slow frames. */
static void strip_menu_back(uint32_t handle, uint32_t state)
{
    static uint32_t handles[4];
    static int held[4];
    int k, down;
    if (g_eax || !state)
        return;
    down = (MEM16(state + 4) & 0x0020u) != 0;
    for (k = 0; k < 3 && handles[k] && handles[k] != handle; k++) {}
    handles[k] = handle;
    if (pc_ui_menu_eats_back()) {
        if (down && !held[k])
            pc_ui_menu_back_pressed();
        MEM16(state + 4) &= (uint16_t)~0x0020u;     /* XINPUT_GAMEPAD_BACK in wButtons, after the packet DWORD */
    }
    held[k] = down;
}
void sub_0027E075(void)
{
    uint32_t handle = MEM32(g_esp + 4), state = MEM32(g_esp + 8);
    if (input_latency_on() || input_consumption_on()) {
        input_latency_xdk_begin(handle);
        sub_0027E075_gen();
        strip_menu_back(handle, state);
        input_consumption_xdk_end(handle, state, g_eax);
        input_late_capture(handle, state, g_eax);
    } else {
        sub_0027E075_gen();
        strip_menu_back(handle, state);
    }
}
/* Optional fresh report at the controller manager's existing update, before
 * DD930/DCE00 advance history. Lifecycle functions serialize with this read. */
/* The game's call into the front end's Flash screen (sub_00144F20: "_level0._root.X", 78 callers), cdecl.
 * The Flash player sets its main object MEM32(0x3B1DC0) and its table of allocators MEM32(0x3B1FD0) when
 * it starts (sub_00146200) and zeroes both when it is shut down (sub_00146450); its heap MEM32(0x3452A8)
 * comes before that and goes after it. A call in between read its functions from address 0 and ran wild. The end of a save does that: the results screen orders the
 * save, the game leaves the results while it runs (a hill copy's own way back to the room, or a quick
 * player), and sub_000D1620 then calls "ActiveController" and "MCOPComplete" while the menu loads. The
 * screen that wanted to hear it is gone, so the call is dropped. The save itself is over by then:
 * sub_000D1620 has cleared its queue and state (0x39FCFA, 0x39FD00) before it calls, and reads no result.
 * Eight test copies on Linux broke there on Dec 29; players' crashes with the same call: F9 fe1b81 (a
 * spectator's rematch), b344f6, e31122, 16041b (a tower's way to the next fight), bce1e2 (a new user ID). */
extern void sub_00144F20_gen(void);
void sub_00144F20(void)
{
    if (!MEM32(0x3B1DC0) || !MEM32(0x3B1FD0) || !MEM32(0x3452A8)) {
        static unsigned told;
        uint32_t name = MEM32(g_esp + 4);
        if (told < 40) {
            told++;
            fprintf(stderr, "[MENU] a call to %.60s from %08X is dropped: the menu's screen player is shut down\n",
                    name >= 0x10000u && name < 0x08000000u ? (const char *)XBOX_PTR(name) : "?", MEM32(g_esp));
        }
        g_eax = 0;
        g_esp += 4;
        return;
    }
    sub_00144F20_gen();
}
/* The memory-card driver's tick (thunk to sub_0019A170), called once a frame by MemCard.Update
 * (sub_000D0C20). It takes at most one response from the driver's worker thread, so a save list
 * reads one step per frame; src/hooks/memcard_fast.c runs it again within the frame while the
 * driver only reads. thiscall, one argument (dt), ret 4. */
extern void sub_00197370_gen(void);
void sub_00197370(void) { memcard_fast_tick(sub_00197370_gen); }
extern void sub_000D1270(void);
static void memcard_worker_sleep(void) { memcard_fast_sleep(sub_000D1270); }
extern void sub_000DC970_gen(void);
void sub_000DC970(void)
{
    uint32_t device=g_ecx, report=MEM32(g_esp+4);
    sub_000DC970_gen();
    if ((g_eax&0xFFu) && input_late_on()) input_late_refresh(device,report);
}
extern void sub_001EB980_gen(void);
void sub_001EB980(void)
{
    uint32_t raw=input_late_raw();
    if (raw) { g_eax=raw;g_esp+=4; } else sub_001EB980_gen();
}
extern void sub_000D7BF0_gen(void);
void sub_000D7BF0(void)
{
    uint32_t port=MEM32(g_esp+8);
    sub_000D7BF0_gen();
    input_late_validate(port);
}
extern void sub_001EBBE0_gen(void);
void sub_001EBBE0(void)
{
    input_late_lock();sub_001EBBE0_gen();input_late_unlock();
}
/*
 * The XInput driver's wait for one USB request (sub_0027F19A: 50 ms, cancel, then for good), entered.
 *
 * The event is a KEVENT the driver writes on its own stack (no KeInitializeEvent), and the
 * runtime's shadow for it is keyed by address and never reset: the second GET_CAPABILITIES transfer
 * of sub_0027DE9D, or the next call at the same depth, found the host event still set from the
 * last one, so the wait returned at once with the request still queued. Its completion then came a
 * few ms later through the request's +8 and wrote 3 words and a byte into whatever frame held that
 * stack slot by then (the boot report 2a67f6 of build 95 called 0x00F7FD50: the slot had become a
 * new KEVENT whose wait list pointed at itself). docs/research/stale-urb-completion.md.
 *
 * The title wrote SignalState = 0 before it submitted, so the host event follows the header here;
 * the toolkit's KeSetEvent writes SignalState = 1 first, so a completion that already came stays
 * seen. The argument is the event: [esp+4] at the entry.
 */
extern int xbox_KeEventResyncFromGuest(uint32_t guest_va);   /* kernel_bridge.c */
static void usb_test_late_cancel(uint32_t urb, uint32_t event);
void sub_0027F19A_enter(void)
{
    static unsigned resets;
    if (xbox_KeEventResyncFromGuest(MEM32(g_esp + 4)) && ++resets <= 3)
        fprintf(stderr, "[XINPUT] a USB request's wait would have returned early (stale event at 0x%08X); "
                        "it waits for the request now (#%u)\n", MEM32(g_esp + 4), resets);
    usb_test_late_cancel(g_edx, MEM32(g_esp + 4));
}
/*
 * A USB request that is cancelled just after it finished (crash sub_0028401D+0x456 / +0x474, the controller
 * driver's start-up: report 95dab3 of build 114, logs/dj/20261219-015401-offline).
 *
 * The driver gives a request 50 ms (sub_0027F19A, and timers of its own for the hub and the enumeration), then
 * cancels it: sub_0028275A(controller, request) marks the endpoint "skip" and links the request into the
 * controller's cancel list (+0x42C); the deferred routine sub_00284476 later takes it off the endpoint's queue
 * (sub_002841BD). That one looks for the request's descriptor from HeadP to TailP and, with none there, takes the
 * empty placeholder at TailP for it: its link is 0xFFFFFFFF, HeadP becomes that, and the next read is the crash.
 * On the console the request cannot finish between the timeout and the cancel but for a few instructions (one
 * CPU). Here the deferred routine has a thread of its own, and a PC that stalls during the load makes the
 * timeout and the answer come together.
 *
 * So: a request with no descriptor on its endpoint is not linked (its completion has come, or sits on the done
 * queue and comes by itself; the caller is told 0, "over"), and the deferred routine drops one that has none by
 * the time it gets to it, with the same bookkeeping as the completion (sub_00283F6F). One lock keeps the cancel
 * and the deferred routine apart, as the raised IRQL does on the console. It is recursive: a completion may
 * cancel another request.
 *
 * RECOMP_USB_CANCEL_CHECK=0 is the old behaviour; RECOMP_TEST_USB_LATE_CANCEL=<n> makes the n-th wait of
 * sub_0027F19A time out on a request that has finished.
 */
static CRITICAL_SECTION s_usb_lock;
static INIT_ONCE s_usb_once = INIT_ONCE_STATIC_INIT;
static int s_usb_check = 1;
static uint32_t s_usb_test_event;           /* set: the late cancel under test, to be signalled again */
static BOOL CALLBACK usb_lock_init(PINIT_ONCE once, PVOID arg, PVOID *ctx)
{
    const char *e = getenv("RECOMP_USB_CANCEL_CHECK");
    (void)once; (void)arg; (void)ctx;
    s_usb_check = !(e && *e == '0');
    InitializeCriticalSection(&s_usb_lock);
    return TRUE;
}
static int usb_lock(void)
{
    InitOnceExecuteOnce(&s_usb_once, usb_lock_init, NULL, NULL);
    if (s_usb_check) EnterCriticalSection(&s_usb_lock);
    return s_usb_check;
}
static void usb_unlock(void) { if (s_usb_check) LeaveCriticalSection(&s_usb_lock); }
static uint32_t usb_read32(uint32_t va)
{
    return crowd_guest_ok(va, 4) ? MEM32(va) : 0xFFFFFFFFu;
}
#define USB_POOL_BASE 0x003CD0A0u           /* physical 0 of the driver's descriptor pool */
static int usb_request_queued(uint32_t urb)
{
    return usb_cancel_request_queued(usb_read32, MEM32(USB_POOL_BASE), MEM32(urb + 0x10), urb);
}
static void usb_cancel_note(const char *where, uint32_t urb)
{
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k <= 5 || k % 100 == 0)
        fprintf(stderr, "[USB] request 0x%08X had finished when it was cancelled (%s); left alone "
                        "(status 0x%08X, flags 0x%02X, #%ld)\n", urb, where, MEM32(urb + 4), MEM8(urb + 0x22), (long)k);
}
extern void sub_0027F189(void);            /* the completion of a waited-for request: KeSetEvent(its context) */
extern void sub_0028275A_gen(void);
void sub_0028275A(void)                     /* stdcall (controller, request) -> eax */
{
    uint32_t urb = MEM32(g_esp + 8), ed;
    int on = usb_lock();
    /* +0x22: 1 being cancelled, 2 still in the driver's own list (no descriptors yet). The endpoint's +0x10 bit
     * 0x10: closing. Those are the driver's own cases. */
    if (on && !(MEM8(urb + 0x22) & 3u) && (ed = MEM32(urb + 0x10)) != 0 && crowd_guest_ok(ed, 0x28)
        && !(MEM8(ed + 0x10) & 0x10u) && !usb_request_queued(urb)) {
        usb_cancel_note("cancel", urb);
        g_eax = 0;
        g_esp += 12;
    } else {
        sub_0028275A_gen();
    }
    usb_unlock();
    if (s_usb_test_event) {                 /* the test took the signal away: give it back */
        uint32_t event = s_usb_test_event, eax = g_eax;
        s_usb_test_event = 0;
        Sleep(60);                          /* the deferred routine gets to the cancel list first */
        g_esp -= 4; MEM32(g_esp) = event;
        g_esp -= 4; MEM32(g_esp) = urb;
        g_esp -= 4; MEM32(g_esp) = 0;
        sub_0027F189();
        g_eax = eax;
    }
}
extern void sub_002841BD_gen(void);
void sub_002841BD(void)                     /* ecx = controller, edx = frame; in the deferred routine */
{
    uint32_t link = g_ecx + 0x42Cu, urb;
    int guard = 0;
    while (s_usb_check && (urb = MEM32(link)) != 0 && ++guard < 64) {
        uint32_t ed = MEM32(urb + 0x10);
        if (!crowd_guest_ok(ed, 0x28) || usb_request_queued(urb)) { link = urb + 0x24u; continue; }
        usb_cancel_note("deferred routine", urb);
        MEM32(link) = MEM32(urb + 0x24);
        MEM32(urb + 0x24) = 0;
        MEM8(ed + 0x20) = (uint8_t)(MEM8(ed + 0x20) - 1u);
        if (!MEM8(ed + 0x20)) { MEM8(ed + 0x10) &= 0xDFu; MEM8(ed + 1) &= 0xBFu; }
    }
    sub_002841BD_gen();
}
extern void sub_00284476_gen(void);
void sub_00284476(void)                     /* the controller's deferred routine */
{
    usb_lock();
    sub_00284476_gen();
    usb_unlock();
}
static void usb_test_late_cancel(uint32_t urb, uint32_t event)
{
    static int at = -1, n;
    int i;
    if (at < 0) at = getenv("RECOMP_TEST_USB_LATE_CANCEL") ? atoi(getenv("RECOMP_TEST_USB_LATE_CANCEL")) : 0;
    if (at <= 0 || ++n != at) return;
    for (i = 0; i < 2000 && !MEM32(event + 4); i++) Sleep(1);
    fprintf(stderr, "[USB] test: request 0x%08X finished after %d ms (status 0x%08X, flags 0x%02X); its wait times out "
                    "all the same\n", urb, i, MEM32(urb + 4), MEM8(urb + 0x22));
    MEM32(event + 4) = 0;
    xbox_KeEventResyncFromGuest(event);
    s_usb_test_event = event;
}
extern void sub_001EBE10_gen(void);
void sub_001EBE10(void)
{
    input_late_lock();sub_001EBE10_gen();input_late_unlock();
}
extern void sub_001EBEA0_gen(void);
void sub_001EBEA0(void)
{
    input_late_lock();sub_001EBEA0_gen();input_late_unlock();
}
/* Equivalent human input producers for the three game-mode update paths.
 * sub_001AD380 is CPU-only. Include writer VA in each cache observation. */
extern void sub_0002D9E0_gen(void);
void sub_0002D9E0(void)
{
    if (input_latency_on()) {
        input_latency_pad_cache(0x003B8F48u, 0, 0x0002D9E0u);
        sub_0002D9E0_gen();
        input_latency_pad_cache(0x003B8F48u, 1, 0x0002D9E0u);
    } else sub_0002D9E0_gen();
}
extern void sub_00079280_gen(void);
void sub_00079280(void)
{
    if (input_latency_on()) {
        input_latency_pad_cache(0x003B8F48u, 0, 0x00079280u);
        sub_00079280_gen();
        input_latency_pad_cache(0x003B8F48u, 1, 0x00079280u);
    } else sub_00079280_gen();
}
extern void sub_00079FA0_gen(void);
void sub_00079FA0(void)
{
    if (input_latency_on()) {
        input_latency_pad_cache(0x003B8F48u, 0, 0x00079FA0u);
        sub_00079FA0_gen();
        input_latency_pad_cache(0x003B8F48u, 1, 0x00079FA0u);
    } else sub_00079FA0_gen();
}
void sub_001A6A80_enter(void)
{
    eightway_hud_result(MEM32(g_esp + 8), MEM32(g_esp + 12));
    eightway_summary_result(MEM32(g_esp + 4), MEM32(g_esp + 12));
    if (defjam_test_observations_enabled())
        defjam_test_result(MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12));
}

/* â”€â”€ ICALL trace ring buffer â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€ */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* Upstream's lifter reports reached instructions it cannot translate. Keep
 * this visible in automated validation, with its optional first-hit trap. */
void recomp_unimpl(const char *text, uint32_t va)
{
    static volatile LONG printed;
    static volatile LONG known_printed;
    const char *trap = getenv("RECOMP_UNIMPL_TRAP");
    int stop = trap && *trap && *trap != '0';
    /* These instructions were already omitted in the accepted baseline
     * (TODO lines in its generated C). Keep them visible and separate from new
     * omissions; repeated IRQ/cache instructions must not exhaust that budget. */
    int known = !strcmp(text, "cli") || !strcmp(text, "sti") || !strcmp(text, "wbinvd");
    /* Exact PUSHFD/POPFD sites from the preserved baseline's lift summary and
     * generated TODOs. Other sites remain failures. Since toolkit v0.16 the
     * lifter translates both through a g_eflags image (#186), so these no
     * longer reach here; kept for code lifted by an older toolkit. */
    if (!strcmp(text, "pushfd"))
        known = va == 0x00088500u || va == 0x0009F2C0u || va == 0x00130B46u
             || va == 0x002470B8u || va == 0x002470C4u;
    else if (!strcmp(text, "popfd"))
        known = va == 0x000330A4u || va == 0x000C3FE4u || va == 0x00130B50u
             || va == 0x002470C3u;
    LONG n = InterlockedIncrement(known ? &known_printed : &printed);
    if (n <= (known ? 10 : 50) || stop) {
        fprintf(stderr, "%s untranslated instruction REACHED: `%s` at 0x%08X\n",
                known ? "[UNIMPL-KNOWN]" : "[UNIMPL]", text, va);
        fflush(stderr);
    }
    if (stop) abort();
}

/* Keep the corrected name hash, with a read-only fallback for saves created
 * before upstream fixed SHRD at count zero. A complete replacement ensures
 * direct and indirect callers both use the compatibility check. */
void sub_001F8360(void)
{
    uint32_t name = MEM32(g_esp + 4);
    uint32_t destination = MEM32(g_esp + 8);
    uint32_t capacity = MEM32(g_esp + 12);
    char folder[13];
    int legacy = defjam_save_directory_name((const uint16_t *)XBOX_PTR(name), folder);
    if (capacity >= sizeof(folder)) {
        memcpy((void *)XBOX_PTR(destination), folder, sizeof(folder));
        g_eax = (unsigned char)folder[0];
    } else {
        g_eax = 0;
    }
    if (legacy) {
        static volatile LONG printed;
        if (InterlockedIncrement(&printed) <= 8)
            fprintf(stderr, "[SAVE-COMPAT] using verified existing folder %s\n", folder);
    }
    g_esp += 16; /* stdcall: return address and three arguments */
}

/* XAPI's tree delete (cdecl: ANSI path, flags). XDeleteSaveGame (sub_001F89FD)
 * calls it with the NT path of U:\<folder>\ once the SaveMeta name matched;
 * the one other caller is sub_001FC736. A profile folder under
 * UDATA\45410049 is copied to <data>/save-backups/quarantine first
 * (src/hooks/pc_launcher_saves.cpp); the delete itself goes ahead. */
void sub_001FBCCA_enter(void) { saves_game_deletes((const char *)XBOX_PTR(MEM32(g_esp + 4))); }

/* â”€â”€ Manual overrides for this title â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
 *
 * memmove/memcpy, XDK 5849 CRT, guest 0x002016B0 (19 direct callers).
 *
 * The lifted version is wrong. MSVC's copy routine dispatches its
 * alignment and tail cases through jump tables embedded in the body
 * (`jmp dword ptr [edx*4 + 0x2017FC]` and friends). Function detection
 * ends the body at 0x00201952, but those tables' arms live at
 * 0x0020194C-0x002019D4, past that end -- so the lifter could not prove
 * they were intra-function, emitted an indirect call instead of a goto,
 * and at runtime the dispatch found no such function:
 *
 *   [ICALL] Failed to resolve VA 0x00201770 (total calls: 2485)
 *   [ICALL] Failed to resolve VA 0x00201954
 *
 * `rep movsd` still copied the aligned bulk, so most calls looked fine
 * and only the head/tail bytes were dropped. A pointer copied by one of
 * those calls came out half-written, which is where the null indirect
 * calls that followed came from.
 *
 * Reimplementing it natively is both the fix and a large speed-up; the
 * original is cdecl, returns the destination in eax, and handles
 * overlap, which is C memmove exactly. Callers must already treat
 * eax/ecx/edx as clobbered, so leaving ecx/edx alone is safe.
 */
void sub_002016B0(void)
{
    uint32_t dst = MEM32(g_esp + 4);
    uint32_t src = MEM32(g_esp + 8);
    uint32_t n   = MEM32(g_esp + 12);

    if (n)
        memmove((void *)XBOX_PTR(dst), (const void *)XBOX_PTR(src), (size_t)n);

    g_eax = dst;
    g_esp += 4;          /* cdecl: consume the return address, caller pops args */
}

/* DirectSound's idle-voice lookup, XDK DSOUND section, guest 0x0025FB7C.
 *
 * When the audio chip traps to say a hardware voice has gone idle, the
 * interrupt routine calls this with the voice's id (thiscall: ecx = the voice
 * manager, one stack argument, `ret 4`). It looks the voice's client up in the
 * manager's 256-entry table at +0x88 and, if the client still owns that voice
 * and is on a list, has sub_002626B5 take it off the hardware voice list.
 *
 * The original does not test the table entry for null: on a console a trapped
 * voice always has a client, because the trap is serviced within microseconds.
 * Here the chip model's frame thread raises the trap and the routine runs about
 * a millisecond later, and the model lets a later method overwrite the trapped
 * voice id, so the entry can be empty by then. With a null client and voice id
 * 0 every test below passes on zero-page reads and sub_002626B5 is called with
 * this == NULL: the read fault at 0xFFFFFFBE seen once in three Debug runs of
 * the four-fighter Terrordome match (docs/research/dsound-voice-list-crash.md).
 *
 * This is the original's logic with that one test added. An empty entry means
 * there is no client to take off any list, so returning is what the original
 * does for every other "nothing to do" case. The chip model's trap handling is
 * the real fault and is still to be fixed; the count below says how often the
 * guard is what saved a run. */
extern void sub_002626B5(void);
void sub_0025FB7C(void)
{
    uint32_t voice = MEM32(g_esp + 4);
    uint32_t manager = g_ecx;

    g_eax = voice;
    if (voice < 0x100u && MEM32(manager + 0x84) == 0) {
        uint32_t voices = MEM32(0x27CCB0);
        g_edx = voice << 7;
        if (!(MEM32(g_edx + voices + 4) & 0x800000u)) {
            uint32_t client = MEM32(manager + voice * 4 + 0x88);
            g_ecx = client;
            if (!client) {
                static volatile LONG empty;
                LONG n = InterlockedIncrement(&empty);
                if (n <= 8 || (n & (n - 1)) == 0) {
                    fprintf(stderr, "[DSOUND] idle trap for voice %u with no client; skipped (%ld so far)\n",
                            voice, (long)n);
                    fflush(stderr);
                }
            } else {
                g_edx = MEM8(client + 0x64);
                g_edx = MEM16(client + g_edx * 2 + 0xA);
                if (voice == g_edx) {
                    g_eax = client + 0x4C;
                    if (MEM32(g_eax) != g_eax) {
                        PUSH32(g_esp, 1);
                        PUSH32(g_esp, 0x0025FBC9u);
                        sub_002626B5();
                    }
                }
            }
        }
    }
    g_esp += 8;          /* ret 4: the return address and the argument */
}

/* DirectSound's GP DSP mailbox, XDK DSOUND section, guest 0x0025F530.
 *
 * DirectSound talks to the APU's DSP through a command block in shared
 * memory, [[[this+8]+0x10]]+0x800: it spins until the status word at +0x10
 * is 0 (the DSP took the last command), writes the next one and sets the
 * status to 2. Nothing here runs a DSP, so the first command posted stays
 * at 2 and the second spins for ever. Def Jam posts on tearing a fight's
 * audio down: "No" to a rematch called Game.Quit() and the main thread hung
 * in this loop with the status word (0x831F8810 in that run) at 2
 * (PROGRESS Â§6 2026-09-28).
 *
 * The same writes, minus the wait, with the command marked taken: with no
 * DSP there is nothing it would have done. thiscall, two stack arguments:
 * a length or offset (used when the second is non-zero) and a count; with
 * the second 0 the pending pair in [this+0x18]/[this+0x1C] is posted,
 * unless there is none (0x8000 / 0).
 *
 * sub_0025F394 posts command 3 to the same block and waits the same way; it
 * has not been seen to run, so it is left alone. */
/* ---- Fight judder: the frame clock's phase (issue #140) ------------------
 *
 * The game does not step once per drawn frame. Its frame clock (the timer
 * chain below, 60 Hz on the host's counter) queues one record per tick, and
 * the main loop's step gate (sub_000D75E0) runs one simulation step per queued
 * record before each frame it draws, 0 to 4 of them. The frames themselves
 * follow the guest vblank, which in the paced mode follows the display. Two
 * clocks of almost the same rate: their phase drifts slowly, and while a tick
 * falls within a millisecond of the gate's first check, host jitter puts it
 * before one check and after the next. A frame then runs no step and the next
 * two, at an even present rate: the fight's motion judders, for as long as a
 * minute until the phase drifts on (the owner's Club 357 fight: 43% of frames,
 * 73% at worst; some scripted fights 0%, others 40%; v0.12.1 alike).
 *
 * So each tick is steered, by at most 1% of a period, towards the middle
 * between two first checks of the gate. The title's own schedule is absolute
 * (each deadline is the last one plus a period, its lateness measured against
 * the delay it stored at +0x1A90), so the same shift goes into that stored
 * delay and the title keeps it instead of correcting it away. Only while the
 * loop runs at the clock's rate (its period within 2%), so a slow host still
 * catches up as before. [display] frame_clock_lock = false, RECOMP_FRAME_CLOCK_LOCK=0 (or
 * RECOMP_TEST_FRAME_CLOCK_LOCK=0) turns the steering off (FFNY Online: a switch since the upstream
 * v1.1.1 merge, so an online problem can be tested without it; it moves only when the host
 * presents, not what a simulation step computes); RECOMP_FRAME_CLOCK_TRACE=1 (or RECOMP_TEST_...) logs the
 * steps per frame every 10 s either way. */
#define FRAME_CLOCK_OBJ    0x003A0178u   /* the clock: period +0x1A80, last arm +0x1A88, stored delay +0x1A90 */
#define FRAME_CLOCK_CB     0x000D7EA0u   /* its callback */
static volatile LONG64 s_fc_check;       /* TSC of the gate's latest first check */
static volatile LONG64 s_fc_frame;       /* smoothed time between two first checks, TSC ticks */
static unsigned s_fc_calls;              /* gate calls since the latest first check */
static unsigned s_fc_hist[4], s_fc_pairs, s_fc_frames, s_fc_prev_steps = 1;
static LONG64 s_fc_shift;                /* steering applied since the last report, TSC ticks */
static int fc_env(const char *name, const char *test_name)
{
    const char *e = getenv(name);
    if (!e || !*e) e = getenv(test_name);
    return !e || !*e ? -1 : *e != '0';
}
static int fc_lock_on(void)
{
    static int on = -1;
    if (on < 0) {
        int env = fc_env("RECOMP_FRAME_CLOCK_LOCK", "RECOMP_TEST_FRAME_CLOCK_LOCK");
        on = env >= 0 ? env : recomp_settings_get("display", "frame_clock_lock", 1) != 0;
        fprintf(stderr, "[FRAME-CLOCK] steering %s (issue #140; [display] frame_clock_lock)\n", on ? "on" : "off");
    }
    return on;
}
static int fc_trace_on(void)
{
    static int on = -1;
    if (on < 0) on = fc_env("RECOMP_FRAME_CLOCK_TRACE", "RECOMP_TEST_FRAME_CLOCK_TRACE") == 1;
    return on;
}
extern uint64_t xbox_ReadTimeStampCounter(void);
/* The step gate, thiscall on the frame queue: +0x1A5C counts this frame's
 * steps and is 0 on the frame's first check (the gate zeroes it when it says
 * stop), so a 0 there is the moment this frame starts taking steps. */
static void step_gate_check(void)
{
    LONG64 now, prev, d, f;
    unsigned steps;
    s_fc_calls++;
    if (MEM32(g_ecx + 0x1A5C) != 0) {
        frame_start_stepped();
        return;
    }
    frame_start_gate();         /* held here for the previous picture: hooks/frame_start.c */
    if (input_latency_on()) input_latency_gate();
    now = (LONG64)xbox_ReadTimeStampCounter();
    prev = s_fc_check;
    if (prev && now > prev) {
        d = now - prev;
        f = s_fc_frame;
        if (d < 12222222 * 4)                        /* a frame, not a pause */
            s_fc_frame = f ? f + (d - f) / 16 : d;
    }
    s_fc_check = now;
    /* The frame that just ended made s_fc_calls - 1 calls (this one is the new
     * frame's), the last of which said stop: one step fewer than its calls. */
    steps = s_fc_calls >= 2 ? s_fc_calls - 2 : 0;
    s_fc_calls = 1;
    if (!fc_trace_on() || !prev)
        return;
    s_fc_hist[steps < 3 ? steps : 3]++;
    if ((steps == 0 && s_fc_prev_steps == 2) || (steps == 2 && s_fc_prev_steps == 0))
        s_fc_pairs++;
    s_fc_prev_steps = steps;
    if (++s_fc_frames >= 600) {
        fprintf(stderr, "[FRAMECLOCK] %u frames: steps 0:%u 1:%u 2:%u 3+:%u, 0/2 alternations %u;"
                        " frame %.3f ms, lock %s, steering %+.3f ms\n",
                s_fc_frames, s_fc_hist[0], s_fc_hist[1], s_fc_hist[2], s_fc_hist[3], s_fc_pairs,
                (double)s_fc_frame / 733333.333, fc_lock_on() ? "on" : "off",
                (double)s_fc_shift / 733333.333);
        memset(s_fc_hist, 0, sizeof s_fc_hist);
        s_fc_pairs = s_fc_frames = 0;
        s_fc_shift = 0;
    }
}
/* Build 121: in a fight a frame runs the steps that were queued (+0x17CC) at its first check and no more. The gate asks
 * again behind every step, and where a step ends about when the next tick comes, on slower PCs and more often with
 * rollback, that tick's step was run in the same frame one time and in the next one the other: the picture stood still and
 * jumped in turns (95% of the gaps between two steps under 25 to 31 ms in players' fights, 18 on a fast PC). Left for the
 * next frame it is run a few ms later, when that frame's picture can show it; the controllers are read by the step, not
 * by the tick. A real backlog is queued at the first check and is caught up on as before.
 *
 * Not while the other player's entry for that step is still on its way, online: the PC that runs ahead waits for it
 * inside the step, ticks pile up meanwhile, and every next frame would run two steps and wait for both (42 pictures a
 * second, half the steps waiting). Being ahead, it owes no step: it lets a tick go by, as with rollback (below). */
extern void sub_000D75E0_gen(void);
extern int netplay_step_would_wait(void);           /* src/hooks/netplay.c */
void defjam_frame_clock_give_back(void);
/* Between the gate's stop and the next frame's first check no game code runs: what changes the fighters then is no part
 * of the game (src/hooks/integrity.c). */
extern void integrity_frame_done(void);
extern void integrity_frame_begin(void);
void sub_000D75E0(void)
{
    static uint32_t due, taken;
    uint32_t queue = g_ecx;
    int first = MEM32(queue + 0x1A5C) == 0;
    step_gate_check();
    if (first) {
        integrity_frame_begin();
        due = MEM32(queue + 0x17CC);
        taken = 0;
    } else if (frame_start_one_batch() && (taken >= due || netplay_step_would_wait())) {
        if (taken < due) defjam_frame_clock_give_back();
        MEM32(queue + 0x1A5C) = 0;                  /* as the gate leaves it when it says stop */
        g_eax &= 0xFFFFFF00u;
        g_esp += 4;
        integrity_frame_done();
        return;
    }
    sub_000D75E0_gen();
    if (g_eax & 0xFFu) taken++;
    else integrity_frame_done();
}

/* The shift for a frame-clock tick due at `target`, or 0. Also writes it into
 * the title's stored delay so its next lateness correction keeps it. */
static LONG64 fc_steer(uint64_t target, uint64_t now)
{
    uint32_t clock = MEM32(FRAME_CLOCK_OBJ);
    LONG64 check = s_fc_check, frame = s_fc_frame, period, phase, err, shift, most;
    uint64_t stored;
    if (!clock || !check || frame <= 0)
        return 0;
    period = (LONG64)(((uint64_t)MEM32(clock + 0x1A84) << 32) | MEM32(clock + 0x1A80));
    if (period <= 0 || frame < period - period / 50 || frame > period + period / 50)
        return 0;                                    /* not running at the clock's rate */
    if ((LONG64)now - check > 3 * frame)
        return 0;                                    /* the loop is not taking steps now */
    phase = ((LONG64)target - check) % frame;
    if (phase < 0) phase += frame;
    err = phase - frame / 2;                         /* -frame/2 .. +frame/2: 0 is mid-frame */
    shift = -err / 8;
    /* Build 121: nearer to a first check than to the middle, up to 6% (1 ms a tick). The frame's start moves by 5 ms at
     * once when a PC runs short of time (frame_start.c), and at 1% the tick sat beside the check for half a second. */
    most = err > frame / 4 || err < -frame / 4 ? period / 16 : period / 100;
    if (shift > most) shift = most;
    if (shift < -most) shift = -most;
    if (!shift)
        return 0;
    stored = ((uint64_t)MEM32(clock + 0x1A94) << 32) | MEM32(clock + 0x1A90);
    stored += (uint64_t)shift;
    MEM32(clock + 0x1A90) = (uint32_t)stored;
    MEM32(clock + 0x1A94) = (uint32_t)(stored >> 32);
    s_fc_shift += shift;
    return shift;
}

/* Build 117, online rollback (netplay.c, sync_step): the PC that is ahead of the other one lets one tick of the
 * frame clock go by: the next tick comes a whole period later, kept in the title's stored delay like the steering
 * above, so the phase to the frames stays and no tick is made up for. One frame then runs no step and shows the
 * picture before once more; the steps themselves are the same. At most one tick at a time. */
static volatile LONG s_fc_give_back;
void defjam_frame_clock_give_back(void) { InterlockedExchange(&s_fc_give_back, 1); }

/* Tests: RECOMP_TEST_FRAME_CLOCK_PPM=<n> makes the clock's period n millionths longer (1000: a 59.94 Hz clock), as
 * two PCs whose displays do not run alike; use it with the steering off, which ties the clock to the display. */
static int fc_test_ppm(void)
{
    static int ppm, read;
    if (!read) {
        const char *e = getenv("RECOMP_TEST_FRAME_CLOCK_PPM");
        ppm = e ? atoi(e) : 0;
        read = 1;
    }
    return ppm;
}

static LONG64 fc_hold(void)
{
    uint32_t clock = MEM32(FRAME_CLOCK_OBJ);
    LONG64 period, shift = 0;
    uint64_t stored;
    if (!clock) return 0;
    period = (LONG64)(((uint64_t)MEM32(clock + 0x1A84) << 32) | MEM32(clock + 0x1A80));
    if (period <= 0) return 0;
    if (InterlockedExchange(&s_fc_give_back, 0)) shift = period;
    shift += period * fc_test_ppm() / 1000000;
    if (!shift) return 0;
    stored = (((uint64_t)MEM32(clock + 0x1A94) << 32) | MEM32(clock + 0x1A90)) + (uint64_t)shift;
    MEM32(clock + 0x1A90) = (uint32_t)stored;
    MEM32(clock + 0x1A94) = (uint32_t)(stored >> 32);
    return shift;
}

/* Direct3D's timer callback (0x00216410, D3DDevice_SetTimerCallback's body:
 * time in TSC ticks, callback, context), with one change: a time already
 * past is armed at once instead of refused.
 *
 * Def Jam's frame clock is a chain of these: the callback (0x000D7EA0, run in
 * Direct3D's PTIMER DPC) asks for the next frame at now + period - lateness
 * (0x000D7DE0). Delivered more than a frame late, that time has passed, the
 * original returns 0x8876082A without arming anything, nothing retries, and
 * the title's tick never runs again -- the screen keeps drawing while its
 * timeline stands still. On the console the DPC is never that late; here a
 * host stall during start-up's loading made it so in about one start in four
 * (the legal screen), once the PTIMER count stopped running away (0074).
 * Armed at once, the callback runs, the title's own lateness correction
 * catches up, and the chain continues. Otherwise identical: raise to
 * DISPATCH_LEVEL, hand the delay to 0x00224082 on the device's timer object,
 * lower, return S_OK. */
extern void sub_00224082(void);
extern uint64_t xbox_ReadTimeStampCounter(void);
extern unsigned char __stdcall xbox_KeRaiseIrqlToDpcLevel(void);
extern void __fastcall xbox_KfLowerIrql(unsigned char NewIrql);

void sub_00216410(void)
{
    uint32_t t_lo = MEM32(g_esp + 4), t_hi = MEM32(g_esp + 8);
    uint32_t cb = MEM32(g_esp + 12), ctx = MEM32(g_esp + 16);
    uint64_t delta = 0;
    unsigned char old = xbox_KeRaiseIrqlToDpcLevel();

    if (cb) {
        uint64_t target = ((uint64_t)t_hi << 32) | t_lo;
        uint64_t now = xbox_ReadTimeStampCounter();
        if (cb == FRAME_CLOCK_CB && fc_lock_on())
            target += (uint64_t)fc_steer(target, now);   /* issue #140, above */
        if (cb == FRAME_CLOCK_CB)
            target += (uint64_t)fc_hold();               /* online, above */
        if (target <= now + 0x28) {
            static unsigned late;
            if (late++ < 8 || (late & (late - 1)) == 0)
                fprintf(stderr, "[TIMER] callback 0x%08X asked for a time %llu us past;"
                                " armed at once (#%u)\n", cb,
                        (unsigned long long)((now - target) / 733), late);
            target = now + 0x28;
        }
        delta = target - now;
    }
    PUSH32(g_esp, ctx);
    PUSH32(g_esp, cb);
    PUSH32(g_esp, (uint32_t)(delta >> 32));
    PUSH32(g_esp, (uint32_t)delta);
    g_ecx = MEM32(0x00234768u) + 0x1C28u;
    PUSH32(g_esp, 0x00216478u);
    sub_00224082();                 /* thiscall, pops its return and 0x10 */
    xbox_KfLowerIrql(old);
    g_eax = 0;
    g_esp += 4 + 0x10;              /* ret 0x10 */
}

void sub_0025F530(void)
{
    uint32_t self = g_ecx;
    uint32_t a1 = MEM32(g_esp + 4), a2 = MEM32(g_esp + 8);
    uint32_t len, count, box;

    if (a2 == 0) {
        len = MEM32(self + 0x18);
        count = MEM32(self + 0x1C);
        if (len == 0x8000 || count == 0)
            goto done;
    } else {
        len = a1;
        count = a2;
    }
    box = MEM32(MEM32(MEM32(self + 8) + 0x10)) + 0x800;
    MEM32(box) = (len >> 2) - MEM32(box + 4) - 0x206;
    MEM32(box + 8) = len;
    MEM32(box + 0xC) = count >> 2;
    MEM32(box + 0x10) = 0;          /* 2 on hardware: posted, until the DSP takes it */
    MEM32(self + 0x1C) = 0;
    MEM32(self + 0x18) = 0x8000;
    g_eax = box;
    g_edx = count >> 2;
done:
    g_esp += 12;         /* thiscall, ret 8 */
}

/* â”€â”€ Manual function overrides â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€ */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       fprintf(stderr, "[TRACE] sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       fprintf(stderr, "[TRACE] sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */


/* ---- A wrapper that does not wrap -------------------------------------
 *
 * Two attempts lived here: `_gen` wrappers on 0x00197650 and 0x0019B0C0, to
 * find out whether the front-end constructor ran and what its allocation
 * returned. Neither ever printed anything, and the reason is worth keeping.
 *
 * Declaring `extern void sub_X_gen(void);` does emit the real body under that
 * name -- and with toolkit v0.13 it also rewrote every direct call site to call
 * `sub_X_gen` instead, so a direct caller went straight to the original body
 * and the wrapper was never on the path. Since v0.16 (upstream #175) a direct
 * call to a wrapped function goes through the manual lookup and does reach the
 * wrapper; these two were not retried. The sleep trace below is reached
 * through a function pointer either way.
 *
 * To trace a function with direct callers, either replace it outright (define
 * it here without the `_gen` declaration and implement the behaviour), or put
 * a hardware watchpoint on something it writes -- src/hooks/watchpoint.c, and
 * scripts/guest-stack.py to read the call chain once it fires.
 */

/* ---- Who is sleeping? ------------------------------------------------
 *
 * The title reaches its loading screen and stays there, and the indirect-call
 * ring (scripts/icall-window.py) says the busiest thing it dispatches is
 * guest 0x000D1270, a two-instruction shim onto XAPI's Sleep. So game code is
 * running and it is waiting for something in a poll-and-sleep loop.
 *
 * Which code is the question this answers. The shim is reached through a
 * function pointer, so recomp_lookup_manual() can intercept it without the
 * lifter being involved at all: on entry the guest stack top is the caller's
 * return address, which names the call site exactly. Then the real body runs,
 * so behaviour is unchanged.
 *
 * Set RECOMP_TRACE_SLEEP to turn it on. Off by default: the interception costs
 * nothing, but the histogram is only meaningful while this question is open.
 */
extern void sub_000D1270(void);

static void trace_sleep_caller(void)
{
    enum { SLOTS = 24 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    uint32_t ret = MEM32(g_esp);
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == ret)
            break;
    if (i == count) {
        if (count < SLOTS) {
            seen[count] = ret;
            hits[count] = 0;
            count++;
        } else {
            sub_000D1270();
            return;
        }
    }
    hits[i]++;
    /* Report at 1, 10, 100, ... so a rare caller shows up once and a loop
     * shows up as a progression, without a line per sleep. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n == 1)
            fprintf(stderr, "[SLEEP] called from 0x%08X -- %llu time(s)\n",
                    ret, (unsigned long long)hits[i]);
        fflush(stderr);
    }
    sub_000D1270();
}

/* ---- The front end's calls into the game --------------------------------
 *
 * Each screen's ActionScript reaches the game through FuncCall, which hands a
 * string such as "Controller.ControllerBind(0)" or
 * "Control.GetScreenInfo(intMain/mainMenu.swf)" to GetURL, and the game's
 * handler, guest 0x00068BA0, dispatches it by module and method
 * (sub_000457D0). That handler is reached through a function pointer only, so
 * it can be wrapped here. Each call is printed as [FUNCCALL] -- the front
 * end's own account of what it is doing, a few a second at most -- and
 * offered to the script anchors, so a pad script can wait for a screen:
 * "@getscreeninfo(intmain/mainmenu" (matched without case).
 */
extern void defjam_skip_intro_enter(void);
void sub_0006BC90_enter(void) { defjam_skip_intro_enter(); }

/* A cutscene's subtitle set-up: show them in every Story cutscene when asked
 * (src/patches/subtitles.c). ecx is the subtitle state; read it before the body. */
extern void sub_000DA8A0_gen(void);
extern void defjam_subtitles_after_nis_setup(uint32_t state);
void sub_000DA8A0(void)
{
    uint32_t state = g_ecx;
    sub_000DA8A0_gen();
    defjam_subtitles_after_nis_setup(state);
}

/* The string-table load: the boot call (returning to 0x00012134) always asks for
 * language 1, US English; [language] game can make it 3, French
 * (src/patches/game_language.c). The argument is on the stack above the return address. */
extern void sub_00044FC0_gen(void);
extern uint32_t defjam_game_language_at_boot(uint32_t asked);
void sub_00044FC0(void)
{
    if (MEM32(g_esp) == 0x00012134u)
        MEM32(g_esp + 4) = defjam_game_language_at_boot(MEM32(g_esp + 4));
    sub_00044FC0_gen();
}

/* A string view's number (thiscall, ecx = the view {ptr, len}, one argument, ret 4): the text
 * element updater sub_000A3E80 parses the view a text-key lookup (sub_0006EC50) gave back, and a
 * failed lookup leaves the view {0, 0}; the C runtime's parser (sub_001E7090 -> sub_001E6EC0) then
 * read 8 bytes below address 0. Two players' reports, the first fight after Story's rewards save and
 * Game.Quit (F9 64c4c2, build 44) and a lockstep match (875ad7, build 28). An empty view is the
 * number 0, as the zeroed out-parameter already says when nothing parses. */
/* The post-fight reward pass (sub_00064ED0, from the fight screen's loader worker sub_00079190 ->
 * sub_0001E1B0 -> sub_00065FD0): it walks each slot's profile (sub_00014C20) and crashed on a created
 * fighter's (sub_000BE3D0). The pads were unlinked from the created records when a step saw phase 3,
 * but Enoc's lockstep rematch (F9 59f513, build 45) ended without such a step and crashed here. The
 * pads are now unlinked on entry, whatever the phase did (created_fighter.c). */
/* The same pass holds the retail bug that keeps the first Toughness milestone out of reach: it
 * stores 0 or 1 into the profile's count of wins with more than two fighters (+0x74, at 0x00064F78)
 * where it adds to every other counter. [gameplay] toughness_fix makes it an add
 * (src/patches/toughness_fix.c). */
extern void sub_00064ED0_gen(void);
extern void sub_00064ED0_8w(void);
void created_fighter_before_rewards(void);
void toughness_fix_before_rewards(int slot);
void toughness_fix_after_rewards(void);
void sub_00064ED0(void)
{
    created_fighter_before_rewards();
    toughness_fix_before_rewards((int)MEM32(g_esp + 4));    /* thiscall, one argument: the slot */
    sub_00064ED0_8w();
    toughness_fix_after_rewards();
}

/* A summary thumb control's update (thiscall, one argument, ret 4), from Battle.SetThumbCtrlID(n)
 * (sub_0004C060: ecx = the summary's per-slot control at +0xC1C). A created fighter's slot has no
 * control once its pad is unlinked from the record before the summary (Battle.StartUserIDThumbCtrl
 * makes one per linked user ID), but the summary still asks for it: ecx 0, a read at 0xFFFFFFxx (F9
 * 03ccd0, ce20af, fee4d0, 2026-11-02, and every two-copy created-vs-created run with 110 ms,
 * logs/dj/20261102-230552-online, both copies). No control, nothing to set. */
extern void sub_0005F440_gen(void);
void sub_0005F440(void)
{
    if (!g_ecx) {
        static int told;
        if (told++ < 4) fprintf(stderr, "[CREATED] the summary set a thumb control a slot does not have (no user ID linked)\n");
        g_esp += 8;                     /* ret 4 */
        return;
    }
    sub_0005F440_gen();
}

extern void sub_000BD440_gen(void);
void sub_000BD440(void)
{
    if (!g_ecx || !MEM32(g_ecx)) {
        static int told;
        if (told++ < 4) fprintf(stderr, "[TEXT] a number read from an empty text (view %08X): 0\n", g_ecx);
        g_eax = 0;
        g_esp += 8;                     /* ret 4 */
        return;
    }
    sub_000BD440_gen();
}

/* Its sibling (thiscall, ecx = the same view, one argument, ret 4): where the number ends in the
 * view's text, or 0 when nothing parses. The text element updater sub_000A22A0 calls sub_000BD440
 * and then this one on the same view, twice, and hands the result to sub_00021870, which treats 0
 * as "no text". With the guard above only, an empty view got past sub_000BD440 and crashed here in
 * the same parser (sub_001E7090 -> sub_001E6EC0 reading 0xFFFFFFF8): F9 9aafd3 (build 47), the first
 * update of a lockstep match, right after "[TEXT] a number read from an empty text". */
extern void sub_000BD400_gen(void);
void sub_000BD400(void)
{
    if (!g_ecx || !MEM32(g_ecx)) {
        static int told;
        if (told++ < 4) fprintf(stderr, "[TEXT] the end of a number in an empty text (view %08X): none\n", g_ecx);
        g_eax = 0;
        g_esp += 8;                     /* ret 4 */
        return;
    }
    sub_000BD400_gen();
}

extern void sub_00068BA0(void);
extern void xbox_NoteAnchorEvent(const char *text);
extern void defjam_unlock_all_on_funccall(const char *text);
extern void eightway_on_funccall(const char *text);

static void funccall_hook(void)
{
    static long printed;
    char text[192];
    uint32_t p = MEM32(g_esp + 4);
    int i;

    for (i = 0; p && i < (int)sizeof text - 1; i++) {
        char c = (char)MEM8(p + (uint32_t)i);
        if (!c)
            break;
        text[i] = c;
    }
    text[i] = 0;
    /* A ControllerSetup with a community fighter beyond the places (ID 1000 and up) reaches the game with the
     * slot's bank; the original command string stays as it was (src/hooks/fighter_bank_hooks.c). */
    fighter_banks_funccall_before(text, sizeof text);
    /* Online.Tick() comes every frame from the patched main menu (scripts/apt-patch.py). */
    /* the menu-list calls repeat a dozen times a screen; 4000 in all ran out early in a long online
     * session, and the end of a session is where a report needs them */
    if (strcmp(text, "Online.Tick()") && strcmp(text, "Game.GetNextMatchType()") && printed++ < 20000)
        fprintf(stderr, "[FUNCCALL] %s\n", text);
    /* The play-test recorder keeps every one, with its time (the log stops at 4000). */
    recorder_event_text("fe", "text", text);
    if (!netplay_hill_watch_quiet())       /* a fight only watched (build 70): not an anchor of this copy's presses */
        xbox_NoteAnchorEvent(text);
    if (automatch_hold_funccall(text)) {    /* online: a rematch the others have not chosen yet */
        g_eax = 0;
        g_esp += 4;                         /* cdecl: only the return address is popped */
        return;
    }
    defjam_unlock_all_on_funccall(text);   /* RECOMP_UNLOCK_ALL, src/patches/dev_unlock.c */
    options_audio_before_funccall(text);   /* the saved volumes, once loaded (options_audio.c) */
    if (!ffny_online_locked())
        cheats_on_funccall(text);          /* Story tracking and Story cheats, src/patches/cheats.c; never online */
    sub_00068BA0();
    fighter_banks_funccall_after(text);    /* the loading/versus/result screens name a bound bank's fighter */
    eightway_on_funccall(text);            /* Story after an 8-way fight (src/hooks/eightway_own.c) */
    new_fighters_after_funccall(text);     /* new fighters in cells of their own */
    options_audio_after_funccall(text);
    /* RECOMP_FE_INJECT: commands of a test's own, after a chosen call (src/hooks/fe_inject.c). */
    fe_inject_after_call(text);
    dev_module_after_call(text);
    automatch_on_funccall(text);    /* a requested match starts here (src/hooks/automatch.c) */
}

/* The fight's "first time help" cards (BLAZIN', weapon, KO): the message-bus handler
 * sub_000D6670(msg, data) takes the request that later pauses the fight and shows a card
 * (docs/research/fight-tips.md). Whether a card comes depends on the player's save, so in an
 * online match one PC would pause and the other not, and the lockstep would stop: while
 * netplay is active the request is dropped (cdecl: only the return address is popped). */
extern void sub_000D6670(void);

static void first_time_help_hook(void)
{
    if (netplay_active()) {
        static int told;
        if (!told++) { fprintf(stderr, "[NETPLAY] a first-time help card was skipped (online match)\n"); fflush(stderr); }
        g_esp += 4;
        return;
    }
    sub_000D6670();
}

/* One front-end command, as the Flash side would send it, on the game thread (the FuncCall
 * hook above is the only caller, through automatch). cdecl: the argument and a dummy return
 * address are pushed below the current stack, the string above the callee's frame. Returns the
 * guest address of the result string, or 0. */
unsigned int defjam_fe_call(const char *command)
{
    char bound[192];
    uint32_t sp0 = g_esp, n, s, i;
    if (fighter_banks_before_call(command, bound, sizeof bound)) {
        fprintf(stderr, "[BANKS] host call %s runs as %s\n", command, bound);
        command = bound;
    }
    n = (uint32_t)strlen(command) + 1;
    s = (sp0 - 0x40u - n) & ~3u;
    for (i = 0; i < n; i++)
        MEM8(s + i) = (uint8_t)command[i];
    g_esp = s;
    PUSH32(g_esp, s);
    PUSH32(g_esp, 0x00000000u);
    sub_00068BA0();
    g_esp = sp0;
    return g_eax;
}

/* ---- Trace chosen functions, by guest address --------------------------
 *
 * The generalisation of the sleep trace below. Set

 *     RECOMP_TRACE_ICALL=0x000D7060,0x0019AB60
 *
 * and every call to one of those addresses is reported -- the first one, then
 * at ten, a hundred, a thousand, so a function called once and a function
 * called in a loop read differently without a line per call. The caller is
 * reported too: on entry the guest stack top is the return address.
 *
 * This only sees calls that arrive indirectly, through a vtable or a function
 * pointer, because that is all recomp_lookup_manual() is asked about. That
 * covers more than it sounds like: a title's per-frame work and all of its
 * state machines go through vtables, and a direct call compiles to an ordinary
 * C call that nothing can intercept without re-lifting.
 *
 * Answering "does this ever run at all" is what it is for. That question came
 * up for the intro sequence at 0x000D7060, which plays movies/eagames,
 * movies/thx and movies/intro from a six-state switch -- and none of those
 * files is ever opened.
 */

#define TRACE_SLOTS 8

static uint32_t s_trace_va[TRACE_SLOTS];
static uint64_t s_trace_hits[TRACE_SLOTS];
static int      s_trace_count = -1;

static void trace_parse(void)
{
    const char *list = getenv("RECOMP_TRACE_ICALL");
    s_trace_count = 0;
    if (!list || !*list)
        return;
    while (*list && s_trace_count < TRACE_SLOTS) {
        char *end;
        unsigned long v = strtoul(list, &end, 0);
        if (end == list)
            break;
        s_trace_va[s_trace_count++] = (uint32_t)v;
        list = (*end == ',' || *end == ' ') ? end + 1 : end;
    }
    fprintf(stderr, "[TRACE] watching %d indirect target(s)\n", s_trace_count);
    fflush(stderr);
}

static void trace_report(int slot)
{
    uint64_t n = ++s_trace_hits[slot];
    uint64_t m = n;

    while (m >= 10 && m % 10 == 0)
        m /= 10;
    if (m != 1)
        return;
    fprintf(stderr, "[TRACE] 0x%08X called from 0x%08X -- %llu time(s)\n",
            s_trace_va[slot], MEM32(g_esp), (unsigned long long)n);
    fflush(stderr);
}

/* One trampoline per slot, because a C function pointer carries no state and
 * the dispatcher hands the target nothing to identify itself with. Eight is
 * more than any one question has needed. */
extern recomp_func_t recomp_lookup(uint32_t xbox_va);

/* recomp_lookup() is the generated table and does not consult this file, so
 * calling it here dispatches the real body rather than recursing. */
static void trace_forward(int slot)
{
    recomp_func_t fn = recomp_lookup(s_trace_va[slot]);
    if (fn)
        fn();
}

static void trace_slot_0(void) { trace_report(0); trace_forward(0); }
static void trace_slot_1(void) { trace_report(1); trace_forward(1); }
static void trace_slot_2(void) { trace_report(2); trace_forward(2); }
static void trace_slot_3(void) { trace_report(3); trace_forward(3); }
static void trace_slot_4(void) { trace_report(4); trace_forward(4); }
static void trace_slot_5(void) { trace_report(5); trace_forward(5); }
static void trace_slot_6(void) { trace_report(6); trace_forward(6); }
static void trace_slot_7(void) { trace_report(7); trace_forward(7); }

static const recomp_func_t s_trace_slots[TRACE_SLOTS] = {
    trace_slot_0, trace_slot_1, trace_slot_2, trace_slot_3,
    trace_slot_4, trace_slot_5, trace_slot_6, trace_slot_7,
};

/* RECOMP_TRACE_VOICE=1: EA's software voice render (0x0012C310, reached
 * through the voice object's vtable) -- its history flag, pitch and saved
 * history on entry, what it returned and the first samples it wrote. Written
 * to find why every 512-sample block of the six-channel mix began with four
 * zero samples. */
extern recomp_func_t recomp_lookup(uint32_t xbox_va);
static void trace_voice_render(void)
{
    static unsigned shown;
    static uint64_t first;
    uint32_t st = MEM32(g_esp + 4), n = MEM32(g_esp + 8);
    uint32_t dec = MEM32(g_esp + 12), out = MEM32(g_esp + 16);
    uint16_t flag = MEM16(st + 0x28), pad = MEM16(st + 0x2A);
    uint32_t pitch = MEM32(st + 0x1C);
    float h[4];
    uint64_t now = GetTickCount64();
    int show;
    recomp_func_t fn = recomp_lookup(0x0012C310u);
    memcpy(h, (const void *)XBOX_PTR(st + 0x2C), sizeof h);
    if (!first)
        first = now;
    show = now - first > 30000 && shown < 60;
    if (fn)
        fn();
    if (show) {
        float o[6];
        memcpy(o, (const void *)XBOX_PTR(out), sizeof o);
        shown++;
        fprintf(stderr, "[VOICE] st %08X n %u pitch %08X flag %u pad %u hist %g %g %g %g"
                        " -> %u; out %g %g %g %g %g %g (dec %08X out %08X) resampler %08X pos %08X\n",
                st, n, pitch, flag, pad, h[0], h[1], h[2], h[3], g_eax,
                o[0], o[1], o[2], o[3], o[4], o[5], dec, out, MEM32(st + 0x24), MEM32(st + 0x20));
    }
}

/* The mixer's "packet retired" callback (type 1 in the deferred queue 0x3A9680, run by sub_00126300):
 * chunk = [param - 4], channel = [chunk] & 0xFF, then sub_001E8340 on 0x3A92A0[channel]. A chunk released
 * already ([chunk] = 0xFFFFFFFE) gave channel 0xFE, whose table slot is the queue itself, and the stream layer
 * read audio samples as an object: the mixer's crash in sub_001E8340 at track changes in rollback tests
 * (docs/research/stream-table-crash.md). Such an event, or one for a channel that is not there, is dropped,
 * as sub_001E8340 itself drops a released chunk. cdecl. */
extern void sub_0011EC80(void);
static void stream_retire_guard(void)
{
    uint32_t p = MEM32(g_esp + 4u), chunk = 0, head = 0, id = 0;
    int ok = p >= 0x80000004u && p < GUEST_WINDOW_HI;
    /* the payload, its chunk and the chunk's channel must all be real: a junk chunk pointer at [p - 4]
     * crashed inside this callback too (five-match run, 2026-10-25) */
    if (ok) chunk = MEM32(p - 4u);
    ok = ok && chunk >= GUEST_WINDOW_LO && chunk < GUEST_WINDOW_HI;
    if (ok) head = MEM32(chunk), id = head & 0xFFu;
    ok = ok && head != 0xFFFFFFFEu && id < MEM8(0x003A9386u) && MEM32(0x003A92A0u + id * 4u);
    if (!ok) {
        static unsigned told;
        if (told++ < 20)
            fprintf(stderr, "[AUDIO] a retired stream packet %08X names chunk %08X = %08X: dropped (rollback re-run %d)\n",
                    p, chunk, head, netplay_rerunning());
        g_esp += 4;     /* ret */
        return;
    }
    sub_0011EC80();
}

/* The front end's custom-control draw (sub_000689B0, reached only through the pointer at
 * 0x3B1E58) walks the 24 control slots at 0x345248 and calls each match's vtable. Twice a slot
 * still named a hero thumb control that had been freed and its memory reused for a new heap
 * block: the "vtable" read was the game heap's block magic 0xAA53C5AA, and the call crashed
 * (Ryzing build 39 after a Story fight, daboii build 24 in Battle's fighter choice;
 * docs/research/crash-000689B0.md). A slot whose object is outside guest memory or whose vtable
 * is outside .rdata (every control vtable lives there) is cleared before the draw. */
extern void sub_000689B0(void);
#define FE_CTRL_SLOTS   0x345248u
#define FE_RDATA_LO     0x285240u
#define FE_RDATA_HI     0x2D54E0u

static int guest_object(uint32_t p)
{
    uint32_t a = p & 0x7FFFFFFFu;               /* the 0x80000000 mirror is the same RAM */
    return a >= 0x10000u && a < 0x04000000u - 4u;
}

static void fe_custom_ctrl_guard(void)
{
    static uint32_t logged;
    int i;
    for (i = 0; i < 24; i++) {
        uint32_t slot = FE_CTRL_SLOTS + 4u * (uint32_t)i, p = MEM32(slot), vt;
        if (!p)
            continue;
        vt = guest_object(p) ? MEM32(p) : 0;
        if (vt >= FE_RDATA_LO && vt < FE_RDATA_HI)
            continue;
        MEM32(slot) = 0;
        if (!(logged & (1u << i))) {
            logged |= 1u << i;
            fprintf(stderr, "[FE] custom control slot %d dropped: object %08X has no control vtable (%08X); "
                    "it was freed and its memory reused\n", i, p, vt);
        }
    }
    sub_000689B0();
}

/* A fighter's state handler for a throw let go (state table in sub_001B54D0, one stack argument: the fighter): in
 * the state's first step it takes the left stick's exact angle as the direction, the only code that reads more of it than
 * eight directions (netplay_feel_rules.h). netplay.c notes it for the step. */
extern void sub_001DB1B0(void);
static void throw_angle_hook(void)
{
    uint32_t actor = MEM32(g_esp + 4);
    if (MEM32(actor + 0x34) == 0) netplay_on_stick_angle(actor);
    sub_001DB1B0();
}

recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    if (xbox_va == 0x000766B0u)
        return sub_000766B0;
    {
        recomp_func_t items = item_ext_lookup(xbox_va);     /* the item containers' methods (item_ext.h) */
        if (items)
            return items;
    }
    if (xbox_va == 0x000689B0u)         /* the front end's custom-control draw: freed controls */
        return fe_custom_ctrl_guard;
    if (xbox_va == 0x001BAA00u && input_latency_on())
        return sub_001BAA00;
    if (xbox_va == 0x0027E075u && (input_latency_on() || input_consumption_on())) return sub_0027E075;
    if (xbox_va == 0x000DC970u && input_late_on()) return sub_000DC970;
    if (xbox_va == 0x001EB980u && input_late_on()) return sub_001EB980;
    if (xbox_va == 0x000D7BF0u && input_late_on()) return sub_000D7BF0;
    if (xbox_va == 0x001EBBE0u && input_late_on()) return sub_001EBBE0;
    if (xbox_va == 0x001EBE10u && input_late_on()) return sub_001EBE10;
    if (xbox_va == 0x001EBEA0u && input_late_on()) return sub_001EBEA0;
    if (xbox_va == 0x0002D9E0u && input_latency_on()) return sub_0002D9E0;
    if (xbox_va == 0x00079280u && input_latency_on()) return sub_00079280;
    if (xbox_va == 0x00079FA0u && input_latency_on()) return sub_00079FA0;
    if (xbox_va == 0x0012C310u && getenv("RECOMP_TRACE_VOICE"))
        return trace_voice_render;
    /* This hook sees indirect calls only, so it suits a trace wrapper or a
     * conditional override. A function with direct callers is replaced
     * instead by defining it in this file: the recompiler reads this file and
     * stops generating any body it finds here. */
    int i;

    if (xbox_va == 0x000D1270u && getenv("RECOMP_TRACE_SLEEP"))
        return trace_sleep_caller;
    if (xbox_va == 0x000D1270u && memcard_fast_on())   /* the memory-card worker's idle sleep */
        return memcard_worker_sleep;
    if (xbox_va == 0x00068BA0u)
        return funccall_hook;
    if (xbox_va == 0x000D6670u)
        return first_time_help_hook;
    if (xbox_va == 0x000480E0u)         /* Game.GetNextFighter: new fighters in cells of their own (new_fighters.c) */
        return new_fighters_get_next;
    if (xbox_va == 0x00054420u)         /* Unlock.GetCharacterList: stock fighters only (new_fighters.c) */
        return new_fighters_unlock_list;
    if (xbox_va == 0x000546B0u)         /* Unlock.GetGlobalCharUnlockInfo: the same count */
        return new_fighters_unlock_info;
    if (xbox_va == 0x001DB1B0u)
        return throw_angle_hook;
    if (xbox_va == 0x00081170u)         /* the crowd's update: its own generator copy online */
        return netplay_crowd_update;
    if (xbox_va == 0x0011EC80u)         /* the mixer's stream packet callback: released chunks */
        return stream_retire_guard;
    if (xbox_va == 0x0001AA10u)         /* a background load is done: a speech file that is not there (speech_files.c) */
        return speech_load_done;
    if (xbox_va == 0x00137010u)         /* the sound engine's commands: silent while steps re-run */
        return netplay_sound_command;
    if (netplay_sound_handler(xbox_va))  /* and the audio subsystem's bus handlers */
        return (recomp_func_t)netplay_sound_handler(xbox_va);
    if (xbox_va == 0x0001DC10u)         /* the sound engine's allocator: its own arena (rollback.c) */
        return rollback_sound_alloc;
    if (xbox_va == 0x0001DC20u)
        return rollback_sound_free;
    if (xbox_va == 0x0002A180u)         /* the game heap's free (vtable 0x28BB14 +8): arena blocks */
        return rollback_heap_free;
    if (xbox_va == 0x0011FCC0u)         /* the mixer's tick: the pages it writes (rollback.c) */
        return rollback_mixer_lock_a;
    if (xbox_va == 0x00121C80u)
        return rollback_mixer_lock_b;
    if (xbox_va == 0x0011FCD0u)
        return rollback_mixer_unlock_a;
    if (xbox_va == 0x00121C90u)
        return rollback_mixer_unlock_b;
    if (xbox_va == 0x00046E40u) {   /* Game.StartGame, src/patches/dev_unlock.c */
        extern recomp_func_t defjam_start_game_hook(void);
        recomp_func_t w = defjam_start_game_hook();
        if (w)
            return w;
    }

    if (s_trace_count < 0)
        trace_parse();
    for (i = 0; i < s_trace_count; i++)
        if (s_trace_va[i] == xbox_va)
            return s_trace_slots[i];

    return (recomp_func_t)0;
}

/* â”€â”€ ICALL failure logging â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€ */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
extern ptrdiff_t g_xbox_mem_offset;
#if defined(_MSC_VER)
extern __declspec(thread) uint32_t g_esp;
extern __declspec(thread) uint32_t g_ecx;
#else
extern __thread uint32_t g_esp;
extern __thread uint32_t g_ecx;
#endif

/* Set by RECOMP_ITAIL_AT around a tail jump, zero otherwise. */
#ifndef RECOMP_ITAIL_RUNTIME_OWNED
uint32_t g_itail_site;
#endif

void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);

    if (g_itail_site) {
        /* A tail jump: no return address was pushed, so the stack says
         * nothing. The lifter recorded the jump site instead, and for a
         * switch that is the dispatch whose table was read out of
         * range. */
        fprintf(stderr, "  tail jump at guest 0x%08X (a switch dispatch; "
                        "its jump table read out of range)\n",
                g_itail_site);
        fflush(stderr);
        return;
    }

    /* Where the call was made from, which the target alone never says.
     *
     * The lifter pushes the guest return address immediately before an
     * indirect call, so it is the word at the top of the guest stack when
     * this runs. A target of 0x000000FF is plainly not an address, and the
     * only useful question about it is which call site read a byte where a
     * function pointer belonged. Printing the return address answers that
     * directly: it symbolizes straight back to the caller through the
     * lifted source. */
    if (g_esp) {
        uint32_t ret = *(volatile uint32_t *)((uintptr_t)g_esp
                                            + (uintptr_t)g_xbox_mem_offset);
        fprintf(stderr, "  called from guest 0x%08X (esp 0x%08X)\n", ret, g_esp);
    }

    /* Dump last 16 call targets from the ring buffer */
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        int idx = (g_icall_trace_idx - 16 + i) & 15;
        if (g_icall_trace[idx])
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);

    /* And where from. RECOMP_ICALL_SAFE calls this before restoring the
     * stack, so the guest return address the lifter pushed for the call is
     * still the top word -- which turns "something called a null pointer"
     * into a line of lifted C. */
    if (g_esp) {
        uint32_t ret = *(volatile uint32_t *)((uintptr_t)g_esp
                                            + (uintptr_t)g_xbox_mem_offset);
        fprintf(stderr, "  called from guest 0x%08X\n", ret);
        /* And the object, since most of these are virtual calls: ecx is
         * the this pointer and the first word of it is the vtable. A null
         * slot in a real vtable and a null vtable on a half-built object
         * look identical from the call site and want different fixes. */
        fprintf(stderr, "  this 0x%08X\n", g_ecx);
        /* The stack too. A vtable thunk has no direct callers to grep for,
         * so the only way to learn who invoked it with a null object is to
         * read the frames above it while they are still there. A scan, so
         * some entries are stale -- scripts/guest-stack.py filters the same
         * shape against the real call sites. */
        {
            int k, shown = 0;
            for (k = 0; k < 256 && shown < 16; k++) {
                uint32_t slot = g_esp + (uint32_t)(k * 4);
                uint32_t v;
                if (slot < 0x1000u || slot >= 0x04000000u) break;
                v = *(volatile uint32_t *)((uintptr_t)slot
                                         + (uintptr_t)g_xbox_mem_offset);
                if (v >= 0x00010000u && v < 0x00400000u) {
                    fprintf(stderr, "    [esp+%-3d] 0x%08X\n", k * 4, v);
                    shown++;
                }
            }
        }
        if (g_ecx >= 0x1000u && g_ecx < GUEST_WINDOW_HI) {
            uint32_t vt = *(volatile uint32_t *)((uintptr_t)g_ecx
                                               + (uintptr_t)g_xbox_mem_offset);
            fprintf(stderr, "  this 0x%08X vtable 0x%08X\n", g_ecx, vt);
        }
    }
    fflush(stderr);
}


/*
 * Direct3D's fence insert (sub_0021EB90), entered: hold the calling thread
 * while the push-buffer executor is far behind.
 *
 * Direct3D numbers a fence every time it kicks the push buffer (the counter
 * at device+0x2C, in steps of two) and the GPU reports the last one it
 * reached through the semaphore the device's +0x30 points at. Its free-space
 * arithmetic finds the GPU's position from that fence in a small table, which
 * holds on a console because the GPU is never more than a few fences behind.
 * The optimised build submits faster than the executor draws: at 24 to 40
 * fence numbers of lag Direct3D judged space free that was not, wrote the next
 * lap over commands still to be run ("[PB] D3D overran the executor"), the
 * executor read the new data as commands, and the title died in its own
 * interrupt-time fixup a moment later. A debug build idles at a lag of 2 and
 * peaks around 12.
 *
 * So this waits, yielding, until the lag is back under 16 or 100 ms have
 * passed (the executor may itself be waiting on this thread).
 * RECOMP_FENCE_HOLD=0 turns it off.
 */
void sub_0021EB90_enter(void)
{
    static int on = -1;
    static LARGE_INTEGER freq;
    static unsigned holds, timeouts;
    uint32_t dev, sem;
    LARGE_INTEGER t0, t1;

    {       /* Swap (sub_00219AA0): its first fence, and its last, behind the flip */
        uint32_t from = MEM32(g_esp), d = MEM32(0x234768);
        if (from == 0x00219A7Fu) frame_start_swap(MEM32(d + 0x2C));
        if (input_latency_on()) {
            if (from == 0x00219B23u || from == 0x00219AE3u) input_latency_swap(0, MEM32(d + 0x2C));
            else if (from == 0x00219A7Fu) input_latency_swap(1, MEM32(d + 0x2C));
        }
    }
    if (on < 0) {
        const char *e = getenv("RECOMP_FENCE_HOLD");
        on = !(e && *e == '0');
        QueryPerformanceFrequency(&freq);
    }
    if (!on)
        return;
    dev = MEM32(0x234768);
    if (dev < 0x10000u)
        return;
    sem = MEM32(dev + 0x30);
    if (sem < 0x10000u || (uint32_t)(MEM32(dev + 0x2C) - MEM32(sem)) < 16u)
        return;
    QueryPerformanceCounter(&t0);
    for (;;) {
        SwitchToThread();
        if ((uint32_t)(MEM32(dev + 0x2C) - MEM32(sem)) < 16u)
            break;
        QueryPerformanceCounter(&t1);
        if ((t1.QuadPart - t0.QuadPart) * 10 > freq.QuadPart) {
            timeouts++;
            break;
        }
    }
    holds++;
    if (holds <= 5 || (holds & (holds - 1)) == 0)
        fprintf(stderr, "[FENCE] held the title for the executor (#%u, %u timed out)\n",
                holds, timeouts);
}

/*
 * The screen manager (registry slot 0x17, docs/research/screen-swap-freeze.md). Its loader thread
 * (sub_000771E0) loads the pending screen (+0x1C) and sets the state (+0x24) to 3; the main loop's
 * sub_00077040 then swaps it in: the pending screen becomes current (+0x18) and the old one is
 * deleted. When a second request woke the loader once more, it set 3 again with nothing pending,
 * and the swap deleted the live screen and stored 0: nothing was drawn any more and the next match
 * never loaded (two-copy tests and players: "a freeze after a few matches, the opponent stops
 * answering"). A state of 3 with nothing pending is put back to 0, as after a finished swap.
 * Called from sub_00077040_enter, which upstream's developer module also uses.
 */
static void screen_swap_guard(void)
{
    static unsigned fixed;
    uint32_t m = g_ecx;
    if (m < 0x10000u || MEM32(m + 0x24) != 3 || MEM32(m + 0x1C) != 0)
        return;
    MEM32(m + 0x24) = 0;
    if (fixed++ < 20)
        fprintf(stderr, "[SCREEN] a swap with no screen loaded was skipped (current %08X, #%u)\n",
                MEM32(m + 0x18), fixed);
}

/* sub_000773A0(kind): a new screen requested. Logged when one arrives while another is still loading
 * (state not 0): the second requester the stray swap above follows. */
void sub_000773A0_enter(void)
{
    static unsigned told;
    uint32_t m = g_ecx;
    if (m < 0x10000u || MEM32(m + 0x24) == 0 || told >= 40)
        return;
    told++;
    fprintf(stderr, "[SCREEN] screen %d requested from %08X while state %u (pending %08X, current %08X)\n",
            (int)MEM32(g_esp + 4), MEM32(g_esp), MEM32(m + 0x24), MEM32(m + 0x1C), MEM32(m + 0x18));
}

/*
 * The display's gamma ramp.
 *
 * Direct3D's SetGammaRamp ends in sub_002203C6(this, ramp): 256 bytes each of
 * red, green and blue, written one at a time to the RAMDAC's palette port
 * (0xFD6813C9). That page is plain memory here, so the ramp went nowhere. The
 * title sets one at start-up and it is not the identity: an S curve (32 -> 18,
 * 64 -> 52, 128 -> 125, 192 -> 198, 224 -> 233) that deepens the shadows,
 * which is why everything looked lighter than the console. The runtime's
 * Direct3D layer already applies a ramp at presentation (d3d8_gamma.c); this
 * hands it the title's, after the player's brightness (src/patches/picture.c, which
 * also keeps g_recomp_gamma, the same ramp for captures, which are read before
 * presentation). RECOMP_GAMMA=0 leaves the title's ramp out.
 */
void sub_002203C6_enter(void)
{
    uint8_t ramp[3 * 256];
    static int on = -1;
    static unsigned sets;
    uint32_t src = MEM32(g_esp + 4);
    int i;

    if (on < 0) {
        const char *e = getenv("RECOMP_GAMMA");
        on = !(e && *e == '0');
    }
    if (!on || src < 0x10000u)
        return;
    for (i = 0; i < 3 * 256; i++)
        ramp[i] = MEM8(src + i);
    picture_title_ramp(ramp);
    if (sets++ < 4)
        fprintf(stderr, "[GAMMA] ramp set: 32 -> %u, 64 -> %u, 128 -> %u, 192 -> %u, 224 -> %u\n",
                ramp[32], ramp[64], ramp[128], ramp[192], ramp[224]);
}

/* XAPI's heap free (ptr), stdcall ret 4: RtlFreeHeap(the process heap at [0x3CD1D0], 0, ptr); returns 0 when
 * freed, else ptr. Hand-written so a rollback fight can hold the game thread's frees: that heap (Direct3D's
 * resource headers among it) is outside the save states, so a load brought back game state that still held a
 * texture or buffer it had released, the game released it again, and the heap's lists broke (the game thread
 * looping in RtlAllocateHeap, sub_001FE621, early in the second match of two five-match runs, 2026-10-25). */
extern void sub_001FF616(void);
void defjam_xapi_free_now(uint32_t ptr)
{
    g_esp -= 4; MEM32(g_esp) = ptr;
    g_esp -= 4; MEM32(g_esp) = 0;
    g_esp -= 4; MEM32(g_esp) = MEM32(0x003CD1D0u);
    g_esp -= 4; MEM32(g_esp) = 0x001FBE2Fu;          /* the return address the original pushes */
    sub_001FF616();                                     /* stdcall: pops it and the three arguments */
    g_eax = (g_eax & 0xFFu) ? 0 : ptr;
}

void sub_001FBE1E(void)
{
    uint32_t ptr = MEM32(g_esp + 4);
    if (rollback_hold_xapi_free(ptr)) g_eax = 0;
    else defjam_xapi_free_now(ptr);
    g_esp += 8;                                         /* ret 4 */
}
/*
 * The venue vignette ([display] vignette, vignette_strength; src/patches/picture.c).
 * sub_000D9AF0 is the platform tint's per-frame draw, whose last argument turns the
 * "Vignette Quad" on; sub_00028460 sets a quad's colour, where a weaker vignette
 * gets its alpha and blend.
 */
void sub_000D9AF0_enter(void) { picture_tint_draw_enter(); }
void sub_00028460_enter(void) { picture_quad_color_enter(); }

/*
 * The rest of the venue post effects ([display] color_tint, scratches). sub_000D8C40 draws the
 * current variance each frame (its entry logs it with RECOMP_POSTFX_TRACE=1); sub_000D8AD0 is
 * the film scratch overlay it calls when the variance's ScratchesEnable is set (thiscall, no
 * arguments, plain ret), skipped when scratches are off.
 */
void sub_000D8C40_enter(void) { picture_postfx_enter(); }
extern void sub_000D8AD0_gen(void);
void sub_000D8AD0(void)
{
    if (!picture_scratches_on()) {
        g_esp += 4;     /* thiscall, no arguments: the return address */
        return;
    }
    sub_000D8AD0_gen();
}

/*
 * Widescreen (src/patches/widescreen.c, docs/widescreen/02-design.md).
 *
 * sub_0001A4E0 is the scene viewport's GetViewParams(this, mode, &fov, &aspect,
 * &y, &height), thiscall, `ret 0x14`, and the one place every 3D view gets its
 * aspect: a 4:3 literal (mode 0), the cutscenes' 16:9 letterbox (mode 1) or the
 * viewport's own width/height (mode 2). With widescreen off it does exactly what
 * the original did; on, full-screen views are widened (Hor+) and cutscenes follow
 * the cutscene setting.
 */
#include "patches/widescreen.h"

/* Sub-view rectangles follow the centred 2D (src/patches/widescreen.c). */
extern void ws_view_rect_enter(void);
void sub_0001A7A0_enter(void) { ws_view_rect_enter(); }

void sub_0001A4E0(void)
{
    ws_view_params(g_ecx, MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12),
                   MEM32(g_esp + 16), MEM32(g_esp + 20));
    g_esp += 24; /* thiscall: return address and five arguments */
}

/* Investigation probes for the 2D placement work (RECOMP_WS_TRACE2D=1; off: nothing). */
extern void ws_trace_pos(void), ws_trace_vtx_arr(void), ws_trace_vtx(void);
void sub_00028F90_enter(void) { ws_trace_pos(); }
void sub_0002E390_enter(void) { ws_trace_vtx_arr(); }
void sub_0002E470_enter(void) { ws_trace_vtx(); }

/* dynload_guard.c: Resolve's unresolved-symbol callback must be a function the lifted code has. */
extern recomp_func_t recomp_lookup(uint32_t xbox_va);
int dynload_code_ok(uint32_t va)
{
    return va >= 0x10000u && (recomp_lookup_manual(va) != NULL || recomp_lookup(va) != NULL);
}

/* ffny 8-way */
/* FFNY 8-Way: the game functions that addressed the fighter records run from moved copies
 * (src/recomp/gen/eightway_reloc.c, written by tools/eightway-reloc.py after the lift). */
/* sub_0003E170: upstream's own wrapper (above) runs the moved copy */
extern void sub_00058BD0_gen(void);
extern void sub_00058BD0_8w(void);
void sub_00058BD0(void) { sub_00058BD0_8w(); }
extern void sub_000594B0_gen(void);
extern void sub_000594B0_8w(void);
void sub_000594B0(void) { sub_000594B0_8w(); }
/* sub_00064ED0: upstream's own wrapper (above) runs the moved copy */
extern void sub_00065070_gen(void);
extern void sub_00065070_8w(void);
void sub_00065070(void) { sub_00065070_8w(); }
extern void sub_00065AA0_gen(void);
extern void sub_00065AA0_8w(void);
void sub_00065AA0(void) { eightway_awards(sub_00065AA0_8w); }  /* the match summary for 5..8 fighters: eightway_summary.c */
extern void sub_000647F0_gen(void);
void sub_000647F0(void) { if (!eightway_awards_winner()) sub_000647F0_gen(); }
/* The size of the menus' own memory pool (three instructions: 0x2EAB58 = the argument), set before the menus come up
 * (sub_00069E60's 0x400000, or 0x200000 after a fight): eightway_menu_pool. */
void sub_00181230(void)
{
    g_eax = eightway_menu_pool(MEM32(g_esp + 4));
    MEM32(0x2EAB58) = g_eax;
    g_esp += 4;
}
extern void sub_000466C0_gen(void);
void sub_000466C0(void) { eightway_summary_text(sub_000466C0_gen); }
extern void sub_0007E940_gen(void);
extern void sub_0007E940_8w(void);
void sub_0007E940(void) { sub_0007E940_8w(); }
extern void sub_00086F20_gen(void);
extern void sub_00086F20_8w(void);
void sub_00086F20(void) { sub_00086F20_8w(); }
extern void sub_00086F40_gen(void);
extern void sub_00086F40_8w(void);
void sub_00086F40(void) { sub_00086F40_8w(); }
extern void sub_00087840_gen(void);
extern void sub_00087840_8w(void);
void sub_00087840(void) { sub_00087840_8w(); }
extern void sub_00087980_gen(void);
extern void sub_00087980_8w(void);
void sub_00087980(void) { sub_00087980_8w(); }
extern void sub_00087E20_gen(void);
extern void sub_00087E20_8w(void);
void sub_00087E20(void) { sub_00087E20_8w(); }
extern void sub_00088530_gen(void);
extern void sub_00088530_8w(void);
void sub_00088530(void) { sub_00088530_8w(); }
extern void sub_000885B0_gen(void);
extern void sub_000885B0_8w(void);
void sub_000885B0(void) { sub_000885B0_8w(); }
extern void sub_00088E80_gen(void);
extern void sub_00088E80_8w(void);
void sub_00088E80(void) { sub_00088E80_8w(); }
extern void sub_000891A0_gen(void);
extern void sub_000891A0_8w(void);
void sub_000891A0(void) { sub_000891A0_8w(); }
extern void sub_00089310_gen(void);
extern void sub_00089310_8w(void);
void sub_00089310(void) { sub_00089310_8w(); }
extern void sub_000897C0_gen(void);
extern void sub_000897C0_8w(void);
void sub_000897C0(void) { sub_000897C0_8w(); }
extern void sub_000898E0_gen(void);
extern void sub_000898E0_8w(void);
void sub_000898E0(void) { netplay_fighters_intro(sub_000898E0_8w); }   /* online: no skip in a scene's first update */
extern void sub_00089BC0_gen(void);
extern void sub_00089BC0_8w(void);
void sub_00089BC0(void) { sub_00089BC0_8w(); }
extern void sub_00089F20_gen(void);
extern void sub_00089F20_8w(void);
void sub_00089F20(void) { sub_00089F20_8w(); }
extern void sub_0008A5B0_gen(void);
extern void sub_0008A5B0_8w(void);
void sub_0008A5B0(void) { sub_0008A5B0_8w(); }
extern void sub_0008B440_gen(void);
extern void sub_0008B440_8w(void);
void sub_0008B440(void) { sub_0008B440_8w(); }
extern void sub_0008B730_gen(void);
extern void sub_0008B730_8w(void);
void sub_0008B730(void) { sub_0008B730_8w(); }
extern void sub_0008BB00_gen(void);
extern void sub_0008BB00_8w(void);
void sub_0008BB00(void) { sub_0008BB00_8w(); }
extern void sub_0008CF90_gen(void);
extern void sub_0008CF90_8w(void);
void sub_0008CF90(void) { sub_0008CF90_8w(); }
extern void sub_00091ED0_gen(void);
extern void sub_00091ED0_8w(void);
void sub_00091ED0(void) { sub_00091ED0_8w(); }
extern void sub_000AA390_gen(void);
extern void sub_000AA390_8w(void);
void sub_000AA390(void) { sub_000AA390_8w(); }
extern void sub_000AC100_gen(void);
extern void sub_000AC100_8w(void);
void sub_000AC100(void) { sub_000AC100_8w(); }
extern void sub_000AC1F0_gen(void);
extern void sub_000AC1F0_8w(void);
void sub_000AC1F0(void) { sub_000AC1F0_8w(); }
extern void sub_000AEB70_gen(void);
extern void sub_000AEB70_8w(void);
void sub_000AEB70(void) { sub_000AEB70_8w(); }
extern void sub_000AFE30_gen(void);
extern void sub_000AFE30_8w(void);
void sub_000AFE30(void) { sub_000AFE30_8w(); }
extern void sub_000AFFCE_gen(void);
extern void sub_000AFFCE_8w(void);
void sub_000AFFCE(void) { sub_000AFFCE_8w(); }
extern void sub_000B03D0_gen(void);
extern void sub_000B03D0_8w(void);
void sub_000B03D0(void) { sub_000B03D0_8w(); }
extern void sub_000BD860_gen(void);
extern void sub_000BD860_8w(void);
void sub_000BD860(void) { sub_000BD860_8w(); }
extern void sub_000C87D0_gen(void);
extern void sub_000C87D0_8w(void);
void sub_000C87D0(void) { sub_000C87D0_8w(); }
extern void sub_000D6EB0_gen(void);
extern void sub_000D6EB0_8w(void);
void sub_000D6EB0(void) { sub_000D6EB0_8w(); }
extern void sub_000D6EE0_gen(void);
extern void sub_000D6EE0_8w(void);
void sub_000D6EE0(void) { sub_000D6EE0_8w(); }
extern void sub_00100BC0_gen(void);
extern void sub_00100BC0_8w(void);
void sub_00100BC0(void) { sub_00100BC0_8w(); }
extern void sub_001A28A0_gen(void);
extern void sub_001A28A0_8w(void);
void sub_001A28A0(void) { sub_001A28A0_8w(); }
extern void sub_001A2BF0_gen(void);
extern void sub_001A2BF0_8w(void);
void sub_001A2BF0(void) { sub_001A2BF0_8w(); }
extern void sub_001A2EA0_gen(void);
extern void sub_001A2EA0_8w(void);
void sub_001A2EA0(void) { sub_001A2EA0_8w(); }
extern void sub_001A2F60_gen(void);
extern void sub_001A2F60_8w(void);
void sub_001A2F60(void) { sub_001A2F60_8w(); }
extern void sub_001A3D50_gen(void);
extern void sub_001A3D50_8w(void);
void sub_001A3D50(void) { sub_001A3D50_8w(); }
extern void sub_001A4780_gen(void);
extern void sub_001A4780_8w(void);
void sub_001A4780(void) { sub_001A4780_8w(); }
extern void sub_001A4A30_gen(void);
extern void sub_001A4A30_8w(void);
void sub_001A4A30(void) { sub_001A4A30_8w(); }
extern void sub_001A4D90_gen(void);
extern void sub_001A4D90_8w(void);
void sub_001A4D90(void) { sub_001A4D90_8w(); }
extern void sub_001A4F30_gen(void);
extern void sub_001A4F30_8w(void);
void sub_001A4F30(void) { sub_001A4F30_8w(); }
extern void sub_001A5810_gen(void);
extern void sub_001A5810_8w(void);
void sub_001A5810(void) { sub_001A5810_8w(); }
/* sub_001A6750: upstream's own wrapper (above) runs the moved copy */
extern void sub_001A6870_gen(void);
extern void sub_001A6870_8w(void);
void sub_001A6870(void) { sub_001A6870_8w(); }
extern void sub_001A6A10_gen(void);
extern void sub_001A6A10_8w(void);
void sub_001A6A10(void) { sub_001A6A10_8w(); }
/* sub_001A6A80: upstream's own wrapper (above) runs the moved copy */
extern void sub_001A6E40_gen(void);
extern void sub_001A6E40_8w(void);
void sub_001A6E40(void) { sub_001A6E40_8w(); }
extern void sub_001A7140_gen(void);
extern void sub_001A7140_8w(void);
void sub_001A7140(void) { sub_001A7140_8w(); }
extern void sub_001A7F30_gen(void);
extern void sub_001A7F30_8w(void);
void sub_001A7F30(void) { sub_001A7F30_8w(); }
extern void sub_001A8180_gen(void);
extern void sub_001A8180_8w(void);
void sub_001A8180(void) { sub_001A8180_8w(); }
extern void sub_001A82B0_gen(void);
extern void sub_001A82B0_8w(void);
void sub_001A82B0(void) { sub_001A82B0_8w(); }
extern void sub_001A8480_gen(void);
extern void sub_001A8480_8w(void);
void sub_001A8480(void) { sub_001A8480_8w(); }
extern void sub_001A8BC0_gen(void);
extern void sub_001A8BC0_8w(void);
void sub_001A8BC0(void) { sub_001A8BC0_8w(); }
extern void sub_001A8E70_gen(void);
extern void sub_001A8E70_8w(void);
void sub_001A8E70(void) { sub_001A8E70_8w(); }
extern void sub_001A91C0_gen(void);
extern void sub_001A91C0_8w(void);
void sub_001A91C0(void) { sub_001A91C0_8w(); }
extern void sub_001A9240_gen(void);
extern void sub_001A9240_8w(void);
void sub_001A9240(void) { sub_001A9240_8w(); }
extern void sub_001A93B0_gen(void);
extern void sub_001A93B0_8w(void);
void sub_001A93B0(void) { sub_001A93B0_8w(); }
extern void sub_001A9700_gen(void);
extern void sub_001A9700_8w(void);
void sub_001A9700(void) { sub_001A9700_8w(); }
extern void sub_001A9870_gen(void);
extern void sub_001A9870_8w(void);
void sub_001A9870(void) { sub_001A9870_8w(); }
extern void sub_001A9BC0_gen(void);
extern void sub_001A9BC0_8w(void);
void sub_001A9BC0(void) { sub_001A9BC0_8w(); }
extern void sub_001AA010_gen(void);
extern void sub_001AA010_8w(void);
void sub_001AA010(void) { sub_001AA010_8w(); }
extern void sub_001AA100_gen(void);
extern void sub_001AA100_8w(void);
void sub_001AA100(void) { sub_001AA100_8w(); }
extern void sub_000BA550_gen(void);
extern void sub_000BA550_8w(void);
void sub_000BA550(void) { sub_000BA550_8w(); }
extern void sub_000BA870_gen(void);
extern void sub_000BA870_8w(void);
void sub_000BA870(void) { sub_000BA870_8w(); }
extern void sub_000BAF90_gen(void);
extern void sub_000BAF90_8w(void);
void sub_000BAF90(void) { sub_000BAF90_8w(); }
extern void sub_001AA1D0_gen(void);
extern void sub_001AA1D0_8w(void);
void sub_001AA1D0(void) { sub_001AA1D0_8w(); }
extern void sub_001AA330_gen(void);
extern void sub_001AA330_8w(void);
void sub_001AA330(void) { sub_001AA330_8w(); }
extern void sub_001AA4F0_gen(void);
extern void sub_001AA4F0_8w(void);
void sub_001AA4F0(void) { sub_001AA4F0_8w(); }
extern void sub_001AA750_gen(void);
extern void sub_001AA750_8w(void);
void sub_001AA750(void) { sub_001AA750_8w(); }
extern void sub_001AA7E0_gen(void);
extern void sub_001AA7E0_8w(void);
void sub_001AA7E0(void) { sub_001AA7E0_8w(); }
extern void sub_001AA840_gen(void);
extern void sub_001AA840_8w(void);
void sub_001AA840(void) { sub_001AA840_8w(); }
extern void sub_001AACA0_gen(void);
extern void sub_001AACA0_8w(void);
void sub_001AACA0(void) { sub_001AACA0_8w(); }
extern void sub_001AAD00_gen(void);
extern void sub_001AAD00_8w(void);
void sub_001AAD00(void) { sub_001AAD00_8w(); }
extern void sub_001AAD40_gen(void);
extern void sub_001AAD40_8w(void);
void sub_001AAD40(void) { sub_001AAD40_8w(); }
extern void sub_001AB200_gen(void);
extern void sub_001AB200_8w(void);
void sub_001AB200(void) { sub_001AB200_8w(); }
extern void sub_001AB2A0_gen(void);
extern void sub_001AB2A0_8w(void);
void sub_001AB2A0(void) { sub_001AB2A0_8w(); }
extern void sub_001AD110_gen(void);
extern void sub_001AD110_8w(void);
void sub_001AD110(void) { sub_001AD110_8w(); }
extern void sub_001AD220_gen(void);
extern void sub_001AD220_8w(void);
void sub_001AD220(void) { sub_001AD220_8w(); }
extern void sub_001AD260_gen(void);
extern void sub_001AD260_8w(void);
void sub_001AD260(void) { sub_001AD260_8w(); }
extern void sub_001AD320_gen(void);
extern void sub_001AD320_8w(void);
void sub_001AD320(void) { sub_001AD320_8w(); }
extern void sub_001AD380_gen(void);
extern void sub_001AD380_8w(void);
void sub_001AD380(void) { sub_001AD380_8w(); }
extern void sub_001AD440_gen(void);
extern void sub_001AD440_8w(void);
void sub_001AD440(void) { sub_001AD440_8w(); }
extern void sub_001AD600_gen(void);
extern void sub_001AD600_8w(void);
void sub_001AD600(void) { sub_001AD600_8w(); }
extern void sub_001AD660_gen(void);
extern void sub_001AD660_8w(void);
void sub_001AD660(void) { sub_001AD660_8w(); }
extern void sub_001AD6E0_gen(void);
extern void sub_001AD6E0_8w(void);
void sub_001AD6E0(void) { sub_001AD6E0_8w(); }
extern void sub_001AD9C0_gen(void);
extern void sub_001AD9C0_8w(void);
void sub_001AD9C0(void) { sub_001AD9C0_8w(); }
extern void sub_001ADBB0_gen(void);
extern void sub_001ADBB0_8w(void);
void sub_001ADBB0(void) { sub_001ADBB0_8w(); }
extern void sub_001ADEB0_gen(void);
extern void sub_001ADEB0_8w(void);
void sub_001ADEB0(void) { sub_001ADEB0_8w(); }
extern void sub_001ADFE0_gen(void);
extern void sub_001ADFE0_8w(void);
void sub_001ADFE0(void) { sub_001ADFE0_8w(); }
extern void sub_001AE0C0_gen(void);
extern void sub_001AE0C0_8w(void);
void sub_001AE0C0(void) { sub_001AE0C0_8w(); }
extern void sub_001AF9E0_gen(void);
extern void sub_001AF9E0_8w(void);
void sub_001AF9E0(void) { sub_001AF9E0_8w(); }
extern void sub_001AFC4F_gen(void);
extern void sub_001AFC4F_8w(void);
void sub_001AFC4F(void) { sub_001AFC4F_8w(); }
extern void sub_001AFC6D_gen(void);
extern void sub_001AFC6D_8w(void);
void sub_001AFC6D(void) { sub_001AFC6D_8w(); }
extern void sub_001B0290_gen(void);
extern void sub_001B0290_8w(void);
void sub_001B0290(void) { sub_001B0290_8w(); }
extern void sub_001B0EC0_gen(void);
extern void sub_001B0EC0_8w(void);
void sub_001B0EC0(void) { sub_001B0EC0_8w(); }
extern void sub_001B0FA0_gen(void);
extern void sub_001B0FA0_8w(void);
void sub_001B0FA0(void) { sub_001B0FA0_8w(); }
extern void sub_001B0FB0_gen(void);
extern void sub_001B0FB0_8w(void);
void sub_001B0FB0(void) { sub_001B0FB0_8w(); }
extern void sub_001B1070_gen(void);
extern void sub_001B1070_8w(void);
void sub_001B1070(void) { sub_001B1070_8w(); }
extern void sub_001B1CA0_gen(void);
extern void sub_001B1CA0_8w(void);
void sub_001B1CA0(void) { sub_001B1CA0_8w(); }
extern void sub_001B2090_gen(void);
extern void sub_001B2090_8w(void);
void sub_001B2090(void) { sub_001B2090_8w(); }
extern void sub_001B2130_gen(void);
extern void sub_001B2130_8w(void);
void sub_001B2130(void) { sub_001B2130_8w(); }
extern void sub_001B2240_gen(void);
extern void sub_001B2240_8w(void);
void sub_001B2240(void) { sub_001B2240_8w(); }
extern void sub_001B22D0_gen(void);
extern void sub_001B22D0_8w(void);
void sub_001B22D0(void) { sub_001B22D0_8w(); }
extern void sub_001B2360_gen(void);
extern void sub_001B2360_8w(void);
void sub_001B2360(void) { sub_001B2360_8w(); }
extern void sub_001B28E0_gen(void);
extern void sub_001B28E0_8w(void);
void sub_001B28E0(void) { sub_001B28E0_8w(); }
extern void sub_001B2C60_gen(void);
extern void sub_001B2C60_8w(void);
void sub_001B2C60(void) { sub_001B2C60_8w(); }
extern void sub_001B2E70_gen(void);
extern void sub_001B2E70_8w(void);
void sub_001B2E70(void) { sub_001B2E70_8w(); }
extern void sub_001B2FD0_gen(void);
extern void sub_001B2FD0_8w(void);
void sub_001B2FD0(void) { sub_001B2FD0_8w(); }
extern void sub_001B3110_gen(void);
extern void sub_001B3110_8w(void);
void sub_001B3110(void) { sub_001B3110_8w(); }
extern void sub_001B3490_gen(void);
extern void sub_001B3490_8w(void);
void sub_001B3490(void) { sub_001B3490_8w(); }
extern void sub_001B3CF0_gen(void);
extern void sub_001B3CF0_8w(void);
void sub_001B3CF0(void) { sub_001B3CF0_8w(); }
extern void sub_001B3EA0_gen(void);
extern void sub_001B3EA0_8w(void);
void sub_001B3EA0(void) { sub_001B3EA0_8w(); }
extern void sub_001B40D0_gen(void);
extern void sub_001B40D0_8w(void);
void sub_001B40D0(void) { sub_001B40D0_8w(); }
extern void sub_001B4120_gen(void);
extern void sub_001B4120_8w(void);
void sub_001B4120(void) { sub_001B4120_8w(); }
extern void sub_001B4BD0_gen(void);
extern void sub_001B4BD0_8w(void);
void sub_001B4BD0(void) { sub_001B4BD0_8w(); }
extern void sub_001B4C50_gen(void);
extern void sub_001B4C50_8w(void);
void sub_001B4C50(void) { sub_001B4C50_8w(); }
extern void sub_001B5090_gen(void);
extern void sub_001B5090_8w(void);
void sub_001B5090(void) { sub_001B5090_8w(); }
extern void sub_001B5D80_gen(void);
extern void sub_001B5D80_8w(void);
void sub_001B5D80(void) { sub_001B5D80_8w(); }
extern void sub_001B8330_gen(void);
extern void sub_001B8330_8w(void);
void sub_001B8330(void) { sub_001B8330_8w(); }
extern void sub_001B8760_gen(void);
extern void sub_001B8760_8w(void);
void sub_001B8760(void) { sub_001B8760_8w(); }
extern void sub_001B8BA0_gen(void);
extern void sub_001B8BA0_8w(void);
void sub_001B8BA0(void) { sub_001B8BA0_8w(); }
extern void sub_001B93B0_gen(void);
extern void sub_001B93B0_8w(void);
void sub_001B93B0(void) { sub_001B93B0_8w(); }
extern void sub_001B95F0_gen(void);
extern void sub_001B95F0_8w(void);
void sub_001B95F0(void) { sub_001B95F0_8w(); }
extern void sub_001B9D60_gen(void);
extern void sub_001B9D60_8w(void);
void sub_001B9D60(void) { sub_001B9D60_8w(); }
extern void sub_001BA0D0_gen(void);
extern void sub_001BA0D0_8w(void);
void sub_001BA0D0(void) { sub_001BA0D0_8w(); }
extern void sub_001BA4C0_gen(void);
extern void sub_001BA4C0_8w(void);
void sub_001BA4C0(void) { sub_001BA4C0_8w(); }
extern void sub_001BA760_gen(void);
extern void sub_001BA760_8w(void);
void sub_001BA760(void) { sub_001BA760_8w(); }
/* sub_001BAA00: upstream's own wrapper (above) runs the moved copy */
extern void sub_001BD210_gen(void);
extern void sub_001BD210_8w(void);
void sub_001BD210(void) { sub_001BD210_8w(); }
extern void sub_001BE0B0_gen(void);
extern void sub_001BE0B0_8w(void);
void sub_001BE0B0(void) { sub_001BE0B0_8w(); }
/* teams of more than two: who is a team mate (EW_MATE) */
extern void sub_001BCDD0_gen(void);
extern void sub_001BCDD0_8w(void);
void sub_001BCDD0(void) { sub_001BCDD0_8w(); }
extern void sub_001C24D0_gen(void);
extern void sub_001C24D0_8w(void);
void sub_001C24D0(void) { sub_001C24D0_8w(); }
extern void sub_001C5FC0_gen(void);
extern void sub_001C5FC0_8w(void);
void sub_001C5FC0(void) { sub_001C5FC0_8w(); }
extern void sub_001D8B40_gen(void);
extern void sub_001D8B40_8w(void);
void sub_001D8B40(void) { sub_001D8B40_8w(); }
extern void sub_001D8BD0_gen(void);
extern void sub_001D8BD0_8w(void);
void sub_001D8BD0(void) { sub_001D8BD0_8w(); }
extern void sub_001C1F70_gen(void);
extern void sub_001C1F70_8w(void);
void sub_001C1F70(void) { sub_001C1F70_8w(); }
extern void sub_001C1FF0_gen(void);
extern void sub_001C1FF0_8w(void);
void sub_001C1FF0(void) { sub_001C1FF0_8w(); }
extern void sub_001C2400_gen(void);
extern void sub_001C2400_8w(void);
void sub_001C2400(void) { sub_001C2400_8w(); }
extern void sub_001C2F50_gen(void);
extern void sub_001C2F50_8w(void);
void sub_001C2F50(void) { sub_001C2F50_8w(); }
extern void sub_001C2FD4_gen(void);
extern void sub_001C2FD4_8w(void);
void sub_001C2FD4(void) { sub_001C2FD4_8w(); }
extern void sub_001C2FD6_gen(void);
extern void sub_001C2FD6_8w(void);
void sub_001C2FD6(void) { sub_001C2FD6_8w(); }
extern void sub_001C306E_gen(void);
extern void sub_001C306E_8w(void);
void sub_001C306E(void) { sub_001C306E_8w(); }
extern void sub_001C3073_gen(void);
extern void sub_001C3073_8w(void);
void sub_001C3073(void) { sub_001C3073_8w(); }
extern void sub_001C31C7_gen(void);
extern void sub_001C31C7_8w(void);
void sub_001C31C7(void) { sub_001C31C7_8w(); }
extern void sub_001C3336_gen(void);
extern void sub_001C3336_8w(void);
void sub_001C3336(void) { sub_001C3336_8w(); }
extern void sub_001C333B_gen(void);
extern void sub_001C333B_8w(void);
void sub_001C333B(void) { sub_001C333B_8w(); }
extern void sub_001C3480_gen(void);
extern void sub_001C3480_8w(void);
void sub_001C3480(void) { sub_001C3480_8w(); }
extern void sub_001C3720_gen(void);
extern void sub_001C3720_8w(void);
void sub_001C3720(void) { sub_001C3720_8w(); }
extern void sub_001C5B50_gen(void);
extern void sub_001C5B50_8w(void);
void eightway_targets(void);
void sub_001C5B50(void) { eightway_targets(); }
extern void sub_001C6130_gen(void);
extern void sub_001C6130_8w(void);
void sub_001C6130(void) { sub_001C6130_8w(); }
extern void sub_001C6CD0_gen(void);
extern void sub_001C6CD0_8w(void);
void sub_001C6CD0(void) { sub_001C6CD0_8w(); }
extern void sub_001C8370_gen(void);
extern void sub_001C8370_8w(void);
void sub_001C8370(void) { sub_001C8370_8w(); }
extern void sub_001C9610_gen(void);
extern void sub_001C9610_8w(void);
void sub_001C9610(void) { sub_001C9610_8w(); }
extern void sub_001C99B0_gen(void);
extern void sub_001C99B0_8w(void);
void sub_001C99B0(void) { sub_001C99B0_8w(); }
extern void sub_001CA7A0_gen(void);
extern void sub_001CA7A0_8w(void);
void sub_001CA7A0(void) { sub_001CA7A0_8w(); }
extern void sub_001CC570_gen(void);
extern void sub_001CC570_8w(void);
void sub_001CC570(void) { sub_001CC570_8w(); }
extern void sub_001CCBC0_gen(void);
extern void sub_001CCBC0_8w(void);
void sub_001CCBC0(void) { sub_001CCBC0_8w(); }
extern void sub_001CCC90_gen(void);
extern void sub_001CCC90_8w(void);
void sub_001CCC90(void) { sub_001CCC90_8w(); }
extern void sub_001CCD40_gen(void);
extern void sub_001CCD40_8w(void);
void sub_001CCD40(void) { sub_001CCD40_8w(); }
extern void sub_001CCE20_gen(void);
extern void sub_001CCE20_8w(void);
void sub_001CCE20(void) { sub_001CCE20_8w(); }
extern void sub_001CCFA0_gen(void);
extern void sub_001CCFA0_8w(void);
void sub_001CCFA0(void) { sub_001CCFA0_8w(); }
extern void sub_001CD110_gen(void);
extern void sub_001CD110_8w(void);
void sub_001CD110(void) { sub_001CD110_8w(); }
extern void sub_001CD1F0_gen(void);
extern void sub_001CD1F0_8w(void);
void sub_001CD1F0(void) { sub_001CD1F0_8w(); }
extern void sub_001CD260_gen(void);
extern void sub_001CD260_8w(void);
void sub_001CD260(void) { sub_001CD260_8w(); }
extern void sub_001CD3A0_gen(void);
extern void sub_001CD3A0_8w(void);
void sub_001CD3A0(void) { sub_001CD3A0_8w(); }
extern void sub_001CDCC0_gen(void);
extern void sub_001CDCC0_8w(void);
void sub_001CDCC0(void) { sub_001CDCC0_8w(); }
extern void sub_001CDEC0_gen(void);
extern void sub_001CDEC0_8w(void);
void sub_001CDEC0(void) { sub_001CDEC0_8w(); }
extern void sub_001CE070_gen(void);
extern void sub_001CE070_8w(void);
void sub_001CE070(void) { sub_001CE070_8w(); }
extern void sub_001CE2C0_gen(void);
extern void sub_001CE2C0_8w(void);
void sub_001CE2C0(void) { sub_001CE2C0_8w(); }
extern void sub_001CE370_gen(void);
extern void sub_001CE370_8w(void);
void sub_001CE370(void) { sub_001CE370_8w(); }
extern void sub_001CE6B0_gen(void);
extern void sub_001CE6B0_8w(void);
void sub_001CE6B0(void) { sub_001CE6B0_8w(); }
extern void sub_001CE870_gen(void);
extern void sub_001CE870_8w(void);
void sub_001CE870(void) { sub_001CE870_8w(); }
extern void sub_001CEAB0_gen(void);
extern void sub_001CEAB0_8w(void);
void sub_001CEAB0(void) { sub_001CEAB0_8w(); }
extern void sub_001CED00_gen(void);
extern void sub_001CED00_8w(void);
void sub_001CED00(void) { sub_001CED00_8w(); }
extern void sub_001CED90_gen(void);
extern void sub_001CED90_8w(void);
void sub_001CED90(void) { sub_001CED90_8w(); }
extern void sub_001CEE50_gen(void);
extern void sub_001CEE50_8w(void);
void sub_001CEE50(void) { sub_001CEE50_8w(); }
extern void sub_001CF100_gen(void);
extern void sub_001CF100_8w(void);
void sub_001CF100(void) { sub_001CF100_8w(); }
extern void sub_001CF1B0_gen(void);
extern void sub_001CF1B0_8w(void);
void sub_001CF1B0(void) { sub_001CF1B0_8w(); }
extern void sub_001CF450_gen(void);
extern void sub_001CF450_8w(void);
void sub_001CF450(void) { sub_001CF450_8w(); }
extern void sub_001CF800_gen(void);
extern void sub_001CF800_8w(void);
void sub_001CF800(void) { sub_001CF800_8w(); }
extern void sub_001D0360_gen(void);
extern void sub_001D0360_8w(void);
void sub_001D0360(void) { sub_001D0360_8w(); }
extern void sub_001D0F80_gen(void);
extern void sub_001D0F80_8w(void);
void sub_001D0F80(void) { sub_001D0F80_8w(); }
extern void sub_001D66A0_gen(void);
extern void sub_001D66A0_8w(void);
void sub_001D66A0(void) { sub_001D66A0_8w(); }
extern void sub_001D75C0_gen(void);
extern void sub_001D75C0_8w(void);
void sub_001D75C0(void) { sub_001D75C0_8w(); }
extern void sub_001D9250_gen(void);
extern void sub_001D9250_8w(void);
void sub_001D9250(void) { sub_001D9250_8w(); }
void eightway_sound_slot(void);
void sub_00034110_enter(void) { eightway_sound_slot(); }
void eightway_trace(const char *what);
void sub_00045100_enter(void) { eightway_trace("text manager made (sub_00045100)"); }
void sub_00045200_enter(void) { eightway_trace("text manager freed (sub_00045200)"); }
void sub_00011060_enter(void) { eightway_trace("sub_00011060 (main's mode function)"); }

#include "hooks/eightway.h"
/* The move sets of a fight: one bank object with 4 sets of 0x2C bytes, one a fighter slot; a move number of a set is
 * slot * 1000 + n (10000 and up are the common moves, another bank). Slots 4.. with a fighter of their own have a second
 * bank (eightway_own_moves); the others fight as the fighter they copy, so they read its set. Without this their own moves (grabs, holds) had no animation and a
 * length of 0, and a grab ended and started again for ever in one step (2026-12-23). The first argument is the set. */
static void ew_move_set(void)
{
    uint32_t set = MEM32(g_esp + 4u);
    if (!EW_WIDE || set < 4u || set >= g_ew_slots) return;
    if (ew_is_own(set)) g_ecx = g_ew_actors + EW_WRES_OFF;      /* slots 4..7 are the second bank's sets 0..3 */
    MEM32(g_esp + 4u) = EW_FEI(set);
}
extern void sub_00087090_gen(void);     /* the match's move animations: the four slots', then slots 4..'s own */
void sub_00087090(void) { sub_00087090_gen(); eightway_own_moves(1); }
extern void sub_0009FE50_gen(void);
void sub_0009FE50(void) { eightway_own_moves(0); sub_0009FE50_gen(); }
extern void sub_000C9110_gen(void);     /* the fighters' AI files */
void sub_000C9110(void) { eightway_own_ai(MEM32(g_esp + 4u)); sub_000C9110_gen(); }
extern void sub_0009FFA0_gen(void);
void sub_0009FFA0(void) { ew_move_set(); sub_0009FFA0_gen(); }
extern void sub_0009FFF0_gen(void);
void sub_0009FFF0(void) { ew_move_set(); sub_0009FFF0_gen(); }
extern void sub_000A0040_gen(void);
void sub_000A0040(void) { ew_move_set(); sub_000A0040_gen(); }
extern void sub_000A0070_gen(void);
void sub_000A0070(void) { ew_move_set(); sub_000A0070_gen(); }
extern void sub_000A00B0_gen(void);
void sub_000A00B0(void) { ew_move_set(); sub_000A00B0_gen(); }
