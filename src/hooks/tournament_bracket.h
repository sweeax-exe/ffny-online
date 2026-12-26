/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Tournaments: the account service's answers read into plain records, and where a bracket's matches go on the page.
 * The pure part of the TOURNAMENTS menu (tournament_ui.inc), in C without Windows, sockets or ImGui, so
 * tests/unit/test_tournament_bracket_native.py runs it natively.
 *
 * The text: one record a line, fields separated by TAB, the first field the record's letter. Unknown letters and
 * extra fields are ignored. Nothing in it is trusted: every count, number, length and link is bounded here, text is
 * cut at whole UTF-8 characters and loses control and direction characters. */
#ifndef DEFJAM_TOURNAMENT_BRACKET_H
#define DEFJAM_TOURNAMENT_BRACKET_H

#ifdef __cplusplus
extern "C" {
#endif

#define TB_TOURNEYS 48
#define TB_PLAYERS  160
#define TB_MATCHES  1100
#define TB_GAMES    2048
#define TB_LINES    40
#define TB_NAME     129     /* a player's or tournament's name, bytes with the 0 */

enum TbStatus { TB_ST_NONE = 0, TB_SOON, TB_OPEN, TB_CLOSED, TB_CHECKIN, TB_RUNNING, TB_FINISHED };
enum TbFormat { TB_DOUBLE = 0, TB_SINGLE, TB_ROUNDROBIN };
enum TbMe { TB_ME_NONE = 0, TB_ME_PENDING, TB_ME_ACCEPTED, TB_ME_WAITLIST, TB_ME_DECLINED, TB_ME_CHECKEDIN, TB_ME_OUT, TB_ME_IN };
enum TbSignup { TB_SIGN_NONE = 0, TB_SIGN_HERE, TB_SIGN_STARTGG };
enum TbSide { TB_W = 0, TB_L, TB_F, TB_S, TB_R, TB_H, TB_SIDES };
enum TbState { TB_WAITING = 0, TB_READY, TB_LIVE, TB_CONFIRMED, TB_REPORTED, TB_VOID, TB_BYE };

typedef struct TbTourney {
    long long id;
    int status, format, me, signup;
    long long start, checkin;       /* unix seconds, 0 none */
    int accepted, max, live;
    char name[TB_NAME], host[TB_NAME];
    char banner[17];                /* its picture's version (lower-case hex), "" none */
} TbTourney;

typedef struct TbPlayer {
    long long account;
    int seed, state, place;         /* state: TB_ME_* */
    char name[TB_NAME];
} TbPlayer;

typedef struct TbMatch {
    long long id, acct[2], next_win, next_lose;
    int side, round, pos, best_of, state, score[2], winner, game;    /* winner 0 none, 1 or 2 */
    char label[28], name[2][TB_NAME];
    char relay[12], room[8];
} TbMatch;

typedef struct TbGame { long long match; int no, venue, fighter[2], winner; } TbGame;

typedef struct TbDoc {
    int valid;                      /* a V record of version 1 was there */
    long long now;                  /* the service's clock, unix seconds */
    int tourneys, players, matches, games, lines;
    TbTourney t[TB_TOURNEYS];
    TbPlayer p[TB_PLAYERS];
    TbMatch m[TB_MATCHES];
    TbGame g[TB_GAMES];
    char line[TB_LINES][204];
    int has_info, set_len, top8_len, gf_len, gf_reset, stock_only;
    char region[40], page[200], startgg[200];
} TbDoc;

/* Reads an answer (len bytes) into *out (cleared first). Returns out->valid. */
int tb_parse(const char *text, int len, TbDoc *out);

/* GET /api/me/tournament ("key=value" lines). */
typedef struct TbMine {
    long long match, tournament;
    int state, best_of;             /* TB_READY, TB_LIVE or TB_WAITING (none) */
    char relay[12], name[TB_NAME], round[28], opponent[TB_NAME];
} TbMine;
int tb_parse_mine(const char *text, TbMine *out);
/* A refusal's {"error": "sentence"}: the sentence, "" none. */
void tb_error(const char *text, char *out, int size);

/* The size a PNG file says it has: 1 when data starts as a PNG of at most TB_BANNER_W x TB_BANNER_H (asked before
 * anything decodes it), else 0. */
#define TB_BANNER_W 1024
#define TB_BANNER_H 512
#define TB_BANNER_BYTES (1024 * 1024)
int tb_png_size(const unsigned char *data, int len, int *w, int *h);

/* ---- the bracket's picture: boxes in the page's units, from 0, 0 ---- */
#define TB_BOX_W  150.0f
#define TB_BOX_H  36.0f
#define TB_COL    180.0f            /* one round to the next */
#define TB_ROW    46.0f             /* one match to the next */
#define TB_HEAD_H 30.0f         /* the titles' room over a side's first row */
#define TB_GAP    22.0f             /* between the winners and the losers */
#define TB_HEADS  96

typedef struct TbBox { int match; int side, col; float x, y; } TbBox;
typedef struct TbLink { int from, to; } TbLink;     /* boxes */
typedef struct TbHead { int match, side; float x, y0, y1; } TbHead;     /* a round's title (its first match's label): over the column, y0..y1 its section */
typedef struct TbLayout {
    int n, links, heads;
    TbBox box[TB_MATCHES];
    TbLink link[TB_MATCHES];
    TbHead head[TB_HEADS];
    float w, h;
} TbLayout;

/* Lays the matches out: winners, losers under them and the grand final after both, one column a round, every match
 * level with the middle of the two that feed it; a round robin and hand-made matches as columns without lines. Byes
 * (and a grand final reset that was not needed) are left out. Any input gives boxes that do not overlap. */
void tb_layout(const TbDoc *d, TbLayout *out);
/* The box of match id, -1 none. */
int tb_box_of(const TbDoc *d, const TbLayout *l, long long id);
/* Where the stick goes from box `cur`: right along the winner's way, left to the feeding match, up and down the
 * column, else the nearest box that way. `cur` when there is none. */
int tb_move(const TbDoc *d, const TbLayout *l, int cur, int dx, int dy);
/* The box the page opens on: `me`'s open match, the first live one, `me`'s next one, the first ready one, the last
 * decided one, else the first. -1 without boxes. */
int tb_start(const TbDoc *d, const TbLayout *l, long long me);
/* `me`'s match that is ready or live (its index), -1 none. */
int tb_open_match(const TbDoc *d, long long me);
/* Matches and games won and lost by `account` in decided matches (a round robin's table). */
void tb_record(const TbDoc *d, long long account, int *w, int *l, int *gw, int *gl);

#ifdef __cplusplus
}
#endif

#endif
