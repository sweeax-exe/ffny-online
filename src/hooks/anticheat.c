/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/*
 * Anti-cheat facts for the online match reports (anticheat.h). What follows is Windows; the Linux game sends the PC's
 * fingerprint and the standstills only (the lower half of this file).
 *
 * Freezes: the online thread passes its loop at least every 20 ms (select() timeout). When a pass
 * comes more than AC_FREEZE_MS after the one before, the whole process stood still: suspended
 * (Resource Monitor, Process Explorer, PsSuspend: the freeze exploit of October 2026), stopped in
 * a debugger, or the PC slept. A network cut does not do that, the thread keeps passing.
 *
 * Tools: the names of running processes are compared with a short list of known cheat, memory,
 * debugger, lag-switch and process-suspend tools. Only the names that match are reported.
 *
 * Fingerprint: SHA-256 of Windows' MachineGuid with a fixed prefix, first 16 bytes. The account
 * service keys it again (HMAC) before keeping it, so the stored value says nothing outside it.
 *
 * Hardware (build 126): a new Windows gives a new MachineGuid, so up to four values of the hardware itself
 * are hashed too, each on its own and with its own prefix (hw_info.h: which, and why those); and the name of
 * the virtual machine the game runs in, if it does. The values themselves are neither sent nor logged. Under
 * Wine there is none of it: what Wine answers is its own, not the PC's.
 */
#define _CRT_SECURE_NO_WARNINGS
#include "account.h"
#include "anticheat.h"
#include "hw_info.h"
#include "integrity.h"
#include "wine_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <winioctl.h>
#if defined(_M_X64) || defined(_M_IX86)
#include <intrin.h>
#endif
#pragma comment(lib, "bcrypt.lib")

#define AC_FREEZE_MS 2000u      /* the online thread never waits this long on its own */
#define AC_TOOLS_MAX 8

/* Lower case, compared with the start of the process name (so cheatengine-x86_64.exe matches). */
static const char *const k_tools[] = {
    "cheatengine", "cheat engine", "ce.exe", "artmoney", "wemod", "x64dbg", "x32dbg", "ollydbg", "windbg",
    "ida.exe", "ida64.exe", "processhacker", "systeminformer", "procexp", "pssuspend", "resmon.exe",
    "clumsy.exe", "netlimiter", "nlclientapp", "wpe", "sandboxie", "speedhack", "autohotkey",
};

static SRWLOCK g_lock = SRWLOCK_INIT;
static uint64_t g_last_tick;
static int g_armed;
static uint32_t g_froze_ms, g_freezes, g_longest_ms;
static char g_tools[AC_TOOLS_MAX][64];
static int g_ntools;
static char g_key[80];              /* the running fight for the service; "": none */
static int (*g_running)(void);
static unsigned g_told;             /* the kinds of findings the service has (integrity_findings; 16: a tool) */
static int g_tell_tries;
static int g_instances;
static int g_games;
static HANDLE g_game_mark;
static char g_hwid[33];
static int g_hw_read;                   /* the values below are looked at once */
static char g_hw[HW_KINDS][33];         /* their hashes, "" for none */
static const char *g_vm;                /* the virtual machine's name, NULL on a real PC */

/* Games running on the PC. The launcher is defjam_recomp.exe too and stays in the background while
 * it runs the game, so counting processes counted every player twice (build 37, MrRenoldz and
 * marcelo). Each game in a fight holds one of these named mutexes; the launcher never takes one,
 * and Windows drops them with their process. Called with g_lock held. */
