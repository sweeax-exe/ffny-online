/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/*
 * Was the running game changed from outside?
 *
 * The rules, without Windows and without guest memory, so tests/unit/test_integrity_native.py builds them alone;
 * integrity.c feeds them. Three findings are evidence of a write or a hook, not of a program that merely runs:
 *
 *   memory  the fighters' health and meters changed while no game code ran (between the last step of a frame and the
 *           first check of the next), or a bait value that only integrity.c writes changed;
 *   code    the game's own machine code is no longer what the .exe on the disk holds;
 *   clock   the clock functions the game calls run at another speed than Windows' own time page (a speed hack hooks
 *           the functions, the page is read directly).
 */
#ifndef DEFJAM_INTEGRITY_H
#define DEFJAM_INTEGRITY_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define INTEGRITY_SLOTS  8
#define INTEGRITY_FIELDS 4          /* of a fighter's record: health, its maximum, the reserve, the momentum meter */
#define INTEGRITY_BAITS  2

typedef struct {
    int armed;                      /* the values below are those of a moment since when no game code ran */
    int slots;
    uint32_t rec[INTEGRITY_SLOTS][INTEGRITY_FIELDS];
    uint32_t writes;                /* frames in which a value had changed */
    uint32_t baits;                 /* frames in which a bait had changed */
    unsigned fields;                /* which fields, a bit each; bit 7 a bait */
} IntegrityTrap;

/* The frame's game code is done: keep what the records hold. */
static inline void integrity_trap_set(IntegrityTrap *t, const uint32_t rec[][INTEGRITY_FIELDS], int slots)
{
    t->slots = slots < 0 ? 0 : slots > INTEGRITY_SLOTS ? INTEGRITY_SLOTS : slots;
    memcpy(t->rec, rec, sizeof(t->rec[0]) * (size_t)t->slots);
    t->armed = 1;
}

/* A fight is set up: the game's own code fills the records, also while the fight before still counts as running (8-Way
 * clears its further slots before the phase goes back). What was kept or found until then says nothing about this fight. */
static inline void integrity_trap_setup(IntegrityTrap *t)
{
    t->armed = 0;
    t->writes = t->baits = 0;
    t->fields = 0;
}

/* Before the next game code runs: 1 when a value is another one now. */
static inline int integrity_trap_check(IntegrityTrap *t, const uint32_t rec[][INTEGRITY_FIELDS], int slots)
{
    int s, f, hit = 0;
    if (!t->armed) return 0;
    t->armed = 0;
    if (slots != t->slots) return 0;
    for (s = 0; s < slots; s++)
        for (f = 0; f < INTEGRITY_FIELDS; f++)
            if (rec[s][f] != t->rec[s][f]) { t->fields |= 1u << f; hit = 1; }
    if (hit) t->writes++;
    return hit;
}

/* 64-bit FNV-1a over 8 bytes at a time: a block of code. */
static inline uint64_t integrity_hash(const uint8_t *p, size_t n)
{
    uint64_t h = 14695981039346656037ull, w;
    size_t i;
    for (i = 0; i + 8 <= n; i += 8) { memcpy(&w, p + i, 8); h = (h ^ w) * 1099511628211ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

/* A clock against the reference over the same stretch: 1 when it runs more than 5% faster or slower. Stretches under
 * 8 s say nothing: the ticks are 16 ms coarse and a busy PC reads the clocks late. */
static inline int integrity_clock_off(uint64_t ref_ms, uint64_t clock_ms)
{
    if (ref_ms < 8000) return 0;
    return clock_ms * 100 > ref_ms * 105 || clock_ms * 100 < ref_ms * 95;
}

/* The program a file's version text names ("" fields allowed), whatever the file is called now; NULL for none of the
 * known ones. Whole names only: "Cheat Engine 7.5" is one, a game called "The Cheat" is not. */
static inline const char *integrity_known_program(const char *text)
{
    static const char *const known[] = { "Cheat Engine", "Process Hacker", "System Informer", "AutoHotkey", "WeMod", "ArtMoney",
                                         "x64dbg", "x32dbg", "OllyDbg", "NetLimiter" };
    size_t i, k, n;
    for (i = 0; text && i < sizeof(known) / sizeof(known[0]); i++) {
        n = strlen(known[i]);
        for (k = 0; k < n; k++) {
            char a = text[k], b = known[i][k];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
        }
        if (k == n && !((text[n] >= 'a' && text[n] <= 'z') || (text[n] >= 'A' && text[n] <= 'Z'))) return known[i];
    }
    return NULL;
}

/* ---- the running game (integrity.c); nothing on Linux, macOS and under Wine ---- */
/* A reported fight starts: the findings back to zero, the watch thread runs until integrity_match_end or 30 minutes. */
void integrity_match_begin(void);
/* On the game thread (sub_000D75E0): the frame's steps are done / the next frame's first check. */
void integrity_frame_done(void);
/* The game sets a fight up (sub_001A4D90's entry), on the same thread. */
void integrity_fight_setup(void);
void integrity_frame_begin(void);
/* The findings of the running fight, as further fields of the report's "ac" object (each starts with a comma). */
int integrity_json(char *json, int size, int n);
/* Which kinds of findings the running fight has, a bit each (1 values, 2 bait, 4 code, 8 clock); libraries are none. */
unsigned integrity_findings(void);
/* Known tools found by their version text (the file may have another name): calls add for each, "name.exe (Cheat Engine)". */
void integrity_tools(void (*add)(const char *name));

#endif
