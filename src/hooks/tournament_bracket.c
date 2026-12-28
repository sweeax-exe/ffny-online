/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The tournaments' answers and the bracket's layout (tournament_bracket.h). */
#include "tournament_bracket.h"

#include <math.h>
#include <string.h>

/* ---- reading ---------------------------------------------------------------------------------- */

typedef struct Span { const char *p; int n; } Span;
#define FIELDS 24

/* Copies text into out (size bytes with the 0): whole UTF-8 characters only, no control, zero-width or direction
 * characters; a broken byte becomes '?'. */
static void put_text(char *out, int size, Span s)
{
    int i = 0, o = 0;
    while (i < s.n) {
        unsigned char c = (unsigned char)s.p[i];
        int len = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0, k;
        unsigned cp = c;
        if (len > 1) {
            cp = c & (0x7Fu >> len);
            if (i + len > s.n) len = 0;
            for (k = 1; k < len; k++) {
                unsigned char d = (unsigned char)s.p[i + k];
                if ((d & 0xC0) != 0x80) { len = 0; break; }
                cp = cp << 6 | (d & 0x3Fu);
            }
            if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp < 0xE000)) len = 0;
        }
        if (!len) {
            if (o + 1 >= size) break;
            out[o++] = '?';
            i++;
            continue;
        }
        if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) ||
            (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF) { i += len; continue; }
        if (o + len >= size) break;
        memcpy(out + o, s.p + i, (size_t)len);
        o += len;
        i += len;
    }
    out[o] = 0;
}

static long long num(Span s)
{
    long long v = 0;
    int i = 0, neg = 0;
    if (s.n && s.p[0] == '-') { neg = 1; i = 1; }
    for (; i < s.n && s.p[i] >= '0' && s.p[i] <= '9'; i++) {
        if (v > 99999999999999999LL) return neg ? -v : v;
        v = v * 10 + (s.p[i] - '0');
    }
    return neg ? -v : v;
}

static int num_in(Span s, int lo, int hi)
{
    long long v = num(s);
    return v < lo ? lo : v > hi ? hi : (int)v;
}

static long long id_of(Span s) { long long v = num(s); return v > 0 ? v : 0; }

static int is(Span s, const char *w) { return s.n == (int)strlen(w) && !memcmp(s.p, w, (size_t)s.n); }

static int word(Span s, const char *const *list, int n, int other)
{
    int i;
    for (i = 0; i < n; i++) if (is(s, list[i])) return i;
    return other;
}

/* Letters and digits only (a relay's id, a room code): anything else gives "". */
static void put_code(char *out, int size, Span s)
{
    int i;
    out[0] = 0;
    if (s.n >= size) return;
    for (i = 0; i < s.n; i++) {
        char c = s.p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-')) { out[0] = 0; return; }
        out[i] = c;
    }
    out[s.n] = 0;
}

/* A web address: printable ASCII only. */
static void put_url(char *out, int size, Span s)
{
    int i;
    out[0] = 0;
    if (s.n >= size || s.n < 8 || (memcmp(s.p, "http://", 7) && memcmp(s.p, "https://", 8))) return;
    for (i = 0; i < s.n; i++) if ((unsigned char)s.p[i] <= 0x20 || (unsigned char)s.p[i] >= 0x7F) return;
    memcpy(out, s.p, (size_t)s.n);
    out[s.n] = 0;
}

static const char *const k_status[] = { "", "soon", "open", "closed", "checkin", "running", "finished" };
static const char *const k_format[] = { "double", "single", "roundrobin" };
static const char *const k_me[] = { "", "pending", "accepted", "waitlist", "declined", "checkedin", "out", "in" };
static const char *const k_signup[] = { "none", "here", "startgg" };
static const char *const k_state[] = { "waiting", "ready", "live", "confirmed", "reported", "void", "bye" };

