"""Background loads and the rollback saves (src/hooks/rollback.c): the code between the game's table of loads and a save or a
step back, taken out of the source and run against synthetic guest memory. A load that a step back caught half way stayed
pending for good and the first BLAZIN' stood still at its scene. Needs MSVC (`cl` on PATH); skips without it."""
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
ROLLBACK_C = (ROOT / 'src/hooks/rollback.c').read_text(encoding='utf-8')


def cut(start, end):
    i = ROLLBACK_C.index(start)
    return ROLLBACK_C[i:ROLLBACK_C.index(end, i)]


DRIVER = r'''
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char memory[0x600000];
#define MEM32(a) (*(volatile uint32_t *)(memory + (a)))
#define MEM8(a)  (*(volatile uint8_t *)(memory + (a)))
#define XBOX_PTR(a) (memory + (a))
#define PAGE 4096u
#define HEAP_LO 0x500000u
#define HEAP_HI 0x600000u
#define HEAP_PAGES ((HEAP_HI - HEAP_LO) / PAGE)
#define FILE_REQUESTS 0x003C8F30u
static LONG s_saves;
static uint8_t *s_mixmask[HEAP_PAGES];
static int mixmask_keep(void) { return 1; }
@DEFINES@
#undef LOAD_WAIT_MS
#define LOAD_WAIT_MS 150
@LOADS@
@CLOCK@
@PAGE@
#define POOL 0x500590u
#define IO   0x504000u
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); return 1; } } while (0)
static uint32_t entry(int i) { return LOADS + (uint32_t)i * LOAD_BYTES; }
/* load n (an object's index), alive: the lower request it waits for is open */
static uint32_t order(int i, uint32_t n, int alive, int music)
{
    uint32_t request = 0x700u | n, open = 0x9000u + n;
    MEM32(entry(i)) = request; MEM8(entry(i) + 0x11u) = 0; MEM8(entry(i) + 0x12u) = (uint8_t)music;
    MEM32(POOL + n * 0x30u) = request; MEM32(POOL + n * 0x30u + 0x1Cu) = open;
    MEM32(IO + 0x170u + n * 0x30u + 4u) = alive ? open : 0;
    return request;
}
static void fresh(void)
{
    memset(memory, 0, sizeof(memory));
    MEM32(LOAD_OBJECTS) = POOL; MEM32(LOAD_OBJECTS_N) = 128; MEM32(FILE_REQUESTS) = IO;
    fight_loads_begin();
}
#define SCREEN_LIST 0x510000u
static DWORD WINAPI screen_worker(void *p) { Sleep(40); MEM32(POOL + (uint32_t)(intptr_t)p * 0x30u + 0x1Cu) = 0; return 0; }
static DWORD WINAPI worker(void *p) { Sleep(40); MEM8(entry((int)(intptr_t)p) + 0x11u) = 1; return 0; }
int main(void)
{
    ULONG64 t;
    uint8_t *saved = (uint8_t *)malloc(PAGE);
    unsigned i;
    fresh();                                        /* a save waits for a running load and is then taken */
    order(2, 5, 1, 0);
    CloseHandle(CreateThread(NULL, 0, worker, (void *)(intptr_t)2, 0, NULL));
    t = copy_clock();
    CHECK(loads_finish(0) == 0 && clock_ms(t) >= 20.0 && s_loads.waited[0] == 1);
    CHECK(loads_finish(0) == 0 && s_loads.waited[0] == 1);
    fresh();                                        /* one that does not end: no save after the limit, no second wait */
    order(2, 5, 1, 0);
    CHECK(loads_finish(0) == 1);
    t = copy_clock();
    CHECK(loads_finish(0) == 1 && clock_ms(t) < 100.0 && s_loads.given_up == 2 && s_loads.dead == 0);
    MEM8(entry(2) + 0x11u) = 1;
    CHECK(loads_finish(0) == 0);
    fresh();                                        /* nobody works on it: told, never waited for again */
    order(2, 5, 0, 0);
    CHECK(loads_finish(0) == 0 && s_loads.dead == 1);
    t = copy_clock();
    CHECK(loads_finish(0) == 0 && clock_ms(t) < 100.0);
    fresh();                                        /* the music's: no save waits for it */
    order(7, 9, 1, 1);
    t = copy_clock();
    CHECK(loads_finish(0) == 0 && clock_ms(t) < 100.0 && s_loads.waited[0] == 0);
    fresh();                                        /* and a step back keeps it, whatever the save has in its entry */
    order(3, 9, 1, 1);
    MEM8(entry(3) + 0x11u) = 1;
    loads_before_back();
    memset(memory + LOADS, 0, LOADS_N * LOAD_BYTES);
    order(3, 4, 1, 0); MEM8(entry(3) + 0x11u) = 1;  /* the save: a scene's load in that entry, done and not taken yet */
    order(5, 8, 1, 1);                              /* and an older load of the music */
    MEM32(entry(0)) = 0x111; MEM8(entry(0) + 0x11u) = 1;
    loads_after_back();
    CHECK(MEM32(entry(3)) == 0x704u && MEM32(entry(0)) == 0x111u && MEM32(entry(1)) == 0x709u);
    CHECK(MEM8(entry(1) + 0x11u) == 1 && MEM8(entry(1) + 0x12u) == 1 && MEM32(entry(5)) == 0 && s_loads.orphans == 0);
    fresh();                                        /* a menu screen's file, outside the table: a save and a step back wait */
    MEM32(SCREEN_NOW) = 0xFFFFFFFFu; MEM32(SCREENS) = SCREEN_LIST;
    CHECK(!rollback_screen_loads() && loads_finish(0) == 0 && loads_finish(1) == 0);
    for (i = 0; i < 2; i++) {
        MEM32(SCREEN_NOW) = 3; MEM32(SCREEN_LIST + 3u * SCREEN_BYTES + 0x108u) = order(4, 6, 1, 0);
        MEM32(entry(4)) = 0;
        CloseHandle(CreateThread(NULL, 0, screen_worker, (void *)(intptr_t)6, 0, NULL));
        t = copy_clock();
        CHECK(rollback_screen_loads() && loads_finish((int)i) == 0 && clock_ms(t) >= 20.0 && s_loads.waited[i] == 1);
        CHECK(rollback_screen_loads());             /* read, but not taken by the game yet */
    }
    order(4, 6, 1, 0); MEM32(entry(4)) = 0;         /* one that does not end: neither of the two */
    CHECK(loads_finish(0) == 1 && loads_finish(1) == 1 && s_loads.dead == 0);
    MEM32(SCREEN_NOW) = 0xFFFFFFFFu;
    CHECK(!rollback_screen_loads() && loads_finish(0) == 0);
    fresh();                                        /* the load objects are never put back, what lies beside them is */
    for (i = 0; i < PAGE; i++) { memory[HEAP_LO + i] = 1; memory[HEAP_LO + PAGE + i] = 1; saved[i] = 2; }
    load_page(0, saved); load_page(1, saved);
    for (i = 0; i < 2 * PAGE; i++) CHECK(memory[HEAP_LO + i] == (HEAP_LO + i >= POOL && HEAP_LO + i < POOL + 128u * 0x30u ? 1 : 2));
    s_mixmask[1] = (uint8_t *)calloc(1, PAGE / 32); /* and the words the mixer writes on such a page stay its own, too */
    s_mixmask[1][PAGE / 32 - 1] = 0x80;
    memory[HEAP_LO + 2 * PAGE - 1] = 1;
    load_page(1, saved);
    CHECK(memory[HEAP_LO + 2 * PAGE - 1] == 1 && memory[HEAP_LO + 2 * PAGE - 5] == 2);
    puts("OK");
    return 0;
}
'''


