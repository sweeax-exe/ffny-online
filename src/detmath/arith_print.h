/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The fingerprint of this computer's arithmetic: every operation the lifted game's code is made of (the toolkit's
 * recomp_types.h helpers, the plain C operators between them, src/detmath), over fixed inputs, one hash a class. Two
 * systems whose hashes are the same compute a fight's steps the same, as far as these operations go; where a class
 * differs, its name says where to look. No game code and no game data is in it.
 *
 * tests/crossplatform/arith_print_main.c prints it, tests/crossplatform/arith_print.txt is what x86-64 prints (Windows
 * and Linux), the Mac's CI job compares, and the test fight's file (src/hooks/fight_check.c) carries it. */
#ifndef ARITH_PRINT_H
#define ARITH_PRINT_H

#ifdef __cplusplus
extern "C" {
#endif

/* Calls `line` with "<class> <16 hex digits>" for each class. The last ones, whose names begin with "nan-", are the bits
 * of NaN results: they follow the processor, not the program (docs/research/arm64-arithmetic.md). */
void arith_print(void (*line)(void *user, const char *text), void *user);

/* Whether an invalid operation (0/0, inf-inf, the root of a negative number: x86 and arm64 give a NaN of other bits)
 * was computed on this thread since the last call. The processor keeps the note by itself; this reads and clears it. */
int arith_invalid_since(void);

#ifdef __cplusplus
}
#endif
#endif
