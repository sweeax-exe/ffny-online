/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Which pages change and who changes them. See page_track.h for the rules. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE             /* REG_ERR; before the first system header */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "page_track.h"
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#include <intrin.h>
#else
#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#if defined(__APPLE__)
#include <sys/ucontext.h>       /* <ucontext.h> refuses to be included there */
#else
#include <ucontext.h>
#endif
#include <unistd.h>
#endif

uint8_t pt_skip[PT_MAX_PAGES], pt_known[PT_MAX_PAGES], pt_guard[PT_MAX_PAGES], pt_unsure[PT_MAX_PAGES];
uint32_t pt_change[PT_MAX_PAGES];
unsigned pt_nchange;
static uint8_t pt_pend[PT_MAX_PAGES];       /* 1: another thread's write opened its group (rule 3) */
static int32_t pt_npend;                    /* notes since the last drain */
static uint8_t *pt_base;
static uint32_t pt_pages, pt_first, pt_group = 1;   /* pt_first: the block's first page within its host page */

/* The flags are shared between threads in fault handlers. Exchanges and stores are sequentially consistent, reads
 * acquire: on arm64 a plain store may be seen after a later one. */
#if defined(_MSC_VER)
static int flag_take(uint8_t *f) { return InterlockedExchange8((volatile char *)f, 0) != 0; }
static void flag_set(uint8_t *f) { InterlockedExchange8((volatile char *)f, 1); }
static int flag_on(const uint8_t *f) { return *(const volatile uint8_t *)f != 0; }
static void count_up(int32_t *n) { InterlockedIncrement((volatile LONG *)n); }
static int32_t count_take(int32_t *n) { return InterlockedExchange((volatile LONG *)n, 0); }
static int32_t count_now(const int32_t *n) { return *(const volatile int32_t *)n; }
static int32_t count_next(int32_t *n) { return InterlockedIncrement((volatile LONG *)n) - 1; }
#else
static int flag_take(uint8_t *f) { return __atomic_exchange_n(f, 0, __ATOMIC_SEQ_CST) != 0; }
static void flag_set(uint8_t *f) { __atomic_store_n(f, 1, __ATOMIC_SEQ_CST); }
static int flag_on(const uint8_t *f) { return __atomic_load_n(f, __ATOMIC_SEQ_CST) != 0; }
static void count_up(int32_t *n) { __atomic_fetch_add(n, 1, __ATOMIC_SEQ_CST); }
static int32_t count_take(int32_t *n)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);    /* a page this thread could write to had its note first (rule 4) */
    return __atomic_exchange_n(n, 0, __ATOMIC_SEQ_CST);
}
static int32_t count_now(const int32_t *n) { return __atomic_load_n(n, __ATOMIC_SEQ_CST); }
static int32_t count_next(int32_t *n) { return __atomic_fetch_add(n, 1, __ATOMIC_SEQ_CST); }
#endif

static int protect(uint32_t p, uint32_t n, int writable)
{
#if defined(_WIN32)
    DWORD old;
    return VirtualProtect(pt_base + (size_t)p * PT_PAGE, (size_t)n * PT_PAGE, writable ? PAGE_READWRITE : PAGE_READONLY, &old) != 0;
#else
    return mprotect(pt_base + (size_t)p * PT_PAGE, (size_t)n * PT_PAGE, writable ? PROT_READ | PROT_WRITE : PROT_READ) == 0;
#endif
}

static uint32_t real_host_page(void)
{
#if defined(_WIN32)
    return PT_PAGE;             /* x86-64 */
#else
    long n = sysconf(_SC_PAGESIZE);
    return n > 0 ? (uint32_t)n : PT_PAGE;
#endif
}

uint32_t page_track_host_page(void)
{
    uint32_t real = real_host_page();
    const char *v = getenv("RECOMP_ROLLBACK_HOST_PAGE");
    uint32_t want = v ? (uint32_t)strtoul(v, NULL, 0) : 0;
    return want > real && !(want & (want - 1)) && want <= 65536u ? want : real;
}

int page_track_layout(void *base, uint32_t pages, uint32_t host_page)
{
    uintptr_t a = (uintptr_t)base;
    if (!pages || pages > PT_MAX_PAGES || host_page < real_host_page() || (host_page & (host_page - 1)) || (a & (PT_PAGE - 1)))
        return 0;
    pt_base = (uint8_t *)base;
    pt_pages = pages;
    pt_group = host_page / PT_PAGE;
    pt_first = (uint32_t)(a & (host_page - 1)) / PT_PAGE;
    return 1;
}

