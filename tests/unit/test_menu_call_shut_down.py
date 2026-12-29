# SPDX-License-Identifier: GPL-3.0-or-later
"""A call into the front end's Flash screen is dropped while its player is shut down (sub_00144F20)."""
import re
from pathlib import Path

SRC = (Path(__file__).resolve().parents[2] / "src" / "recomp_manual.c").read_text(encoding="utf-8")


def body():
    m = re.search(r"^void sub_00144F20\(void\)\n\{(.*?)^\}", SRC, re.M | re.S)
    assert m, "the wrapper around sub_00144F20 is gone"
    return m[1]


def test_wrapped_not_replaced():
    assert "extern void sub_00144F20_gen(void);" in SRC
    assert body().rstrip().endswith("sub_00144F20_gen();")


def test_dropped_while_a_pointer_is_zero():
    b = body()
    assert "if (!MEM32(0x3B1DC0) || !MEM32(0x3B1FD0) || !MEM32(0x3452A8)) {" in b
    dropped = b[: b.index("sub_00144F20_gen();")]
    # cdecl: the return address only, the caller takes its arguments back; no result
    assert "g_esp += 4;" in dropped and "g_eax = 0;" in dropped and "return;" in dropped
