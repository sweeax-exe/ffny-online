"""A USB request cancelled after it finished is not on its endpoint's queue (src/hooks/usb_cancel_rules.h), and the
driver's cancel and deferred routine ask that first (src/recomp_manual.c). Crash sub_0028401D+0x474."""
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
MANUAL = (ROOT / 'src/recomp_manual.c').read_text(encoding='utf-8')

PROGRAM = r'''
#include <stdio.h>
#include <string.h>
#include "usb_cancel_rules.h"
#define BASE 0x80000000u
static unsigned char mem[0x1000];
static uint32_t rd(uint32_t va)
{
    uint32_t v;
    if (va < BASE || va + 4 > BASE + sizeof mem || va + 4 < va) return 0xFFFFFFFFu;
    memcpy(&v, mem + (va - BASE), 4);
    return v;
}
static void wr(uint32_t pa, uint32_t v) { memcpy(mem + pa, &v, 4); }
static void ed(uint32_t tail, uint32_t head) { wr(0x104, tail); wr(0x108, head); }
static void td(uint32_t at, uint32_t next, uint32_t urb) { wr(at + 8, next); wr(at + 0x18, urb); }
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
int main(void)
{
    const uint32_t E = BASE + 0x100;
    int bad = 0;
    td(0x200, 0x220, 0xAAAA); td(0x220, 0x240, 0xAAAA); td(0x240, 0x260, 0xBBBB);
    td(0x260, 0xFFFFFFFF, 0xCCCC);                      /* the placeholder, with a stale owner */
    ed(0x260, 0x200);
    CHECK(usb_cancel_request_queued(rd, BASE, E, 0xAAAA) && usb_cancel_request_queued(rd, BASE, E, 0xBBBB));
    CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xCCCC));     /* the crash: nobody's descriptor */
    ed(0x260, 0x240 | 3);                               /* A is through; halted and toggle bits set */
    CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xAAAA) && usb_cancel_request_queued(rd, BASE, E, 0xBBBB));
    ed(0x260, 0x260 | 2);                               /* all through */
    CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xBBBB) && !usb_cancel_request_queued(rd, BASE, E, 0xCCCC));
    ed(0, 0); CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xAAAA));
    ed(0x260, 0xFFFFFFFF); CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xAAAA));   /* a freed endpoint */
    td(0x200, 0x200, 0xAAAA); ed(0x260, 0x200);         /* a ring ends */
    CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xDDDD));
    td(0x200, 0x00FFFF00, 0xAAAA); CHECK(!usb_cancel_request_queued(rd, BASE, E, 0xDDDD));    /* out of memory */
    return bad;
}
'''


def test_request_queued(tmp_path):
    compiler = shutil.which('clang') or shutil.which('cc') or shutil.which('gcc')
    if not compiler:
        pytest.skip('no C compiler')
    src = tmp_path / 't.c'
    src.write_text(PROGRAM, encoding='utf-8')
    exe = tmp_path / 't.exe'
    subprocess.run([compiler, '-std=c11', '-Wall', '-Werror', '-I', str(ROOT / 'src/hooks'), str(src), '-o', str(exe)],
                   check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout


def test_wiring():
    cancel = MANUAL.split('void sub_0028275A(void)', 1)[1].split('\n}\n', 1)[0]
    assert cancel.index('usb_lock()') < cancel.index('!usb_request_queued(urb)') < cancel.index('sub_0028275A_gen();')
    assert 'g_esp += 12;' in cancel         # stdcall, two arguments and the return address
    drop = MANUAL.split('void sub_002841BD(void)', 1)[1].split('\n}\n', 1)[0]
    assert drop.index('usb_request_queued(urb)') < drop.index('sub_002841BD_gen();')
    deferred = MANUAL.split('void sub_00284476(void)', 1)[1].split('\n}\n', 1)[0]
    assert re.search(r'usb_lock\(\);\s*sub_00284476_gen\(\);\s*usb_unlock\(\);', deferred)
