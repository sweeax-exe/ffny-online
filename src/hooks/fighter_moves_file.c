/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The own move lists' file (fighter_moves.h), written by setup/ffnycontent/moveset.py: "FMV1", the entry count, a
 * check word of eight bytes, then per fighter four u32 (fighter, coreID, bank, 0), its parameters and its list.
 * And the list of own Blazins, "FBZ1". No game or host state. */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <string.h>
#include "fighter_moves.h"

#define HEAD 16u
#define ENTRY (16u + FM_PARAMS + FM_LIST)

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int fighter_moves_parse(const uint8_t *file, uint32_t size, int i, FighterMoves *out)
{
    uint32_t count;
    const uint8_t *e;
    if (!file || size < HEAD || memcmp(file, "FMV1", 4)) return 0;
    count = rd32(file + 4);
    if (!count || count > FM_MAX_FIGHTERS || size != HEAD + count * ENTRY) return 0;
    if (i < 0) return (int)count;
    if ((uint32_t)i >= count) return 0;
    e = file + HEAD + (uint32_t)i * ENTRY;
    out->fighter = (int)rd32(e);
    out->core = (int)rd32(e + 4);
    out->bank = (int)rd32(e + 8);
    out->params = e + 16;
    out->list = e + 16 + FM_PARAMS;
    return out->core >= 1 && out->core <= FM_CORES && out->bank >= FM_FIRST_BANK && out->bank <= FM_LAST_BANK;
}

int fighter_moves_blazin_entry(const uint8_t *file, uint32_t size, int i)
{
    uint32_t count, k;
    if (!file || size < 12u || size > FM_BLAZIN_LIMIT || memcmp(file, "FBZ1", 4)) return 0;
    count = rd32(file + 4);
    if (!count || count > FM_MAX_FIGHTERS || size != 8u + 4u * count) return 0;
    for (k = 0; k < count; k++)
        if (rd32(file + 8u + 4u * k) > 0x7FFFFFFFu || (k && rd32(file + 8u + 4u * k) <= rd32(file + 4u + 4u * k)))
            return 0;
    if (i < 0) return (int)count;
    return (uint32_t)i < count ? (int)rd32(file + 8u + 4u * (uint32_t)i) : -1;
}

int fighter_moves_blazin_path(int i, char *out, int size)
{
    int n;
    if (i < 0 || i >= FM_MAX_FIGHTERS || size < 1) return 0;
    n = snprintf(out, (size_t)size, "motion\\bz%04d.viv", i);
    return n > 0 && n < size;
}
