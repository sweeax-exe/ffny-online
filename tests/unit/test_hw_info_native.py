"""The hardware values that recognise a PC and the virtual machine check (src/hooks/hw_info.h), with made-up SMBIOS
tables: the parser, the placeholders, and what is and is not a virtual machine."""
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

PROGRAM = r'''
#include <stdio.h>
#include <stdlib.h>
#include "hw_info.h"
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)

static uint8_t g_t[4096];
static size_t g_n;
static void raw(const void *p, size_t n) { memcpy(g_t + g_n, p, n); g_n += n; }
/* One structure: its formatted part from offset 4 on, then its strings (up to four, NULL ends) */
static void add(uint8_t type, const uint8_t *body, uint8_t blen, const char *a, const char *b, const char *c, const char *d)
{
    const char *s[4];
    uint8_t head[4];
    int i;
    s[0] = a; s[1] = b; s[2] = c; s[3] = d;
    head[0] = type; head[1] = (uint8_t)(4 + blen); head[2] = head[3] = 0;
    raw(head, 4);
    raw(body, blen);
    for (i = 0; i < 4 && s[i]; i++) raw(s[i], strlen(s[i]) + 1);
    raw("\0", i ? 1 : 2);
}
static const uint8_t k_uuid[16] = { 0x4C,0x4C,0x45,0x44,0x00,0x31,0x10,0x50,0x80,0x31,0xC7,0xC0,0x4F,0x4D,0x31,0x32 };
/* BIOS, system, mainboard, end */
static void pc(const char *maker, const char *product, const char *serial, const uint8_t *uuid, const char *board_maker,
               const char *board, const char *board_serial, hw_smbios *o)
{
    uint8_t bios[14] = { 1, 2 }, sys[23] = { 1, 2, 3, 4 }, brd[11] = { 1, 2, 3, 4 };
    g_n = 0;
    add(0, bios, 14, "American Megatrends Inc.", "1.20", NULL, NULL);
    memcpy(sys + 4, uuid, 16);
    add(1, sys, 23, maker, product, "1.0", serial);
    add(2, brd, 11, board_maker, board, "Rev 1", board_serial);
    add(127, brd, 0, NULL, NULL, NULL, NULL);
    hw_smbios_parse(g_t, g_n, o);
}
static int shared(const char *text) { char p[HW_TEXT]; hw_plain(p, sizeof p, text); return hw_placeholder(p); }
static const char *vm(const char *maker, const char *product, const char *cpu, const char *cpu2)
{
    hw_smbios b;
    const char *v;
    pc(maker, product, "S1", k_uuid, "x", "y", "z", &b);
    v = hw_virtual_machine(&b, cpu, cpu2);
    return v ? v : "";
}

int main(void)
{
    hw_smbios b;
    char v[HW_KINDS][HW_TEXT];
    size_t cut;
    int bad = 0;

    /* a laptop: every value */
    pc("LENOVO", "21CB", "PF-3ABCD7", k_uuid, "LENOVO", "21CB000", "L1HF29X01Z9", &b);
    CHECK(!strcmp(b.maker, "LENOVO") && !strcmp(b.product, "21CB") && !strcmp(b.serial, "PF-3ABCD7"));
    CHECK(!strcmp(b.board_maker, "LENOVO") && !strcmp(b.board_product, "21CB000") && !strcmp(b.board_serial, "L1HF29X01Z9"));
    CHECK(b.has_uuid && !memcmp(b.uuid, k_uuid, 16));
    hw_values(&b, "  0025_3851_2140_1234.", v);
    CHECK(!strcmp(v[HW_UUID], "4C4C4544003110508031C7C04F4D3132"));
    CHECK(!strcmp(v[HW_SYSTEM], "PF3ABCD7") && !strcmp(v[HW_BOARD], "L1HF29X01Z9") && !strcmp(v[HW_DISK], "0025385121401234"));

    /* the board repeats the system's serial number: one value, not two */
    pc("Acme", "Book", "PF-3ABCD7", k_uuid, "Acme", "Book", "pf3abcd7", &b);
    hw_values(&b, "", v);
    CHECK(v[HW_SYSTEM][0] && !v[HW_BOARD][0] && !v[HW_DISK][0]);

    /* a self-built PC nobody filled in: nothing at all */
    {
        static const uint8_t none[16] = { 0 };
        pc("To Be Filled By O.E.M.", "To Be Filled By O.E.M.", "To Be Filled By O.E.M.", none, "ASRock", "B450M", "Default string", &b);
        hw_values(&b, "0000_0000_0000_0001.", v);
        CHECK(!v[HW_UUID][0] && !v[HW_SYSTEM][0] && !v[HW_BOARD][0] && !v[HW_DISK][0]);
    }

    /* placeholders and shared numbers, however they are written */
    CHECK(shared("") && shared("0") && shared("None") && shared("N/A") && shared("Default string") && shared("default  STRING"));
    CHECK(shared("To be filled by O.E.M.") && shared("System Serial Number") && shared("Base Board Serial Number"));
    CHECK(shared("Not Specified") && shared("Not Applicable") && shared("INVALID") && shared("Unknown") && shared("OEM_Serial"));
    CHECK(shared("0123456789") && shared("123456789") && shared("MB-1234567890") && shared("SYS-9876543210"));
    CHECK(shared("00000000") && shared("FFFFFFFF") && shared("XXXXXXXXXX") && shared("0100_0000_0000_0000."));
    CHECK(shared("AA000000000000000001") && shared("Volume1") && shared("Virtual HD"));
    CHECK(!shared("5CD1234ABC") && !shared("PF3ABCD7") && !shared("07C6821_L51E123456") && !shared("S4EWNX0N123456K") && !shared("BSS-0123456"));
    {
        static const uint8_t ff[16] = { 255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255 };
        static const uint8_t table[16] = { 0,2,0,3,0,4,0,5,0,6,0,7,0,8,0,9 };       /* 03000200-0400-0500-0006-... in a table */
        static const uint8_t old[16] = { 3,0,2,0,4,0,5,0,0,6,0,7,0,8,0,9 };         /* before SMBIOS 2.6 */
        static const uint8_t mac[16] = { 0,0,0,0,0,0,0,0,0,0,0x1C,0x1B,0x0D,0x9E,0xAF,0x46 };  /* the board's network address */
        CHECK(hw_uuid_placeholder(ff) && hw_uuid_placeholder(table) && hw_uuid_placeholder(old));
        CHECK(!hw_uuid_placeholder(mac) && !hw_uuid_placeholder(k_uuid));
    }

    /* broken tables: every cut, a length that lies, string numbers that point nowhere; nothing is read outside */
    pc("LENOVO", "21CB", "PF-3ABCD7", k_uuid, "LENOVO", "21CB000", "L1HF29X01Z9", &b);
    for (cut = 0; cut <= g_n; cut++) {
        uint8_t *copy = (uint8_t *)malloc(cut ? cut : 1);
        memcpy(copy, g_t, cut);
        hw_smbios_parse(copy, cut, &b);
        free(copy);
    }
    {
        static const uint8_t lie[] = { 1, 200, 0, 0, 1, 2 }, small[] = { 1, 2, 0, 0, 0, 0 };
        static const uint8_t nowhere[] = { 1, 8, 0, 0, 9, 9, 9, 9, 'A', 0, 0 };
        hw_smbios_parse(lie, sizeof lie, &b); CHECK(!b.maker[0] && !b.has_uuid);
        hw_smbios_parse(small, sizeof small, &b); CHECK(!b.maker[0]);
        hw_smbios_parse(nowhere, sizeof nowhere, &b); CHECK(!b.maker[0] && !b.serial[0] && !b.has_uuid);
    }

    /* real PCs: Hyper-V, WSL 2 or memory integrity on make Windows itself run on "Microsoft Hv" */
    CHECK(!vm("LENOVO", "21CB", "", "")[0]);
    CHECK(!vm("ASUS", "System Product Name", "Microsoft Hv", "")[0]);
    CHECK(!vm("Microsoft Corporation", "Surface Laptop 5", "Microsoft Hv", "")[0]);
    CHECK(!vm("Microsoft Corporation", "Virtual Machine Reader", "Microsoft Hv", "")[0]);
    CHECK(!vm("Valve", "Jupiter", "", "")[0] && !vm("Apple Inc.", "MacBookPro15,1", "", "")[0]);
    CHECK(!vm("Google", "Eve", "", "")[0] && !vm("", "", "", "")[0]);
    /* virtual machines */
    CHECK(!strcmp(vm("Microsoft Corporation", "Virtual Machine", "Microsoft Hv", ""), "Hyper-V"));
    CHECK(!strcmp(vm("VMware, Inc.", "VMware20,1", "VMwareVMware", ""), "VMware"));
    CHECK(!strcmp(vm("innotek GmbH", "VirtualBox", "VBoxVBoxVBox", ""), "VirtualBox"));
    CHECK(!strcmp(vm("QEMU", "Standard PC (Q35 + ICH9, 2009)", "Microsoft Hv", "KVMKVMKVM"), "QEMU"));
    CHECK(!strcmp(vm("Parallels International GmbH.", "Parallels ARM Virtual Machine", "", ""), "Parallels"));
    CHECK(!strcmp(vm("Xen", "HVM domU", "XenVMMXenVMM", ""), "Xen"));
    /* the tables copied from the host: the CPU still says it */
    CHECK(!strcmp(vm("ASUS", "System Product Name", "VMwareVMware", ""), "VMware"));
    CHECK(!strcmp(vm("ASUS", "System Product Name", "Microsoft Hv", "KVMKVMKVM"), "QEMU"));

    /* the hash the account service expects for a value (its hwban_test.go has the same pair) */
    hw_plain(v[0], HW_TEXT, " pf1-abcd7 ");
    printf("%s:%s\n", hw_kind_name[HW_BOARD], v[0]);
    return bad;
}
'''