int tb_parse(const char *text, int len, TbDoc *d)
{
    const char *p = text, *end = text + (len > 0 ? len : 0);
    memset(d, 0, sizeof(*d));
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p)), *stop = nl ? nl : end, *q = p;
        Span f[FIELDS] = { { 0, 0 } };
        int n = 0, i;
        if (stop > p && stop[-1] == '\r') stop--;
        for (i = 0; i < FIELDS; i++) f[i].p = stop;
        while (n < FIELDS) {
            const char *tab = q < stop ? memchr(q, '\t', (size_t)(stop - q)) : NULL;
            f[n].p = q;
            f[n].n = (int)((tab ? tab : stop) - q);
            n++;
            if (!tab) break;
            q = tab + 1;
        }
        p = nl ? nl + 1 : end;
        if (f[0].n != 1) continue;
        switch (f[0].p[0]) {
        case 'V':
            d->valid = num(f[1]) == 1;
            d->now = id_of(f[2]);
            break;
        case 'T': {
            TbTourney *t;
            if (n < 12 || d->tourneys >= TB_TOURNEYS || !id_of(f[1])) break;
            t = &d->t[d->tourneys++];
            t->id = id_of(f[1]);
            t->status = word(f[2], k_status, 7, TB_CLOSED);
            t->start = id_of(f[3]);
            t->accepted = num_in(f[4], 0, 9999);
            t->max = num_in(f[5], 0, 9999);
            t->format = word(f[6], k_format, 3, TB_DOUBLE);
            t->me = word(f[7], k_me, 8, TB_ME_NONE);
            t->live = num_in(f[8], 0, 999);
            t->signup = word(f[9], k_signup, 3, TB_SIGN_NONE);
            t->checkin = id_of(f[10]);
            put_text(t->name, sizeof(t->name), f[11]);
            put_text(t->host, sizeof(t->host), f[12]);
            put_code(t->banner, sizeof(t->banner), f[13]);
            if (strspn(t->banner, "0123456789abcdef") != strlen(t->banner)) t->banner[0] = 0;
            break;
        }
        case 'I':
            d->has_info = 1;
            d->set_len = num_in(f[1], 0, 99);
            d->top8_len = num_in(f[2], 0, 99);
            d->gf_len = num_in(f[3], 0, 99);
            d->gf_reset = num(f[4]) != 0;
            d->stock_only = num(f[5]) != 0;
            put_text(d->region, sizeof(d->region), f[6]);
            put_url(d->page, sizeof(d->page), f[7]);
            put_url(d->startgg, sizeof(d->startgg), f[8]);
            break;
        case 'D':
            if (d->lines < TB_LINES) { put_text(d->line[d->lines], sizeof(d->line[0]), f[1]); d->lines++; }
            break;
        case 'P': {
            TbPlayer *e;
            if (n < 6 || d->players >= TB_PLAYERS) break;
            e = &d->p[d->players++];
            e->account = id_of(f[1]);
            e->seed = num_in(f[2], 0, 9999);
            e->state = word(f[3], k_me, 8, TB_ME_NONE);
            e->place = num_in(f[4], 0, 9999);
            put_text(e->name, sizeof(e->name), f[5]);
            break;
        }
        case 'M': {
            TbMatch *m;
            const char *side;
            if (n < 13 || d->matches >= TB_MATCHES || !id_of(f[1]) || f[2].n != 1) break;
            side = strchr("WLFSRH", f[2].p[0]);
            if (!side || !*side) break;
            m = &d->m[d->matches++];
            m->id = id_of(f[1]);
            m->side = (int)(side - "WLFSRH");
            m->round = num_in(f[3], 1, 255);
            m->pos = num_in(f[4], 1, 99999);
            put_text(m->label, sizeof(m->label), f[5]);
            m->best_of = num_in(f[6], 0, 99);
            m->state = word(f[7], k_state, 7, TB_WAITING);
            m->acct[0] = id_of(f[8]);
            m->acct[1] = id_of(f[9]);
            put_text(m->name[0], sizeof(m->name[0]), f[10]);
            put_text(m->name[1], sizeof(m->name[1]), f[11]);
            m->score[0] = num_in(f[12], 0, 99);
            m->score[1] = num_in(f[13], 0, 99);
            m->winner = num_in(f[14], 0, 2);
            m->next_win = id_of(f[15]);
            m->next_lose = id_of(f[16]);
            put_code(m->relay, sizeof(m->relay), f[17]);
            put_code(m->room, sizeof(m->room), f[18]);
            m->game = num_in(f[19], 0, 99);
            break;
        }
        case 'G': {
            TbGame *g;
            if (n < 7 || d->games >= TB_GAMES) break;
            g = &d->g[d->games++];
            g->match = id_of(f[1]);
            g->no = num_in(f[2], 0, 99);
            g->venue = num_in(f[3], 0, 255);
            g->fighter[0] = num_in(f[4], -1, 99999);
            g->fighter[1] = num_in(f[5], -1, 99999);
            g->winner = num_in(f[6], 0, 2);
            break;
        }
        default: break;
        }
    }
    return d->valid;
}

int tb_parse_mine(const char *text, TbMine *out)
{
    const char *p = text;
    memset(out, 0, sizeof(*out));
    while (p && *p) {
        const char *nl = strchr(p, '\n'), *stop = nl ? nl : p + strlen(p), *eq = memchr(p, '=', (size_t)(stop - p));
        if (eq) {
            Span k = { p, (int)(eq - p) }, v = { eq + 1, (int)(stop - eq - 1) };
            if (v.n && v.p[v.n - 1] == '\r') v.n--;
            if (is(k, "match")) out->match = id_of(v);
            else if (is(k, "state")) out->state = is(v, "ready") ? TB_READY : is(v, "live") ? TB_LIVE : TB_WAITING;
            else if (is(k, "relay")) put_code(out->relay, sizeof(out->relay), v);
            else if (is(k, "tournament")) out->tournament = id_of(v);
            else if (is(k, "name")) put_text(out->name, sizeof(out->name), v);
            else if (is(k, "round")) put_text(out->round, sizeof(out->round), v);
            else if (is(k, "opponent")) put_text(out->opponent, sizeof(out->opponent), v);
            else if (is(k, "bestof")) out->best_of = num_in(v, 0, 99);
            else if (is(k, "noshow")) out->noshow = num_in(v, 0, 7200);
        }
        p = nl ? nl + 1 : NULL;
    }
    return out->match > 0;
}

int tb_note_step(TbNote *n, unsigned long long now, const TbMine *mine, long long left_ms, long long inside, int hidden, int *rang)
{
    int late;
    *rang = 0;
    if (mine->match <= 0 || (mine->state != TB_READY && mine->state != TB_LIVE)) {     /* decided, or none */
        memset(n, 0, sizeof(*n));
        return TB_NOTE_NONE;
    }
    if (n->match != mine->match) {
        memset(n, 0, sizeof(*n));
        n->match = mine->match;
    }
    if (inside == n->match) {       /* in it. Out of its room again before it is decided: the line, and one reminder */
        n->told = n->entered = 1;
        n->reminded = 0;
        n->until = n->open_at = 0;
        return TB_NOTE_NONE;
    }
    if (mine->state != TB_LIVE) n->open_at = 0;
    else if (!n->open_at) n->open_at = now;
    late = left_ms >= 0 ? left_ms <= TB_NOTE_LATE_S * 1000LL : n->open_at && now - n->open_at >= TB_NOTE_OPEN_MS;
    if (hidden) return TB_NOTE_NONE;
    if (!n->told || (late && !n->reminded && now >= n->until)) {
        n->told = 1;
        if (late) n->reminded = 1;  /* a first notice this late is the reminder too */
        n->until = now + TB_NOTE_MS;
        *rang = 1;
    }
    return now < n->until ? TB_NOTE_BOX : TB_NOTE_LINE;
}

int tb_mine_every(const TbDoc *list, long long now, int *soon)
{
    int i, every = 0;
    *soon = 0;
    for (i = 0; i < list->tourneys; i++) {
        const TbTourney *t = &list->t[i];
        int runs = t->status == TB_RUNNING || t->status == TB_CHECKIN;
        int in = t->me == TB_ME_ACCEPTED || t->me == TB_ME_CHECKEDIN || t->me == TB_ME_IN;
        if (t->status == TB_FINISHED || t->me == TB_ME_NONE || t->me == TB_ME_DECLINED) continue;
        if (runs || t->start - now < 1800) *soon = 1;
        if (in && runs) every = 10000;
        /* before the start, and out of the bracket: the host may still make them a match by hand */
        else if ((in || t->me == TB_ME_OUT) && !every) every = 30000;
    }
    return every;
}

void tb_error(const char *text, char *out, int size)
{
    const char *k = text ? strstr(text, "\"error\"") : NULL, *q;
    char raw[256];
    int n = 0;
    Span s;
    if (size <= 0) return;
    out[0] = 0;
    q = k ? strchr(k + 7, '"') : NULL;
    if (!q) return;
    for (q++; *q && *q != '"' && n < (int)sizeof(raw); q++) {
        if (*q == '\\' && q[1]) {
            q++;
            if (*q == 'u') {    /* the service writes only < > & this way */
                int j, v = 0;
                for (j = 1; j <= 4; j++) {
                    char c = q[j];
                    int h = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
                    if (h < 0) return;
                    v = v * 16 + h;
                }
                q += 4;
                raw[n++] = v >= 0x20 && v < 0x7F ? (char)v : '?';
                continue;
            }
            raw[n++] = *q == 'n' || *q == 't' || *q == 'r' ? ' ' : *q;
            continue;
        }
        raw[n++] = *q;
    }
    s.p = raw;
    s.n = n;
    put_text(out, size, s);
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
}

int tb_png_size(const unsigned char *d, int len, int *w, int *h)
{
    static const unsigned char sig[16] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
    unsigned pw, ph;
    if (!d || len < 45 || len > TB_BANNER_BYTES || memcmp(d, sig, sizeof(sig))) return 0;
    pw = (unsigned)d[16] << 24 | (unsigned)d[17] << 16 | (unsigned)d[18] << 8 | d[19];
    ph = (unsigned)d[20] << 24 | (unsigned)d[21] << 16 | (unsigned)d[22] << 8 | d[23];
    if (!pw || !ph || pw > TB_BANNER_W || ph > TB_BANNER_H) return 0;
    *w = (int)pw;
    *h = (int)ph;
    return 1;
}

/* ---- layout ----------------------------------------------------------------------------------- */

static int index_of(const TbDoc *d, long long id)
{
    int i;
    if (id <= 0) return -1;
    for (i = 0; i < d->matches; i++) if (d->m[i].id == id) return i;
    return -1;
}

static int hidden(const TbMatch *m)
{
    return m->state == TB_BYE || (m->state == TB_VOID && m->side == TB_F);
}

typedef struct Work {
    int first[TB_MATCHES], next[TB_MATCHES];    /* the shown matches of the same side that feed match i, by position */
    int to[TB_MATCHES];                         /* the shown match i's winner goes to, -1 none */
    int box[TB_MATCHES];                        /* match -> box, -1 */
    unsigned char seen[TB_MATCHES];
    int order[TB_MATCHES];
} Work;

static int before(const TbMatch *a, const TbMatch *b)
{
    if (a->round != b->round) return a->round < b->round;
    if (a->pos != b->pos) return a->pos < b->pos;
    return a->id < b->id;
}

/* The row of match i: the middle of the matches that feed it, else the next free row. */
static float place(const TbDoc *d, Work *w, float *row, int i, float *slot, int depth)
{
    float lo = 0, hi = 0;
    int c, got = 0;
    w->seen[i] = 1;
    for (c = w->first[i]; c >= 0; c = w->next[c]) {
        float y;
        if (w->seen[c] || depth > 40) continue;
        y = place(d, w, row, c, slot, depth + 1);
        if (!got || y < lo) lo = y;
        if (!got || y > hi) hi = y;
        got = 1;
    }
    if (got) row[i] = (lo + hi) / 2;
    else { row[i] = *slot; *slot += 1; }
    return row[i];
}

/* One side's matches from column col0 and height y0 (its titles first): returns the rows it took. */
static float side_out(const TbDoc *d, TbLayout *o, Work *w, float *row, int side, int col0, float y0, int tree, int *cols)
{
    int list[TB_MATCHES], n = 0, i, k, col = col0 - 1, last_round = -1, h0 = o->heads;
    float slot = 0, rows = 0, prev = 0;
    for (i = 0; i < d->matches; i++) if (d->m[w->order[i]].side == side && !hidden(&d->m[w->order[i]])) list[n++] = w->order[i];
    *cols = 0;
    if (!n) return 0;
    if (tree) {
        for (k = n - 1; k >= 0; k--) {      /* the last round first; within it from the top */
            int r = d->m[list[k]].round, a = k;
            while (a > 0 && d->m[list[a - 1]].round == r) a--;
            for (i = a; i <= k; i++) if (!w->seen[list[i]]) place(d, w, row, list[i], &slot, 0);
            k = a;
        }
    }
    for (k = 0; k < n; k++) {
        const TbMatch *m = &d->m[list[k]];
        TbBox *b = &o->box[o->n];
        int fresh = side == TB_H ? k % 7 == 0 : m->round != last_round;
        float r;
        if (fresh) {
            col++;
            last_round = m->round;
            prev = -1;
            if (tree) {     /* this round from the top: by row, not by position (odd links) */
                int e = k, x, y;
                while (e + 1 < n && d->m[list[e + 1]].round == m->round) e++;
                for (x = k + 1; x <= e; x++)
                    for (y = x; y > k && row[list[y]] < row[list[y - 1]]; y--) { int t = list[y]; list[y] = list[y - 1]; list[y - 1] = t; }
                m = &d->m[list[k]];
            }
            if (o->heads < TB_HEADS) {
                TbHead *h = &o->head[o->heads++];
                h->match = list[k];
                h->side = side;
                h->x = col * TB_COL;
                h->y0 = y0;
            }
        }
        r = tree ? row[list[k]] : prev + 1;
        if (r < prev + 1) r = prev + 1;     /* never two on one spot */
        prev = r;
        if (r + 1 > rows) rows = r + 1;
        b->match = list[k];
        b->side = side;
        b->col = col;
        b->x = col * TB_COL;
        b->y = y0 + TB_HEAD_H + r * TB_ROW;
        w->box[list[k]] = o->n++;
    }
    *cols = col - col0 + 1;
    for (i = h0; i < o->heads; i++) o->head[i].y1 = y0 + TB_HEAD_H + rows * TB_ROW;
    return rows;
}

void tb_layout(const TbDoc *d, TbLayout *o)
{
    Work w;
    float row[TB_MATCHES], y = 0, mid = -1, top;
    int i, j, cols = 0, c = 0, s;
    o->n = o->links = o->heads = 0;
    o->w = o->h = 0;
    for (i = 0; i < d->matches; i++) { w.first[i] = w.next[i] = w.to[i] = w.box[i] = -1; w.seen[i] = 0; row[i] = 0; }
    /* by round and position (shell sort: up to TB_MATCHES of them) */
    for (i = 0; i < d->matches; i++) w.order[i] = i;
    for (s = d->matches / 2; s > 0; s /= 2)
        for (i = s; i < d->matches; i++)
            for (j = i; j >= s && before(&d->m[w.order[j]], &d->m[w.order[j - s]]); j -= s) {
                int t = w.order[j]; w.order[j] = w.order[j - s]; w.order[j - s] = t;
            }
    /* who feeds whom, past the byes left out; the last by position first, so each list comes out in order */
    for (i = d->matches - 1; i >= 0; i--) {
        int k = w.order[i], to = index_of(d, d->m[k].next_win), hops = 0;
        if (hidden(&d->m[k])) continue;
        while (to >= 0 && hidden(&d->m[to]) && hops++ < 16) to = index_of(d, d->m[to].next_win);
        if (to < 0 || to == k || hidden(&d->m[to])) continue;
        w.to[k] = to;
        if (d->m[to].side == d->m[k].side && d->m[to].round > d->m[k].round) { w.next[k] = w.first[to]; w.first[to] = k; }
    }
    for (s = TB_W; s <= TB_L; s++) {
        float rows = side_out(d, o, &w, row, s, 0, y, 1, &c);
        if (rows > 0) y += TB_HEAD_H + rows * TB_ROW + TB_GAP;
        if (c > cols) cols = c;
    }
    if (side_out(d, o, &w, row, TB_S, cols, 0, 1, &c) > 0) cols += c;
    /* the grand final after both, level with the winners' last match */
    for (i = 0; i < o->n; i++) if (o->box[i].side == TB_W || (o->box[i].side == TB_S && mid < 0)) mid = o->box[i].y;
    top = mid >= 0 ? mid - TB_HEAD_H : 0;
    side_out(d, o, &w, row, TB_F, cols, top, 0, &c);
    for (s = TB_R; s <= TB_H; s++) {
        float below = 0;
        for (i = 0; i < o->n; i++) if (o->box[i].y + TB_BOX_H + TB_GAP > below) below = o->box[i].y + TB_BOX_H + TB_GAP;
        side_out(d, o, &w, row, s, 0, below, 0, &c);
    }
    for (i = 0; i < o->n; i++) {
        const TbBox *b = &o->box[i];
        int to = w.to[b->match];
        if (b->x + TB_BOX_W > o->w) o->w = b->x + TB_BOX_W;
        if (b->y + TB_BOX_H > o->h) o->h = b->y + TB_BOX_H;
        if (to >= 0 && w.box[to] >= 0 && o->box[w.box[to]].col > b->col) {
            o->link[o->links].from = i;
            o->link[o->links++].to = w.box[to];
        }
    }
}

