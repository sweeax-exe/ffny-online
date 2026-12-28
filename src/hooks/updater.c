/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The launcher's updater. See updater.h and docs/updates.md.
 *
 * Trust: latest.json is only believed when latest.json.sig is a valid ECDSA P-256
 * signature over its exact bytes by the key whose public half is below (made with
 * server/relay/cmd/updatesign; the private half stays with whoever publishes). The
 * setup it names is only run when its SHA-256 is the one the signed manifest states.
 * The server and the connection are therefore not trusted; plain HTTP is enough.
 *
 * Layout: the working directory is the source tree (pc_settings_init). A copy installed
 * by setup lives at <install>\versions\<id>\source, with <install>\installed.json
 * naming its data folder; a development checkout has no such receipt and is told to
 * update from its source instead. */
#define _CRT_SECURE_NO_WARNINGS
#include "host.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "updater.h"
#include "online_platform.h"
#include "account.h"
#include "update_sig.h"
#include "pc_launcher_saves.h"

#if !defined(_WIN32) && !DEFJAM_ONLINE_POSIX

void updater_check(void) {}
void updater_restart(void) {}
enum UpdaterState updater_state(void) { return UPDATER_CURRENT; }
int updater_local_build(void)
{
    int build = 0;
    FILE *f = fopen("config/remaster-version.txt", "r");
    if (!f) return 0;
    if (fscanf(f, "%d", &build) != 1) build = 0;
    fclose(f);
    return build;
}
int updater_online_build(void) { return 0; }
int updater_is_beta(void) { return 0; }
int updater_beta_auto(void) { return 0; }
int updater_beta_with_everyone(void) { return 0; }
int updater_public_build(void) { return 0; }
int updater_elsewhere_build(void) { return 0; }
void updater_info(int *b, char *v, int vs, char *n, int ns) { if (b) *b = 0; if (vs > 0) v[0] = 0; if (ns > 0) n[0] = 0; }
int updater_can_install(void) { return 0; }
void updater_install(void) {}
double updater_progress(void) { return 0; }
void updater_message(char *t, int size) { if (size > 0) t[0] = 0; }
int updater_stage(int *i, int *t, char *n, int size) { if (i) *i = 0; if (t) *t = 0; if (size > 0) n[0] = 0; return 0; }
int updater_elapsed(void) { return 0; }
int updater_download(unsigned long long *got, unsigned long long *total) { if (got) *got = 0; if (total) *total = 0; return 0; }

#else

#if defined(_WIN32)
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#else
/* Linux and macOS: the check (signed manifest) runs as on Windows, through libcurl. On Linux the setup is the
 * AppImage of src/app_linux: downloaded to <install>/update, checked like the Windows one and run without its
 * window (--background-update) while this launcher shows its steps. On macOS it is the disk image: downloaded and
 * checked the same way, then its setup opens and this launcher closes, as on Windows (open_mac_setup). */
#include <limits.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "online_posix.h"
#include "http_posix.h"
typedef unsigned short INTERNET_PORT;
#define INTERNET_DEFAULT_HTTPS_PORT 443
#define _snwprintf swprintf
#define _strtoi64 strtoll
static DWORD GetCurrentDirectoryA(DWORD size, char *out) { return getcwd(out, size) ? (DWORD)strlen(out) : 0; }
#endif
#if defined(_WIN32)
#include "updater_guard.h"
#endif

/* The update service on the project's server (server/relay -updates-listen): its name, its address
 * (for a resolver that does not know the name yet), then the first server, for as long as installs
 * from before the name still ask there.
 * The manifest is signed (below), so the host only needs to be reachable, not trusted. */
static const wchar_t *const k_update_hosts[] = { L"play.defjam.online", L"49.12.78.32", L"142.132.178.17" };
#define UPDATE_PORT 27778
#define MANIFEST_MAX (64 * 1024)
#define SETUP_MAX    (512u * 1024 * 1024)
#define BETA_AUTO_TRIES 2

static CRITICAL_SECTION g_cs;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static volatile LONG g_state = UPDATER_IDLE;
static char g_message[512];
static int g_build, g_beta;           /* g_beta: only for this player's account (updater_is_beta) */
static int g_beta_online;             /* the public build that beta plays online as; 0: only with itself */
static volatile LONG g_elsewhere; /* a newer build that is out for Windows but not for this system; 0 none */
static volatile LONG g_public_build;
static char g_version[64], g_notes[1024], g_setup[96], g_sha256[65];
static unsigned long long g_size;
static volatile LONG g_permille;
/* The step shown as "Step n of m": 1 is the download, then the setup's own steps from its
 * <status>.stage file ("<index> <total> <key> <name>", setup/engine.py write_stage), one later.
 * g_step 0 = no step known (an older setup writes no stage file). */
#define SETUP_STEPS_DEFAULT 7      /* setup/engine.py stage_steps() without HD textures */
static int g_step, g_steps;
static char g_step_name[64];
static volatile LONG64 g_got;      /* bytes of the setup downloaded */
static volatile ULONGLONG g_started;   /* GetTickCount64 when the update began, 0 before */
static volatile ULONGLONG g_test_offer;   /* RECOMP_TEST_UPDATE_PROGRESS=<step>,popup: "available" until then */

static BOOL CALLBACK init_once(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_cs);
    return TRUE;
}

static void say(enum UpdaterState state, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    EnterCriticalSection(&g_cs);
    vsnprintf(g_message, sizeof(g_message), format, args);
    LeaveCriticalSection(&g_cs);
    va_end(args);
    InterlockedExchange(&g_state, state);
    fprintf(stderr, "[UPDATE] %s\n", g_message);
    fflush(stderr);
}

static void set_step(int step, int steps, const char *name)
{
    EnterCriticalSection(&g_cs);
    g_step = step;
    g_steps = steps;
    snprintf(g_step_name, sizeof(g_step_name), "%s", name);
    LeaveCriticalSection(&g_cs);
}

int updater_local_build(void)
{
    int build = 0;
    FILE *f;
    /* tests: RECOMP_TEST_LOCAL_BUILD=22 plays an older build, so the published one shows as an update */
    const char *test = getenv("RECOMP_TEST_LOCAL_BUILD");
    if (test && atoi(test) > 0) return atoi(test);
    f = fopen("config\\remaster-version.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &build) != 1) build = 0;
        fclose(f);
    }
    return build;
}

