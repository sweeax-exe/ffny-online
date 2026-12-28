/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The checks of integrity.h on the running game. They only look and report; what follows is the account service's
 * decision (relay/accounts/tamper.go) and the team's. */
#define _CRT_SECURE_NO_WARNINGS
#include "integrity.h"
#include "anticheat.h"
#include "eightway.h"
#include "wine_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomp/gen/recomp_types.h"

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#include <softpub.h>
#include <tlhelp32.h>
#include <wintrust.h>
#pragma comment(lib, "version.lib")
#pragma comment(lib, "wintrust.lib")

#define ACTOR_STRIDE   0x12E8u
#define G_MATCH_PHASE  0x003B8F30u      /* 0 start, 1 fighting, 2 decided, 3 finished */
#define BLOCK          0x10000u         /* the code is compared 64 KiB at a time */
#define PASS_MS        10000u           /* between two passes over the code, the clocks and the programs */
#define TELL_MS        2000u            /* between two looks whether there is something to tell the service */
#define WATCH_MS       (30u * 60000u)
#define DLLS_MAX       6
#define FOUND_MAX      6

static const uint32_t k_field[INTEGRITY_FIELDS] = { 0x350u, 0x354u, 0x358u, 0x364u };

static IntegrityTrap g_trap;                    /* the game thread's */
static volatile uint32_t g_bait[INTEGRITY_BAITS];       /* the first fighter's health, as a float and in percent */
static uint32_t g_bait_was[INTEGRITY_BAITS];
static int g_bait_on;

static SRWLOCK g_lock = SRWLOCK_INIT;           /* everything below */
static volatile LONG g_off = -1;                /* 1: under Wine, nothing is looked at */
static HANDLE g_thread;
static ULONGLONG g_until;
static unsigned g_clock_bad, g_code_bad;
static uint32_t g_code_at;
static char g_dlls[DLLS_MAX][48];
static int g_ndlls;
static char g_found[FOUND_MAX][64];
static int g_nfound;

/* the watch thread's own */
static const uint8_t *g_text;
static uint32_t g_text_rva, g_text_n, g_blocks;
static uint64_t *g_sum;
static uint8_t *g_seen;                         /* a block that differed in the pass before */

static int off(void)
{
    if (g_off < 0) {
        wine_info w;
        InterlockedExchange(&g_off, wine_info_read(&w) ? 1 : 0);
        if (g_off) fprintf(stderr, "[INTEGRITY] not looked at under Wine\n");
    }
    return g_off > 0;
}

/* ---------------------------------------------------------------- memory */

static int read_records(uint32_t rec[][INTEGRITY_FIELDS])
{
    uint32_t base = eightway_actors(), end = eightway_actors_end();
    int slots = (int)((end - base) / ACTOR_STRIDE), s, f;
    if (slots > INTEGRITY_SLOTS) slots = INTEGRITY_SLOTS;
    for (s = 0; s < slots; s++)
        for (f = 0; f < INTEGRITY_FIELDS; f++) rec[s][f] = MEM32(base + (uint32_t)s * ACTOR_STRIDE + k_field[f]);
    return slots;
}

/* tests: RECOMP_TEST_TAMPER=health | bait | code | clock, once every 60 frames, as a program outside would do it */
static const char *tamper(void)
{
    static const char *v;
    static int read;
    if (!read) { read = 1; v = getenv("RECOMP_TEST_TAMPER"); if (!v) v = ""; }
    return v;
}

/* What was found goes to the service and not into the log on the player's PC (owner, 2026-12-26); there only in a test that
 * makes the finding itself. */
static int say(void)
{
    const char *t = tamper();
    return !strcmp(t, "health") || !strcmp(t, "bait") || !strcmp(t, "code") || !strcmp(t, "clock") ||
           !strcmp(t, "show");      /* changes nothing: the log names what a clean fight finds */
}

void integrity_frame_done(void)
{
    uint32_t rec[INTEGRITY_SLOTS][INTEGRITY_FIELDS];
    float now, top, pct;
    int slots;
    g_trap.armed = 0;
    if (off() || MEM32(G_MATCH_PHASE) != 1u) return;    /* setting a fight up fills the records between two steps too */
    slots = read_records(rec);
    if (slots <= 0) return;
    integrity_trap_set(&g_trap, (const uint32_t (*)[INTEGRITY_FIELDS])rec, slots);
    memcpy(&now, &rec[0][0], 4);
    memcpy(&top, &rec[0][1], 4);
    pct = top > 0.0f && now >= 0.0f && now <= top ? 100.0f * now / top : 0.0f;
    g_bait[0] = g_bait_was[0] = rec[0][0];
    g_bait[1] = g_bait_was[1] = (uint32_t)(pct + 0.5f);
    g_bait_on = 1;
    if (tamper()[0]) {
        static unsigned n;
        if (++n % 60 == 0) {
            if (!strcmp(tamper(), "health")) MEMF(eightway_actors() + k_field[0]) += 1.0f;
            else if (!strcmp(tamper(), "bait")) g_bait[1] = 100000;
        }
    }
}

