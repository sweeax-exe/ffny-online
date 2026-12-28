/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The launcher's updater. A signed manifest on the update server names the newest build
 * and its setup; when it is newer than this installation, the launcher offers it, and on
 * yes downloads the setup, checks it against the manifest's SHA-256 and starts it in its
 * update mode (setup/main.cpp --update), which rebuilds the game from the installed game
 * files. The game itself is never downloaded: every PC builds its own from its own dump.
 * See docs/updates.md. */
#ifndef DEFJAM_UPDATER_H
#define DEFJAM_UPDATER_H

#ifdef __cplusplus
extern "C" {
#endif

enum UpdaterState {
    UPDATER_IDLE,           /* not checked yet */
    UPDATER_CHECKING,
    UPDATER_CURRENT,        /* this is the newest build */
    UPDATER_AVAILABLE,      /* a newer build: updater_info */
    UPDATER_DOWNLOADING,    /* updater_progress */
    UPDATER_INSTALLING,     /* the setup builds the new version in the background: updater_progress */
    UPDATER_INSTALLED,      /* done: updater_restart starts it */
    UPDATER_STARTED,        /* (older flow) the setup window runs: close the launcher */
    UPDATER_FAILED          /* updater_message says why; the game still plays */
};

/* Start the newly installed version (its stable launcher) and let this one close. */
void updater_restart(void);

/* Look for an update in the background (once per call; the launcher calls it at start). */
void updater_check(void);

enum UpdaterState updater_state(void);

/* This build's number (config/remaster-version.txt), or 0 if unknown. */
int updater_local_build(void);

/* A beta update is one the team unlocked for this player's account in the admin menu (server docs/admin.md): signed like
 * every update, but asked for with the player's sign-in and downloaded over HTTPS. 1 when the offered build is one. */
int updater_is_beta(void);

/* The build this one plays online as (netplay.c's fingerprint): the second line of config/remaster-version.txt, a lower
 * number, in a beta that meets the players of that public build; otherwise updater_local_build(). Only for a beta whose
 * fights calculate exactly like that build's, or both games desync. */
int updater_online_build(void);

/* Whether the offered beta plays with everyone (1) or only with the same beta (0). */
int updater_beta_with_everyone(void);

/* Beta players applied for it, so a beta installs without asking: the launcher calls this while it shows. It starts the
 * install when a beta is offered and returns 1 while and after a beta installs this way (the launcher then restarts by
 * itself). Two tries per build, counted over restarts; after that the beta is offered with a button like any update, so an
 * install that does not take can not go round and round. */
int updater_beta_auto(void);

/* The newest build everyone on this system gets, 0 while not known or none is out for it. Only this one makes a build outdated for online play: a beta that
 * waits to be installed does not. */
int updater_public_build(void);

/* A build newer than this one that is out for Windows but not for this system (the state is then UPDATER_CURRENT: there is
 * nothing to install); 0 none. Always 0 on Windows. */
int updater_elsewhere_build(void);

/* The offered build: its number, version text and release notes. */
void updater_info(int *build, char *version, int version_size, char *notes, int notes_size);

/* 1 when this copy can update itself (it was installed by setup); 0 for a development
 * checkout, which updates from its source instead. */
int updater_can_install(void);

/* Download the offered setup and start it. */
void updater_install(void);

/* Download progress, 0..1. */
double updater_progress(void);

/* A line for the screen: what happened or went wrong. */
void updater_message(char *text, int size);

/* The step an update is on, for "Step 6 of 8 - Translating the game code": 1 is the download, then
 * the setup's steps (setup/engine.py STAGE_NAMES). Returns 0 (index 0) while no step is known, as
 * with an older setup that does not report its steps. */
int updater_stage(int *index, int *total, char *name, int size);

/* Seconds since the update was started (download included); 0 before. */
int updater_elapsed(void);

/* Bytes of the setup downloaded so far, and its size from the signed manifest. */
int updater_download(unsigned long long *got, unsigned long long *total);

#ifdef __cplusplus
}
#endif

#endif
