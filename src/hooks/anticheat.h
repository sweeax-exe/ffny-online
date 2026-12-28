/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/*
 * The facts a signed-in game adds to its online match reports for the anti-cheat (build 37):
 * whether the whole game stood still during the fight (a frozen or suspended process, not the
 * network), how many copies of the game run on the PC, known cheat and freeze tools that run, and a
 * hashed fingerprint of the PC. The account service and the team judge them; the game only reports.
 */
#ifndef DEFJAM_ANTICHEAT_H
#define DEFJAM_ANTICHEAT_H

#include <stdint.h>

/* A fight starts (its "start" report goes out): counters back to zero, the PC looked at once. key names it to the account
 * service (a match's report key, or "towers <run>-<floor>"; "" for a fight it does not know); running says whether that
 * fight still runs. */
void ac_match_begin(const char *key, int (*running)(void));
/* Its last report goes out: nothing more is told on the way (ac_tell). */
void ac_match_end(void);
/* From integrity.c's watch thread, every 2 s: a kind of finding the service does not have yet for the running fight goes to
 * it now (POST /api/matches/notice, build 129) and not only with the fight's report. Blocks for the request. Nothing is
 * shown or logged. */
void ac_tell(void);
/* From the online thread, every pass of its loop: a pass that comes much later than the one before
 * means the whole process stood still (the online thread waits at most 20 ms a pass). */
void ac_net_tick(uint64_t now_ms);
/* Appends ,"ac":{...} for the running fight to json at n and returns the new length; the PC is
 * looked at again first, so a tool started during the fight is seen. */
int ac_json(char *json, int size, int n);
/* Appends ,"hw":{"uuid":"..","system":"..","board":"..","disk":".."},"vm":".." to json at n and returns the new length:
 * hashes of the PC's hardware values (those it has; build 126) and the virtual machine the game runs in, if any. For
 * the account service: with the match reports, at sign-in and when a saved sign-in is checked. Nothing when it does
 * not fit, and nothing on Linux or under Wine. */
int ac_device_json(char *json, int size, int n);
/* The PC fingerprint (the same hash the reports carry as "pc") as 16 bytes, for the relay's one session
 * per PC (build 46); 0 when there is none (no MachineGuid; on Linux no machine-id; macOS). */
int ac_pc_id(uint8_t out[16]);

#endif
