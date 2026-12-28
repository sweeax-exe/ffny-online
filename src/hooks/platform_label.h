/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Which FFNY Online this is, for the launcher's label "Windows, Build 130" (pc_ui.cpp; build option
 * FFNY_PLATFORMS, off by default). Names only: nothing decides what the game does by them. */
#ifndef DEFJAM_PLATFORM_LABEL_H
#define DEFJAM_PLATFORM_LABEL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <winapifamily.h>
#endif

enum PlatformKind { PLATFORM_WINDOWS, PLATFORM_XBOX, PLATFORM_LINUX, PLATFORM_STEAM_DECK, PLATFORM_MACOS, PLATFORM_KINDS };

static const char *platform_name(PlatformKind kind)
{
    static const char *const names[PLATFORM_KINDS] = { "Windows", "Xbox", "Linux", "Steam Deck", "macOS" };
    return names[kind];
}

/* A Steam Deck by the product name its firmware gives (LCD: Jupiter, OLED: Galileo). */
static bool platform_is_deck_product(const char *product)
{
    return !strncmp(product, "Jupiter", 7) || !strncmp(product, "Galileo", 7);
}

static PlatformKind platform_detect(void)
{
    /* pictures and tests: RECOMP_TEST_PLATFORM="Steam Deck" */
    const char *test = getenv("RECOMP_TEST_PLATFORM");
    for (int i = 0; test && i < PLATFORM_KINDS; i++)
        if (!strcmp(test, platform_name((PlatformKind)i))) return (PlatformKind)i;
#if defined(_WIN32)
#if defined(WINAPI_FAMILY) && WINAPI_FAMILY != WINAPI_FAMILY_DESKTOP_APP
    return PLATFORM_XBOX;               /* the packaged app is only built for the console */
#else
    return PLATFORM_WINDOWS;
#endif
#elif defined(__APPLE__)
    return PLATFORM_MACOS;
#else
    char product[64] = "";
    FILE *f = fopen("/sys/class/dmi/id/product_name", "r");
    if (f) {
        if (!fgets(product, sizeof(product), f)) product[0] = 0;
        fclose(f);
    }
    return platform_is_deck_product(product) ? PLATFORM_STEAM_DECK : PLATFORM_LINUX;
#endif
}

/* It does not change while the launcher runs. */
static PlatformKind platform_kind(void)
{
    static const PlatformKind kind = platform_detect();
    return kind;
}

/* "Windows . Build 130", with the middle dot the launcher's other lines use */
static void platform_label(char *out, size_t size, int build)
{
    snprintf(out, size, "%s  \xC2\xB7  Build %d", platform_name(platform_kind()), build);
}

#endif
