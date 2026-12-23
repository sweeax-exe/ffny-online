/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* What makes a PC this PC, for the ban of a PC (build 126), and whether it is a virtual machine: the pure parts, tested
 * with made-up tables (tests/unit/test_hw_info_native.py). anticheat.c reads the real tables, hashes each value on its
 * own and sends only the hashes.
 *
 * What is per machine, by the SMBIOS specification and by what the makers put there:
 *   uuid    type 1 UUID: made per board or machine. Survives a new Windows and a new drive.
 *   system  type 1 serial number: the service tag of laptops and brand PCs; a placeholder on most self-built PCs.
 *   board   type 2 serial number: per mainboard. Some makers repeat the system's here: then it says nothing new, and
 *           one value must not count as two, so it is left out.
 *   disk    the serial number of the drive Windows is on: per drive.
 * Not used: type 0 (the BIOS: only its vendor, version and date, the same on every PC of the model), type 3 (the
 * chassis: a placeholder or the system's serial number again), asset tags (typed in by the owner).
 * Placeholders ("Default string") are shared by thousands of PCs and are no value at all. */
#ifndef HW_INFO_H
#define HW_INFO_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { HW_UUID, HW_SYSTEM, HW_BOARD, HW_DISK, HW_KINDS };
static const char *const hw_kind_name[HW_KINDS] = { "uuid", "system", "board", "disk" };

#define HW_TEXT 72      /* a value's letters and digits; longer ones are cut */

typedef struct {
    char maker[64], product[64], serial[64], board_maker[64], board_product[64], board_serial[64];
    uint8_t uuid[16];
    int has_uuid;
} hw_smbios;

/* String number n (from 1) of a structure's string area; "" when it has none. */
static void hw_smbios_string(char *out, size_t size, const uint8_t *s, const uint8_t *end, unsigned n)
{
    size_t i = 0;
    out[0] = 0;
    if (!n) return;
    while (s < end && *s && --n) {
        while (s < end && *s) s++;
        if (s < end) s++;
    }
    if (n) return;
    while (s < end && *s && i + 1 < size) out[i++] = (char)*s++;
    out[i] = 0;
}

/* The SMBIOS structure table (without Windows' header). The first structure of a type counts. Never reads outside
 * t[0..len), whatever the table says. */
static void hw_smbios_parse(const uint8_t *t, size_t len, hw_smbios *o)
{
    const uint8_t *p = t, *end = t + len;
    unsigned seen = 0;
    memset(o, 0, sizeof *o);
    while ((size_t)(end - p) >= 4) {
        unsigned type = p[0], size = p[1];
        const uint8_t *text = p + size, *next;
        if (size < 4 || size > (size_t)(end - p) || type == 127) return;
        for (next = text; (size_t)(end - next) >= 2 && (next[0] || next[1]); next++) {}
#define HW_STR(field, at) hw_smbios_string(o->field, sizeof o->field, text, end, size > (at) ? p[at] : 0u)
        if (type < 3 && !(seen & (1u << type))) {
            seen |= 1u << type;
            if (type == 1) {
                HW_STR(maker, 4);
                HW_STR(product, 5);
                HW_STR(serial, 7);
                if (size >= 24) { memcpy(o->uuid, p + 8, 16); o->has_uuid = 1; }
            }
            if (type == 2) {
                HW_STR(board_maker, 4);
                HW_STR(board_product, 5);
                HW_STR(board_serial, 7);
            }
        }
#undef HW_STR
        if ((size_t)(end - next) < 2) return;
        p = next + 2;
    }
}

/* Letters and digits only, in upper case: how a value is compared and hashed. */
static void hw_plain(char *out, size_t size, const char *in)
{
    size_t n = 0;
    for (; *in && n + 1 < size; in++) {
        char c = *in;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) out[n++] = c;
    }
    out[n] = 0;
}

static int hw_distinct(const uint8_t *b, size_t n)
{
    uint8_t seen[256] = { 0 };
    int count = 0;
    size_t i;
    for (i = 0; i < n; i++) if (!seen[b[i]]++) count++;
    return count;
}

/* Is a serial number (hw_plain) one that nobody filled in, or that many devices share? */
static int hw_placeholder(const char *plain)
{
    static const char *const part[] = { "FILLED", "OEM", "DEFAULT", "SERIAL", "STRING", "UNKNOW", "INVALID", "NOTSPEC",
        "NOTAPPL", "NOTAVAIL", "BASEBOARD", "MOTHERBOARD", "MAINBOARD", "CHASSIS", "ASSET", "1234567", "9876543", "XXXXX", "VOLUME", "ARRAY", "RAID",
        "VIRTUAL" };
    size_t len = strlen(plain), i;
    if (len < 6 || hw_distinct((const uint8_t *)plain, len) < 4) return 1;      /* "None", "0", "00000000", "0000 0001" */
    for (i = 0; i < sizeof part / sizeof part[0]; i++) if (strstr(plain, part[i])) return 1;
    return 0;
}