int updater_online_build(void)
{
    int local = updater_local_build(), own = 0, online = 0;
    const char *test = getenv("RECOMP_TEST_ONLINE_BUILD");      /* tests, beside RECOMP_TEST_LOCAL_BUILD */
    FILE *f = test ? NULL : fopen("config\\remaster-version.txt", "r");
    if (test) online = atoi(test);
    if (f) {
        if (fscanf(f, "%d %d", &own, &online) != 2 || own != local) online = 0;
        fclose(f);
    }
    return online > 0 && online < local ? online : local;
}

/* ---- the installation ---------------------------------------------------------------- */

/* <install> and its data folder from <install>\installed.json, or 0 for a development checkout. */
static int find_install(char *install, size_t isize, char *data, size_t dsize)
{
#if !defined(_WIN32)
    /* setup/linux/launcher.sh, or on macOS the app setup makes (setup/macos/Launcher), says where it is installed; its
     * receipt says that setup did it. */
    char path[MAX_PATH * 2];
    const char *root = getenv("DEFJAM_INSTALL_DIR"), *saves = getenv("DEFJAM_DATA");
    if (!root || root[0] != '/' || !saves) return 0;
    snprintf(path, sizeof(path), "%s/installed.json", root);
    if (access(path, R_OK)) return 0;
#if !defined(__APPLE__)
    snprintf(path, sizeof(path), "%s/FFNY-Online-Setup.AppImage", root);
    if (access(path, X_OK)) return 0;               /* installed by an older setup, or by hand */
#endif
    snprintf(install, isize, "%s", root);
    snprintf(data, dsize, "%s", saves);
    return 1;
#else
    char cwd[MAX_PATH], path[MAX_PATH * 2], buf[16384], *p;
    size_t n, i, o = 0;
    FILE *f;
    if (!GetCurrentDirectoryA(sizeof(cwd), cwd)) return 0;
    snprintf(path, sizeof(path), "%s\\..\\..\\..\\installed.json", cwd);
    f = fopen(path, "rb");
    if (!f) return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    p = strstr(buf, "\"data\"");
    if (!p || !(p = strchr(p + 6, '"'))) return 0;
    for (i = 1; p[i] && p[i] != '"' && o + 1 < dsize; i++) {
        if (p[i] == '\\' && p[i + 1]) i++;              /* JSON escapes: \\ and \" */
        data[o++] = p[i];
    }
    data[o] = 0;
    if (!GetFullPathNameA(path, (DWORD)isize, install, NULL)) return 0;
    if ((p = strrchr(install, '\\')) != NULL) *p = 0;   /* drop installed.json */
    return data[0] != 0;
#endif
}

int updater_can_install(void)
{
    char install[MAX_PATH * 2], data[MAX_PATH * 2];
    return find_install(install, sizeof(install), data, sizeof(data));
}

/* ---- HTTP ------------------------------------------------------------------------------- */

typedef int (*Sink)(const void *data, DWORD size, void *user);

/* One host; *started says whether data reached the sink (then no other host may be tried).
 * port 0 is the update port over plain HTTP; any other port is HTTPS. */
#if !defined(_WIN32)
typedef struct { Sink sink; void *user; int *started; int failed; } PosixSink;
static int posix_piece(void *ctx, const char *data, unsigned n)
{
    PosixSink *p = (PosixSink *)ctx;
    *p->started = 1;
    if (!p->sink(data, (DWORD)n, p->user)) { p->failed = 1; return 1; }
    return 0;
}

static int http_get_from(const wchar_t *host, INTERNET_PORT port, const wchar_t *path, Sink sink, void *user,
                         unsigned long long *length, int *started)
{
    HttpRequest r;
    PosixSink ps;
    char h[128], p[1024];
    int status;
    if (!online_posix_from_wide(host, h, sizeof(h)) || !online_posix_from_wide(path, p, sizeof(p))) return 0;
    memset(&r, 0, sizeof(r));
    r.host = h; r.port = port ? port : UPDATE_PORT; r.secure = port != 0;
    r.method = "GET"; r.path = p;
    r.connect_ms = 5000; r.send_ms = 10000; r.receive_ms = 30000;
    r.user_agent = "DefJamRecomp-Updater/1";
    ps.sink = sink; ps.user = user; ps.started = started; ps.failed = 0;
    r.sink = posix_piece; r.ctx = &ps;
    if (length) *length = 0;   /* nobody reads it here */
    status = http_posix_request(&r, NULL);
    return status == 200 && !ps.failed;
}
#else
static int http_get_from(const wchar_t *host, INTERNET_PORT port, const wchar_t *path, Sink sink, void *user,
                         unsigned long long *length, int *started)
{
    HINTERNET session = NULL, connect = NULL, request = NULL;
    int ok = 0;
    DWORD status = 0, size = sizeof(status);
    session = WinHttpOpen(L"DefJamRecomp-Updater/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) WinHttpSetTimeouts(session, 5000, 5000, 10000, 30000);
    if (session) connect = WinHttpConnect(session, host, port ? port : UPDATE_PORT, 0);
    if (connect) request = WinHttpOpenRequest(connect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, port ? WINHTTP_FLAG_SECURE : 0);
    if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, NULL) &&
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL) &&
        status == 200) {
        wchar_t text[32];
        DWORD tsize = sizeof(text);
        if (length) {
            *length = 0;
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, NULL, text, &tsize, NULL))
                *length = _wcstoui64(text, NULL, 10);
        }
        ok = 1;
        for (;;) {
            char buf[64 * 1024];
            DWORD avail = 0, got = 0;
            if (!WinHttpQueryDataAvailable(request, &avail)) { ok = 0; break; }
            if (!avail) break;
            if (avail > sizeof(buf)) avail = sizeof(buf);
            if (!WinHttpReadData(request, buf, avail, &got)) { ok = 0; break; }
            if (!got) break;
            *started = 1;
            if (!sink(buf, got, user)) { ok = 0; break; }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}
#endif

/* The update port first; where a firewall, VPN or school network blocks it, the same files over
 * HTTPS on port 443 (play.defjam.online/updates/..., served by Caddy). The manifest's signature
 * check is the same either way. */
