"""A speech file that is not there (src/hooks/speech_files.c, docs/research/missing-speech-files.md), compiled natively.

Crash b6e30a of build 130: an entrance line without a file was played all the same, from a buffer that still held the line
before it, and sub_001E7CD0 walked out of memory. Needs MSVC (`cl` on PATH); skips without it."""
import re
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


SPEECH = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp/gen/recomp_types.h"
#include "speech_files.h"
unsigned char memory[0x400000];
uint32_t g_esp = 0x1000u;
static unsigned ended;
@CHECK@
#define RAM  0x100000u
#define POOL 0x200000u
#define SPEECH_ROWS     0x003403A4u
#define SPEECH_ROW_SIZE 0x64u
#define SPEECH_VOICE    0x10u
@VOICES@
/* the game's callback, as far as it matters: the entry gets the object's address less the bytes read, and "done" */
void sub_0001AA10(void)
{
    uint32_t r = MEM32(g_esp + 4u), i, o = POOL + (r & 0xFFu) * 0x30u;
    for (i = 0; i < 32u && MEM32(0x3319A0u + i * 0x14u) != r; i++) {}
    if (i == 32u) return;
    MEM32(0x3319A4u + i * 0x14u) = MEM32(o + 0x2Cu) - MEM32(o + 8u);
    MEM32(0x3319A8u + i * 0x14u) = MEM32(o + 8u);
    MEM8(0x3319B1u + i * 0x14u) = 1;
    ended++;
}
/* a line of `blocks` blocks of `len` bytes between its first and its end block; returns its size */
static uint32_t line(uint32_t at, unsigned blocks, uint32_t len)
{
    uint32_t a = at;
    memcpy(memory + a, "SCHl", 4); MEM32(a + 4u) = 36; a += 36;
    while (blocks--) { memset(memory + a, 0x55, len); memcpy(memory + a, "SCDl", 4); MEM32(a + 4u) = len; a += len; }
    memcpy(memory + a, "SCEl", 4); MEM32(a + 4u) = 8;
    return a + 8u - at;
}
static uint32_t finish(int entry, uint32_t n, uint32_t buffer, uint32_t read, int into)
{
    uint32_t r = 0x500u | n, o = POOL + n * 0x30u;
    MEM32(0x3319A0u + (uint32_t)entry * 0x14u) = r; MEM8(0x3319B2u + (uint32_t)entry * 0x14u) = (uint8_t)into;
    MEM32(o) = r; MEM32(o + 8u) = read; MEM32(o + 0x2Cu) = buffer + read;
    MEM32(g_esp + 4u) = r;
    speech_load_done();
    return MEM32(0x3319A4u + (uint32_t)entry * 0x14u);
}
int main(void)
{
    uint32_t n, k;
    MEM32(0x0033E9E4u) = RAM; MEM32(0x003C9100u) = POOL; MEM32(0x003C90FCu) = 128;
    n = line(RAM, 60, 0x4FF);
    CHECK(speech_stream_whole(memory + RAM, n) && !speech_stream_whole(memory + RAM, n - 1) && speech_may_play(RAM));
    CHECK(finish(0, 5, RAM, n, 1) == RAM);                      /* there: as ever */
    CHECK(finish(1, 6, RAM, 0, 1) == 0 && MEM8(0x3319B1u + 0x14u) == 1);  /* not there: done, and no address */
    CHECK(finish(2, 7, RAM, n - 100, 1) == 0);                  /* cut off */
    CHECK(finish(3, 8, RAM, 0, 0) == RAM && finish(4, 9, 0x300000u, 0, 1) == 0x300000u);   /* not the audio code's */
    memcpy(memory + RAM + 0x50000, "BNKl", 4);                  /* the music's overlay is another format */
    CHECK(finish(5, 10, RAM + 0x50000u, 0x9000, 1) == RAM + 0x50000u && ended == 6);
    line(RAM, 100, 0x9F8);                                      /* the crash: another line over the rear of a longer one */
    CHECK(speech_may_play(RAM));
    line(RAM + 0x25800u, 58, 0x4FF);
    CHECK(speech_may_play(RAM + 0x25800u) && !speech_may_play(RAM));
    line(RAM, 60, 0x4FF); MEM32(RAM + 36u + 4u) = 0;            /* a length of 0 would walk for ever */
    CHECK(!speech_may_play(RAM) && speech_may_play(0x300000u));
    for (k = 0; k < 24; k++) MEM32(0x28E48Cu + 4u * k) = k < 7 ? (k ? 531u + k : 116u) : 1132339291u;
    for (k = 0; k < 4; k++) MEM32(SPEECH_ROWS + k * 0x64u) = k == 3 ? 0xFFFFFFFFu : 100u;
    MEM32(SPEECH_ROWS + 0x10u) = 116; MEM32(SPEECH_ROWS + 0x74u) = 534; MEM32(SPEECH_ROWS + 0xD8u) = 1132339291u;
    MEM32(SPEECH_ROWS + 0x13Cu) = 116;
    voice_numbers_check();
    CHECK(MEM32(SPEECH_ROWS + 0x10u) == 532 && MEM32(SPEECH_ROWS + 0x74u) == 534 && MEM32(SPEECH_ROWS + 0xD8u) == 532);
    CHECK(MEM32(SPEECH_ROWS + 0x13Cu) == 116);                  /* an empty slot's row is nobody's */
    CHECK(speech_voice_plausible(-1) && speech_voice_plausible(0) && speech_voice_plausible(67) && speech_voice_plausible(538));
    CHECK(!speech_voice_plausible(116) && !speech_voice_plausible(-2) && !speech_voice_plausible(999));
    puts("OK");
    return 0;
}
'''


def test_a_speech_file_that_is_not_there(tmp_path):
    voices = cut(source('new_fighters.c'), '#define CREATED_VOICES', 'void new_fighters_voice(void)')
    build_and_run(tmp_path, SPEECH.replace('@CHECK@', CHECK).replace('@VOICES@', voices), 'speech_files.c')


def test_the_speech_hooks_are_in():
    manual = (ROOT / 'src/recomp_manual.c').read_text(encoding='utf-8')
    assert re.search(r'if \(xbox_va == 0x0001AA10u\)[^\n]*\n\s+return speech_load_done;', manual)
    assert 'if (!speech_may_play(MEM32(g_esp + 8u))) { g_eax = 1; g_esp += 4; return; }' in manual
