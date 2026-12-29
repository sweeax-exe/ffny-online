/* The save states' write tracking (src/hooks/page_track.c) without the game: real read-only pages, real faults, threads.
 * Built and run by tests/unit/test_page_track_native.py on Linux and macOS (there with the host's own 16 KB pages);
 * the argument is the page size to play (0: the host's).
 *
 * A "game" thread and an "other" thread write to a block. The game's pages must come back as saved, the other's must
 * never be put back. Which pages each owns is fixed, so the test knows the truth. */
#include "page_track.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define PAGES 259u              /* no multiple of a group: the last one is cut off */
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s (round %u)\n", __FILE__, __LINE__, #c, g_round); exit(1); } } while (0)

static uint8_t *g_mem, *g_ref, *g_save;
static unsigned g_round, g_npages, g_group;
static pthread_t g_game;
static volatile int g_tracking, g_faults, g_alone;
static volatile uint32_t g_other_fault;     /* the last page another thread's write faulted on, + 1 */

static int on_write(uintptr_t a)
{
    uintptr_t lo = (uintptr_t)g_mem;
    uint32_t p;
    if (a < lo || a >= lo + PAGES * PT_PAGE) return 0;
    p = (uint32_t)((a - lo) / PT_PAGE);
    if (!g_tracking && !pt_guard[p]) return 0;
    __atomic_fetch_add(&g_faults, 1, __ATOMIC_SEQ_CST);
    if (!pthread_equal(pthread_self(), g_game)) __atomic_store_n(&g_other_fault, p + 1u, __ATOMIC_SEQ_CST);
    if (page_track_open(p, pthread_equal(pthread_self(), g_game))) __atomic_fetch_add(&g_alone, 1, __ATOMIC_SEQ_CST);
    return page_track_writable(p);
}

static volatile uint32_t *word(uint32_t p) { return (volatile uint32_t *)(g_mem + (size_t)p * PT_PAGE + (p * 52u) % PT_PAGE / 4u * 4u); }
/* The write may fault, and the handler changes the lists: the compiler cannot know that without the barrier. */
static void put(uint32_t p, uint32_t v)
{
    __asm__ volatile("" ::: "memory");
    *word(p) = v;
    __asm__ volatile("" ::: "memory");
}

/* as rollback.c saves and loads */
static void save(void)
{
    unsigned i;
    page_track_drain();
    for (i = 0; i < pt_nchange; i++) memcpy(g_save + (size_t)i * PT_PAGE, g_mem + (size_t)pt_change[i] * PT_PAGE, PT_PAGE);
    g_npages = pt_nchange;
}
static void load(void)
{
    unsigned i;
    page_track_drain();
    for (i = 0; i < pt_nchange; i++)
        if (!pt_skip[pt_change[i]])
            memcpy(g_mem + (size_t)pt_change[i] * PT_PAGE,
                   i < g_npages ? g_save + (size_t)i * PT_PAGE : g_ref + (size_t)pt_change[i] * PT_PAGE, PT_PAGE);
}

static void begin(const uint8_t *skip)
{
    memset(pt_skip, 0, sizeof(pt_skip));
    if (skip) memcpy(pt_skip, skip, PAGES);
    memset(pt_known, 0, sizeof(pt_known));
    pt_nchange = 0;
    memcpy(g_ref, g_mem, PAGES * PT_PAGE);
    g_tracking = 1;
    page_track_start();
}
static void end(void) { g_tracking = 0; page_track_stop(); }

/* ---- another thread, one write at a time ---- */
static uint32_t g_other_page;
static void *other_write(void *v) { (void)v; put(g_other_page, *word(g_other_page) + 1000u); return NULL; }
static void other(uint32_t p)
{
    pthread_t t;
    g_other_page = p;
    CHECK(!pthread_create(&t, NULL, other_write, NULL));
    CHECK(!pthread_join(t, NULL));
}