unsigned page_track_group(void) { return pt_group; }

/* The pages lo <= q < hi of p's group of `group` pages that lie in the block; 1 when that is the whole group. */
static int group_of(uint32_t p, uint32_t group, uint32_t first, uint32_t *lo, uint32_t *hi)
{
    uint32_t at = p + first, start = at - at % group, end = start + group;     /* counted from the host page's start */
    *lo = start > first ? start - first : 0;
    *hi = end - first < pt_pages ? end - first : pt_pages;
    return *hi - *lo == group;
}

static void add_known(uint32_t p, int unsure)
{
    if (pt_known[p]) return;
    pt_known[p] = 1;
    if (unsure) flag_set(&pt_unsure[p]);
    pt_change[pt_nchange++] = p;
}

/* ---- the shadow: larger groups, played through beside the real 4 KB pages ---- */

static uint32_t sh_group, sh_first;
static uint8_t sh_state[PT_MAX_PAGES];      /* SH_...; written in the handlers of any thread: a diagnosis */
enum { SH_WATCHED = 1, SH_GAME, SH_UNSURE, SH_ALONE };
static uint32_t sh_missed[64];
static int32_t sh_nmissed;

void page_track_shadow(uint32_t host_page)
{
    sh_group = host_page > PT_PAGE && !(host_page & (host_page - 1)) && host_page <= 65536u ? host_page / PT_PAGE : 0;
}

static void shadow_start(void)
{
    uint32_t p, q, lo, hi;
    if (!sh_group || pt_group != 1) return;
    count_take(&sh_nmissed);
    sh_first = (uint32_t)((uintptr_t)pt_base & (sh_group * PT_PAGE - 1)) / PT_PAGE;
    for (p = 0; p < pt_pages; p = hi) {
        int watch = group_of(p, sh_group, sh_first, &lo, &hi);
        for (q = lo; q < hi; q++) if (pt_skip[q]) watch = 0;
        for (q = lo; q < hi; q++) sh_state[q] = pt_skip[q] ? SH_ALONE : watch ? SH_WATCHED : SH_UNSURE;
    }
}

static void shadow_write(uint32_t p, int game)
{
    uint32_t q, lo, hi;
    if (!sh_group || pt_group != 1) return;
    if (sh_state[p] == SH_UNSURE && !game) {
        int32_t n = count_next(&sh_nmissed);
        if (n < 64) sh_missed[n] = p;
    }
    if (sh_state[p] == SH_WATCHED) {
        group_of(p, sh_group, sh_first, &lo, &hi);
        for (q = lo; q < hi; q++) if (sh_state[q] == SH_WATCHED) sh_state[q] = SH_UNSURE;
    }
    sh_state[p] = game ? SH_GAME : SH_ALONE;
}

unsigned page_track_shadow_missed(uint32_t *pages, unsigned max)
{
    unsigned n = (unsigned)count_now(&sh_nmissed), i;
    for (i = 0; i < n && i < max && i < 64; i++) pages[i] = sh_missed[i];
    return n;
}

unsigned page_track_shadow_changing(void)
{
    unsigned p, n = 0;
    if (!sh_group || pt_group != 1) return 0;
    for (p = 0; p < pt_pages; p++) n += sh_state[p] == SH_GAME || sh_state[p] == SH_UNSURE;
    return n;
}

/* ---- the tracking ---- */

unsigned page_track_start(void)
{
    uint32_t p, q, lo, hi, run;
    unsigned guarded = 0;
    memset(pt_guard, 0, sizeof(pt_guard));
    memset(pt_unsure, 0, sizeof(pt_unsure));
    memset(pt_pend, 0, sizeof(pt_pend));
    count_take(&pt_npend);
    shadow_start();
    for (p = 0; p < pt_pages; p = run) {
        /* the groups from p on that can be watched, protected in one call */
        for (run = p; run < pt_pages; run = hi) {
            int watch = group_of(run, pt_group, pt_first, &lo, &hi);
            for (q = lo; q < hi; q++) if (pt_skip[q]) watch = 0;
            if (watch) continue;
            if (run > p) break;
            for (q = lo; q < hi; q++) if (!pt_skip[q]) add_known(q, 1);     /* rule 1 */
            p = hi;
        }
        if (run <= p) continue;
        for (q = p; q < run; q++) flag_set(&pt_guard[q]);   /* before the protection: a fault finds the flag set */
        if (protect(p, run - p, 0)) guarded += run - p;
        else for (q = p; q < run; q++) if (flag_take(&pt_guard[q])) add_known(q, 1);
    }
    return guarded;
}

