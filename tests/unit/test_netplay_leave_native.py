"""Leaving a fight for the room: the hold's rules (src/hooks/netplay_leave_rules.h), compiled natively. A short press
never does anything, two seconds do once, both buttons come up before the next, and a standstill starts it over. Needs
MSVC (`cl` on PATH, e.g. after scripts/env.ps1); skips without it."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = r'''
#include <stdio.h>
#include "netplay_leave_rules.h"
static LeaveHold h;
static uint64_t t = 1000;
static unsigned held;
static int run(int down, int allowed, unsigned ms)      /* 60 a second */
{
    int fired = 0;
    uint64_t end = t + ms;
    while (t < end) { fired += leave_hold_step(&h, down, allowed, t, &held); t += 16; }
    return fired;
}
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void)
{
    int i, item = 0, down = 0;
    uint64_t began = 0;
    CHECK(run(0, 1, 500) == 0);
    for (i = 0; i < 50; i++) { CHECK(run(1, 1, 1900) == 0); CHECK(held > 1800); CHECK(run(0, 1, 16) == 0 && held == 0); }
    CHECK(run(1, 1, 1000) == 0 && held > 900 && held < 1000);
    CHECK(run(1, 1, 1100) == 1 && held == 0);
    CHECK(run(1, 1, 9000) == 0 && held == 0);           /* still down: once only */
    CHECK(run(0, 1, 16) == 0);
    CHECK(run(1, 1, 2100) == 1);                        /* again: the call-off */
    CHECK(run(0, 1, 16) == 0);
    CHECK(run(1, 0, 3000) == 0);                        /* not allowed (decided) */
    CHECK(run(1, 1, 3000) == 0);                        /* ... and held on into a fight: let go first */
    CHECK(run(0, 1, 16) == 0);
    CHECK(run(1, 1, 1500) == 0);
    t += 5000;                                          /* a standstill does not count as holding */
    CHECK(run(1, 1, 1500) == 0);
    CHECK(run(1, 1, 700) == 1);
    /* the tests' simulated holds */
    for (i = 0; i < 1000; i++) down += leave_test_down("1:100:1500,2:50", 1, (unsigned)i, i * 16u + 1u, &item, &began);
    CHECK(down >= 93 && down <= 95 && item == 1);
    CHECK(leave_test_down("1:100:1500,2:50", 2, 49, 50000, &item, &began) == 0);
    CHECK(leave_test_down("1:100:1500,2:50", 2, 50, 50016, &item, &began) == 1);
    CHECK(leave_test_down("1:100:1500,2:50", 2, 60, 52300, &item, &began) == 1);
    CHECK(leave_test_down("1:100:1500,2:50", 2, 70, 52400, &item, &began) == 0);
    CHECK(leave_test_down("1:100:1500,2:50", 2, 80, 60000, &item, &began) == 0);
    printf("ok\n");
    return 0;
}
'''


def test_hold(tmp_path):
    if not shutil.which("cl"):
        pytest.skip("needs MSVC (cl on PATH)")
    src = tmp_path / "leave.c"
    src.write_text(DRIVER)
    subprocess.run(["cl", "/nologo", "/W4", "/WX", f"/I{ROOT / 'src' / 'hooks'}", str(src), f"/Fe{tmp_path / 'leave.exe'}",
                    f"/Fo{tmp_path / 'leave.obj'}"], check=True, cwd=tmp_path, capture_output=True, text=True)
    r = subprocess.run([str(tmp_path / "leave.exe")], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout
