/* FFNY 8-Way: stages brought back from the story's cutscene sets (Crow's Alley first), for the 8-way build only.
 *
 * kit/stages/build_stages.py (play-8way.ps1 runs it before every start) writes copies of the game files the stages
 * change (assets/djv2.sod: the Venue row; assets/v2ta.viv: camera banks; assets/nis.viv: the fly-in; assets/v2bg.viv:
 * the post effects) to
 * <8-way folder>/8way-stages/out, with manifest.ini naming, for each copy, the size and time of the file it was made
 * from. This serves those copies in place of the game's own through the toolkit's game-file redirect, at the front
 * of the chain (after the community content, pc_content.c, and the language packs, pc_language.c; every other path
 * goes on down that chain).
 *
 * It serves them only when every base is still the file the game would load now (the chain's answer, else
 * <data>/override, else the dump), with the same size and time: a copy made from another version would hide a
 * content pack's or the override's changes. Otherwise it serves none and says why; the next start rebuilds them.
 * Only with RECOMP_EIGHTWAY=1 (the 8-way launchers); RECOMP_8WAY_STAGES=0 turns it off.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <windows.h>
typedef WCHAR ews_char;
#else
#include "host.h"
typedef char ews_char;
#endif

#if !defined(EWS_NO_GUEST)
#include <stdint.h>
#include <stddef.h>
extern ptrdiff_t g_xbox_mem_offset;
#define EWS_MEM32(a) (*(volatile uint32_t *)((uintptr_t)(uint32_t)(a) + g_xbox_mem_offset))
#endif

extern BOOL (*g_xbox_game_file_redirect)(const char *relative, ews_char *host_path, DWORD size);

#define EWS_MAX 8
#define EWS_PATH 1024

static struct {
    char rel[128];
    char host[EWS_PATH + 160];  /* UTF-8 */
} g_ews[EWS_MAX];
static int g_ews_n;
static BOOL (*g_ews_previous)(const char *relative, ews_char *host_path, DWORD size);

static int ews_same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a == '\\' ? '/' : (char)tolower((unsigned char)*a);
        char y = *b == '\\' ? '/' : (char)tolower((unsigned char)*b);
        if (x != y) return 0;
    }
    return *a == *b;
}

/* size and time (seconds) of a UTF-8 path; 0 when it is not a file */
static int ews_stat(const char *path, long long *size, long long *mtime)
{
#if defined(_WIN32)
    WCHAR w[EWS_PATH];
    struct _stat64 st;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, EWS_PATH) || _wstat64(w, &st) || !(st.st_mode & _S_IFREG))
        return 0;
#else
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return 0;
#endif
    *size = (long long)st.st_size;
    *mtime = (long long)st.st_mtime;
    return 1;
}

static FILE *ews_fopen(const char *path)
{
#if defined(_WIN32)
    WCHAR w[EWS_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, EWS_PATH)) return NULL;
    return _wfopen(w, L"rb");
#else
    return fopen(path, "rb");
#endif
}

/* an environment variable as UTF-8 ("" when unset) */
static void ews_env(const char *name, char *out, size_t size)
{
#if defined(_WIN32)
    WCHAR wname[64], *v;
    out[0] = 0;
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 64) || !(v = _wgetenv(wname))) return;
    if (!WideCharToMultiByte(CP_UTF8, 0, v, -1, out, (int)size, NULL, NULL)) out[0] = 0;
#else
    const char *v = getenv(name);
    snprintf(out, size, "%s", v ? v : "");
#endif
}

static void ews_native(char *p)
{
#if defined(_WIN32)
    for (; *p; p++) if (*p == '/') *p = '\\';
#else
    (void)p;
#endif
}

/* the file the game would load for rel without the stages: the chain below, <data>/override, the dump */
static int ews_base(const char *data, const char *rel, char *out, size_t size, const char **kind)
{
    long long s, t;
    if (g_ews_previous) {
        ews_char host[EWS_PATH];
        if (g_ews_previous(rel, host, EWS_PATH)) {
#if defined(_WIN32)
            if (!WideCharToMultiByte(CP_UTF8, 0, host, -1, out, (int)size, NULL, NULL)) return 0;
#else
            snprintf(out, size, "%s", host);
#endif
            *kind = "content or language pack";
            return 1;
        }
    }
    snprintf(out, size, "%s/override/%s", data, rel);
    ews_native(out);
    if (ews_stat(out, &s, &t)) { *kind = "override"; return 1; }
    snprintf(out, size, "%s/extracted/%s", data, rel);
    ews_native(out);
    *kind = "dump";
    return ews_stat(out, &s, &t);
}

