/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Prints src/detmath/arith_print.c by itself: no game, no dump (tests/crossplatform/arith_print.py builds it). */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <math.h>
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include "arith_print.h"

ptrdiff_t g_xbox_mem_offset;
int g_force_return;
uint32_t g_xbox_code_lo, g_xbox_code_hi;
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_fs_base, g_seh_ebp, g_ebp, g_eflags, g_mxcsr = 0x1F80, g_itail_site;
RECOMP_TLS double g_fp_stack[8];
RECOMP_TLS int g_fp_top, g_df, g_fp_cmp;
RECOMP_TLS uint16_t g_fp_control_word = 0x027F, g_fp_cc;
RECOMP_TLS RecompXmm g_xmm0, g_xmm1, g_xmm2, g_xmm3, g_xmm4, g_xmm5, g_xmm6, g_xmm7;
RECOMP_TLS RecompMmx g_mm0, g_mm1, g_mm2, g_mm3, g_mm4, g_mm5, g_mm6, g_mm7;

static void out(void *user, const char *text) { (void)user; printf("%s\n", text); }
int main(void)
{
    volatile double zero = 0.0, r;
    arith_print(out, NULL);
    r = zero / zero;
    (void)r;
    if (arith_invalid_since() != 1 || arith_invalid_since() != 0) { printf("the note of an invalid operation does not work\n"); return 1; }
    return 0;
}
