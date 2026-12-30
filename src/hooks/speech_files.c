/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* A speech file that is not there (docs/research/missing-speech-files.md; crash b6e30a of build 130, 2026-12-28).
 *
 * The entrance and victory lines (speech\streams\intro|extro\NNN.asf: sub_00038440, sub_0003C400) are ordered into the
 * audio code's work buffer ([0x33E9E4], 0x96000 bytes, the same for the shops' lines and the music's overlays) with
 * sub_0001ADD0. A file that is not there is reported like one that was read: "done", the buffer's address, size 0, and
 * the size is asked for by nobody. sub_00034CF0 / 00034E10 then played what the buffer still held. The player
 * (sub_001E7CD0) walks a stream's blocks to its end block, with no limit: over the end of an older, longer line, whose
 * rear part the other fighter's line had been read over, it ran out of memory.
 *
 * The game knows a line that did not come (no address: nothing is played, the fight goes on), it only never gets that
 * answer. It does now, for a file that is missing or cut off. And nothing is played that has no end in the buffer.
 * RECOMP_SPEECH_FILES=game: as the game has it (to compare). */
#include "speech_files.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef SPEECH_FILES_RULES_ONLY         /* tests/unit/test_speech_files.py */
#include "recomp/gen/recomp_types.h"
#endif

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int speech_stream_whole(const uint8_t *p, size_t n)
{
    size_t at = 0;
    if (!p || n < 8 || memcmp(p, "SCHl", 4)) return 0;
    while (n - at >= 8) {
        uint32_t len = le32(p + at + 4);
        if (len < 8 || len > n - at) return 0;
        if (!memcmp(p + at, "SCEl", 4)) return 1;
        at += len;
    }
    return 0;
}

int speech_voice_plausible(int voice)
{
    return voice == -1 || (voice >= 0 && voice < 100) || (voice >= 500 && voice < 600);
}

#ifndef SPEECH_FILES_RULES_ONLY
extern void sub_0001AA10(void);

#define LOAD_TABLE      0x003319A0u     /* 32 x 0x14: +0 the request, +0x12 "into the caller's buffer" */
#define LOAD_TABLE_N    32u
#define LOAD_OBJ        0x003C9100u     /* the load objects, 0x30 each, and [0x3C90FC], how many */
#define LOAD_OBJ_N      0x003C90FCu
#define OBJ_SIZE        0x08u           /* bytes read */
#define OBJ_AT          0x2Cu           /* the buffer's address plus the bytes read */
#define WORK_BUFFER     0x0033E9E4u
#define WORK_BUFFER_SIZE 0x96000u

static int as_the_game(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_SPEECH_FILES");
        on = e && !strcmp(e, "game");
    }
    return on;
}

/* What is left of the work buffer from va on; 0 when va is not in it. */
static uint32_t work_buffer_room(uint32_t va)
{
    uint32_t lo = MEM32(WORK_BUFFER);
    return lo >= 0x10000u && va >= lo && va - lo < WORK_BUFFER_SIZE ? WORK_BUFFER_SIZE - (va - lo) : 0;
}

/* sub_0001AA10 (cdecl (request); on whichever thread ended the load): sub_001E69D0 in it hands the entry the object's
 * address less the bytes read. With both at 0 the entry says "done, nothing there". */
void speech_load_done(void)
{
    static unsigned told;
    uint32_t request = MEM32(g_esp + 4u), i, obj, size, room;
    if (!as_the_game() && request >= 0x100u && (request & 0xFFu) < MEM32(LOAD_OBJ_N)) {
        obj = MEM32(LOAD_OBJ) + (request & 0xFFu) * 0x30u;
        for (i = 0; i < LOAD_TABLE_N && MEM32(LOAD_TABLE + i * 0x14u) != request; i++) {}
        if (i < LOAD_TABLE_N && MEM8(LOAD_TABLE + i * 0x14u + 0x12u) && MEM32(obj) == request) {
            size = MEM32(obj + OBJ_SIZE);
            room = work_buffer_room(MEM32(obj + OBJ_AT) - size);
            if (room && (!size || (size >= 4u && !memcmp((const void *)XBOX_PTR(MEM32(obj + OBJ_AT) - size), "SCHl", 4) &&
                                   !speech_stream_whole((const uint8_t *)XBOX_PTR(MEM32(obj + OBJ_AT) - size),
                                                        size < room ? size : room)))) {
                if (told++ < 20)
                    fprintf(stderr, "[SPEECH] a file for the audio code's buffer (at +%X) is %s: nothing is played\n",
                            WORK_BUFFER_SIZE - room, size ? "cut off" : "not there");
                MEM32(obj + OBJ_AT) = 0;
                MEM32(obj + OBJ_SIZE) = 0;
            }
        }
    }
    sub_0001AA10();
}

int speech_may_play(uint32_t ptr)
{
    static unsigned told;
    uint32_t room = work_buffer_room(ptr);
    if (as_the_game() || !room || speech_stream_whole((const uint8_t *)XBOX_PTR(ptr), room)) return 1;
    if (told++ < 20) fprintf(stderr, "[SPEECH] no whole line at %08X (+%X): not played\n", ptr, WORK_BUFFER_SIZE - room);
    return 0;
}
#endif