/* one after the other: every rule of page_track.h */
static void rules(void)
{
    uint8_t skip[PAGES] = { 0 };
    uint32_t p, was[PAGES];
    unsigned n;

    /* rule 1: a page left alone from the start, and the cut-off group at the end */
    skip[9] = 1;
    begin(skip);
    for (p = 0; p < PAGES; p++) {
        int mixed = p / g_group == 9 / g_group || (g_group > 1 && p / g_group == PAGES / g_group);
        CHECK(pt_guard[p] == !mixed);
        CHECK(pt_known[p] == (mixed && !skip[p]));
    }
    n = pt_nchange;

    /* rule 2: the game's write, seen before and after a save */
    was[40] = *word(40);
    put(40, 7);
    CHECK(pt_known[40] && !pt_skip[40] && !pt_unsure[40] && pt_nchange == n + g_group);
    save();
    put(40, 8);
    put(41, 9);              /* the neighbour, or a page of its own with 4 KB */
    put(60, 10);             /* first written after the save: back to the reference */
    was[60] = *(uint32_t *)(g_ref + 60 * PT_PAGE + (60 * 52u) % PT_PAGE / 4u * 4u);
    load();
    CHECK(*word(40) == 7 && *word(60) == was[60]);

    /* rule 3: another thread's write between a save and the game's write beside it */
    save();
    was[100] = *word(100);
    was[101] = *word(101);
    other(100);
    CHECK(pt_skip[100]);
    if (g_group > 1) CHECK(!pt_guard[101] && !pt_known[101]);       /* a note, not on the list yet */
    put(101, 77);            /* the game, unseen on a host with groups */
    load();                     /* the save before: the game's page back, the other's kept */
    CHECK(*word(101) == was[101] && *word(100) == was[100] + 1000u);
    CHECK(!pt_skip[101] && pt_known[101]);
    put(101, 78);
    save();
    put(101, 79);
    other(100);
    load();
    CHECK(*word(101) == 78 && *word(100) == was[100] + 2000u);

    /* rule 1 again: beside a page left alone the game's writes come back too, and that page is never touched */
    was[8] = *word(8);
    save();
    put(8, 5);
    put(9, 6);
    load();
    CHECK(*word(8) == was[8] && *word(9) == 6);
    end();
    put(200, 1);             /* nothing is protected any more */
    CHECK(!pt_guard[200]);
}

/* ---- the first writes of both threads to one group at the same moment ---- */
#define ROUNDS 6000u
static volatile unsigned g_go_other, g_done;
static uint32_t g_a, g_b;
static volatile unsigned g_spin_game, g_spin_other;
static void *meet_other(void *v)
{
    unsigned r = 0;
    (void)v;
    for (;;) {
        unsigned s;
        while (__atomic_load_n(&g_go_other, __ATOMIC_ACQUIRE) == r) {}
        r++;
        if (r > ROUNDS) return NULL;
        for (s = 0; s < g_spin_other; s++) __atomic_signal_fence(__ATOMIC_SEQ_CST);
        put(g_b, *word(g_b) + 1000u);
        __atomic_store_n(&g_done, r, __ATOMIC_RELEASE);
    }
}

static void meet(void)
{
    pthread_t t;
    unsigned seen = 0, unseen = 0;
    CHECK(!pthread_create(&t, NULL, meet_other, NULL));
    for (g_round = 1; g_round <= ROUNDS; g_round++) {
        uint32_t base = 16u + (g_round * 4u) % 224u, wa, wb;
        unsigned s;
        g_a = base + g_round % 4u;
        g_b = base + (g_round / 4u) % 4u;
        if (g_a == g_b) g_b = base + (g_b - base + 1u) % 4u;
        g_spin_game = (g_round * 7919u) % 600u;
        g_spin_other = (g_round * 104729u) % 600u;
        g_other_fault = 0;
        begin(NULL);
        save();
        wa = *word(g_a);
        wb = *word(g_b);
        __atomic_store_n(&g_go_other, g_round, __ATOMIC_RELEASE);
        for (s = 0; s < g_spin_game; s++) __atomic_signal_fence(__ATOMIC_SEQ_CST);
        put(g_a, wa + 1u);
        while (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) != g_round) {}
        page_track_drain();
        /* the game's own page is always among the saved ones, whoever came first */
        CHECK(pt_known[g_a] && !pt_skip[g_a] && !pt_guard[g_a]);
        /* the other's page is left alone when its write faulted, also when the game opened the group between the fault
         * and its handler (rule 5) */
        CHECK(!!pt_skip[g_b] == (g_other_fault == g_b + 1u));
        if (pt_skip[g_b]) seen++;
        else { unseen++; CHECK(g_group > 1 && pt_known[g_b] && pt_unsure[g_b]); }
        load();
        CHECK(*word(g_a) == wa);
        if (pt_skip[g_b]) CHECK(*word(g_b) == wb + 1000u);
        /* and a second save and load has the game's page right */
        put(g_a, wa + 2u);
        save();
        put(g_a, wa + 3u);
        load();
        CHECK(*word(g_a) == wa + 2u);
        end();
    }
    __atomic_store_n(&g_go_other, ROUNDS + 1u, __ATOMIC_RELEASE);
    pthread_join(t, NULL);
    printf("meetings %u: the other thread's write seen %u, passed as a neighbour %u\n", ROUNDS, seen, unseen);
    CHECK(g_group > 1 || !unseen);
}

