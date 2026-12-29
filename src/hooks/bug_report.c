/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/*
 * Bug reports. Players found it hard to find and attach the right run-....log.err, and a log
 * alone cannot show a wrong picture, so F9 in the game sends both: this session's log and the
 * picture F9 just took, as multipart/form-data to POST /api/report on the account service.
 * The answer is a short id the toast shows, so a player can name the report in a ticket.
 *
 * Without a keyboard: a pad's four shoulder buttons held for two seconds are F9 (report_chord.h), and the
 * launcher's "Report a bug" sends the log of the last game session, without a picture (kind "session").
 *
 * What leaves the PC: the log, cut to its first 512 KB and last 2.5 MB if it is longer, with the
 * Windows user folder blanked; the picture as a PNG; the build number; and, from F9, the one line
 * the player may write in the box that asks what is wrong (pc_ui.cpp). The privacy page
 * (accounts/server.go) says the same.
 */
#include "bug_report.h"
#include "pc_content.h"

#if defined(_WIN32) || DEFJAM_ONLINE_POSIX
#include "account.h"
#include "updater.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#else
/* Linux and macOS: the log is the file stderr goes to, the home folder is $HOME; the rest is the
 * runtime's Win32 file calls (win32_compat.h) and online_posix.h. */
#include "host.h"
#include "online_posix.h"
#include <unistd.h>
static DWORD GetEnvironmentVariableA(const char *name, char *out, DWORD size)
{
    const char *v = getenv(name);
    if (!v || !*v || strlen(v) >= size) return 0;
    snprintf(out, size, "%s", v);
    return (DWORD)strlen(out);
}
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include "../../tools/xboxrecomp/src/nv2a/stb/stb_image_write.h"

#define LOG_HEAD (512 << 10)
#define LOG_TAIL (2560 << 10)
#define TOAST_MS 8000
#define COOLDOWN_MS 60000

typedef struct { char *p; size_t n, cap; } Buf;

static int put(Buf *b, const void *data, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 1 << 16;
        char *p;
        while (cap < b->n + n) cap *= 2;
        if (!(p = (char *)realloc(b->p, cap))) return 0;
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
    return 1;
}

static int puts_(Buf *b, const char *s) { return put(b, s, strlen(s)); }

static void png_out(void *ctx, void *data, int n) { put((Buf *)ctx, data, (size_t)n); }

static SRWLOCK s_lock = SRWLOCK_INIT;
static char s_toast[160];
static ULONGLONG s_toast_until;    /* 0: shown while sending */
static volatile LONG s_busy;

static void set_toast(const char *text, int lasting)
{
    AcquireSRWLockExclusive(&s_lock);
    snprintf(s_toast, sizeof(s_toast), "%s", text);
    s_toast_until = lasting ? GetTickCount64() + TOAST_MS : 0;
    ReleaseSRWLockExclusive(&s_lock);
}

int bug_report_toast(char *out, int size)
{
    int on;
    AcquireSRWLockShared(&s_lock);
    on = s_toast[0] && (!s_toast_until || GetTickCount64() < s_toast_until);
    if (on) snprintf(out, size, "%s", s_toast);
    ReleaseSRWLockShared(&s_lock);
    return on;
}

/* Replace every case-insensitive occurrence of what with by, in place (by is not longer). */
static size_t blank(char *s, size_t n, const char *what, const char *by)
{
    size_t wl = strlen(what), bl = strlen(by), i = 0, o = 0;
    if (wl < 4 || bl > wl) return n;
    while (i < n) {
        if (i + wl <= n && _strnicmp(s + i, what, wl) == 0) {
            memcpy(s + o, by, bl);
            o += bl;
            i += wl;
        } else {
            s[o++] = s[i++];
        }
    }
    return o;
}

/* The log, its head and tail if long, with the user folder blanked. */
/* Lines a long session repeats by the hundred thousand and that tell nothing about a bug: the
 * graphics queue's positions, the per-frame counters, kernel call counts, USB polls. About nine in
 * ten lines of a long log; left out, a report's head and tail reach much further into the session.
 * The frame's [BATCH] dump and every other line stay. */
