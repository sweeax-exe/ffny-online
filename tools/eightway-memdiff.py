#!/usr/bin/env python3
"""Compares two copies' RECOMP_NETPLAY_MEMDUMP folders step by step: where the fight's memory parts, and when.

usage: eightway-memdiff.py FOLDER [A B] [--max N] [--from STEP]
p<A>-s<step>.bin against p<B>-s<step>.bin (default 0 1). Prints each word the first time it differs; an address that
was equal again and differs anew is printed again."""
import re
import sys
from pathlib import Path

GAME, SIZE = 0x3A0000, 0x2A000      # the file: this part of the game's data, then the 8-way block, then each
                                    # fighter's model object and its three pose buffers


def name(off):
    if off < SIZE:
        return "%06X" % (GAME + off)
    b = off - SIZE
    if b >= 0x40000:
        k, r = divmod(b - 0x40000, 0xAD20 + 3 * 0x1200)
        if r < 0xAD20:
            return "model %d +0x%04X" % (k, r)
        return "pose %d buffer %d bone %d +0x%02X" % (k, (r - 0xAD20) // 0x1200, (r - 0xAD20) % 0x1200 // 0x30, (r - 0xAD20) % 0x30)
    if b < 8 * 0x12E8:
        return "fighter %d +0x%03X" % (b // 0x12E8, b % 0x12E8)
    if 0x10000 <= b < 0x10000 + 4 * 0xAD20:
        return "object of fighter %d +0x%04X" % (4 + (b - 0x10000) // 0xAD20, (b - 0x10000) % 0xAD20)
    return "block+%05X" % b


def main():
    args = sys.argv[1:]
    opt = {"--max": 60, "--from": 0}
    for o in opt:
        if o in args:
            i = args.index(o)
            opt[o] = int(args[i + 1])
            del args[i:i + 2]
    folder, p, q = Path(args[0]), args[1] if len(args) > 2 else "0", args[2] if len(args) > 2 else "1"
    before = set()
    for f in sorted(folder.glob("p%s-s*.bin" % p)):
        g = folder / re.sub(r"^p\d+", "p" + q, f.name)
        if not g.is_file() or int(re.search(r"s(\d+)", f.name)[1]) < opt["--from"]:
            continue
        x, y = f.read_bytes(), g.read_bytes()
        words = [] if x == y else [i for i in range(0, min(len(x), len(y)), 4) if x[i:i + 4] != y[i:i + 4]]
        new = [i for i in words if i not in before]
        if new:
            print("%s: %d words differ, %d new" % (f.name, len(words), len(new)))
        for i in new[:opt["--max"]]:
            print("   %-32s %s  %s" % (name(i), x[i:i + 4][::-1].hex(), y[i:i + 4][::-1].hex()))
        before = set(words)


main()