int tb_box_of(const TbDoc *d, const TbLayout *l, long long id)
{
    int i;
    if (id <= 0) return -1;
    for (i = 0; i < l->n; i++) if (d->m[l->box[i].match].id == id) return i;
    return -1;
}

int tb_move(const TbDoc *d, const TbLayout *l, int cur, int dx, int dy)
{
    int i, best = -1;
    float score = 0;
    const TbBox *a;
    (void)d;
    if (cur < 0 || cur >= l->n || (!dx && !dy)) return cur;
    a = &l->box[cur];
    if (dx > 0) for (i = 0; i < l->links; i++) if (l->link[i].from == cur) return l->link[i].to;
    if (dx < 0) {       /* the upper one of the two */
        for (i = 0; i < l->links; i++)
            if (l->link[i].to == cur && (best < 0 || l->box[l->link[i].from].y < l->box[best].y)) best = l->link[i].from;
        if (best >= 0) return best;
    }
    for (i = 0; i < l->n; i++) {
        const TbBox *b = &l->box[i];
        float ahead = dx ? (b->x - a->x) * dx : (b->y - a->y) * dy, aside = dx ? fabsf(b->y - a->y) : fabsf(b->x - a->x), s;
        if (ahead < 1) continue;
        s = dx ? ahead + aside * 2 : ahead + aside * 6;     /* up and down stay in the column where they can */
        if (best < 0 || s < score) { best = i; score = s; }
    }
    return best < 0 ? cur : best;
}

int tb_open_match(const TbDoc *d, long long me)
{
    int i, ready = -1;
    if (me <= 0) return -1;
    for (i = 0; i < d->matches; i++) {
        const TbMatch *m = &d->m[i];
        if (m->acct[0] != me && m->acct[1] != me) continue;
        if (m->state == TB_LIVE) return i;
        if (m->state == TB_READY && ready < 0) ready = i;
    }
    return ready;
}

int tb_start(const TbDoc *d, const TbLayout *l, long long me)
{
    int i, live = -1, next = -1, ready = -1, done = -1, open = tb_open_match(d, me);
    if (l->n <= 0) return -1;
    if (open >= 0 && (i = tb_box_of(d, l, d->m[open].id)) >= 0) return i;
    for (i = 0; i < l->n; i++) {
        const TbMatch *m = &d->m[l->box[i].match];
        if (m->state == TB_LIVE && live < 0) live = i;
        if (m->state == TB_WAITING && me > 0 && (m->acct[0] == me || m->acct[1] == me) && next < 0) next = i;
        if (m->state == TB_READY && ready < 0) ready = i;
        if (m->state == TB_CONFIRMED && (done < 0 || l->box[i].col >= l->box[done].col)) done = i;
    }
    return live >= 0 ? live : next >= 0 ? next : ready >= 0 ? ready : done >= 0 ? done : 0;
}

void tb_record(const TbDoc *d, long long account, int *w, int *l, int *gw, int *gl)
{
    int i;
    *w = *l = *gw = *gl = 0;
    if (account <= 0) return;
    for (i = 0; i < d->matches; i++) {
        const TbMatch *m = &d->m[i];
        int s = m->acct[0] == account ? 0 : m->acct[1] == account ? 1 : -1;
        if (s < 0 || m->state != TB_CONFIRMED || !m->winner) continue;
        if (m->winner - 1 == s) ++*w; else ++*l;
        *gw += m->score[s];
        *gl += m->score[1 - s];
    }
}