/* Is a UUID empty or one that a maker put on every board? */
static int hw_uuid_placeholder(const uint8_t u[16])
{
    /* as written; a table has the first three groups the other way round (SMBIOS 2.6) or, before that, as here */
    static const uint8_t shared[][16] = {
        { 0x03,0x00,0x02,0x00, 0x04,0x00, 0x05,0x00, 0x00,0x06, 0x00,0x07,0x00,0x08,0x00,0x09 },
        { 0x00,0x02,0x00,0x03, 0x00,0x04, 0x00,0x05, 0x00,0x06, 0x00,0x07,0x00,0x08,0x00,0x09 },
        { 0x12,0x34,0x56,0x78, 0x12,0x34, 0x56,0x78, 0x90,0xAB, 0xCD,0xDE,0xEF,0xAA,0xBB,0xCC },
        { 0x12,0x34,0x56,0x78, 0x90,0xAB, 0xCD,0xEF, 0x12,0x34, 0x56,0x78,0x90,0xAB,0xCD,0xEF },
        { 0x01,0x23,0x45,0x67, 0x89,0xAB, 0xCD,0xEF, 0x01,0x23, 0x45,0x67,0x89,0xAB,0xCD,0xEF },
        { 0x6A,0xB5,0xB3,0x00, 0x53,0x8D, 0x10,0x14, 0x9F,0xB5, 0xB0,0x68,0x4D,0x00,0x7B,0x53 },
        { 0x8E,0x27,0x58,0x44, 0x17,0x8F, 0x44,0xA8, 0xAC,0xEB, 0xA7,0xD7,0xE5,0x17,0x8C,0x63 },
    };
    uint8_t w[16];
    size_t i;
    if (hw_distinct(u, 16) < 5) return 1;       /* all 00, all FF, 01010101-..., 12345678-1234-5678-... */
    memcpy(w, u, 16);
    w[0] = u[3]; w[1] = u[2]; w[2] = u[1]; w[3] = u[0]; w[4] = u[5]; w[5] = u[4]; w[6] = u[7]; w[7] = u[6];
    for (i = 0; i < sizeof shared / sizeof shared[0]; i++)
        if (!memcmp(u, shared[i], 16) || !memcmp(w, shared[i], 16)) return 1;
    return 0;
}

/* The values to hash, "" where the PC has none. disk: the drive's serial number as it reports it. */
static void hw_values(const hw_smbios *b, const char *disk, char out[HW_KINDS][HW_TEXT])
{
    static const char hex[] = "0123456789ABCDEF";
    int i;
    memset(out, 0, HW_KINDS * HW_TEXT);
    if (b->has_uuid && !hw_uuid_placeholder(b->uuid))
        for (i = 0; i < 16; i++) {
            out[HW_UUID][2 * i] = hex[b->uuid[i] >> 4];
            out[HW_UUID][2 * i + 1] = hex[b->uuid[i] & 15];
        }
    hw_plain(out[HW_SYSTEM], HW_TEXT, b->serial);
    hw_plain(out[HW_BOARD], HW_TEXT, b->board_serial);
    hw_plain(out[HW_DISK], HW_TEXT, disk);
    for (i = HW_SYSTEM; i < HW_KINDS; i++) if (hw_placeholder(out[i])) out[i][0] = 0;
    if (!strcmp(out[HW_BOARD], out[HW_SYSTEM])) out[HW_BOARD][0] = 0;
}

static int hw_starts(const char *s, const char *with) { return !strncmp(s, with, strlen(with)); }

/* Which virtual machine this is, NULL on a real PC. cpu and cpu2: the hypervisor's name from CPUID 40000000h and
 * 40000100h (KVM moves there when it plays Hyper-V), "" when there is none.
 *
 * "Microsoft Hv" alone never counts: Windows itself runs on Hyper-V on an ordinary PC with memory integrity, WSL 2 or
 * Hyper-V on. A Hyper-V guest names itself in SMBIOS ("Microsoft Corporation", "Virtual Machine"; a Surface has the
 * same maker and another product). The other names are only ever seen by a guest. */
static const char *hw_virtual_machine(const hw_smbios *b, const char *cpu, const char *cpu2)
{
    static const struct { const char *cpu, *name; } by_cpu[] = {
        { "VMwareVMware", "VMware" }, { "VBoxVBoxVBox", "VirtualBox" }, { "KVMKVMKVM", "QEMU" }, { "TCGTCGTCGTCG", "QEMU" },
        { "prl hyperv", "Parallels" }, { " lrpepyh vr", "Parallels" }, { "XenVMMXenVMM", "Xen" }, { "bhyve bhyve", "bhyve" },
    };
    size_t i;
    if (hw_starts(b->maker, "VMware") || hw_starts(b->product, "VMware")) return "VMware";
    if (!strcmp(b->product, "VirtualBox") || hw_starts(b->maker, "innotek") || !strcmp(b->board_product, "VirtualBox"))
        return "VirtualBox";
    if (hw_starts(b->maker, "Parallels") || hw_starts(b->product, "Parallels")) return "Parallels";
    if (!strcmp(b->maker, "Microsoft Corporation") && !strcmp(b->product, "Virtual Machine")) return "Hyper-V";
    if (hw_starts(b->maker, "QEMU") || hw_starts(b->product, "QEMU") || hw_starts(b->product, "Standard PC (") ||
        !strcmp(b->product, "KVM")) return "QEMU";
    if (!strcmp(b->maker, "Xen") || !strcmp(b->product, "HVM domU")) return "Xen";
    if (hw_starts(b->product, "BHYVE")) return "bhyve";
    for (i = 0; i < sizeof by_cpu / sizeof by_cpu[0]; i++)
        if (hw_starts(cpu, by_cpu[i].cpu) || hw_starts(cpu2, by_cpu[i].cpu)) return by_cpu[i].name;
    return NULL;
}
#endif