static int http_get(const wchar_t *path, Sink sink, void *user, unsigned long long *length)
{
    wchar_t secure[512];
    int started = 0;
    size_t i;
    for (i = 0; i < sizeof(k_update_hosts) / sizeof(k_update_hosts[0]); i++) {
        if (http_get_from(k_update_hosts[i], 0, path, sink, user, length, &started)) return 1;
        if (started) return 0;
    }
    _snwprintf(secure, sizeof(secure) / sizeof(secure[0]), L"/updates%ls", path);
    secure[sizeof(secure) / sizeof(secure[0]) - 1] = 0;
    if (http_get_from(L"play.defjam.online", INTERNET_DEFAULT_HTTPS_PORT, secure, sink, user, length, &started)) {
        fprintf(stderr, "[UPDATE] the update port was unreachable; used HTTPS instead\n");
        return 1;
    }
    return 0;
}

typedef struct { char *data; DWORD used, cap; } Memory;

static int to_memory(const void *data, DWORD size, void *user)
{
    Memory *m = (Memory *)user;
    if (m->used + size > m->cap) return 0;
    memcpy(m->data + m->used, data, size);
    m->used += size;
    return 1;
}

/* ---- trust ------------------------------------------------------------------------------ */

#define unhex(text, out, bytes) update_unhex((text), (out), (unsigned long)(bytes))
#define signature_ok(manifest, size, sig) update_signature_ok((manifest), (unsigned long)(size), (sig), NULL)

/* The update service's hosts and port, for other downloads from it (graphics_mod.cpp). */
const wchar_t *updater_host(int i)
{
    return i >= 0 && i < (int)(sizeof(k_update_hosts) / sizeof(k_update_hosts[0])) ? k_update_hosts[i] : NULL;
}
int updater_port(void) { return UPDATE_PORT; }

/* ---- the manifest ----------------------------------------------------------------------- */

static int json_string(const char *json, const char *key, char *out, size_t size)
{
    char needle[48];
    const char *p;
    size_t o = 0;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    if (!(p = strstr(json, needle)) || !(p = strchr(p + strlen(needle), ':')) || !(p = strchr(p, '"'))) return 0;
    for (p++; *p && *p != '"' && o + 1 < size; p++) {
        if (*p == '\\' && p[1] == 'u' && isxdigit((unsigned char)p[2]) && isxdigit((unsigned char)p[3])
                && isxdigit((unsigned char)p[4]) && isxdigit((unsigned char)p[5])) {
            /* \uXXXX: Go's encoder writes '>' and '&' this way ("Launcher \u003e Settings" showed as
             * "Launcher u003e Settings"); as UTF-8, surrogates left out */
            char hex[5] = { p[2], p[3], p[4], p[5], 0 };
            unsigned c = (unsigned)strtoul(hex, NULL, 16);
            p += 5;
            if (c < 0x80) {
                out[o++] = (char)c;
            } else if (c < 0x800 && o + 2 < size) {
                out[o++] = (char)(0xC0 | (c >> 6));
                out[o++] = (char)(0x80 | (c & 0x3F));
            } else if (c >= 0x800 && (c < 0xD800 || c > 0xDFFF) && o + 3 < size) {
                out[o++] = (char)(0xE0 | (c >> 12));
                out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
                out[o++] = (char)(0x80 | (c & 0x3F));
            }
        } else if (*p == '\\' && p[1]) {
            p++;
            out[o++] = *p == 'n' ? '\n' : *p;
        } else {
            out[o++] = *p;
        }
    }
    out[o] = 0;
    return 1;
}

static long long json_number(const char *json, const char *key)
{
    char needle[48];
    const char *p;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    if (!(p = strstr(json, needle)) || !(p = strchr(p + strlen(needle), ':'))) return -1;
    return _strtoi64(p + 1, NULL, 10);
}

static int safe_name(const char *name)
{
    const char *p;
    if (!*name || strlen(name) > 90 || name[0] == '.') return 0;
    for (p = name; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '-' || *p == '_')) return 0;
    return strstr(name, "..") == NULL;
}

typedef struct {
    int build, beta, online;
    int newest;                 /* the newest build of any system: Windows' */
    int here;                   /* the manifest has a build with its setup for this system; 0: build is 0 too */
    unsigned long long size;
    char version[64], notes[1024], setup[96], sha256[65];
} Offer;

/* A manifest whose signature held: 1 when it can be used; o->build is then this system's newest build. */
static int read_offer(const char *manifest, Offer *o)
{
    memset(o, 0, sizeof(*o));
    o->build = (int)json_number(manifest, "build");
    o->size = (unsigned long long)json_number(manifest, "size");
    o->beta = json_number(manifest, "beta") == 1;
    o->online = (int)json_number(manifest, "online");
    json_string(manifest, "version", o->version, sizeof(o->version));
    json_string(manifest, "notes", o->notes, sizeof(o->notes));
    json_string(manifest, "setup", o->setup, sizeof(o->setup));
    json_string(manifest, "sha256", o->sha256, sizeof(o->sha256));
    o->here = 1;
    o->newest = o->build;
#if ONLINE_PLATFORM
    /* This system's newest build stands beside the Windows one under keys of its own (docs/crossplay.md): flat ones,
     * because every launcher since build 11 takes the first "setup" it finds. It has its own number: a build that is only
     * out for Windows is not an update here. Without usable keys there is nothing to install (here 0). */
    if (o->build > 0) {
#define OWN(key) ONLINE_PLATFORM_KEY "_" key
        Offer own;
        memset(&own, 0, sizeof(own));
        own.newest = o->newest;
        own.beta = o->beta;
        own.online = o->online;
        own.build = (int)json_number(manifest, OWN("build"));
        own.size = json_number(manifest, OWN("size")) > 0 ? (unsigned long long)json_number(manifest, OWN("size")) : 0;
        json_string(manifest, OWN("setup"), own.setup, sizeof(own.setup));
        json_string(manifest, OWN("sha256"), own.sha256, sizeof(own.sha256));
        own.here = own.build > 0 && safe_name(own.setup) && strlen(own.sha256) == 64 && own.size != 0 && own.size <= SETUP_MAX;
        if (!own.here) {
            own.build = 0;
            own.size = 0;
            own.setup[0] = own.sha256[0] = 0;
        } else {
            json_string(manifest, OWN("version"), own.version, sizeof(own.version));
            json_string(manifest, OWN("notes"), own.notes, sizeof(own.notes));
            /* the same build as on Windows: one set of notes. An older one never shows the newer one's. */
            if (own.build == o->build && !own.version[0]) memcpy(own.version, o->version, sizeof(own.version));
            if (own.build == o->build && !own.notes[0]) memcpy(own.notes, o->notes, sizeof(own.notes));
            if (!own.version[0]) snprintf(own.version, sizeof(own.version), "%d", own.build);
        }
        *o = own;
#undef OWN
        return 1;
    }
#endif
    return o->build > 0 && safe_name(o->setup) && strlen(o->sha256) == 64 && o->size != 0 && o->size <= SETUP_MAX;
}