#define AC_GAME_MARKS 16
static void count_games(void)
{
    wchar_t name[48];
    int n, games = 0;
    if (!g_game_mark)
        for (n = 0; n < AC_GAME_MARKS && !g_game_mark; n++) {
            HANDLE h;
            swprintf(name, 48, L"Local\\FFNY-game-%d", n);
            h = CreateMutexW(NULL, FALSE, name);
            if (h && GetLastError() == ERROR_ALREADY_EXISTS) CloseHandle(h);
            else g_game_mark = h;
        }
    for (n = 0; n < AC_GAME_MARKS; n++) {
        HANDLE h;
        swprintf(name, 48, L"Local\\FFNY-game-%d", n);
        h = OpenMutexW(SYNCHRONIZE, FALSE, name);
        if (h) { games++; CloseHandle(h); }
    }
    if (games > g_games) g_games = games;
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

static void add_tool(const char *name)
{
    int i;
    for (i = 0; i < g_ntools; i++)
        if (!strcmp(g_tools[i], name)) return;
    if (g_ntools < AC_TOOLS_MAX) snprintf(g_tools[g_ntools++], sizeof(g_tools[0]), "%s", name);
}

/* The running processes: copies of the game, and known tools. Called with g_lock held. */
static void scan_processes(void)
{
    PROCESSENTRY32W pe;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    int copies = 0;
    unsigned i;
    if (snap == INVALID_HANDLE_VALUE) return;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            char name[MAX_PATH];
            WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, (int)sizeof(name), NULL, NULL);
            lower(name);
            if (!strcmp(name, "defjam_recomp.exe")) copies++;
            for (i = 0; i < sizeof(k_tools) / sizeof(k_tools[0]); i++)
                if (!strncmp(name, k_tools[i], strlen(k_tools[i]))) add_tool(name);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (copies > g_instances) g_instances = copies;
}

/* SHA-256 of a text, the first 16 bytes as hex. */
static void hash16(const char *text, char out[33])
{
    uint8_t digest[32];
    BCRYPT_ALG_HANDLE alg;
    int i;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return;
    if (BCryptHash(alg, NULL, 0, (PUCHAR)text, (ULONG)strlen(text), digest, sizeof(digest)) == 0)
        for (i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", digest[i]);
    BCryptCloseAlgorithmProvider(alg, 0);
}

static void make_hwid(void)
{
    wchar_t guid[64];
    DWORD size = sizeof(guid);
    char text[96];
    if (g_hwid[0]) return;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid",
                     RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, guid, &size) != ERROR_SUCCESS)
        return;
    snprintf(text, sizeof(text), "ffny-pc:%ls", guid);
    hash16(text, g_hwid);
}

static void read_smbios(hw_smbios *b)
{
    DWORD size = GetSystemFirmwareTable('RSMB', 0, NULL, 0), got;
    uint8_t *raw = size > 8 && size < (1u << 20) ? (uint8_t *)malloc(size) : NULL;
    memset(b, 0, sizeof *b);
    if (!raw) return;
    got = GetSystemFirmwareTable('RSMB', 0, raw, size);
    if (got > 8 && got <= size) {               /* 4 bytes of versions, the table's length, the table */
        DWORD len;
        memcpy(&len, raw + 4, 4);
        hw_smbios_parse(raw + 8, len < got - 8 ? len : got - 8, b);
    }
    free(raw);
}

/* The serial number of the drive Windows is on, "" for none. Handles without any access right are enough for these
 * questions, so nothing here needs an administrator. */
static void read_disk(char *out, size_t size)
{
    wchar_t dir[MAX_PATH], path[40];
    union { STORAGE_DEVICE_DESCRIPTOR d; char bytes[2048]; } u;
    STORAGE_PROPERTY_QUERY query;
    VOLUME_DISK_EXTENTS where;
    HANDLE h;
    DWORD got = 0;
    BOOL ok;
    out[0] = 0;
    if (!GetSystemWindowsDirectoryW(dir, MAX_PATH) || dir[1] != L':') return;
    swprintf(path, 40, L"\\\\.\\%c:", dir[0]);
    h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    memset(&where, 0, sizeof where);
    ok = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &where, sizeof where, &got, NULL);
    CloseHandle(h);
    if (!ok || where.NumberOfDiskExtents != 1) return;          /* a volume over several drives */
    swprintf(path, 40, L"\\\\.\\PhysicalDrive%lu", (unsigned long)where.Extents[0].DiskNumber);
    h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    memset(&query, 0, sizeof query);
    memset(&u, 0, sizeof u);
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &u, sizeof u - 1, &got, NULL);
    CloseHandle(h);
    if (!ok || got < sizeof(DWORD) * 2 || !u.d.SerialNumberOffset || u.d.SerialNumberOffset >= got) return;
    switch (u.d.BusType) {              /* a USB case's number is often every case's; the others are no drive */
    case BusTypeUsb: case BusTypeiScsi: case BusTypeVirtual: case BusTypeFileBackedVirtual: case BusTypeSpaces: return;
    default: break;
    }
    snprintf(out, size, "%s", u.bytes + u.d.SerialNumberOffset);
}

