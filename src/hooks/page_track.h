/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Which pages of a block of memory change, and who changes them: the write tracking of the save states (rollback.c),
 * apart from the game so that a test without game files can run it (tests/page_track).
 *
 * The unit is a page of 4 KB. All pages are made read-only at the reference; the first write to one faults, and the
 * handler notes the page and makes it writable. A host with larger pages (Apple Silicon: 16 KB) can only protect
 * GROUPS of them, by host address. The rules for groups, with "the game" for the thread whose memory is saved and
 * "another" for every other one:
 *
 *  1. A group is protected only when all of it lies in the block and none of its pages is left alone (pt_skip). The
 *     pages of any other group cannot be watched: they count as changing from the start.
 *  2. A write by the game opens the group: all its pages count as changing from then on (pt_known). Too many is only
 *     slower. A page that never changes is put back as it is.
 *  3. A write by another thread leaves alone the one page it hit. The other pages of the group cannot be watched any
 *     more, so they count as changing (rule 2): leaving them alone would drop the game's own writes there from the
 *     saves, which is a desync. They had not changed until that moment. So a save taken before it is right with the
 *     reference copy for them, and every later save has them: it does not matter when exactly they join the list. The
 *     list belongs to the game's thread; the handler only leaves a note (pt_pend), and the game's thread takes the
 *     notes in before each save and load (page_track_drain).
 *  4. The note is written before the group is made writable. Else the game could write to such a page and save
 *     without it.
 *  5. A page that is on the list only for its neighbours (pt_unsure, or a note not yet taken in) and then faults for
 *     another thread is left alone after all: two threads met in one group. So the mark is set before the page's
 *     pt_guard is taken, and there is no moment at which that thread finds neither.
 *
 * What groups lose: once a group is open, another thread's first write to one of its other pages goes unseen, and a
 * load takes it back. With 4 KB pages that is so only for pages the game wrote itself. page_track_shadow() runs the
 * rules for larger groups beside the real 4 KB ones and counts every such write, on a host that can see it. */
#ifndef PAGE_TRACK_H
#define PAGE_TRACK_H
#include <stddef.h>
#include <stdint.h>

#define PT_PAGE      4096u
#define PT_MAX_PAGES (256u * 1024u * 1024u / PT_PAGE)

#ifdef __cplusplus
extern "C" {
#endif

extern uint8_t pt_skip[PT_MAX_PAGES];       /* 1: left alone, never saved or put back (the caller's, and rule 3's) */
extern uint8_t pt_known[PT_MAX_PAGES];      /* 1: in pt_change */
extern uint8_t pt_guard[PT_MAX_PAGES];      /* 1: read-only, not written since the reference */
extern uint8_t pt_unsure[PT_MAX_PAGES];     /* 1: known only because it could not be watched */
extern uint32_t pt_change[PT_MAX_PAGES];    /* the pages that change, in the order found; the game's thread only */
extern unsigned pt_nchange;

/* The host's page size (tests: RECOMP_ROLLBACK_HOST_PAGE=16384 makes groups on a host with 4 KB pages). */
uint32_t page_track_host_page(void);
/* The block: its host address and size. host_page: a power of two, at least the host's own. 0: it cannot be tracked. */
int page_track_layout(void *base, uint32_t pages, uint32_t host_page);
unsigned page_track_group(void);            /* 4 KB pages in one host page */
/* Protects what can be watched; pt_skip is set, pt_known and pt_nchange are clear. Returns the pages protected. */
unsigned page_track_start(void);
void page_track_stop(void);
/* Page p is about to be written, or was, by the game (1) or another thread (0): notes it and makes it writable. In a
 * fault handler of any thread: no locks. Returns 1 when p is left alone from now on because of this write. */
int page_track_open(uint32_t p, int game);
int page_track_writable(uint32_t p);        /* its protection taken off once more; 0: refused, or never ours */
unsigned page_track_drain(void);            /* the game's thread: takes the notes in; how many */

/* The rules for groups of host_page beside the real ones (which must be 4 KB): page_track_start arms it. */
void page_track_shadow(uint32_t host_page);
/* Another thread's first writes the groups would not have seen: how many, and the pages of the first few. */
unsigned page_track_shadow_missed(uint32_t *pages, unsigned max);
unsigned page_track_shadow_changing(void);  /* pages the groups would have on the list */

#if !defined(_WIN32)
/* Puts a handler for writes to protected memory in front of those already there; on_write gets the address and answers
 * whether the write may go on. Every other fault goes to the handlers before it. 0: done. */
int page_track_catch(int (*on_write)(uintptr_t address));
#endif

#ifdef __cplusplus
}
#endif
#endif