/* The beta update unlocked for the signed-in player: GET /api/updates/beta answers {"manifest","signature"}, the
 * manifest as the signed text. 0 when there is none, nobody is signed in or the service does not answer. */
static int beta_offer(int local, Offer *o)
{
    static char answer[2 * MANIFEST_MAX], manifest[MANIFEST_MAX + 1];       /* check_thread's: one at a time */
    char path[64], sig[256];
    snprintf(path, sizeof(path), "/api/updates/beta?build=%d", local);
    if (account_call("GET", path, NULL, answer, sizeof(answer), 0, NULL) != 200) return 0;
    if (!json_string(answer, "manifest", manifest, sizeof(manifest)) ||
        !json_string(answer, "signature", sig, sizeof(sig)) || !signature_ok(manifest, strlen(manifest), sig)) {
        fprintf(stderr, "[UPDATE] a beta update is not signed by the project; it was ignored\n");
        return 0;
    }
    return read_offer(manifest, o) && o->beta && o->here;
}

static DWORD WINAPI check_thread(LPVOID unused)
{
    static char manifest[MANIFEST_MAX + 1];
    char sig[256];
    Memory m = { manifest, 0, MANIFEST_MAX }, s = { sig, 0, sizeof(sig) - 1 };
    int local = updater_local_build(), known = 0;
    const char *problem = NULL;
    Offer offer, beta;
    (void)unused;
    memset(&offer, 0, sizeof(offer));
    if (!http_get(L"/latest.json", to_memory, &m, NULL) || !http_get(L"/latest.json.sig", to_memory, &s, NULL)) {
        problem = "Could not reach the update server; you can play as you are.";
    } else {
        manifest[m.used] = 0;
        sig[s.used] = 0;
        if (!signature_ok(manifest, m.used, sig))
            problem = "The update information is not signed by the project; it was ignored.";
        else if (!read_offer(manifest, &offer) || offer.beta)       /* a beta is never everyone's update */
            problem = "The update information is incomplete; it was ignored.";
        else
            known = 1;
    }
    if (known) {
        InterlockedExchange(&g_public_build, offer.build);
        InterlockedExchange(&g_elsewhere, offer.newest > offer.build && offer.newest > local ? offer.newest : 0);
    }
    if (beta_offer(local, &beta) && beta.build > local && (!known || beta.build > offer.build)) {
        offer = beta;
        known = 1;
    }
    if (!known) {
        say(UPDATER_FAILED, "%s", problem);
        return 0;
    }
    EnterCriticalSection(&g_cs);
    g_build = offer.build;
    g_beta = offer.beta;
    g_beta_online = offer.online;
    g_size = offer.size;
    memcpy(g_version, offer.version, sizeof(g_version));
    memcpy(g_notes, offer.notes, sizeof(g_notes));
    memcpy(g_setup, offer.setup, sizeof(g_setup));
    memcpy(g_sha256, offer.sha256, sizeof(g_sha256));
    LeaveCriticalSection(&g_cs);
    if (offer.build <= local && g_elsewhere)
        say(UPDATER_CURRENT, "Build %d is not on " ONLINE_PLATFORM_NAME " yet.", (int)g_elsewhere);
    else if (offer.build <= local)
        say(UPDATER_CURRENT, "You have the newest version (build %d).", local);
    else
        say(UPDATER_AVAILABLE, "%s %s (build %d) is available; you have build %d.", offer.beta ? "Beta version" : "Version",
            offer.version, offer.build, local);
    return 0;
}

/* Tests: RECOMP_TEST_UPDATE_PROGRESS=<step>[,popup] shows a made-up update in progress, with no
 * network and no setup: step 1 is the download, 2..8 the setup's steps (setup/engine.py STAGE_NAMES).
 * ",popup" offers it first, so the launcher opens its "Update available" window, which then shows
 * the progress. Off by default; meant for pictures of the launcher (RECOMP_WINDOW_SHOT). */
static int test_progress(void)
{
    static const char *const names[] = {
        "Downloading the update", "Getting the new version", "Checking your game files", "Checking the build tools",
        "Preparing the game code", "Translating the game code", "Building the game (the longest step)", "Finishing up" };
    static const char *const messages[] = {
        "Downloading the setup for version test...", "Verifying the setup payload", "Verifying and preparing your dump",
        "Checking C++ compiler, Windows SDK, CMake and Ninja", "Analysis in progress (this may take several minutes)",
        "Lift in progress (this may take several minutes)", "Build in progress (this may take several minutes)",
        "Creating launch shortcuts and install receipt" };
    static const int permille[] = { 370, 10, 60, 110, 150, 215, 640, 975 };
    const char *test = getenv("RECOMP_TEST_UPDATE_PROGRESS");
    int step;
    if (!test || (step = atoi(test)) < 1 || step > 8) return 0;
    EnterCriticalSection(&g_cs);
    g_build = updater_local_build() + 1;
    g_size = 56u * 1024 * 1024;
    snprintf(g_version, sizeof(g_version), "%s", "test");
    snprintf(g_notes, sizeof(g_notes), "%s", "A made-up update for pictures of the launcher (RECOMP_TEST_UPDATE_PROGRESS).");
    LeaveCriticalSection(&g_cs);
    set_step(step, 8, names[step - 1]);
    g_started = GetTickCount64() - (ULONGLONG)(step == 1 ? 9 : 161) * 1000;
    InterlockedExchange64(&g_got, step == 1 ? (LONG64)(g_size * 37 / 100) : (LONG64)g_size);
    InterlockedExchange(&g_permille, permille[step - 1]);
    say(step == 1 ? UPDATER_DOWNLOADING : UPDATER_INSTALLING, "%s", messages[step - 1]);
    if (strstr(test, "popup")) {
        g_test_offer = GetTickCount64() + 1500;
        InterlockedExchange(&g_state, UPDATER_AVAILABLE);
    }
    return 1;
}