def test_hw_info(tmp_path):
    import hashlib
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
    text = 'ffny-hw-' + run.stdout.strip()
    assert hashlib.sha256(text.encode()).hexdigest()[:32] == 'd4967cb227844cce5d2bf8cb5e699546'


def test_only_hashes_leave_and_wine_says_nothing():
    code = (ROOT / 'src/hooks/anticheat.c').read_text(encoding='utf-8')
    assert '"ffny-pc:%ls"' in code and '"ffny-hw-%s:%s"' in code
    read = code.split('static void read_hardware(void)', 1)[1].split('\n}\n', 1)[0]
    assert read.index('wine_info_read(') < read.index('read_smbios(')          # Wine's answers are not the PC's
    for call in re.findall(r'fprintf\(stderr.*?;', read, re.S):
        assert not re.search(r'\b(value|disk|text|b\.|cpu2?)\b(?!\s*%)', re.sub(r'"[^"]*"', '', call)), call
    send = code.split('int ac_device_json(', 1)[1].split('\n}\n', 1)[0]
    assert 'g_hw[i]' in send and 'g_vm' in send and 'value' not in send


def test_wiring():
    netplay = (ROOT / 'src/hooks/netplay.c').read_text(encoding='utf-8')
    report = netplay.split('static int report_json(', 1)[1].split('\n}\n', 1)[0]
    assert report.index('strcmp(event, "start")') < report.index('ac_device_json(')     # with "left" and "result" only
    account = (ROOT / 'src/hooks/account.c').read_text(encoding='utf-8')
    check = account.split('static DWORD WINAPI check_thread(', 1)[1].split('\n}\n', 1)[0]
    assert check.index('L"/api/me/device"') < check.index('L"/api/me"')     # a banned PC is recorded, then refused
    assert 'status == 403' in check and 'ACCOUNT_FAILED' in check
    sign_in = account.split('static DWORD WINAPI sign_in_thread(', 1)[1].split('\n}\n', 1)[0]
    assert 'put_device(body' in sign_in and 'status == 403' in sign_in
    password = account.split('int account_password(', 1)[1].split('\n}\n', 1)[0]
    assert password.index('put_device(body') < password.index('request(L"POST", path')
    # the Towers' reports stay without them
    assert 'ac_device_json' not in (ROOT / 'src/hooks/towers.c').read_text(encoding='utf-8')