void page_track_stop(void)
{
    uint32_t p, run, lo, hi, end;
    for (p = 0; p < pt_pages; p = run) {
        int on = flag_on(&pt_guard[p]);
        for (run = p + 1; run < pt_pages && flag_on(&pt_guard[run]) == on; run++) {}
        if (!on) continue;
        group_of(p, pt_group, pt_first, &lo, &hi);      /* whole host pages, whatever a handler just takes off beside them */
        group_of(run - 1, pt_group, pt_first, &end, &hi);
        protect(lo, hi - lo, 1);
    }
    memset(pt_guard, 0, sizeof(pt_guard));
}

int page_track_writable(uint32_t p)
{
    uint32_t lo, hi;
    if (!group_of(p, pt_group, pt_first, &lo, &hi)) return 0;   /* never protected here */
    return protect(lo, hi - lo, 1);
}

int page_track_open(uint32_t p, int game)
{
    uint32_t q, lo, hi;
    int was, alone = 0;
    group_of(p, pt_group, pt_first, &lo, &hi);
    was = flag_take(&pt_guard[p]);
    if (was) shadow_write(p, game);
    for (q = lo; q < hi; q++) {
        if (q == p || !flag_on(&pt_guard[q])) continue;
        flag_set(game ? &pt_unsure[q] : &pt_pend[q]);       /* before pt_guard is taken (rule 5) */
        if (!game) count_up(&pt_npend);
        if (flag_take(&pt_guard[q]) && game) add_known(q, 1);
    }
    if (game) {
        flag_take(&pt_unsure[p]);
        if (was) add_known(p, 0);
    } else if (was || flag_on(&pt_pend[p]) || flag_on(&pt_unsure[p])) {
        alone = !flag_on(&pt_skip[p]);
        flag_set(&pt_skip[p]);
    }
    page_track_writable(p);
    return alone;
}

unsigned page_track_drain(void)
{
    uint32_t p;
    unsigned n = 0;
    if (!count_take(&pt_npend)) return 0;   /* taken before the notes are read: one written meanwhile counts again */
    for (p = 0; p < pt_pages; p++)
        if (flag_on(&pt_pend[p])) {
            if (!pt_known[p]) { add_known(p, 1); n++; }     /* pt_unsure is set before the note goes (rule 5) */
            flag_take(&pt_pend[p]);
        }
    return n;
}

#if !defined(_WIN32)
/* ---- the fault ---- */

static int (*pt_on_write)(uintptr_t address);
static struct sigaction pt_prev_segv, pt_prev_bus;

/* A write to a page without the right to. 0: a read, or an instruction fetch. */
static int is_write(const ucontext_t *uc)
{
#if defined(__APPLE__) && defined(__aarch64__)
    uint32_t esr = uc->uc_mcontext->__es.__esr;
    return (esr >> 26) == 0x24u && (esr >> 6 & 1u);         /* a data abort from user space, WnR */
#elif defined(__APPLE__) && defined(__x86_64__)
    return (uc->uc_mcontext->__es.__err & 2u) != 0;
#elif defined(__x86_64__)
    return (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;       /* the page fault's error code: a write */
#else
    (void)uc;
    return 0;
#endif
}

static void on_fault(int sig, siginfo_t *si, void *uctx)
{
    const struct sigaction *prev = sig == SIGBUS ? &pt_prev_bus : &pt_prev_segv;
    int saved = errno, ours = is_write((const ucontext_t *)uctx) && pt_on_write((uintptr_t)si->si_addr);
    errno = saved;
    if (ours) return;
    if (prev->sa_flags & SA_SIGINFO) {
        if (prev->sa_sigaction) { prev->sa_sigaction(sig, si, uctx); return; }
    } else if (prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) {
        prev->sa_handler(sig);
        return;
    }
    signal(sig, SIG_DFL);       /* the default: let the instruction fault again */
}

int page_track_catch(int (*on_write)(uintptr_t address))
{
    struct sigaction sa;
    pt_on_write = on_write;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGUSR2);        /* no guest-CPU hand-over inside a fault, as in the toolkit's mmio_trap.c */
#if defined(__APPLE__)
    if (sigaction(SIGBUS, &sa, &pt_prev_bus)) return -1;    /* a write to a read-only page is SIGBUS there */
#endif
    return sigaction(SIGSEGV, &sa, &pt_prev_segv) ? -1 : 0;
}
#endif