void updater_check(void)
{
    HANDLE t;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    if (test_progress()) return;
    if (g_state == UPDATER_CHECKING || g_state == UPDATER_DOWNLOADING || g_state == UPDATER_INSTALLING
            || g_state == UPDATER_STARTED) return;
    if (getenv("RECOMP_NO_UPDATE_CHECK")) return;
    account_init();         /* the saved sign-in: a beta update is asked for with it */
    InterlockedExchange(&g_state, UPDATER_CHECKING);
    t = CreateThread(NULL, 0, check_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else InterlockedExchange(&g_state, UPDATER_FAILED);
}

/* ---- download and start --------------------------------------------------------------------- */
#if !defined(_WIN32)
typedef struct { FILE *file; OnlineSha256 *hash; unsigned long long got, total; } Download;
#else
typedef struct { HANDLE file; BCRYPT_HASH_HANDLE hash; unsigned long long got, total; } Download;
#endif

/* "<index> <total> <key> <name>" from the setup, e.g. "5 7 lift Translating the game code";
 * anything else leaves the step as it was. */
static void read_stage_line(char *text)
{
    int index = 0, total = 0, used = 0;
    char key[32];
    size_t n = strlen(text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == ' ')) text[--n] = 0;
    if (sscanf(text, "%d %d %31s %n", &index, &total, key, &used) < 3 || !used || index < 1 || total < index
            || total > 30 || !text[used])
        return;
    set_step(index + 1, total + 1, text + used);
}

static int to_file(const void *data, DWORD size, void *user)
{
    Download *d = (Download *)user;
#if !defined(_WIN32)
    if (d->got + size > d->total || fwrite(data, 1, size, d->file) != size) return 0;
    online_sha256_add(d->hash, data, size);
#else
    DWORD written;
    if (d->got + size > SETUP_MAX) return 0;
    if (!WriteFile(d->file, data, size, &written, NULL) || written != size) return 0;
    BCryptHashData(d->hash, (PUCHAR)data, size, 0);
#endif
    d->got += size;
    InterlockedExchange64(&g_got, (LONG64)d->got);
    if (d->total) InterlockedExchange(&g_permille, (LONG)(d->got * 1000 / d->total));
    return 1;
}

static int to_file_sink(void *ctx, const char *data, unsigned n) { return to_file(data, n, ctx); }

/* The setup of a beta update, with the player's sign-in; a line that drops goes on where it stopped. */
static int beta_download(Download *d)
{
    char path[160];
    int tries, partial, status = 0;
    unsigned long long before;
    snprintf(path, sizeof(path), "/api/updates/beta/%s", g_setup);
    for (tries = 0; tries < 5 && d->got < d->total; tries++) {
        if (tries) Sleep(2000);
        before = d->got;
        status = account_download(path, before, to_file_sink, d, &partial);
        if (status == 200 && before) return 0;      /* sent from the start again: the hash will not hold */
        if (status > 0 && status != 200 && status != 206) break;      /* taken back, or signed out */
        if (status < 0) break;
        if (d->got > before) tries = 0;
    }
    return d->got == d->total;
}

static DWORD install_run(void);

#if !defined(_WIN32)
static DWORD WINAPI install_thread(LPVOID unused)
{
    (void)unused;
    return install_run();           /* one game at a time holds play.lock, so there is no other launcher */
}

/* The first line of a small file the setup writes, or "". */
static void first_line(const char *folder, const char *name, char *out, int size)
{
    char path[MAX_PATH * 2];
    FILE *f;
    size_t n;
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    out[0] = 0;
    if (!(f = fopen(path, "r"))) return;
    if (!fgets(out, size, f)) out[0] = 0;
    fclose(f);
    for (n = strlen(out); n && (out[n - 1] == '\n' || out[n - 1] == '\r'); ) out[--n] = 0;
}

#if defined(__APPLE__)
/* One of the system's own tools, waited for: its exit code, -1 when it did not run. */
static int run_tool(const char *const *argv)
{
    int code = -1;
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); }
        for (fd = 3; fd < 256; fd++) close(fd);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (pid < 0 || waitpid(pid, &code, 0) != pid || !WIFEXITED(code)) return -1;
    return WEXITSTATUS(code);
}

/* The setup app out of the checked disk image, beside it, and opened with the installation's folder: the player presses
 * Update there. The image was not downloaded by a browser, so macOS has no question about it. 1 when it is open. */
static int open_mac_setup(const char *image, const char *folder, const char *install)
{
    static const char app[] = "FFNY Online Setup.app";      /* scripts/build-setup.sh */
    char mount[MAX_PATH * 3], from[MAX_PATH * 3 + 32], to[MAX_PATH * 3];
    const char *attach[] = { "/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse", "-noautoopen", "-mountpoint", mount, image, NULL };
    const char *clear[] = { "/bin/rm", "-rf", to, NULL };
    const char *copy[] = { "/usr/bin/ditto", from, to, NULL };
    const char *detach[] = { "/usr/bin/hdiutil", "detach", "-force", mount, NULL };
    const char *start[] = { "/usr/bin/open", "-n", to, "--args", "-FFNYUpdateFolder", install, NULL };
    int ok;
    snprintf(mount, sizeof(mount), "%s/image", folder);
    snprintf(from, sizeof(from), "%s/%s", mount, app);
    snprintf(to, sizeof(to), "%s/%s", folder, app);
    mkdir(mount, 0700);
    run_tool(detach);               /* one an interrupted update left */
    if (run_tool(attach) != 0) return 0;
    ok = run_tool(clear) == 0 && run_tool(copy) == 0;
    run_tool(detach);
    rmdir(mount);
    unlink(image);                  /* its app is beside it now; the next update downloads its own */
    return ok && run_tool(start) == 0;
}
#endif

/* The checked setup, without its window, in a session of its own: closing the game does not stop it. */
static pid_t start_setup(const char *setup, const char *status)
{
    pid_t pid = fork();
    if (pid == 0) {
        int fd, null;
        sigset_t none;
        setsid();
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (access("/dev/fuse", F_OK)) setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
        null = open("/dev/null", O_RDWR);
        for (fd = 0; fd < 3; fd++) dup2(null, fd);
        for (fd = 3; fd < 4096; fd++) close(fd);
        execl(setup, setup, "--background-update", "--status-file", status, (char *)NULL);
        _exit(127);
    }
    return pid;
}

