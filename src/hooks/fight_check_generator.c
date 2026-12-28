/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
#include <string.h>
#include "guest_call.h"
#include "test_observations.h"
#include "fight_check.h"

extern void sub_000AA0D0(void);     /* the game's own seeding routine: ecx = generator, two words */

/* The test fight (fight_check.h) seeds the generator that effects draw once a picture, as many pictures as the host shows, at
 * every step, as an online fight does (netplay.c shared_gen_reseed), so that its state is the step's. */
void fight_check_pin_generator(uint32_t step)
{
    uint32_t args[2];
    double fp[8];
    uint16_t fp_cw = g_fp_control_word;
    memcpy(fp, g_fp_stack, sizeof(fp));
    args[0] = step * 0x9E3779B9u ^ 0x0039C0E0u;
    args[1] = (step * 0x85EBCA6Bu ^ 0x5EED39C1u) | 1u;      /* the increment stays odd */
    defjam_test_quiet_seed = 1;
    guest_call(sub_000AA0D0, 0x0039C0E0u, 2, args);
    defjam_test_quiet_seed = 0;
    memcpy(g_fp_stack, fp, sizeof(fp));
    g_fp_control_word = fp_cw;
}