static const char *const k_noise[] = {
    "  [NV2A] DMA_PUT", "  [NV2A] PCRTC_START", "[TRANS] frames ", "  [GPU] draw #", "  [READ] from=",
    "  [KERNEL]   ordinal", "  [KTRAIL]", "  [OHCI0] periodic", "  [DPC] queued", "  [PGRAPH] software method",
    "  [NV2A] interrupt",
};

static int noise(const char *line, size_t n)
{
    size_t i, k;
    for (i = 0; i < sizeof(k_noise) / sizeof(k_noise[0]); i++) {
        k = strlen(k_noise[i]);
        if (n >= k && !memcmp(line, k_noise[i], k)) return 1;
    }
    return 0;
}

/* The log without the noise: its first LOG_HEAD bytes and its last LOG_TAIL, with the user folder
 * blanked. Read through once in pieces, so a log of hundreds of MB costs no more memory. */
static int read_log(const char *path, Buf *out)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    Buf head = { 0 }, tail = { 0 };
    char *chunk, *line = NULL;
    size_t line_n = 0, line_cap = 0, cut = 0, dropped = 0;
    int head_full = 0;
    DWORD got;
    char profile[MAX_PATH], user[128], seg[140], note[96];
    if (h == INVALID_HANDLE_VALUE) return 0;
    chunk = (char *)malloc(1 << 20);
    if (!chunk) { CloseHandle(h); return 0; }
    for (;;) {
        DWORD i, from = 0;
        int last = !ReadFile(h, chunk, 1 << 20, &got, NULL) || got == 0;
        for (i = 0; i <= got; i++) {
            int end = last ? i == got : i < got && chunk[i] == '\n';
            if (!end && i < got) continue;
            if (i == got && !last) {            /* a line that goes on in the next piece */
                size_t k = i - from;
                if (line_n + k > line_cap) {
                    char *p2 = (char *)realloc(line, line_cap = (line_n + k) * 2 + 256);
                    if (!p2) break;
                    line = p2;
                }
                memcpy(line + line_n, chunk + from, k);
                line_n += k;
                break;
            }
            {
                size_t k = i - from + (i < got ? 1 : 0);
                const char *text = chunk + from;
                if (line_n) {                   /* finish the line carried over */
                    if (line_n + k > line_cap) {
                        char *p2 = (char *)realloc(line, line_cap = (line_n + k) * 2 + 256);
                        if (!p2) break;
                        line = p2;
                    }
                    memcpy(line + line_n, text, k);
                    text = line;
                    k += line_n;
                    line_n = 0;
                }
                if (k && noise(text, k)) dropped++;
                else if (k && !head_full && head.n + k <= LOG_HEAD) put(&head, text, k);
                else if (k) {
                    head_full = 1;          /* in order: once full, everything goes on in the tail */
                    put(&tail, text, k);
                    if (tail.n > 2 * LOG_TAIL) {    /* keep only the newest LOG_TAIL bytes, from a line start */
                        size_t keep = LOG_TAIL, at = tail.n - keep;
                        while (at < tail.n && tail.p[at - 1] != '\n') at++;
                        cut += at;
                        memmove(tail.p, tail.p + at, tail.n - at);
                        tail.n -= at;
                    }
                }
            }
            from = i + 1;
        }
        if (last) break;
    }
    CloseHandle(h);
    free(chunk);
    free(line);
    if (tail.n > LOG_TAIL) {
        size_t at = tail.n - LOG_TAIL;
        while (at < tail.n && tail.p[at - 1] != '\n') at++;
        cut += at;
        memmove(tail.p, tail.p + at, tail.n - at);
        tail.n -= at;
    }
    if (cut || dropped) {
        snprintf(note, sizeof(note), "\n[REPORT] ... %zu bytes left out here; %zu noise lines left out ...\n", cut, dropped);
        put(&head, note, strlen(note));
    }
    if (tail.n) put(&head, tail.p, tail.n);
    free(tail.p);
    if (!head.p) return 0;
#if defined(_WIN32)
    if (GetEnvironmentVariableA("USERPROFILE", profile, sizeof(profile)))
        head.n = blank(head.p, head.n, profile, "%USERPROFILE%");
    if (GetEnvironmentVariableA("USERNAME", user, sizeof(user))) {     /* in other folders: D:\<name>\Games */
        snprintf(seg, sizeof(seg), "\\%s\\", user);
        head.n = blank(head.p, head.n, seg, "\\%USER%\\");
    }
