/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* A raw P-256 signature (r then s, 32 bytes each) as Apple's Security framework takes it: DER, SEQUENCE { INTEGER r,
 * INTEGER s }, each number in its shortest form (update_sig.c; tests/unit/test_update_sig_native.py). */
#ifndef FFNY_ECDSA_DER_H
#define FFNY_ECDSA_DER_H

#include <string.h>

#define ECDSA_DER_MAX 72

/* 0 < number < n, the order of the P-256 group: anything else is no signature. */
static int ecdsa_p256_in_range(const unsigned char number[32])
{
    static const unsigned char order[32] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84, 0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51 };
    static const unsigned char zero[32];
    return memcmp(number, zero, 32) != 0 && memcmp(number, order, 32) < 0;
}

static int ecdsa_der_number(const unsigned char number[32], unsigned char *out)
{
    int skip = 0, pad;
    while (skip < 31 && !number[skip]) skip++;
    pad = (number[skip] & 0x80) != 0;       /* a set top bit would make it negative */
    out[0] = 0x02;
    out[1] = (unsigned char)(32 - skip + pad);
    if (pad) out[2] = 0;
    memcpy(out + 2 + pad, number + skip, (size_t)(32 - skip));
    return 2 + pad + 32 - skip;
}

/* The length written: at most ECDSA_DER_MAX. */
static int ecdsa_der(const unsigned char raw[64], unsigned char out[ECDSA_DER_MAX])
{
    int n = ecdsa_der_number(raw, out + 2);
    n += ecdsa_der_number(raw + 32, out + 2 + n);
    out[0] = 0x30;
    out[1] = (unsigned char)n;
    return 2 + n;
}

#endif
