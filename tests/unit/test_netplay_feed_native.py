"""Late watching's entry decoder (src/hooks/netplay_feed.h), compiled natively, against an encoder written from the
format in that file (the relay's own is feed.go, appendFeedEntries), and damaged data, which it must refuse without
reading past its end. Needs MSVC (`cl` on PATH, e.g. after scripts/env.ps1); skips without it."""
import random
import shutil
import struct
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
# the same bytes are in the relay's TestFeedCodec: rest twice, then a change in groups 0 and 3, held for three
VECTOR = bytes.fromhex("82" "09" "05" "1122" "80" "7f" "82")

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include "netplay_feed.h"
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
    int h[2];
    static uint8_t out[NETFEED_STEPS][NETFEED_ENTRY];
    while (fread(h, 4, 2, f) == 2) {        /* steps, bytes */
        uint8_t *b = (uint8_t *)malloc(h[1] ? h[1] : 1);    /* its own block: a read past the end is one past the heap block */
        const uint8_t *r;
        int left = -1;
        if (h[1] && fread(b, 1, h[1], f) != (size_t)h[1]) return 1;
        memset(out, 0xEE, sizeof(out));
        r = netfeed_entries(b, b + h[1], h[0], out);
        if (r) left = (int)(b + h[1] - r);
        fwrite(&left, 4, 1, o);
        fwrite(out, NETFEED_ENTRY, h[0], o);
        free(b);
    }
    fclose(o);
    return 0;
}
'''


def encode(entries):
    out, prev, run = bytearray(), bytes(32), 0
    for e in entries:
        if e == prev and run < 127:
            run += 1
            continue
        if run:
            out.append(0x80 | run)
        run = 0
        if e == prev:
            run = 1
            continue
        groups, body = 0, bytearray()
        for g in range(4):
            mask = sum(1 << j for j in range(8) if e[8 * g + j] != prev[8 * g + j])
            if mask:
                groups |= 1 << g
                body.append(mask)
                body += bytes(e[8 * g + j] for j in range(8) if mask >> j & 1)
        out.append(groups)
        out += body
        prev = e
    if run:
        out.append(0x80 | run)
    return bytes(out)


def test_entries(tmp_path):
    if not shutil.which("cl"):
        pytest.skip("cl is not on PATH")
    rnd = random.Random(5)
    cases, want = [], []
    for _ in range(400):
        entries, e = [], bytes(32)
        for _ in range(rnd.randrange(1, 256)):
            b = bytearray(e)
            for _ in range(rnd.randrange(4) * rnd.randrange(12)):
                b[rnd.randrange(32)] = rnd.randrange(256)
            e = bytes(b)
            entries.append(e)
        enc, tail = encode(entries), bytes(rnd.randrange(4))
        cases.append((len(entries), enc + tail))
        want.append((len(tail), b"".join(entries)))
        cases.append((len(entries), enc[:rnd.randrange(len(enc))]))       # cut short: refused
        want.append((-1, None))
        bad = bytearray(enc)
        bad[rnd.randrange(len(bad))] ^= rnd.randrange(1, 256)
        cases.append((len(entries), bytes(bad)))                           # damaged: anything but a crash
        want.append(None)
    e = bytearray(32)
    e[0], e[2], e[31] = 0x11, 0x22, 0x7F
    cases.append((5, VECTOR))
    want.append((0, bytes(64) + bytes(e) * 3))
    for b in (b"", b"\x80", b"\x00", b"\x10", b"\x86", b"\x01", b"\x01\x01"):
        cases.append((5, b))
        want.append((-1, None))
    (tmp_path / "in.bin").write_bytes(b"".join(struct.pack("<ii", n, len(b)) + b for n, b in cases))
    (tmp_path / "t.c").write_text(DRIVER)
    subprocess.run(["cl", "/nologo", "/W3", "/WX", "/D_CRT_SECURE_NO_WARNINGS", "/fsanitize=address", "/Zi", "/MD",
                    "/I" + str(ROOT / "src" / "hooks"), "t.c", "/Fe:t.exe"], cwd=tmp_path, check=True, capture_output=True)
    subprocess.run([str(tmp_path / "t.exe"), "in.bin", "out.bin"], cwd=tmp_path, check=True)
    out, at = (tmp_path / "out.bin").read_bytes(), 0
    for (n, _), w in zip(cases, want):
        left, = struct.unpack_from("<i", out, at)
        got = out[at + 4:at + 4 + 32 * n]
        at += 4 + 32 * n
        if w is not None:
            assert left == w[0]
            assert w[1] is None or got == w[1]
    assert at == len(out)