void integrity_frame_begin(void)
{
    uint32_t rec[INTEGRITY_SLOTS][INTEGRITY_FIELDS], was;
    int slots, i, bait = 0, s, f;
    if (!g_trap.armed) return;
    if (MEM32(G_MATCH_PHASE) != 1u) { g_trap.armed = g_bait_on = 0; return; }
    slots = read_records(rec);
    was = g_trap.writes;
    integrity_trap_check(&g_trap, (const uint32_t (*)[INTEGRITY_FIELDS])rec, slots);
    for (i = 0; g_bait_on && i < INTEGRITY_BAITS; i++) if (g_bait[i] != g_bait_was[i]) bait = 1;
    g_bait_on = 0;
    if (bait) { g_trap.baits++; g_trap.fields |= 0x80u; }
    if (say() && g_trap.writes != was && g_trap.writes <= 5)
        for (s = 0; s < slots; s++)
            for (f = 0; f < INTEGRITY_FIELDS; f++)
                if (rec[s][f] != g_trap.rec[s][f])
                    fprintf(stderr, "[INTEGRITY] fighter %d +%03X changed while no game code ran: %08X -> %08X\n", s, k_field[f],
                            g_trap.rec[s][f], rec[s][f]);
    if (say() && bait && g_trap.baits <= 5) fprintf(stderr, "[INTEGRITY] a bait value was written\n");
}

/* ---------------------------------------------------------------- code */

/* The code as the .exe on the disk holds it, moved to where Windows loaded it; summed up block by block. A file that is
 * not the running one any more (replaced by an update) is not used: then the memory as it is now is the measure. */
static void code_baseline(void)
{
    uint8_t *mod = (uint8_t *)GetModuleHandleW(NULL), *copy = NULL;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(mod + ((IMAGE_DOS_HEADER *)mod)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt), *text = NULL;
    IMAGE_DATA_DIRECTORY rel = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    wchar_t path[1024];
    uint8_t head[4096];
    HANDLE h;
    DWORD got = 0, i;
    int disk = 0;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (!memcmp(sec[i].Name, ".text", 6)) text = &sec[i];
    if (!text) return;
    g_text_rva = text->VirtualAddress;
    g_text_n = text->Misc.VirtualSize < text->SizeOfRawData ? text->Misc.VirtualSize : text->SizeOfRawData;
    g_text = mod + g_text_rva;
    g_blocks = (g_text_n + BLOCK - 1) / BLOCK;
    g_sum = (uint64_t *)calloc(g_blocks, sizeof *g_sum);
    g_seen = (uint8_t *)calloc(g_blocks, 1);
    if (!g_sum || !g_seen) { g_blocks = 0; return; }
    if (GetModuleFileNameW(NULL, path, 1024) &&
        (h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL)) != INVALID_HANDLE_VALUE) {
        IMAGE_NT_HEADERS *fnt;
        LONG at = ((IMAGE_DOS_HEADER *)mod)->e_lfanew;
        LARGE_INTEGER where;
        where.QuadPart = text->PointerToRawData;
        if (ReadFile(h, head, sizeof head, &got, NULL) && got == sizeof head && at > 0 && at < 4096 - (LONG)sizeof *fnt &&
            (fnt = (IMAGE_NT_HEADERS *)(head + at))->FileHeader.TimeDateStamp == nt->FileHeader.TimeDateStamp &&
            fnt->OptionalHeader.SizeOfImage == nt->OptionalHeader.SizeOfImage &&
            fnt->OptionalHeader.CheckSum == nt->OptionalHeader.CheckSum && (copy = (uint8_t *)malloc(g_text_n)) != NULL &&
            SetFilePointerEx(h, where, NULL, FILE_BEGIN) && ReadFile(h, copy, g_text_n, &got, NULL) && got == g_text_n) {
            uint64_t base;
            memcpy(&base, &fnt->OptionalHeader.ImageBase, 8);
            disk = 1;
            for (i = 0; i + 8 <= rel.Size; ) {          /* the addresses inside the code that Windows moved */
                IMAGE_BASE_RELOCATION *r = (IMAGE_BASE_RELOCATION *)(mod + rel.VirtualAddress + i);
                WORD *e = (WORD *)(r + 1);
                DWORD k, n;
                if (r->SizeOfBlock < sizeof *r) break;
                n = (r->SizeOfBlock - sizeof *r) / 2;
                for (k = 0; k < n; k++) {
                    uint32_t rva = r->VirtualAddress + (e[k] & 0xFFFu);
                    uint64_t v;
                    if (e[k] >> 12 != IMAGE_REL_BASED_DIR64 || rva < g_text_rva || rva + 8 > g_text_rva + g_text_n) continue;
                    memcpy(&v, copy + (rva - g_text_rva), 8);
                    v += (uint64_t)(uintptr_t)mod - base;
                    memcpy(copy + (rva - g_text_rva), &v, 8);
                }
                i += r->SizeOfBlock;
            }
        }
        CloseHandle(h);
    }
    for (i = 0; i < g_blocks; i++) {
        uint32_t a = i * BLOCK, n = g_text_n - a < BLOCK ? g_text_n - a : BLOCK;
        g_sum[i] = integrity_hash((disk ? copy : g_text) + a, n);
        if (disk && !(i & 15)) Sleep(1);
    }
    free(copy);
    fprintf(stderr, "[INTEGRITY] code: %u KiB in %u blocks, measured against %s\n", g_text_n / 1024, g_blocks,
            disk ? "the file on the disk" : "the memory at the start");
}

static void code_pass(void)
{
    uint32_t i, bad = 0, first = 0;
    for (i = 0; i < g_blocks; i++) {
        uint32_t a = i * BLOCK, n = g_text_n - a < BLOCK ? g_text_n - a : BLOCK;
        int differs = integrity_hash(g_text + a, n) != g_sum[i];
        if (differs && g_seen[i]) { if (!bad++) first = a; }     /* in two passes, 10 s apart */
        g_seen[i] = (uint8_t)differs;
        if (!(i & 15)) Sleep(1);
    }
    if (!bad) return;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_code_bad && say()) fprintf(stderr, "[INTEGRITY] the game's code was changed: %u blocks, the first at +%X\n", bad, g_text_rva + first);
    g_code_bad = bad;
    g_code_at = g_text_rva + first;
    ReleaseSRWLockExclusive(&g_lock);
}

/* ---------------------------------------------------------------- clocks */

/* Windows' time page (KUSER_SHARED_DATA.InterruptTime): read directly, no function a hook could sit in. */
static uint64_t page_ms(void)
{
    volatile const uint32_t *t = (volatile const uint32_t *)(uintptr_t)0x7FFE0008u;
    uint32_t hi, lo;
    do { hi = t[1]; lo = t[0]; } while (hi != t[2]);
    return (((uint64_t)hi << 32) | lo) / 10000u;
}

static void clock_pass(int restart)
{
    static uint64_t ref0, tick0, qpc0;
    static int bad_before;
    LARGE_INTEGER q, f;
    uint64_t ref, tick, qpc;
    int bad, tries = 0;
    QueryPerformanceFrequency(&f);
    do {                                /* read together: a busy PC can put this thread aside between two of them */
        ref = page_ms();
        tick = GetTickCount64();
        QueryPerformanceCounter(&q);
    } while (page_ms() - ref > 40 && ++tries < 20);
    if (tries >= 20) restart = 1;       /* this stretch says nothing */
    qpc = (uint64_t)((double)q.QuadPart * 1000.0 / (double)f.QuadPart);
    if (!strcmp(tamper(), "clock")) qpc *= 2;
    if (restart) bad_before = 0;
    else {
        bad = integrity_clock_off(ref - ref0, tick - tick0) || integrity_clock_off(ref - ref0, qpc - qpc0);
        if (bad && bad_before) {        /* two stretches in a row */
            AcquireSRWLockExclusive(&g_lock);
            if (!g_clock_bad++ && say())
                fprintf(stderr, "[INTEGRITY] the game's clocks run at another speed: %llu ms were %llu and %llu ms\n",
                        (unsigned long long)(ref - ref0), (unsigned long long)(tick - tick0), (unsigned long long)(qpc - qpc0));
            ReleaseSRWLockExclusive(&g_lock);
        }
        bad_before = bad;
    }
    ref0 = ref; tick0 = tick; qpc0 = qpc;
}

/* ---------------------------------------------------------------- libraries and programs */

static int is_signed(const wchar_t *path)
{
    WINTRUST_FILE_INFO file = { sizeof file };
    WINTRUST_DATA data = { sizeof data };
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG r;
    file.pcwszFilePath = path;
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    r = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &data);
    return r == ERROR_SUCCESS;
}

/* Libraries in the game's process without a signature that are neither Windows' nor in the game's folder. */
static void dll_pass(void)
{
    static HMODULE known[512];
    static int nknown;
    HMODULE mod[512];
    wchar_t win[MAX_PATH], own[1024], path[1024], *slash;
    DWORD need = 0, i, k, n;
    size_t wn, on;
    if (!K32EnumProcessModules(GetCurrentProcess(), mod, sizeof mod, &need)) return;
    wn = GetSystemWindowsDirectoryW(win, MAX_PATH);
    if (!GetModuleFileNameW(NULL, own, 1024) || !(slash = wcsrchr(own, L'\\'))) return;
    slash[1] = 0;
    on = wcslen(own);
    n = need / sizeof mod[0];
    if (n > 512) n = 512;
    for (i = 0; i < n; i++) {
        char name[48];
        for (k = 0; k < (DWORD)nknown && known[k] != mod[i]; k++) { }
        if (k < (DWORD)nknown) continue;
        if (nknown < 512) known[nknown++] = mod[i];
        if (!GetModuleFileNameW(mod[i], path, 1024)) continue;
        if (!_wcsnicmp(path, win, wn) || !_wcsnicmp(path, own, on) || is_signed(path)) continue;
        slash = wcsrchr(path, L'\\');
        if (!WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : path, -1, name, sizeof name, NULL, NULL)) continue;
        AcquireSRWLockExclusive(&g_lock);
        if (g_ndlls < DLLS_MAX) snprintf(g_dlls[g_ndlls++], sizeof g_dlls[0], "%s", name);
        ReleaseSRWLockExclusive(&g_lock);
        if (say()) fprintf(stderr, "[INTEGRITY] an unsigned library from outside is loaded: %s\n", name);
    }
}

static const char *version_program(const wchar_t *path)
{
    static const wchar_t *const field[] = { L"ProductName", L"FileDescription", L"OriginalFilename", L"InternalName" };
    struct { WORD lang, page; } *tr = NULL;
    DWORD dummy, size = GetFileVersionInfoSizeW(path, &dummy);
    const char *hit = NULL;
    UINT n = 0;
    void *v;
    int i;
    if (!size || size > (1u << 20) || !(v = malloc(size))) return NULL;
    if (GetFileVersionInfoW(path, 0, size, v) && VerQueryValueW(v, L"\\VarFileInfo\\Translation", (void **)&tr, &n) && n >= sizeof *tr)
        for (i = 0; i < 4 && !hit; i++) {
            wchar_t key[64], *text = NULL;
            char s[96];
            swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\%ls", tr->lang, tr->page, field[i]);
            if (VerQueryValueW(v, key, (void **)&text, &n) && text && n &&
                WideCharToMultiByte(CP_UTF8, 0, text, -1, s, sizeof s, NULL, NULL)) hit = integrity_known_program(s);
        }
    free(v);
    return hit;
}

/* The programs that run, each file looked at once: what its version text says it is. */
static void program_pass(void)
{
    static DWORD seen[1024];
    static int nseen;
    PROCESSENTRY32W pe;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    int k, now = 0;
    static DWORD here[1024];
    if (snap == INVALID_HANDLE_VALUE) return;
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) do {
        wchar_t path[1024];
        DWORD len = 1024;
        const char *what;
        HANDLE h;
        if (now < 1024) here[now++] = pe.th32ProcessID;
        for (k = 0; k < nseen && seen[k] != pe.th32ProcessID; k++) { }
        if (k < nseen || pe.th32ProcessID == GetCurrentProcessId()) continue;
        if (!(h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID))) continue;
        if (QueryFullProcessImageNameW(h, 0, path, &len) && (what = version_program(path)) != NULL) {
            char name[40];
            if (WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, sizeof name, NULL, NULL) <= 0) name[0] = 0;
            AcquireSRWLockExclusive(&g_lock);
            if (g_nfound < FOUND_MAX) snprintf(g_found[g_nfound++], sizeof g_found[0], "%s (%s)", name, what);
            ReleaseSRWLockExclusive(&g_lock);
        }
        CloseHandle(h);
        Sleep(2);
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    memcpy(seen, here, sizeof seen);
    nseen = now;
}

void integrity_tools(void (*add)(const char *name))
{
    int i;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nfound; i++) add(g_found[i]);
    ReleaseSRWLockShared(&g_lock);
}

/* ---------------------------------------------------------------- the watch */

static DWORD WINAPI watch(LPVOID unused)
{
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    if (!g_sum) {                       /* the file is read behind everything else the PC does */
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        code_baseline();
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    }
    clock_pass(1);
    for (;;) {
        ULONGLONG until;
        if (!strcmp(tamper(), "code") && g_text) {      /* tests: a hook at the end of the code (padding), nothing runs it */
            DWORD was;
            uint8_t *p = (uint8_t *)g_text + g_text_n - 16;
            if (VirtualProtect(p, 1, PAGE_EXECUTE_READWRITE, &was)) { *p ^= 0xFF; VirtualProtect(p, 1, was, &was); }
            Sleep(PASS_MS);
            code_pass();
            Sleep(100);
        }
        code_pass();
        program_pass();
        dll_pass();
        for (until = 0; until < PASS_MS; until += TELL_MS) { Sleep(TELL_MS); ac_tell(); }
        clock_pass(0);
        AcquireSRWLockShared(&g_lock);
        until = g_until;
        ReleaseSRWLockShared(&g_lock);
        if (GetTickCount64() > until) {         /* no fight for a while: until the next one */
            AcquireSRWLockExclusive(&g_lock);
            if (GetTickCount64() > g_until) {
                CloseHandle(g_thread);
                g_thread = NULL;
                ReleaseSRWLockExclusive(&g_lock);
                return 0;
            }
            ReleaseSRWLockExclusive(&g_lock);
        }
    }
}

void integrity_fight_setup(void)
{
    integrity_trap_setup(&g_trap);
    g_bait_on = 0;
}

void integrity_match_begin(void)
{
    if (off()) return;
    g_trap.writes = g_trap.baits = 0;
    g_trap.fields = 0;
    AcquireSRWLockExclusive(&g_lock);
    g_clock_bad = 0;                    /* the code stays changed, and the libraries stay loaded */
    g_until = GetTickCount64() + WATCH_MS;
    if (!g_thread) g_thread = CreateThread(NULL, 0, watch, NULL, 0, NULL);
    ReleaseSRWLockExclusive(&g_lock);
}

unsigned integrity_findings(void)
{
    return (g_trap.writes ? 1u : 0u) | (g_trap.baits ? 2u : 0u) | (g_code_bad ? 4u : 0u) | (g_clock_bad ? 8u : 0u);
}

int integrity_json(char *json, int size, int n)
{
    int i, len = 0;
    char add[640];
    if (off()) return n;
    AcquireSRWLockShared(&g_lock);
    if (g_trap.writes || g_trap.baits)
        len += snprintf(add + len, sizeof add - (size_t)len, ",\"mem\":%u,\"bait\":%u,\"mem_fields\":%u", g_trap.writes, g_trap.baits, g_trap.fields);
    if (g_code_bad) len += snprintf(add + len, sizeof add - (size_t)len, ",\"code\":%u,\"code_at\":\"%X\"", g_code_bad, g_code_at);
    if (g_clock_bad) len += snprintf(add + len, sizeof add - (size_t)len, ",\"clock\":%u", g_clock_bad);
    if (g_ndlls) {
        len += snprintf(add + len, sizeof add - (size_t)len, ",\"dlls\":[");
        for (i = 0; i < g_ndlls; i++) {
            char *p;
            len += snprintf(add + len, sizeof add - (size_t)len, "%s\"", i ? "," : "");
            for (p = g_dlls[i]; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) add[len++] = *p;
            add[len++] = '"';
        }
        add[len++] = ']';
        add[len] = 0;
    }
    ReleaseSRWLockShared(&g_lock);
    if (!len || n + len >= size) return n;      /* no room: nothing, never half a field */
    memcpy(json + n, add, (size_t)len + 1);
    return n + len;
}

#else

void integrity_match_begin(void) {}
void integrity_frame_done(void) {}
void integrity_fight_setup(void) {}
void integrity_frame_begin(void) {}
unsigned integrity_findings(void) { return 0; }
int integrity_json(char *json, int size, int n) { (void)json; (void)size; return n; }
void integrity_tools(void (*add)(const char *name)) { (void)add; }

#endif