/* The hypervisor's name at a CPUID leaf, "" without one. */
static void read_hypervisor(unsigned leaf, char name[13])
{
    memset(name, 0, 13);
#if defined(_M_X64) || defined(_M_IX86)
    {
        int r[4];
        __cpuid(r, 1);
        if (!(r[2] & (1 << 31))) return;
        __cpuid(r, (int)leaf);
        memcpy(name, &r[1], 12);
    }
#else
    (void)leaf;
#endif
}

/* The hardware values and the virtual machine. Called with g_lock held. */
static void read_hardware(void)
{
    char value[HW_KINDS][HW_TEXT], text[HW_TEXT + 32], disk[128], cpu[13], cpu2[13];
    wine_info wine;
    hw_smbios b;
    int i;
    if (g_hw_read) return;
    g_hw_read = 1;
    if (wine_info_read(&wine)) {
        fprintf(stderr, "[ANTICHEAT] hardware: not looked at under Wine\n");
        return;
    }
    read_smbios(&b);
    read_disk(disk, sizeof disk);
    read_hypervisor(0x40000000u, cpu);
    read_hypervisor(0x40000100u, cpu2);
    g_vm = hw_virtual_machine(&b, cpu, cpu2);
    hw_values(&b, disk, value);
    for (i = 0; i < HW_KINDS; i++)
        if (value[i][0]) {
            snprintf(text, sizeof text, "ffny-hw-%s:%s", hw_kind_name[i], value[i]);
            hash16(text, g_hw[i]);
        }
    SecureZeroMemory(&b, sizeof b);
    SecureZeroMemory(disk, sizeof disk);
    SecureZeroMemory(value, sizeof value);
    SecureZeroMemory(text, sizeof text);
    fprintf(stderr, "[ANTICHEAT] hardware: uuid %s, system %s, board %s, disk %s; virtual machine: %s\n",
            g_hw[HW_UUID][0] ? "yes" : "no", g_hw[HW_SYSTEM][0] ? "yes" : "no", g_hw[HW_BOARD][0] ? "yes" : "no",
            g_hw[HW_DISK][0] ? "yes" : "no", g_vm ? g_vm : "no");
}

void ac_match_begin(const char *key, int (*running)(void))
{
    AcquireSRWLockExclusive(&g_lock);
    snprintf(g_key, sizeof g_key, "%s", key ? key : "");
    g_running = running;
    g_told = 0;
    g_tell_tries = 0;
    g_froze_ms = g_freezes = g_longest_ms = 0;
    g_ntools = g_instances = g_games = 0;
    g_armed = 1;
    g_last_tick = 0;
    scan_processes();
    count_games();
    make_hwid();
    ReleaseSRWLockExclusive(&g_lock);
    integrity_match_begin();
    fprintf(stderr, "[ANTICHEAT] match armed\n");
}

void ac_match_end(void)
{
    AcquireSRWLockExclusive(&g_lock);
    g_key[0] = 0;
    g_running = NULL;
    ReleaseSRWLockExclusive(&g_lock);
}