/* ---- long: random writes of both threads, each to its own pages, saves and loads between them ---- */
static volatile int g_stop;
static uint8_t g_owner[PAGES];      /* 1: the other thread's */
static uint32_t g_other_count[PAGES];
static void *soak_other(void *v)
{
    uint32_t x = 12345u;
    (void)v;
    while (!g_stop) {
        uint32_t p;
        x = x * 1664525u + 1013904223u;
        p = (x >> 8) % PAGES;
        if (!g_owner[p]) continue;
        put(p, *word(p) + 1u);
        g_other_count[p]++;
        if (!(x >> 27)) usleep(50);
    }
    return NULL;
}
static void soak(void)
{
    pthread_t t;
    uint32_t p, x = 99u, model[PAGES], kept[PAGES];
    uint8_t skip[PAGES] = { 0 };
    unsigned step, loads = 0;
    memset(g_owner, 0, sizeof(g_owner));
    memset(g_mem, 0, PAGES * PT_PAGE);
    /* the other thread's pages are known and left alone from the start, as the game's are (rollback_prepare) */
    for (p = 0; p < PAGES; p++) if (p % 37u == 5u || p % 53u == 0u) g_owner[p] = skip[p] = 1;
    memset(model, 0, sizeof(model));
    g_stop = 0;
    begin(skip);
    CHECK(!pthread_create(&t, NULL, soak_other, NULL));
    save();
    memcpy(kept, model, sizeof(kept));
    for (step = 0; step < 40000u; step++) {
        g_round = step;
        x = x * 1664525u + 1013904223u;
        p = (x >> 8) % PAGES;
        if (!g_owner[p]) { put(p, x); model[p] = x; }
        if (step % 16u == 7u) { save(); memcpy(kept, model, sizeof(kept)); }
        if (step % 16u == 15u) {
            load();
            memcpy(model, kept, sizeof(model));
            loads++;
            for (p = 0; p < PAGES; p++) if (!g_owner[p]) CHECK(*word(p) == model[p]);
        }
    }
    g_stop = 1;
    pthread_join(t, NULL);
    for (p = 0; p < PAGES; p++) if (g_owner[p]) CHECK(*word(p) == g_other_count[p]);   /* no write of it was taken back */
    end();
    printf("soak: %u loads, every page of both threads right\n", loads);
}

/* The rules for larger groups beside real 4 KB pages: they count the writes groups would not see. */
static void shadow(void)
{
    uint32_t page[4];
    page_track_shadow(16384u);
    begin(NULL);
    put(40, 1);
    other(41);                  /* a neighbour of the game's: unseen in a group */
    other(80);                  /* seen */
    put(81, 2);
    CHECK(page_track_shadow_missed(page, 4) == 1 && page[0] == 41);
    CHECK(page_track_shadow_changing() == 3u + 3u + PAGES % 4u);
    end();
    page_track_shadow(0);
}

/* a fault that is not ours goes on to the handler before */
static volatile int g_passed;
static uint8_t *volatile g_elsewhere;
static void before(int sig) { (void)sig; g_passed++; mprotect(g_elsewhere, (size_t)sysconf(_SC_PAGESIZE), PROT_READ | PROT_WRITE); }

int main(int argc, char **argv)
{
    uint32_t host = argc > 1 && atoi(argv[1]) ? (uint32_t)atoi(argv[1]) : page_track_host_page();
    size_t real = (size_t)sysconf(_SC_PAGESIZE);
    signal(SIGSEGV, before);
    signal(SIGBUS, before);
    g_game = pthread_self();
    g_mem = (uint8_t *)mmap(NULL, 512u * PT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK(g_mem != MAP_FAILED);
    g_mem = (uint8_t *)(((uintptr_t)g_mem + 65535u) & ~(uintptr_t)65535u);
    g_ref = (uint8_t *)malloc(PAGES * PT_PAGE);
    g_save = (uint8_t *)malloc(PAGES * PT_PAGE);
    CHECK(!page_track_catch(on_write));
    CHECK(page_track_layout(g_mem, PAGES, host));
    g_group = page_track_group();
    printf("host pages of %zu, tracked in groups of %u\n", real, g_group);
    rules();
    meet();
    soak();
    if (g_group == 1) shadow();
    CHECK(g_faults > 0 && g_alone > 0);
    g_elsewhere = (uint8_t *)mmap(NULL, real, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    *(volatile uint8_t *)g_elsewhere = 1;
    CHECK(g_passed == 1);
    /* a block that starts inside a host page: its first group is cut off as well */
    CHECK(page_track_layout(g_mem + PT_PAGE, PAGES, host));
    begin(NULL);
    CHECK(pt_guard[0] == (g_group == 1) && pt_guard[g_group - 1] && (g_group == 1 || !pt_guard[g_group - 2]));
    end();
    printf("OK, %d faults\n", g_faults);
    return 0;
}
