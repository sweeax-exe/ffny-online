/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The test fight: one fixed offline fight that plays by itself for a minute, and one file with a hash of every step of
 * it. Two systems whose files hold the same hashes compute the game the same, which is what a fight between them needs.
 * For a player to run without a terminal: launcher, Settings, Diagnostics, "Record the test fight". The file is opened
 * in its folder when the fight is over; tests/crossplatform/compare_step_hashes.py compares two of them.
 *
 * The fight is the same everywhere: a fresh save area of its own, the default settings (the player's are neither read nor
 * changed), a fixed seed, the pressed buttons by step, and no input from a controller. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The launcher's button: starts this program again as the test fight. POSIX: in place of the launcher (it does not come
 * back unless that fails); Windows: beside it. 0 when it could not. */
int fight_check_start(void);

/* The first thing main does: with --fight-check on the command line, the environment of the test fight. */
void fight_check_begin(int asked);

/* NULL but in the test fight. test_telemetry.c calls it at the start of each step, before (hashed 0) and after (1) the step's
 * hash is written. `phase` is the match's (2: decided). It ends the program after the last step. */
extern void (*fight_check_watch)(long long step, unsigned phase, int hashed);
void fight_check_pin_generator(uint32_t step);      /* fight_check_generator.c */

#ifdef __cplusplus
}
#endif
