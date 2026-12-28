/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The system this game was built for, as the servers know it (docs/crossplay.md; relay/crossplay.go has the same table).
 * Windows says nothing: its HELLO and its questions to the relays are what they always were. The game under Wine or
 * Proton is the Windows one. */
#ifndef FFNY_ONLINE_PLATFORM_H
#define FFNY_ONLINE_PLATFORM_H

#if defined(DEFJAM_XBOX)
#define ONLINE_PLATFORM      4          /* the platform byte of HELLO, STATUS, ROOMLIST, PLAYERLIST and RINGS */
#define ONLINE_PLATFORM_KEY  "xbox"     /* its keys in latest.json: "xbox_build", "xbox_setup", ... */
#define ONLINE_PLATFORM_NAME "Xbox"     /* for the player, and in the User-Agent */
#elif defined(__linux__)
#define ONLINE_PLATFORM      2
#define ONLINE_PLATFORM_KEY  "linux"
#define ONLINE_PLATFORM_NAME "Linux"
#elif defined(__APPLE__)
#define ONLINE_PLATFORM      3
#define ONLINE_PLATFORM_KEY  "mac"
#define ONLINE_PLATFORM_NAME "Mac"
#else
#define ONLINE_PLATFORM      0
#define ONLINE_PLATFORM_KEY  ""         /* the plain keys: "build", "setup", ... */
#define ONLINE_PLATFORM_NAME "Windows"
#endif

#endif
