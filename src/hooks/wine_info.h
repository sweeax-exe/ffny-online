/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Does the game run under Wine (Linux, macOS, a console), and on what? Wine's ntdll says so itself; on Windows
 * there is nothing to say. Header only, game-free: tests/unit/test_wine_info_native.py.
 * Used by the log's header (pc_settings.c) and the match reports (netplay.c report_json). */
#ifndef WINE_INFO_H
#define WINE_INFO_H
#include <stdio.h>
#if defined(_WIN32)
#include <windows.h>
#endif

typedef struct { char version[16], host[16], release[32]; } wine_info;     /* version "" : not under Wine */

/* Only letters, digits, '.', '-' and '_' go on, so a value needs no escaping in a report. */
static void wine_info_word(char *out, size_t size, const char *in)
{
    size_t n = 0;
    for (; in && *in && n + 1 < size; in++)
        if ((*in >= '0' && *in <= '9') || (*in >= 'A' && *in <= 'Z') || (*in >= 'a' && *in <= 'z') || *in == '.' ||
            *in == '-' || *in == '_') out[n++] = *in;
    out[n] = 0;
}

static int wine_info_read(wine_info *w)
{
    w->version[0] = w->host[0] = w->release[0] = 0;
#if defined(_WIN32)
    {
        typedef const char *(__cdecl *version_fn)(void);
        typedef void (__cdecl *host_fn)(const char **, const char **);
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        version_fn version = ntdll ? (version_fn)(void (*)(void))GetProcAddress(ntdll, "wine_get_version") : NULL;
        host_fn host = ntdll ? (host_fn)(void (*)(void))GetProcAddress(ntdll, "wine_get_host_version") : NULL;
        const char *name = NULL, *release = NULL;
        if (!version) return 0;
        wine_info_word(w->version, sizeof w->version, version());
        if (!w->version[0]) snprintf(w->version, sizeof w->version, "unknown");
        if (host) host(&name, &release);
        wine_info_word(w->host, sizeof w->host, name);
        wine_info_word(w->release, sizeof w->release, release);
    }
#endif
    return w->version[0] != 0;
}

/* ,"wine":"11.0","wine_on":"Linux" for a match report; "" on Windows. Returns the length written. */
static int wine_info_json(const wine_info *w, char *out, size_t size)
{
    int n;
    if (size) out[0] = 0;
    if (!w->version[0]) return 0;
    n = snprintf(out, size, ",\"wine\":\"%s\",\"wine_on\":\"%s\"", w->version, w->host);
    if (n < 0 || (size_t)n >= size) { if (size) out[0] = 0; return 0; }
    return n;
}
#endif