void ac_tell(void)
{
    char json[2048], key[sizeof g_key], buf[256];
    int (*running)(void);
    unsigned now, told;
    int n, status, tries;
    AcquireSRWLockShared(&g_lock);
    memcpy(key, g_key, sizeof key);
    running = g_running;
    told = g_told;
    tries = g_tell_tries;
    now = integrity_findings() | (g_ntools ? 16u : 0u);
    ReleaseSRWLockShared(&g_lock);
    if (!key[0] || !running || !running() || !(now & ~told) || tries >= 5) return;
    n = snprintf(json, sizeof json, "{\"key\":\"%s\"", key);
    n = ac_json(json, (int)sizeof json - 2, n);
    if (n >= (int)sizeof json - 2) return;
    json[n++] = '}';
    json[n] = 0;
    status = account_call("POST", "/api/matches/notice", json, buf, (int)sizeof buf, 5000, NULL);
    AcquireSRWLockExclusive(&g_lock);
    if (!strcmp(key, g_key)) {          /* still the same fight */
        if (status >= 200 && status < 300) { g_told |= now; g_tell_tries = 0; }
        else g_tell_tries++;            /* its start report may still be on the way */
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void ac_net_tick(uint64_t now_ms)
{
    uint64_t gap;
    if (!g_armed) {
        g_last_tick = now_ms;
        return;
    }
    gap = g_last_tick ? now_ms - g_last_tick : 0;
    g_last_tick = now_ms;
    if (gap < AC_FREEZE_MS) return;
    AcquireSRWLockExclusive(&g_lock);
    g_freezes++;
    g_froze_ms += (uint32_t)gap;
    if (gap > g_longest_ms) g_longest_ms = (uint32_t)gap;
    ReleaseSRWLockExclusive(&g_lock);
    fprintf(stderr, "[ANTICHEAT] the whole game stood still for %llu ms during the fight\n", (unsigned long long)gap);
}

static int put_name(char *json, int size, int n, const char *s)
{
    if (n < size) json[n++] = '"';
    for (; *s && n < size - 2; s++)
        if (*s != '"' && *s != '\\' && (unsigned char)*s >= 0x20) json[n++] = *s;
    if (n < size) json[n++] = '"';
    return n;
}

int ac_pc_id(uint8_t out[16])
{
    int i, ok;
    AcquireSRWLockExclusive(&g_lock);
    make_hwid();
    ok = g_hwid[0] != 0;
    for (i = 0; ok && i < 16; i++) {
        unsigned v = 0;
        if (sscanf(g_hwid + 2 * i, "%2x", &v) != 1) ok = 0;
        out[i] = (uint8_t)v;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

int ac_device_json(char *json, int size, int n)
{
    char add[320];
    int i, len = 0, any = 0;
    AcquireSRWLockExclusive(&g_lock);
    read_hardware();
    for (i = 0; i < HW_KINDS; i++)
        if (g_hw[i][0]) len += snprintf(add + len, sizeof add - (size_t)len, "%s\"%s\":\"%s\"", any++ ? "," : ",\"hw\":{",
                                        hw_kind_name[i], g_hw[i]);
    if (any) len += snprintf(add + len, sizeof add - (size_t)len, "}");
    if (g_vm) len += snprintf(add + len, sizeof add - (size_t)len, ",\"vm\":\"%s\"", g_vm);
    ReleaseSRWLockExclusive(&g_lock);
    if (!len || n < 0 || n + len >= size) return n;     /* no room: nothing, never half a field */
    memcpy(json + n, add, (size_t)len + 1);
    return n + len;
}

int ac_json(char *json, int size, int n)
{
    int i;
    AcquireSRWLockExclusive(&g_lock);
    scan_processes();
    integrity_tools(add_tool);          /* the same tools under another file name */
    count_games();
    n += snprintf(json + n, (size_t)(size - n), ",\"ac\":{\"froze_ms\":%u,\"freezes\":%u,\"longest_ms\":%u,\"copies\":%d,\"game_copies\":%d,\"pc\":\"%s\",\"tools\":[",
                  g_froze_ms, g_freezes, g_longest_ms, g_instances, g_games, g_hwid);
    for (i = 0; i < g_ntools && n < size - 60; i++) {
        if (i) json[n++] = ',';
        n = put_name(json, size, n, g_tools[i]);
    }
    n += snprintf(json + n, (size_t)(size - n), "]");
    n = integrity_json(json, size - 2, n);      /* build 127: writes from outside, changed code, a wrong clock */
    n += snprintf(json + n, (size_t)(size - n), "}");
    ReleaseSRWLockExclusive(&g_lock);
    return n < size ? n : size - 1;
}

#elif DEFJAM_ONLINE_POSIX

/* The Linux game: the PC's fingerprint, so that the service's and the relay's rules per PC (one session, new accounts,
 * bans) hold here as they do on Windows, and the standstills. No process list, no hardware values, no memory checks. */
#include "host.h"
#include "online_posix.h"

#define AC_FREEZE_MS 2000u      /* the online thread never waits this long on its own */

static SRWLOCK g_lock = SRWLOCK_INIT;
static uint64_t g_last_tick;
static int g_armed, g_looked;
static uint32_t g_froze_ms, g_freezes, g_longest_ms;
static uint8_t g_id[16];
static int g_has_id;

#if defined(__APPLE__)
#include <time.h>
#include <unistd.h>
/* The Mac's own ID (gethostuuid; the hardware's, so it stays with the Mac), and only a hash of it with a text of ours
 * leaves this function. Called with g_lock held. */
static void look_at_pc(void)
{
    struct timespec wait = { 2, 0 };
    unsigned char id[16] = { 0 }, any = 0, text[13 + 16];
    uint8_t digest[32];
    int i;
    if (g_looked) return;
    g_looked = 1;
    if (gethostuuid(id, &wait) != 0) return;
    for (i = 0; i < 16; i++) any |= id[i];
    memcpy(text, "ffny-mac-pc:", 12);
    text[12] = 0;
    memcpy(text + 13, id, 16);
    if (any && online_posix_sha256(text, sizeof text, digest)) {
        memcpy(g_id, digest, sizeof g_id);
        g_has_id = 1;
    }
    memset(id, 0, sizeof id);
    memset(text, 0, sizeof text);
}
#else
/* systemd's machine-id, new with every installation as MachineGuid is on Windows. Its manual asks programs to pass on
 * only a hash made with a text of their own. Called with g_lock held. */
static void look_at_pc(void)
{
    static const char *const files[] = { "/etc/machine-id", "/var/lib/dbus/machine-id" };
    char id[40] = "", text[80];
    uint8_t digest[32];
    int i, k;
    if (g_looked) return;
    g_looked = 1;
    for (i = 0; i < 2; i++) {
        FILE *f = fopen(files[i], "r");
        if (!f) continue;
        if (!fgets(id, sizeof id, f)) id[0] = 0;
        fclose(f);
        for (k = 0; (id[k] >= '0' && id[k] <= '9') || (id[k] >= 'a' && id[k] <= 'f'); k++) {}
        id[k] = 0;
        if (k == 32) break;
        id[0] = 0;              /* "uninitialized", or empty in a container */
    }
    if (id[0]) {
        snprintf(text, sizeof text, "ffny-linux-pc:%s", id);
        if (BCryptHash(NULL, NULL, 0, (unsigned char *)text, (unsigned)strlen(text), digest, sizeof digest) == 0) {
            memcpy(g_id, digest, sizeof g_id);
            g_has_id = 1;
        }
    }
    memset(id, 0, sizeof id);
    memset(text, 0, sizeof text);
}
#endif

int ac_pc_id(uint8_t out[16])
{
    int ok;
    AcquireSRWLockExclusive(&g_lock);
    look_at_pc();
    ok = g_has_id;
    if (ok) memcpy(out, g_id, sizeof g_id);
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void ac_match_begin(const char *key, int (*running)(void))
{
    (void)key; (void)running;
    AcquireSRWLockExclusive(&g_lock);
    g_froze_ms = g_freezes = g_longest_ms = 0;
    g_last_tick = 0;
    g_armed = 1;
    look_at_pc();
    ReleaseSRWLockExclusive(&g_lock);
}

void ac_match_end(void) {}
void ac_tell(void) {}

void ac_net_tick(uint64_t now_ms)
{
    uint64_t gap = g_armed && g_last_tick ? now_ms - g_last_tick : 0;
    g_last_tick = now_ms;
    if (gap < AC_FREEZE_MS) return;
    AcquireSRWLockExclusive(&g_lock);
    g_freezes++;
    g_froze_ms += (uint32_t)gap;
    if (gap > g_longest_ms) g_longest_ms = (uint32_t)gap;
    ReleaseSRWLockExclusive(&g_lock);
    fprintf(stderr, "[ANTICHEAT] the whole game stood still for %llu ms during the fight\n", (unsigned long long)gap);
}

int ac_json(char *json, int size, int n)
{
    char add[256], id[33] = "";
    int i, len;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; g_has_id && i < 16; i++) snprintf(id + 2 * i, 3, "%02x", g_id[i]);
    len = snprintf(add, sizeof add, ",\"ac\":{\"froze_ms\":%u,\"freezes\":%u,\"longest_ms\":%u,\"copies\":0,\"game_copies\":0,"
                   "\"pc\":\"%s\",\"tools\":[]}", g_froze_ms, g_freezes, g_longest_ms, id);
    ReleaseSRWLockExclusive(&g_lock);
    if (n < 0 || n + len >= size) return n;     /* no room: nothing, never half a field */
    memcpy(json + n, add, (size_t)len + 1);
    return n + len;
}

int ac_device_json(char *json, int size, int n) { (void)json; (void)size; return n; }

#else

void ac_match_begin(const char *key, int (*running)(void)) { (void)key; (void)running; }
void ac_match_end(void) {}
void ac_tell(void) {}
void ac_net_tick(uint64_t now_ms) { (void)now_ms; }
int ac_json(char *json, int size, int n) { (void)json; (void)size; return n; }
int ac_device_json(char *json, int size, int n) { (void)json; (void)size; return n; }
int ac_pc_id(uint8_t out[16]) { (void)out; return 0; }

#endif