/* game-bases.ini beside the copies: for each file the stages change, the file the game loads this run without them
 * (UTF-8 path|size|time). build_stages.py takes its bases from here first, so a setting it reads differently from
 * the game (Community content in offline play, 2026-12-10) is right again at the next start. */
static const char *const k_ews_files[] = { "assets/djv2.sod", "assets/v2ta.viv", "assets/nis.viv", "assets/v2bg.viv" };

static void ews_write_bases(const char *data, const char *dir)
{
    char path[EWS_PATH + 32], base[EWS_PATH];
    FILE *f;
    size_t i;
    snprintf(path, sizeof path, "%s/game-bases.ini", dir);
    ews_native(path);
#if defined(_WIN32)
    {
        WCHAR w[EWS_PATH + 32];
        if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, EWS_PATH + 32) || !(f = _wfopen(w, L"wb"))) return;
    }
#else
    if (!(f = fopen(path, "wb"))) return;
#endif
    fprintf(f, "[game-bases]\n");
    for (i = 0; i < sizeof k_ews_files / sizeof k_ews_files[0]; i++) {
        const char *kind = "";
        long long s, t;
        if (ews_base(data, k_ews_files[i], base, sizeof base, &kind) && ews_stat(base, &s, &t))
            fprintf(f, "file=%s|%s|%lld|%lld\n", k_ews_files[i], base, s, t);
    }
    fclose(f);
}

/* Crow's Alley's sounds. The game's audio table (default.xbe 0x2DC220.., 44 bytes a core ID: flags, announcer,
 * speech, crowd, archive, ambient, ambient2, sound bank, ...) has a placeholder at core 18, 16A's: Stapleton
 * Athletics' gym (Joshua, 2026-12-10). Core 17's entry (Crow's Office: the same no-crowd, no-announcer entry) cannot be
 * used through the Venue row: a fight at core 17 reads BlazinKO_<venue>.xml (sub_0008ABF0, cores 4/5/7/17), which 16A
 * does not have, and crashed (sub_0002B640). So core 18's archive, ambient and sound-bank pointers take core 17's, in
 * guest memory, only when both entries are the retail ones. Nothing else uses core 18 (08A/18A/20B are cut, 16A was
 * cinema only). It runs from eightway_fight_setup (fight init, on the game's own thread), never from the file
 * redirect: host threads call the redirect too (netplay's game-file print, at start-up), and the first version, which
 * patched at the first redirect call, killed the game at every start with no crash report (2026-12-10). */
#define EWS_AUDIO_17 0x002DC400u      /* core 17: archive, ambient, ambient2, sound bank */
#define EWS_AUDIO_18 0x002DC42Cu      /* core 18: the same four */
void eightway_stages_fight(void)
{
#if !defined(EWS_NO_GUEST)
    static int done;
    int i;
    if (done || !g_ews_n) return;
    done = 1;
    if (EWS_MEM32(EWS_AUDIO_17 + 4) != 0x0028D63Cu || EWS_MEM32(EWS_AUDIO_18 + 4) != 0x0028D664u ||
        EWS_MEM32(EWS_AUDIO_17 + 12) != 0x0028D648u || EWS_MEM32(EWS_AUDIO_18 + 12) != 0x0028D668u) {
        fprintf(stderr, "[8WAY-STAGES] audio table not the retail one: Crow's Alley keeps its own sounds\n");
        return;
    }
    for (i = 0; i < 4; i++) EWS_MEM32(EWS_AUDIO_18 + 4u * i) = EWS_MEM32(EWS_AUDIO_17 + 4u * i);
    fprintf(stderr, "[8WAY-STAGES] Crow's Alley's sounds: Crow's Office's ambience and hits (core 18 audio entry)\n");
#endif
}

