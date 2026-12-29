"""The clean-up after a rollback fight keeps what a kept, still named block names (src/hooks/rollback.c,
docs/research/rollback-sound-crashes.md), compiled natively.

Crash 3b7f68 of build 130: the ambience's sound object was given away, only its 0x10-byte holder was still found, and the
next fight released another's memory (sub_0013A430). Needs MSVC (`cl` on PATH); skips without it."""
import shutil
import subprocess
from pathlib import Path

import pytest

from native_hooks_fixtures import STUB_TYPES

ROOT = Path(__file__).resolve().parents[2]
CHECK = '#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\\n", __LINE__, #c); return 1; } } while (0)\n'


def source(name):
    return (ROOT / 'src/hooks' / name).read_text(encoding='utf-8')


def cut(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def build_and_run(folder, driver, *sources):
    compiler = shutil.which('cl')
    if not compiler:
        pytest.skip('needs MSVC')
    (folder / 'recomp/gen').mkdir(parents=True)
    (folder / 'recomp/gen/recomp_types.h').write_text(STUB_TYPES)
    (folder / 'driver.c').write_text(driver, encoding='utf-8')
    exe = folder / 'driver.exe'
    built = subprocess.run([compiler, '/nologo', '/O2', '/TC', '/I' + str(folder), '/I' + str(ROOT / 'src/hooks'), 'driver.c',
                            *[str(ROOT / 'src/hooks' / s) for s in sources], '/Fe:' + str(exe)], cwd=folder,
                           capture_output=True, text=True, errors='replace')
    assert built.returncode == 0, built.stdout + built.stderr
    run = subprocess.run([str(exe)], cwd=folder, capture_output=True, text=True, errors='replace', timeout=60)
    assert run.returncode == 0 and run.stdout.strip().endswith('OK'), run.stdout + run.stderr


KEPT = r'''
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char *memory;        /* the guest's address space, two parts of it there */
#define MEM32(a) (*(volatile uint32_t *)(memory + (a)))
#define XBOX_PTR(a) ((uintptr_t)memory + (a))
#define HEAP_LO 0x05000000u
#define GUEST_WINDOW_HI 0x05100000u
#define ARENA_BLOCKS 64
typedef struct { uint32_t addr, size, user; int used, freed, fight, game; LONG at; } Block;
static Block s_blk[ARENA_BLOCKS];
static int s_nblk;
static uint32_t s_arena;
static CRITICAL_SECTION s_arena_cs;
static unsigned gone;
static int arena_free_now(uint32_t a)
{
    int i;
    for (i = 0; i < s_nblk; i++) if (s_blk[i].user == a) { s_blk[i].used = 0; gone |= 1u << i; }
    return 1;
}
@KEPT@
@CHECK@
#define USER(i) (0x05010000u + (uint32_t)(i) * 0x100u + 0x80u)
int main(void)
{
    int i;
    InitializeCriticalSection(&s_arena_cs);
    memory = (unsigned char *)VirtualAlloc(NULL, GUEST_WINDOW_HI, MEM_RESERVE, PAGE_READWRITE);
    CHECK(memory && VirtualAlloc(memory + 0x330000, 0x10000, MEM_COMMIT, PAGE_READWRITE) &&
          VirtualAlloc(memory + HEAP_LO, GUEST_WINDOW_HI - HEAP_LO, MEM_COMMIT, PAGE_READWRITE));
    s_arena = 0x05010000u; s_nblk = 9;
    for (i = 0; i < s_nblk; i++) {
        s_blk[i].addr = 0x05010000u + (uint32_t)i * 0x100u; s_blk[i].size = 0x100; s_blk[i].user = USER(i);
        s_blk[i].used = 1; s_blk[i].freed = i == 8 ? 0 : 2;
    }
    MEM32(0x33EBC4u) = USER(5);         /* the handle -> its object -> the sound object -> a listener */
    MEM32(USER(5)) = USER(2); MEM32(USER(2) + 0xCu) = USER(6);
    MEM32(USER(0)) = USER(1); MEM32(USER(1)) = USER(0);     /* two dead ones that name each other */
    MEM32(USER(3)) = USER(2);           /* a dead one that names a live one */
    MEM32(USER(8) + 4u) = USER(4) + 8u; /* a block in use names one, inside it */
    release_kept_arena();
    CHECK(gone == (1u << 0 | 1u << 1 | 1u << 3 | 1u << 7));
    gone = 0; MEM32(0x33EBC4u) = 0;     /* the handle is cleared: the next clean-up takes all three */
    release_kept_arena();
    CHECK(gone == (1u << 5 | 1u << 2 | 1u << 6));
    puts("OK");
    return 0;
}
'''


def test_the_clean_up_keeps_what_a_named_object_names(tmp_path):
    kept = cut(source('rollback.c'), 'typedef struct { uint32_t lo, hi; int ref; } Kept;', 'int rollback_prepare(void)')
    build_and_run(tmp_path, KEPT.replace('@KEPT@', kept).replace('@CHECK@', CHECK))