static DWORD install_run(void)
{
    char install[MAX_PATH * 2], data[MAX_PATH * 2], folder[MAX_PATH * 2 + 16], setup[MAX_PATH * 3], pending[MAX_PATH * 3 + 8],
        status[MAX_PATH * 3], text[256], hex[65];
    wchar_t url[160], wsetup[96];
    unsigned char digest[32] = { 0 }, want[32];
    Download d;
    pid_t pid;
    int i, ok, hashed, code = 0;
    if (!find_install(install, sizeof(install), data, sizeof(data))) {
        say(UPDATER_FAILED, "This copy was not installed by setup; update it from its source instead.");
        return 0;
    }
#if defined(__APPLE__)
    if (strlen(g_setup) < 5 || strcmp(g_setup + strlen(g_setup) - 4, ".dmg")) {     /* another system's setup */
        say(UPDATER_FAILED, "Build %d is not out for " ONLINE_PLATFORM_NAME " yet. Please look again later.", g_build);
        return 0;
    }
#endif
    snprintf(folder, sizeof(folder), "%s/update", install);
    snprintf(setup, sizeof(setup), "%s/%s", folder, g_setup);
    snprintf(pending, sizeof(pending), "%s.part", setup);
    snprintf(status, sizeof(status), "%s/status.txt", folder);
    mkdir(folder, 0700);
    memset(&d, 0, sizeof(d));
    d.total = g_size;
    d.file = fopen(pending, "wb");
    d.hash = online_sha256_begin();
    if (!d.file || !d.hash) {
        if (d.file) fclose(d.file);
        online_sha256_end(d.hash, NULL);
        say(UPDATER_FAILED, "Could not prepare the download in %s.", folder);
        return 0;
    }
    InterlockedExchange(&g_permille, 0);
    InterlockedExchange64(&g_got, 0);
    say(UPDATER_DOWNLOADING, "Downloading the setup for version %s...", g_version);
    MultiByteToWideChar(CP_UTF8, 0, g_setup, -1, wsetup, 96);
    _snwprintf(url, sizeof(url) / sizeof(url[0]), L"/%ls", wsetup);
    ok = g_beta ? beta_download(&d) : http_get(url, to_file, &d, NULL);
    if (fflush(d.file) || fsync(fileno(d.file))) ok = 0;
    fclose(d.file);
    hashed = online_sha256_end(d.hash, digest);
    for (i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    if (!ok || d.got != g_size || !hashed || !unhex(g_sha256, want, 32) || memcmp(digest, want, 32)) {
        unlink(pending);
        say(UPDATER_FAILED, ok ? "The downloaded setup did not match the signed update information; it was deleted."
                               : "The download did not finish; try again later.");
        return 0;
    }
    fprintf(stderr, "[UPDATE] checked %s: %s\n", g_setup, hex);
    /* Only now a program: nothing unchecked can be started from here. */
    if (chmod(pending, 0755) || rename(pending, setup)) {
        say(UPDATER_FAILED, "The setup could not be saved in %s.", folder);
        return 0;
    }
#if defined(__APPLE__)
    if (open_mac_setup(setup, folder, install))
        say(UPDATER_STARTED, "The setup for version %s is open. Press Update there.", g_version);
    else
        say(UPDATER_FAILED, "The downloaded setup could not be opened; your current version still plays.");
    (void)status; (void)text; (void)code; (void)pid;
    return 0;
#else
    unlink(status);
    for (i = 0; i < 2; i++) {
        snprintf(pending, sizeof(pending), "%s.%s", status, i ? "stage" : "progress");
        unlink(pending);
    }
    if ((pid = start_setup(setup, status)) < 0) { say(UPDATER_FAILED, "The setup could not be started."); return 0; }
    InterlockedExchange(&g_permille, 0);
    set_step(0, 0, "");                 /* until the setup names its first step */
    say(UPDATER_INSTALLING, "Installing version %s...", g_version);
    while (waitpid(pid, &code, WNOHANG) == 0) {
        int permille;
        Sleep(500);
        first_line(folder, "status.txt", text, sizeof(text));
        if (text[0]) {
            EnterCriticalSection(&g_cs);
            snprintf(g_message, sizeof(g_message), "%s", text);
            LeaveCriticalSection(&g_cs);
        }
        first_line(folder, "status.txt.progress", text, sizeof(text));
        if (text[0] && (permille = atoi(text)) >= 0 && permille <= 1000) InterlockedExchange(&g_permille, permille);
        first_line(folder, "status.txt.stage", text, sizeof(text));
        if (text[0]) read_stage_line(text);
    }
    if (WIFEXITED(code) && WEXITSTATUS(code) == 0) {
        InterlockedExchange(&g_permille, 1000);
        say(UPDATER_INSTALLED, "Version %s is installed. Restart to play it.", g_version);
        return 0;
    }
    first_line(folder, "status.txt", text, sizeof(text));
    if (!strncmp(text, "Setup stopped: ", 15))
        say(UPDATER_FAILED, "The update stopped: %s. Your current version still plays.", text + 15);
    else
        say(UPDATER_FAILED, "The update stopped (code %d); your current version still plays.", WIFEXITED(code) ? WEXITSTATUS(code) : -1);
    return 0;
#endif
}

/* setup/linux/launcher.sh, which waits for this game to end, starts the installed version again. */
void updater_restart(void)
{
    char install[MAX_PATH * 2], data[MAX_PATH * 2], path[MAX_PATH * 3];
    FILE *f;
    if (!find_install(install, sizeof(install), data, sizeof(data))) return;
    snprintf(path, sizeof(path), "%s/restart", install);
    if ((f = fopen(path, "w")) != NULL) fclose(f);
}
#else
static DWORD WINAPI install_thread(LPVOID unused)
{
    HANDLE m;
    DWORD r;
    (void)unused;
    if (!update_lock(&m)) {
        say(UPDATER_FAILED, "Another FFNY launcher (the one in the tray?) is already downloading this update; "
                            "it goes on there. Open that one, or try again once it is done.");
        return 0;
    }
    r = install_run();
    update_unlock(m);
    return r;
}

static DWORD install_run(void)
{
    char install[MAX_PATH * 2], data[MAX_PATH * 2], line[MAX_PATH * 2], hex[65];
    wchar_t wpath[MAX_PATH * 2], wdir[MAX_PATH * 2], url[160], wsetup[96];
    unsigned char digest[32], want[32];
    Download d;
    int i, ok;
    if (!find_install(install, sizeof(install), data, sizeof(data))) {
        say(UPDATER_FAILED, "This copy was not installed by setup; update it from its source instead.");
        return 0;
    }
    MultiByteToWideChar(CP_UTF8, 0, g_setup, -1, wsetup, 96);
    if (!update_path(wdir, MAX_PATH * 2, NULL) || !update_path(wpath, MAX_PATH * 2, wsetup)) {
        say(UPDATER_FAILED, "Could not prepare the download folder (the temp folder's path is too long).");
        return 0;
    }
    CreateDirectoryW(wdir, NULL);
    {
        /* the setups of earlier updates (about 56 MB each) stayed here for good */
        WIN32_FIND_DATAW found;
        HANDLE h;
        wchar_t pattern[MAX_PATH * 2], old[MAX_PATH * 2];
        if (update_path(pattern, MAX_PATH * 2, L"DefJamSetup-*.exe") &&
            (h = FindFirstFileW(pattern, &found)) != INVALID_HANDLE_VALUE) {
            do {
                if (_wcsicmp(found.cFileName, wsetup) && update_path(old, MAX_PATH * 2, found.cFileName))
                    DeleteFileW(old);
            } while (FindNextFileW(h, &found));
            FindClose(h);
        }
    }
    _snwprintf(url, sizeof(url) / sizeof(url[0]), L"/%s", wsetup);
    memset(&d, 0, sizeof(d));
    d.total = g_size;
    d.file = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (d.file == INVALID_HANDLE_VALUE || BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &d.hash, NULL, 0, NULL, 0, 0)) {
        DWORD err = d.file == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        if (d.file != INVALID_HANDLE_VALUE) CloseHandle(d.file);
        if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION)
            say(UPDATER_FAILED, "The update's setup is in use by another program (another launcher, or the setup "
                                "itself still running); try again in a minute.");
        else
            say(UPDATER_FAILED, "Could not prepare the download folder (error %lu).", (unsigned long)err);
        return 0;
    }
    InterlockedExchange(&g_permille, 0);
    InterlockedExchange64(&g_got, 0);
    say(UPDATER_DOWNLOADING, "Downloading the setup for version %s...", g_version);
    ok = g_beta ? beta_download(&d) : http_get(url, to_file, &d, NULL);
    CloseHandle(d.file);
    BCryptFinishHash(d.hash, digest, 32, 0);
    BCryptDestroyHash(d.hash);
    for (i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    if (!ok || d.got != g_size || !unhex(g_sha256, want, 32) || memcmp(digest, want, 32)) {
        DeleteFileW(wpath);
        say(UPDATER_FAILED, ok ? "The downloaded setup did not match the signed update information; it was deleted."
                               : "The download did not finish; try again later.");
        return 0;
    }
    /* The setup runs without its window (--silent) while this launcher stays open: the new
     * version is built beside the running one (setup/engine.py --allow-running; each version
     * has its own executable) and this launcher shows the setup's status and progress files. */
    {
        wchar_t cmd[MAX_PATH * 8], winstall[MAX_PATH * 2], wdata[MAX_PATH * 2], wstatus[MAX_PATH * 2], wlog[MAX_PATH * 2];
        wchar_t wprogress[MAX_PATH * 2], wstage[MAX_PATH * 2];
        char text[256];
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        DWORD code = 1;
        update_path(wstatus, MAX_PATH * 2, L"status.txt");
        update_path(wprogress, MAX_PATH * 2, L"status.txt.progress");
        update_path(wstage, MAX_PATH * 2, L"status.txt.stage");
        update_path(wlog, MAX_PATH * 2, L"update-log.txt");
        DeleteFileW(wstatus);
        DeleteFileW(wprogress);
        DeleteFileW(wstage);
        WideCharToMultiByte(CP_UTF8, 0, wlog, -1, line, (int)sizeof(line), NULL, NULL);    /* for the message */
        MultiByteToWideChar(CP_UTF8, 0, install, -1, winstall, MAX_PATH * 2);
        MultiByteToWideChar(CP_UTF8, 0, data, -1, wdata, MAX_PATH * 2);
        _snwprintf(cmd, sizeof(cmd) / sizeof(cmd[0]),
                   L"\"%s\" --silent --reuse-extracted --allow-running --install-prerequisites --no-shortcuts"
                   L" --install-dir \"%s\" --data-dir \"%s\" --status-file \"%s\" --log \"%s\"",
                   wpath, winstall, wdata, wstatus, wlog);
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                            NULL, NULL, &si, &pi)) {
            say(UPDATER_FAILED, "The setup could not be started.");
            return 0;
        }
        CloseHandle(pi.hThread);
        InterlockedExchange(&g_permille, 0);
        set_step(0, 0, "");             /* until the setup names its first step */
        say(UPDATER_INSTALLING, "Installing version %s...", g_version);
        while (WaitForSingleObject(pi.hProcess, 500) == WAIT_TIMEOUT) {
            FILE *f = _wfopen(wstatus, L"r");
            if (f) {
                if (fgets(text, sizeof(text), f)) {
                    size_t n = strlen(text);
                    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = 0;
                    EnterCriticalSection(&g_cs);
                    snprintf(g_message, sizeof(g_message), "%s", text);
                    LeaveCriticalSection(&g_cs);
                }
                fclose(f);
            }
            if ((f = _wfopen(wprogress, L"r")) != NULL) {
                int permille;
                if (fscanf(f, "%d", &permille) == 1 && permille >= 0 && permille <= 1000)
                    InterlockedExchange(&g_permille, permille);
                fclose(f);
            }
            if ((f = _wfopen(wstage, L"r")) != NULL) {
                if (fgets(text, sizeof(text), f)) read_stage_line(text);
                fclose(f);
            }
        }
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        if (code == 0) {
            InterlockedExchange(&g_permille, 1000);
            say(UPDATER_INSTALLED, "Version %s is installed. Restart to play it.", g_version);
        } else {
            /* the setup's own reason, its last "Setup stopped: ..." line (players only saw a code) */
            char why[200] = "";
            FILE *f;
            size_t n;
            if ((f = _wfopen(wlog, L"r")) != NULL) {
                while (fgets(text, sizeof(text), f))
                    if (!strncmp(text, "Setup stopped: ", 15)) snprintf(why, sizeof(why), "%s", text + 15);
                fclose(f);
            }
            for (n = strlen(why); n && (why[n - 1] == '\n' || why[n - 1] == '\r' || why[n - 1] == '.'); ) why[--n] = 0;
            if (why[0])
                say(UPDATER_FAILED, "The update stopped: %s. Your current version still plays. Details: %s",
                    why, line);
            else
                say(UPDATER_FAILED, "The update stopped (code %lu); your current version still plays. Details: %s",
                    (unsigned long)code, line);
        }
    }
    return 0;
}

