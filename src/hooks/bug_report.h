/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Bug reports: the game's log and a picture of the screen, sent to the developers through the
 * account service (server/relay/accounts/reports.go). F9 in the game takes the picture
 * (d3d11_translator.c) and sends both; both shoulder buttons and both triggers of a pad held for two
 * seconds do the same (report_chord.h, pc_ui.cpp). The launcher's "Report a bug" sends the last game
 * session's log. Windows only, like the account service. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Send a report in the background. kind is "picture" (F9) or "crash"; log_path NULL means this
 * session's own log, read a moment later so the draws F9 asked for are in it; picture_path is a
 * 24-bit BMP or NULL. */
void bug_report_send(const char *kind, const char *log_path, const char *picture_path);

/* The same with the player's note from F9's "What's wrong?" box (pc_ui.cpp), NULL or "" for none.
 * Sent as the form field "note": printable ASCII, at most BUG_REPORT_NOTE_MAX characters. */
#define BUG_REPORT_NOTE_MAX 200
void bug_report_send_note(const char *kind, const char *log_path, const char *picture_path, const char *note);

/* F9 in an online match (no box: the fight cannot pause): send now with a note_key, and offer the
 * note after the match (pc_ui.cpp). The toast says so at once. */
void bug_report_send_online(const char *kind, const char *log_path, const char *picture_path);
/* That report, once the service took it: 1 and its id while a note may still follow (two hours). */
int bug_report_note_waiting(char *id, int size);
/* The player let the offer go: no note for it. */
void bug_report_note_drop(void);
/* The note for it (POST /api/report/note, in the background); an empty one drops the offer. */
void bug_report_add_note(const char *note);

/* A line for the screen while a report is on its way and for a few seconds after; 0 otherwise. */
int bug_report_toast(char *out, int size);
int bug_report_busy(void);
/* F9 pressed: 1 to take the picture and send it now, 0 while the last one is under a minute old
 * or still on its way (a toast says so). */
int bug_report_f9(void);
/* The pad's four buttons, before they count as F9: 1 shows "keep holding ...", 0 takes the line away. */
void bug_report_hold_hint(int on);

/* The launcher's "Report a bug": the newest run before this one in which the game itself ran (a start
 * that never left the launcher has nothing to tell). 0 when there is none. */
typedef struct {
    char path[300];
    char when[40];      /* "29 Dec 2026, 09:41" */
    int crashed, froze;
} BugReportSession;
int bug_report_last_session(BugReportSession *out);
/* A log's name as the launcher shows its time ("run-20261229-094113.log.err"); 0 for any other name. */
int bug_report_log_time(const char *name, char *out, int size);

/* After a crash: the previous run's log, when it ended in a crash report and the launcher has not
 * offered it yet (1, path in out). bug_report_crash_seen marks it offered, sent or not. */
int bug_report_last_crash(char *out, int size);
int bug_report_last_was_hang(void);     /* that run froze (the hang watch's mark) rather than crashed */
void bug_report_crash_seen(const char *log_path);

#ifdef __cplusplus
}
#endif