#else
    if (GetEnvironmentVariableA("HOME", profile, sizeof(profile)))
        head.n = blank(head.p, head.n, profile, "~");
    if (GetEnvironmentVariableA("USER", user, sizeof(user))) {         /* in other folders: /run/media/<name>/card */
        snprintf(seg, sizeof(seg), "/%s/", user);
        head.n = blank(head.p, head.n, seg, "/~/");
    }
#endif
    put(out, head.p, head.n);
    free(head.p);
    return 1;
}

/* The F9 picture (our own 24-bit bottom-up BMP) as a PNG. */
static int read_picture(const char *path, Buf *out)
{
    FILE *f = fopen(path, "rb");
    unsigned char hdr[54], *rgb;
    int w, h, row, y, ok = 0;
    if (!f) return 0;
    if (fread(hdr, 1, 54, f) == 54 && hdr[0] == 'B' && hdr[1] == 'M' && hdr[28] == 24) {
        w = hdr[18] | hdr[19] << 8;
        h = hdr[22] | hdr[23] << 8;
        row = (w * 3 + 3) & ~3;
        rgb = (w > 0 && h > 0 && w <= 8192 && h <= 8192) ? (unsigned char *)malloc((size_t)w * h * 3) : NULL;
        if (rgb) {
            unsigned char *line = (unsigned char *)malloc(row);
            ok = line != NULL;
            fseek(f, hdr[10] | hdr[11] << 8, SEEK_SET);
            for (y = 0; ok && y < h; y++) {
                unsigned char *dst = rgb + (size_t)(h - 1 - y) * w * 3;
                int x;
                if (fread(line, 1, row, f) != (size_t)row) { ok = 0; break; }
                for (x = 0; x < w; x++) {
                    dst[x * 3] = line[x * 3 + 2];
                    dst[x * 3 + 1] = line[x * 3 + 1];
                    dst[x * 3 + 2] = line[x * 3];
                }
            }
            free(line);
            ok = ok && stbi_write_png_to_func(png_out, out, w, h, 3, rgb, w * 3);
            free(rgb);
        }
    }
    fclose(f);
    return ok;
}

/* This session's log: wherever stderr goes, if it is a file. */
static int own_log(char *out, int size)
{
#if !defined(_WIN32)
    return online_posix_stderr_file(out, size);     /* a terminal or pipe is not a file to send */
#else
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(stderr));
    char path[MAX_PATH + 8];
    DWORD n;
    if (h == INVALID_HANDLE_VALUE || GetFileType(h) != FILE_TYPE_DISK) return 0;
    n = GetFinalPathNameByHandleA(h, path, sizeof(path), FILE_NAME_NORMALIZED);
    if (!n || n >= sizeof(path)) return 0;
    snprintf(out, size, "%s", strncmp(path, "\\\\?\\", 4) == 0 ? path + 4 : path);
    return 1;
#endif
}

typedef struct {
    char kind[16], log[MAX_PATH + 8], picture[MAX_PATH + 8], note[BUG_REPORT_NOTE_MAX + 1];
    char key[33];       /* online (bug_report_send_online): the note_key for the note after the match */
} Job;

/* The report sent from an online match, waiting for its note: its id and key, set once the service
 * took it (s_later_cs guards them). The note may follow for LATER_MS (the service: 3 hours). */
#define LATER_MS (2 * 60 * 60 * 1000ULL)
static CRITICAL_SECTION s_later_cs;
static INIT_ONCE s_later_once = INIT_ONCE_STATIC_INIT;
static char s_later_id[8], s_later_key[33];
static ULONGLONG s_later_at;
static volatile LONG s_note_busy;

static BOOL CALLBACK later_init(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&s_later_cs);
    return TRUE;
}
static void later_lock(void) { InitOnceExecuteOnce(&s_later_once, later_init, NULL, NULL); EnterCriticalSection(&s_later_cs); }
static void later_unlock(void) { LeaveCriticalSection(&s_later_cs); }

