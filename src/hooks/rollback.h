/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Save states of a fight, for rollback netcode (docs/research/rollback-state.md,
 * docs/research/rollback-step-structure.md).
 *
 * The fight's state is the game's heap (one block in the 0x80000000 window) and the XBE's
 * .data/.bss, less what other threads own: the sound engine and its mixer (found at start-up),
 * the 60 Hz frame-record queue, and every page another thread writes while the game thread is
 * held for a moment at the match's first step. A save copies .data and the heap pages known to
 * change; which pages change is learned while the match runs, against a reference copy taken at
 * its start. Saves and loads happen on the game thread between two game updates.
 *
 * Windows only, like netplay. */
#ifndef DEFJAM_ROLLBACK_H
#define DEFJAM_ROLLBACK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROLLBACK_SLOTS 16
/* How many saves (one per game update, and one per update run again) a load may go back, and so how long
 * arena and XAPI frees are held: the slots are per fight step, and with several updates to a step (slow
 * motion, a move that stops the steps) a slot 9 steps back was older than the 18 saves the frees were held
 * (a load then brought back pointers to blocks already given out again); and loads more than 64 updates
 * back were refused, leaving a wrong prediction uncorrected. */
#define ROLLBACK_HOLD_SAVES 240

/* RECOMP_ROLLBACK=on: rollback is used (build 17 ships it off). */
int rollback_enabled(void);

/* The audio subsystem's start-up (sub_0003C6E0) begins / the next registry store ends it. */
void rollback_audio_init_begin(void);
void rollback_audio_init_end(void);
/* The sound engine's allocator (vtable 0x289480 +0 / +4), as recomp_lookup_manual hands it out. */
void rollback_sound_alloc(void);
void rollback_sound_free(void);
/* sub_00029500's first test: 1 when the block was taken from the arena (the audio code asked). */
int rollback_route_alloc(void);
/* Live memory (the arena) for state that follows the device, not the fight; 0 when there is none. */
uint32_t rollback_live_alloc(uint32_t size);
int rollback_live_free(uint32_t addr);     /* 1 when it was such a block */
/* A dynamic load (sub_0010AC20) begins; `caller` is its return address. */
void rollback_note_dynamic_load(uint32_t caller, uint32_t handle);
/* DynamicLoader starts parsing the object file of input descriptor `desc` (sub_00109F80), in place. */
void rollback_loader_parse(uint32_t desc);
unsigned rollback_dynamic_loads(void);      /* how many so far (a clock for slow rollbacks) */
/* Tests (RECOMP_ROLLBACK_CHECK=1): the game allocator returned block for size bytes; says so when it
 * lies over the tables of the last loaded object, or those tables no longer hold. */
void rollback_check_alloc(uint32_t caller, uint32_t size, uint32_t block);
void rollback_check_tables(const char *where);
/* Called by the crash report (src/main.c) when set: netplay prints the rollback state. */
extern void (*rollback_crash_cb)(void);
void rollback_heap_range(uint32_t *lo, uint32_t *hi);   /* the game's heap block in the contiguous window */
void rollback_soak_phase(int phase);        /* tests: 1 first correct re-run, 2 wrong, 3 second, 0 off */
void rollback_soak_carriers(long long step);    /* tests: what the wrong pass left outside the saves */
int rollback_soak_diff_on(void);            /* tests: RECOMP_ROLLBACK_SOAK_DIFF=1 */
void rollback_soak_before(void);            /* the whole .data and heap before a soak goes back */
void rollback_soak_after(int depth, long long step, int verbose);  /* what the re-run made otherwise */
void rollback_server_allows(int allowed);   /* netplay.c: the relay's CAPS answer, kept for the next start */
/* netplay.c (build 52): the modes in which the relay's CAPS answer makes rollback mandatory, kept for the
 * next start (rollback_enabled sets up the audio arena whatever the setting says while they are not 0). */
void rollback_server_modes(unsigned modes);
/* The player's own opt-in: the rollback setting (tests: RECOMP_ROLLBACK=on; "server" and "off": no). */
int rollback_opted_in(void);
/* 1 when this session started without rollback because the server did not allow it then, and the setting
 * is on and the server allows it now: a restart uses it (the online menu says so, once). 2 (build 52):
 * the server makes rollback mandatory now, and this session started without it. */
int rollback_restart_hint(void);
/* Whether this build can roll back at all. 0 on a Mac whose player has not turned the trial on ([online] rollback_mac,
 * read at start): its fights play in lockstep, with anyone, and no server changes that. Tests: RECOMP_TEST_NO_ROLLBACK_BUILD=1 with RECOMP_ROLLBACK=off on any system. */
int rollback_in_build(void);
/* 1 when the rollback setting is on but this session runs without it (a restart would use it). */
int rollback_setting_idle(void);
extern uint32_t rollback_crash_va;          /* src/main.c: the guest address of the fault, before the callback */
void rollback_crash_objects(void);          /* the registers' objects and their pages (crash reports) */
void rollback_set_resim(int on);            /* netplay.c: steps are being run again */
void rollback_keep_sound_globals_once(void); /* tests: the next re-run leaves the sound globals as it made them */
const char *rollback_page_state(uint32_t addr);
/* The crash report: the arena blocks the guest registers point into, with their last allocations and frees. */
void rollback_arena_history(void);
/* A sound command (guest esp at its entry) that names an engine object already given back. */
int rollback_sound_command_dead(uint32_t sp);
/* An XAPI heap free (sub_001FBE1E) on the game thread in a fight: held; 1 if it was. */
int rollback_hold_xapi_free(uint32_t ptr);
/* 1 on the thread that runs the fight's updates (once a fight has been tracked). */
int rollback_on_game_thread(void);
/* The game heap's free (sub_0002A180), as recomp_lookup_manual hands it out. */
void rollback_heap_free(void);
/* The mixer's lock and unlock (0x2E61C0 / 0x2E61C4 point at one of two pairs). */
void rollback_mixer_lock_a(void);     /* sub_0011FCC0 */
void rollback_mixer_lock_b(void);     /* sub_00121C80 */
void rollback_mixer_unlock_a(void);   /* sub_0011FCD0 */
void rollback_mixer_unlock_b(void);   /* sub_00121C90 */

/* A match's first step, on the game thread: hold it for a moment and note every page the
 * other threads write meanwhile. Returns 0 when the save states are usable. */
int rollback_prepare(void);
/* At a clean point after rollback_prepare: the reference copy; pages known to change restart. */
int rollback_reference(void);
/* Compare 1/fraction of the pages not yet known to change with the reference. */
void rollback_discover(int fraction);
/* The calling thread enters (1) or leaves (0) the sound engine: its first writes meanwhile are
 * the engine's memory, which is not saved. */
void rollback_sound_context(int on);
int rollback_ready(void);
int rollback_save(int slot);
int rollback_load(int slot);
void rollback_reset(void);
/* Every update of any match: one line when a BLAZIN' has waited 10 s for its scene. Reads only. */
void rollback_watch_blazin(void);
/* 1 while a menu screen's file is ordered and not taken yet (sub_00181BF0; its request is outside the saves). */
int rollback_screen_loads(void);
/* At each update of a rollback match, on the game thread: the D3D device lets go of its textures
 * and palettes, so that no save or load holds a device reference the other does not. */
void rollback_unbind_textures(void);
int rollback_device_bindings(void);    /* textures and palettes the device holds now (tests: a save should see none) */
/* For the log and tests: KB a save copies, pages known to change, pages left alone. */
void rollback_stats(unsigned *save_kb, unsigned *changing, unsigned *skipped);

#ifdef __cplusplus
}
#endif
#endif