/* The new version's launcher can only take play.lock once this game -- and the old launcher
 * waiting for it -- has exited: a hidden helper waits for this process, then starts it. */
void updater_restart(void)
{
    char install[MAX_PATH * 2], data[MAX_PATH * 2], cmd[MAX_PATH * 6];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    if (!find_install(install, sizeof(install), data, sizeof(data))) return;
    snprintf(cmd, sizeof(cmd),
             "powershell.exe -NoProfile -WindowStyle Hidden -Command \"Wait-Process -Id %lu -ErrorAction SilentlyContinue; "
             "Start-Sleep -Seconds 2; Start-Process -FilePath '%s\\DefJamLauncher.exe' -WorkingDirectory '%s'\"",
             (unsigned long)GetCurrentProcessId(), install, install);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}
#endif

void updater_install(void)
{
    HANDLE t;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    if (g_state != UPDATER_AVAILABLE && g_state != UPDATER_FAILED) return;
    if (!g_build || getenv("RECOMP_TEST_UPDATE_PROGRESS")) return;
    saves_backup_before_update();       /* save-backups/: the saves as they were before this build */
    InterlockedExchange64(&g_got, 0);
    set_step(1, 1 + SETUP_STEPS_DEFAULT, "Downloading the update");
    g_started = GetTickCount64();
    InterlockedExchange(&g_state, UPDATER_DOWNLOADING);
    t = CreateThread(NULL, 0, install_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

enum UpdaterState updater_state(void)
{
    /* RECOMP_TEST_UPDATE_PROGRESS=<step>,popup: offered for a moment (the launcher opens its
     * window), then in progress */
    if (g_test_offer && GetTickCount64() >= g_test_offer) {
        g_test_offer = 0;
        InterlockedExchange(&g_state, g_step == 1 ? UPDATER_DOWNLOADING : UPDATER_INSTALLING);
    }
    return (enum UpdaterState)g_state;
}

int updater_is_beta(void) { return g_beta; }
int updater_beta_with_everyone(void) { return g_beta && g_beta_online > 0; }

/* The tries so far to install this beta by itself, plus one: "<build> <tries>" beside the downloaded setup. */
#if !defined(_WIN32)
#define UPDATE_FOPEN(path, mode) fopen(path, mode)
#else
#define UPDATE_FOPEN(path, mode) _wfopen(path, L##mode)
#endif
static int beta_try(int build)
{
    int was = 0, tries = 0;
    FILE *f;
#if !defined(_WIN32)
    /* not in update/, which goes with a finished update: a beta that crashes and is taken back must not come again and
     * again (setup/linux/launcher.sh) */
    char install[MAX_PATH * 2], data[MAX_PATH * 2], path[MAX_PATH * 3];
    if (!find_install(install, sizeof(install), data, sizeof(data))) return 0;
    snprintf(path, sizeof(path), "%s/beta-auto.txt", install);
#else
    wchar_t dir[MAX_PATH * 2], path[MAX_PATH * 2];
    if (!update_path(dir, MAX_PATH * 2, NULL) || !update_path(path, MAX_PATH * 2, L"beta-auto.txt")) return 0;
    CreateDirectoryW(dir, NULL);
#endif
    if ((f = UPDATE_FOPEN(path, "r")) != NULL) {
        if (fscanf(f, "%d %d", &was, &tries) != 2 || was != build) tries = 0;
        fclose(f);
    }
    if (tries < 0 || tries >= BETA_AUTO_TRIES || (f = UPDATE_FOPEN(path, "w")) == NULL) return 0;    /* not counted: not done */
    fprintf(f, "%d %d\n", build, tries + 1);
    return fclose(f) == 0;
}

int updater_beta_auto(void)
{
    static int asked, on;       /* asked: the build decided on */
    if (g_state == UPDATER_AVAILABLE && g_beta && g_build != asked) {
        asked = g_build;
        on = updater_can_install() && beta_try(g_build);
        if (on) {
            fprintf(stderr, "[UPDATE] beta build %d installs by itself\n", g_build);
            updater_install();
        }
    }
    return on && g_beta && g_build == asked;
}

int updater_public_build(void) { return (int)g_public_build; }
int updater_elsewhere_build(void) { return (int)g_elsewhere; }

void updater_info(int *build, char *version, int version_size, char *notes, int notes_size)
{
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    if (build) *build = g_build;
    if (version_size > 0) snprintf(version, (size_t)version_size, "%s", g_version);
    if (notes_size > 0) snprintf(notes, (size_t)notes_size, "%s", g_notes);
    LeaveCriticalSection(&g_cs);
}

double updater_progress(void) { return g_permille / 1000.0; }

int updater_stage(int *index, int *total, char *name, int size)
{
    int step;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    step = g_step;
    if (index) *index = g_step;
    if (total) *total = g_steps;
    if (size > 0) snprintf(name, (size_t)size, "%s", g_step_name);
    LeaveCriticalSection(&g_cs);
    return step > 0;
}

int updater_elapsed(void)
{
    ULONGLONG started = g_started;
    return started ? (int)((GetTickCount64() - started) / 1000) : 0;
}

int updater_download(unsigned long long *got, unsigned long long *total)
{
    if (got) *got = (unsigned long long)InterlockedCompareExchange64(&g_got, 0, 0);
    if (total) *total = g_size;
    return g_size > 0;
}

void updater_message(char *text, int size)
{
    if (size <= 0) return;
    InitOnceExecuteOnce(&g_once, init_once, NULL, NULL);
    EnterCriticalSection(&g_cs);
    snprintf(text, (size_t)size, "%s", g_message);
    LeaveCriticalSection(&g_cs);
}

#endif