@pytest.fixture(scope='module')
def driver(tmp_path_factory):
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('needs MSVC')
    folder = tmp_path_factory.mktemp('rollback-loads')
    text = DRIVER
    for mark, part in (('@DEFINES@', cut('#define LOADS       ', '#define HOLD_MS')),
                       ('@LOADS@', cut('static ULONG64 copy_clock(void);\n', '/* Called every update, in every kind of match')),
                       ('@CLOCK@', cut('static ULONG64 copy_clock(void)\n{', '/* The time since `from` in ms.')),
                       ('@PAGE@', cut('static void load_page(', 'int rollback_load('))):
        text = text.replace(mark, part)
    (folder / 'driver.c').write_text(text, encoding='utf-8')
    exe = folder / 'driver.exe'
    built = subprocess.run([compiler, '/nologo', '/O2', '/TC', 'driver.c', '/Fe:' + str(exe)], cwd=folder,
                           capture_output=True, text=True, errors='replace')
    assert built.returncode == 0, built.stdout + built.stderr
    return exe


def test_loads_and_saves(driver):
    run = subprocess.run([str(driver)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip().endswith('OK'), run.stdout + run.stderr


def body(name):
    m = re.search(r'^[a-z][a-zA-Z0-9_ *]*\b%s\([^;{]*\)\n\{\n(.*?)^\}' % name, ROLLBACK_C, re.M | re.S)
    assert m, name
    return m.group(1)


def test_a_save_and_a_step_back_ask_first():
    save, back = body('rollback_save'), body('rollback_load')
    assert save.index('loads_finish(0)') < save.index('memcpy(')
    assert back.index('loads_finish(1)') < back.index('loads_before_back()') < back.index('memcpy(')
    assert back.index('load_page(') < back.index('loads_after_back()')


def test_no_step_runs_again_after_a_menu_screen_is_ordered():
    netplay = (ROOT / 'src/hooks/netplay.c').read_text(encoding='utf-8')
    update = netplay[netplay.index('\nvoid netplay_on_update(void)\n{'):]
    rule = update.index('rollback_screen_loads()')
    assert update.index('N.rb_fought = 1;') < rule < update.index('if (f) rollback_to(f);') < update.index('rollback_to(f0);')
    assert 'N.rb_fought &&' in update[update.rindex('if (', 0, rule):rule]     # not the last match's phase, at a rematch