static void field(Buf *b, const char *boundary, const char *name, const char *file, const char *ctype)
{
    puts_(b, "--");
    puts_(b, boundary);
    puts_(b, "\r\nContent-Disposition: form-data; name=\"");
    puts_(b, name);
    if (file) {
        puts_(b, "\"; filename=\"");
        puts_(b, file);
    }
    puts_(b, "\"\r\n");
    if (ctype) {
        puts_(b, "Content-Type: ");
        puts_(b, ctype);
        puts_(b, "\r\n");
    }
    puts_(b, "\r\n");
}

/* RECOMP_TEST_REPORT_BODY=<path>: a test keeps a copy of what would be sent, to read the fields back.
 * Only with RECOMP_ACCOUNT_SERVER set, like the test's F9 (d3d11_translator.c): a test report goes to
 * a local service or a closed port, never to the players' one. */
static void test_save_body(const Buf *body)
{
    const char *path = getenv("RECOMP_TEST_REPORT_BODY"), *acc = getenv("RECOMP_ACCOUNT_SERVER");
    FILE *f;
    if (!path || !*path || !acc || !*acc) return;
    f = fopen(path, "wb");
    if (!f) return;
    fwrite(body->p, 1, body->n, f);
    fclose(f);
    fprintf(stderr, "[REPORT] test: the report's body (%zu bytes) kept in %s\n", body->n, path);
}

/* The note as it is sent: printable ASCII only (the box takes nothing else), one line, no spaces at
 * either end, at most BUG_REPORT_NOTE_MAX characters. The service cleans it again (reports.go). */