static BOOL ews_redirect(const char *relative, ews_char *host_path, DWORD size)
{
    int i;
    for (i = 0; i < g_ews_n; i++) {
        if (!ews_same(relative, g_ews[i].rel)) continue;
#if defined(_WIN32)
        if (!MultiByteToWideChar(CP_UTF8, 0, g_ews[i].host, -1, host_path, (int)size)) break;
#else
        if ((size_t)snprintf(host_path, size, "%s", g_ews[i].host) >= size) break;
#endif
        return TRUE;
    }
    return g_ews_previous ? g_ews_previous(relative, host_path, size) : FALSE;
}

void eightway_stages_start(void)
{
    char on[8], off[8], data[EWS_PATH], dir[EWS_PATH], path[EWS_PATH + 32], line[1600], stages[160] = "";
    FILE *f;
    int n = 0, bad = 0, k;
    ews_env("RECOMP_EIGHTWAY", on, sizeof on);
    ews_env("RECOMP_8WAY_STAGES", off, sizeof off);
    if (strcmp(on, "1")) return;
    if (!strcmp(off, "0")) { fprintf(stderr, "[8WAY-STAGES] off for this run (RECOMP_8WAY_STAGES=0)\n"); return; }
    ews_env("DEFJAM_DATA", data, sizeof data);
    ews_env("RECOMP_8WAY_STAGES_DIR", dir, sizeof dir);
    if (!dir[0]) snprintf(dir, sizeof dir, "8way-stages/out");
    ews_native(dir);
    g_ews_previous = g_xbox_game_file_redirect;
    if (data[0]) ews_write_bases(data, dir);
    snprintf(path, sizeof path, "%s/manifest.ini", dir);
    ews_native(path);
    if (!data[0] || !(f = ews_fopen(path))) {
        fprintf(stderr, "[8WAY-STAGES] no stages this run: %s not found (start with a Play FFNY 8-Way launcher)\n",
                data[0] ? path : "DEFJAM_DATA");
        return;
    }
    while (fgets(line, sizeof line, f)) {
        char *s = line, *field[5];
        long long want_size, want_time, out_size, have_size, have_time;
        const char *kind = "";
        char base[EWS_PATH];
        s[strcspn(s, "\r\n")] = 0;
        if (!strncmp(s, "stages=", 7)) { snprintf(stages, sizeof stages, "%s", s + 7); continue; }
        if (strncmp(s, "file=", 5)) continue;
        field[0] = s + 5;
        for (k = 1; k < 5; k++) {
            char *bar = strchr(field[k - 1], '|');
            if (!bar) break;
            *bar = 0;
            field[k] = bar + 1;
        }
        if (k < 5 || n >= EWS_MAX || strlen(field[0]) >= sizeof g_ews[0].rel || strstr(field[0], "..")) { bad = 1; break; }
        want_size = atoll(field[2]);
        want_time = atoll(field[3]);
        out_size = atoll(field[4]);
        if (!ews_base(data, field[0], base, sizeof base, &kind) || !ews_stat(base, &have_size, &have_time) ||
            have_size != want_size || have_time != want_time) {
            fprintf(stderr, "[8WAY-STAGES] %s changed since the stages were built (made from the %s, the game now "
                    "loads %s from the %s): no stages this run, the next start rebuilds them\n",
                    field[0], field[1], field[0], kind);
            bad = 1;
            break;
        }
        snprintf(g_ews[n].rel, sizeof g_ews[n].rel, "%s", field[0]);
        snprintf(g_ews[n].host, sizeof g_ews[n].host, "%s/%s", dir, field[0]);
        ews_native(g_ews[n].host);
        if (!ews_stat(g_ews[n].host, &have_size, &have_time) || have_size != out_size) {
            fprintf(stderr, "[8WAY-STAGES] %s is missing or incomplete: no stages this run\n", g_ews[n].host);
            bad = 1;
            break;
        }
        n++;
    }
    fclose(f);
    if (bad || !n) {
        g_ews_n = 0;
        if (!bad) fprintf(stderr, "[8WAY-STAGES] the manifest lists no files: no stages this run\n");
        return;
    }
    g_ews_n = n;
    g_xbox_game_file_redirect = ews_redirect;
    fprintf(stderr, "[8WAY-STAGES] %s: %d file(s) served from %s\n", stages[0] ? stages : "stages", n, dir);
    for (k = 0; k < n; k++) fprintf(stderr, "[8WAY-STAGES]   %s\n", g_ews[k].rel);
}