static void clean_note(char *out, size_t size, const char *in)
{
    size_t n = 0;
    if (!size) return;
    while (in && *in == ' ') in++;
    for (; in && *in && n + 1 < size && n < BUG_REPORT_NOTE_MAX; in++)
        if ((unsigned char)*in >= 0x20 && (unsigned char)*in <= 0x7E) out[n++] = *in;
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

static DWORD WINAPI send_thread(LPVOID param)
{
    Job *job = (Job *)param;
    Buf log = { 0 }, pic = { 0 }, body = { 0 };
    char boundary[48], ctype[96], build[16], answer[128], text[160];
    int status = 0, have_pic;

    if (!job->log[0]) {
        Sleep(2500);                /* the frame after F9 and its draws (nv2a_pb_dump_next_frame) */
        pc_content_report_line();   /* build 83: the content state now, in the log the report sends */
        fflush(stderr);
        if (!own_log(job->log, sizeof(job->log))) job->log[0] = 0;
    }
    if (!job->log[0] || !read_log(job->log, &log)) {
        set_toast("Bug report not sent: this session has no log file.", 1);
        goto done;
    }
    have_pic = job->picture[0] && read_picture(job->picture, &pic);

    snprintf(boundary, sizeof(boundary), "ffny%08lx%08lx", (unsigned long)GetTickCount(), (unsigned long)GetCurrentProcessId());
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", boundary);
    snprintf(build, sizeof(build), "%d", updater_local_build());
    field(&body, boundary, "kind", NULL, NULL);
    puts_(&body, job->kind);
    puts_(&body, "\r\n");
    field(&body, boundary, "build", NULL, NULL);
    puts_(&body, build);
    puts_(&body, "\r\n");
    field(&body, boundary, "log", "run.log.err", "text/plain");
    put(&body, log.p, log.n);
    puts_(&body, "\r\n");
    if (have_pic) {
        field(&body, boundary, "picture", "picture.png", "image/png");
        put(&body, pic.p, pic.n);
        puts_(&body, "\r\n");
    }
    if (job->note[0]) {         /* an older service ignores a field it does not know */
        field(&body, boundary, "note", NULL, NULL);
        puts_(&body, job->note);
        puts_(&body, "\r\n");
    }
    if (job->key[0]) {          /* the note after the match must name it (accounts/reports.go) */
        field(&body, boundary, "note_key", NULL, NULL);
        puts_(&body, job->key);
        puts_(&body, "\r\n");
    }
    puts_(&body, "--");
    puts_(&body, boundary);
    if (!puts_(&body, "--\r\n")) {
        set_toast("Bug report not sent: out of memory.", 1);
        goto done;
    }
    test_save_body(&body);
    status = account_send_bug_report(ctype, body.p, (int)body.n, answer, sizeof(answer));
    fprintf(stderr, "[REPORT] bug report (%s, log %zu bytes, picture %zu bytes, note %zu characters) sent: HTTP %d %s\n",
            job->kind, log.n, pic.n, strlen(job->note), status, status == 201 ? answer : "");
    if (status == 201 && job->key[0]) {
        later_lock();
        snprintf(s_later_id, sizeof(s_later_id), "%.6s", answer);
        snprintf(s_later_key, sizeof(s_later_key), "%s", job->key);
        s_later_at = GetTickCount64();
        later_unlock();
        fprintf(stderr, "[REPORT] report %.6s: a note may follow after the match\n", answer);
        snprintf(text, sizeof(text), "Bug report sent - code %.6s. Add a note after the match.", answer);
    } else if (status == 201)
        snprintf(text, sizeof(text), "Bug report sent - code %.6s. Thanks!", answer);
    else if (status == 429)
        snprintf(text, sizeof(text), "Bug report not sent: too many reports, try again in an hour.");
    else
        snprintf(text, sizeof(text), "Bug report not sent (%s).%s",
                 status ? "the server said no" : "no connection",
                 job->picture[0] ? " The picture is beside settings.ini." : "");
    set_toast(text, 1);
done:
    free(log.p);
    free(pic.p);
    free(body.p);
    free(job);
    InterlockedExchange(&s_busy, 0);
    return 0;
}

void bug_report_send(const char *kind, const char *log_path, const char *picture_path)
{
    bug_report_send_note(kind, log_path, picture_path, NULL);
}

void bug_report_send_note(const char *kind, const char *log_path, const char *picture_path, const char *note)
{
    Job *job;
    HANDLE t;
    if (InterlockedExchange(&s_busy, 1)) return;        /* one at a time */
    job = (Job *)calloc(1, sizeof(*job));
    if (!job) { InterlockedExchange(&s_busy, 0); return; }
    snprintf(job->kind, sizeof(job->kind), "%s", kind);
    if (log_path) snprintf(job->log, sizeof(job->log), "%s", log_path);
    if (picture_path) snprintf(job->picture, sizeof(job->picture), "%s", picture_path);
    clean_note(job->note, sizeof(job->note), note);
    if (job->note[0])           /* in the log too, so the note can be read beside the log it came with */
        fprintf(stderr, "[REPORT] note (%zu characters): %s\n", strlen(job->note), job->note);
    set_toast("Sending the bug report...", 0);
    t = CreateThread(NULL, 0, send_thread, job, 0, NULL);
    if (t) CloseHandle(t);
    else { free(job); InterlockedExchange(&s_busy, 0); set_toast("", 1); }
}

void bug_report_send_online(const char *kind, const char *log_path, const char *picture_path)
{
    Job *job;
    HANDLE t;
    unsigned char raw[16];
    int i;
    if (InterlockedExchange(&s_busy, 1)) return;
    job = (Job *)calloc(1, sizeof(*job));
    if (!job) { InterlockedExchange(&s_busy, 0); return; }
    snprintf(job->kind, sizeof(job->kind), "%s", kind);
    if (log_path) snprintf(job->log, sizeof(job->log), "%s", log_path);
    if (picture_path) snprintf(job->picture, sizeof(job->picture), "%s", picture_path);
    if (BCryptGenRandom(NULL, raw, sizeof(raw), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0)
        for (i = 0; i < 16; i++) snprintf(job->key + 2 * i, 3, "%02x", raw[i]);
    SecureZeroMemory(raw, sizeof(raw));
    later_lock();                       /* a newer report replaces the one still waiting */
    s_later_id[0] = 0;
    later_unlock();
    set_toast("Bug report sent. Add a note after the match.", 0);
    t = CreateThread(NULL, 0, send_thread, job, 0, NULL);
    if (t) CloseHandle(t);
    else { free(job); InterlockedExchange(&s_busy, 0); set_toast("", 1); }
}

int bug_report_note_waiting(char *id, int size)
{
    int on;
    later_lock();
    if (s_later_id[0] && GetTickCount64() - s_later_at > LATER_MS) s_later_id[0] = 0;
    on = s_later_id[0] != 0 && !s_note_busy;
    if (on && id && size > 0) snprintf(id, size, "%s", s_later_id);
    later_unlock();
    return on;
}

void bug_report_note_drop(void)
{
    later_lock();
    if (s_later_id[0]) fprintf(stderr, "[REPORT] report %s: no note after the match\n", s_later_id);
    s_later_id[0] = 0;
    SecureZeroMemory(s_later_key, sizeof(s_later_key));
    later_unlock();
}

typedef struct { char id[8], key[33], note[BUG_REPORT_NOTE_MAX + 1]; } NoteJob;

static DWORD WINAPI note_thread(LPVOID param)
{
    NoteJob *job = (NoteJob *)param;
    Buf body = { 0 };
    char boundary[48], ctype[96], answer[64], text[160];
    int status = 0;
    snprintf(boundary, sizeof(boundary), "ffny%08lx%08lx", (unsigned long)GetTickCount(), (unsigned long)GetCurrentProcessId());
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", boundary);
    field(&body, boundary, "id", NULL, NULL);
    puts_(&body, job->id);
    puts_(&body, "\r\n");
    field(&body, boundary, "key", NULL, NULL);
    puts_(&body, job->key);
    puts_(&body, "\r\n");
    field(&body, boundary, "note", NULL, NULL);
    puts_(&body, job->note);
    puts_(&body, "\r\n");
    puts_(&body, "--");
    puts_(&body, boundary);
    if (puts_(&body, "--\r\n"))
        status = account_send_report_note(ctype, body.p, (int)body.n, answer, sizeof(answer));
    fprintf(stderr, "[REPORT] note after the match for report %s (%zu characters) sent: HTTP %d\n", job->id, strlen(job->note), status);
    if (status == 201)
        snprintf(text, sizeof(text), "Note added to bug report %s. Thanks!", job->id);
    else
        snprintf(text, sizeof(text), "Note not added (%s).",
                 status == 409 ? "it already has one" : status ? "the server said no" : "no connection");
    set_toast(text, 1);
    SecureZeroMemory(job->key, sizeof(job->key));
    free(body.p);
    free(job);
    InterlockedExchange(&s_note_busy, 0);
    return 0;
}

void bug_report_add_note(const char *note)
{
    NoteJob *job;
    HANDLE t;
    char clean[BUG_REPORT_NOTE_MAX + 1];
    clean_note(clean, sizeof(clean), note);
    if (!clean[0]) { bug_report_note_drop(); return; }
    if (InterlockedExchange(&s_note_busy, 1)) return;
    job = (NoteJob *)calloc(1, sizeof(*job));
    if (!job) { InterlockedExchange(&s_note_busy, 0); return; }
    later_lock();
    snprintf(job->id, sizeof(job->id), "%s", s_later_id);
    snprintf(job->key, sizeof(job->key), "%s", s_later_key);
    s_later_id[0] = 0;                  /* one note per report */
    SecureZeroMemory(s_later_key, sizeof(s_later_key));
    later_unlock();
    if (!job->id[0]) { free(job); InterlockedExchange(&s_note_busy, 0); return; }
    snprintf(job->note, sizeof(job->note), "%s", clean);
    fprintf(stderr, "[REPORT] note for report %s (%zu characters): %s\n", job->id, strlen(job->note), job->note);
    set_toast("Adding the note to the bug report...", 0);
    t = CreateThread(NULL, 0, note_thread, job, 0, NULL);
    if (t) CloseHandle(t);
    else { free(job); InterlockedExchange(&s_note_busy, 0); set_toast("", 1); }
}

int bug_report_busy(void) { return s_busy != 0; }

/* F9 pressed: whether to take the picture and send it now. One report a minute from a game; the
 * service has its own limit per address (accounts/reports.go). Says on screen either way. */
int bug_report_f9(void)
{
    static ULONGLONG next_allowed;
    ULONGLONG now = GetTickCount64();
    char text[96];
    if (s_busy) return 0;               /* the toast already says it is on its way */
    if (now < next_allowed) {
        snprintf(text, sizeof(text), "Please wait %u s before the next bug report.",
                 (unsigned)((next_allowed - now + 999) / 1000));
        set_toast(text, 1);
        return 0;
    }
    next_allowed = now + COOLDOWN_MS;
#if defined(_WIN32)
    set_toast("Bug report: taking a picture...", 0);
#endif
    return 1;
}

static const char k_hold_hint[] = "Keep holding to send a bug report...";
void bug_report_hold_hint(int on)
{
    if (s_busy) return;                 /* a report is on its way: its own line stays */
    if (on) { set_toast(k_hold_hint, 0); return; }
    AcquireSRWLockExclusive(&s_lock);   /* let go: only this line, never a report's answer */
    if (strcmp(s_toast, k_hold_hint) == 0) s_toast[0] = 0;
    ReleaseSRWLockExclusive(&s_lock);
}

/* Where the runs' logs are, with the last slash. Windows: logs\ beside the game. On Linux and a Mac the installed game's
 * start (setup/linux/launcher.sh, setup/macos/Launcher) writes them to DEFJAM_LOG_DIR as play-<time>.log.err; a copy
 * started without it keeps its own in logs/ (pc_settings.c). */
static const char *log_folder(void)
{
#if defined(_WIN32)
    return "logs\\";
#else
    static char folder[MAX_PATH];
    char dir[MAX_PATH - 2];
    snprintf(folder, sizeof(folder), "%s/", GetEnvironmentVariableA("DEFJAM_LOG_DIR", dir, sizeof(dir)) ? dir : "logs");
    return folder;
#endif
}

/* A log's name from its time on ("20261229-094113.log.err"): these sort by time. NULL: not a run's log. */
static const char *log_stamp(const char *name)
{
    if (!strncmp(name, "run-", 4)) return name + 4;
#if !defined(_WIN32)
    if (!strncmp(name, "play-", 5)) return name + 5;
#endif
    return NULL;
}

static const char *file_name(const char *path)
{
    const char *p, *name = path;
    for (p = path; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

/* The newest log that is not this run's own, and older than below if that names one. Its name; 0: none. */
static int newest_log(const char *below, char *best, int size)
{
    char own[MAX_PATH + 8] = "", pattern[MAX_PATH + 16], when[40];
    WIN32_FIND_DATAA fd;
    HANDLE find;
    best[0] = 0;
    if (!own_log(own, sizeof(own))) own[0] = 0;
    snprintf(pattern, sizeof(pattern), "%s*.log.err", log_folder());
    find = FindFirstFileA(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        if (_stricmp(fd.cFileName, file_name(own)) == 0 || !bug_report_log_time(fd.cFileName, when, sizeof(when))) continue;
        if (below && below[0] && strcmp(log_stamp(fd.cFileName), log_stamp(below)) >= 0) continue;
        if (!best[0] || strcmp(log_stamp(fd.cFileName), log_stamp(best)) > 0) snprintf(best, size, "%s", fd.cFileName);
    } while (FindNextFileA(find, &fd));
    FindClose(find);
    return best[0] != 0;
}

int bug_report_log_time(const char *name, char *out, int size)
{
    static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    unsigned y, mo, d, h, mi, s;
    int end = 0;
    if ((name = log_stamp(name)) == NULL) return 0;
    if (sscanf(name, "%4u%2u%2u-%2u%2u%2u%n", &y, &mo, &d, &h, &mi, &s, &end) != 6 || end != 15 ||
        _stricmp(name + end, ".log.err") || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59) return 0;
    snprintf(out, size, "%u %s %u, %02u:%02u", d, months[mo - 1], y, h, mi);
    return 1;
}

/* Whether a piece of a log holds text: the first `bytes` (from the start) or the last ones (from the end). */
static int log_has(const char *path, const char *text, DWORD bytes, int from_end)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    size_t n = strlen(text);
    LARGE_INTEGER size, at;
    DWORD got = 0, i;
    int found = 0;
    char *piece;
    if (h == INVALID_HANDLE_VALUE) return 0;
    piece = (char *)malloc(bytes);
    if (piece && GetFileSizeEx(h, &size)) {
        at.QuadPart = from_end && size.QuadPart > (LONGLONG)bytes ? size.QuadPart - bytes : 0;
        if (SetFilePointerEx(h, at, NULL, FILE_BEGIN) && ReadFile(h, piece, bytes, &got, NULL))
            for (i = 0; i + n <= got && !found; i++) found = piece[i] == text[0] && memcmp(piece + i, text, n) == 0;
    }
    free(piece);
    CloseHandle(h);
    return found;
}

/* The game's own USB controller comes up as soon as the game runs (ohci.c, some 30 KB into a log); a start that stayed
 * in the launcher never writes the line. Forty runs back at most. */
#define SESSION_MARK "[OHCI0] operational after"
#define SESSION_HEAD (4u << 20)
int bug_report_last_session(BugReportSession *out)
{
    char below[64] = "", best[64], path[MAX_PATH + 96];
    int tries;
    memset(out, 0, sizeof(*out));
    for (tries = 0; tries < 40 && newest_log(below, best, sizeof(best)); tries++) {
        snprintf(path, sizeof(path), "%s%s", log_folder(), best);
        if (strlen(path) < sizeof(out->path) && log_has(path, SESSION_MARK, SESSION_HEAD, 0)) {
            snprintf(out->path, sizeof(out->path), "%s", path);
            bug_report_log_time(best, out->when, sizeof(out->when));
            out->crashed = log_has(path, "[CRASH]", 1u << 20, 1);
            snprintf(path, sizeof(path), "%s%s.hang", log_folder(), best);
            out->froze = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
            return 1;
        }
        snprintf(below, sizeof(below), "%s", best);
    }
    return 0;
}

/* The run before this one, if it ended in a crash report (main.c) not offered yet. Logs are
 * named by their start time (pc_settings.c), so the newest other one is the previous run. */
static int g_last_was_hang;
int bug_report_last_was_hang(void) { return g_last_was_hang; }

int bug_report_last_crash(char *out, int size)
{
    char best[64], path[MAX_PATH + 96], mark[MAX_PATH + 104];
    if (!newest_log(NULL, best, sizeof(best))) return 0;
    snprintf(path, sizeof(path), "%s%s", log_folder(), best);
    if (strlen(path) >= (size_t)size) return 0;
    snprintf(mark, sizeof(mark), "%s.seen", path);
    if (GetFileAttributesA(mark) != INVALID_FILE_ATTRIBUTES) return 0;
    /* Build 58: a run the hang watch left marked (hang_watch.c): it froze, and was closed by hand */
    snprintf(mark, sizeof(mark), "%s.hang", path);
    g_last_was_hang = GetFileAttributesA(mark) != INVALID_FILE_ATTRIBUTES;
    if (!g_last_was_hang && !log_has(path, "[CRASH]", 1u << 20, 1)) return 0;
    snprintf(out, size, "%s", path);
    return 1;
}

void bug_report_crash_seen(const char *log_path)
{
    char path[MAX_PATH + 16];
    HANDLE h;
    snprintf(path, sizeof(path), "%s.seen", log_path);
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

#else

void bug_report_send(const char *kind, const char *log_path, const char *picture_path)
{ (void)kind; (void)log_path; (void)picture_path; }
void bug_report_send_note(const char *kind, const char *log_path, const char *picture_path, const char *note)
{ (void)kind; (void)log_path; (void)picture_path; (void)note; }
int bug_report_toast(char *out, int size) { (void)out; (void)size; return 0; }
void bug_report_send_online(const char *kind, const char *log_path, const char *picture_path)
{ (void)kind; (void)log_path; (void)picture_path; }
int bug_report_note_waiting(char *id, int size) { (void)id; if (size > 0) id[0] = 0; return 0; }
void bug_report_note_drop(void) {}
void bug_report_add_note(const char *note) { (void)note; }
int bug_report_busy(void) { return 0; }
int bug_report_f9(void) { return 0; }
void bug_report_hold_hint(int on) { (void)on; }
int bug_report_log_time(const char *name, char *out, int size) { (void)name; (void)out; (void)size; return 0; }
int bug_report_last_session(BugReportSession *out) { out->path[0] = 0; return 0; }
int bug_report_last_crash(char *out, int size) { (void)out; (void)size; return 0; }
int bug_report_last_was_hang(void) { return 0; }
void bug_report_crash_seen(const char *log_path) { (void)log_path; }

#endif
