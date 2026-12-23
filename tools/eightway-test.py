"""FFNY 8-Way: one offline 4-way fight with N fighters (4..8), all CPUs but slot 0.
    python tools/eightway-test.py N [ko step, 0 = fight it out] [venue feID] [seconds]"""
import json, os, re, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "defjam-mcp"))
from djlib import scenarios
n = int(sys.argv[1]); ko = int(sys.argv[2]) if len(sys.argv) > 2 else 3600
venue = int(sys.argv[3]) if len(sys.argv) > 3 else 1
secs = int(sys.argv[4]) if len(sys.argv) > 4 else 300
f = [55, 22, 58, 56]
spec = "type=3,venue=%d," % venue + ",".join("f%d=%d,p%d=%d" % (i, x, i, 0 if i == 0 else -1) for i, x in enumerate(f))
r = scenarios.offline(type=3, venue=venue, fast_ko=ko, timeout=secs, shots_every=12, shots_from=4, lock_timeout=600,
                      extra_env={"RECOMP_AUTOMATCH": spec, "RECOMP_8WAY_FIGHTERS": str(n), "RECOMP_8WAY_GUARD": "1"})
log = r.get("log") or ""
t = open(log, encoding="utf-8", errors="ignore").read() if os.path.exists(log) else ""
r["shots"] = r.get("shots", [])
print(json.dumps(r, indent=1)[:3500])
print("--- 8way lines")
for l in [l for l in t.splitlines() if l.startswith("[8WAY]")][:20]: print(l[:200])
st = {}
for m in re.finditer(r"slot (\d): rec\+0x28 (-?\d+) state (\S+) pos (\S+) (\S+) (\S+) yaw \S+ health (\S+)/(\S+) cpu (\d) target (\S+).*?ko (\d)", t):
    st.setdefault(int(m.group(1)), []).append((m.group(3), float(m.group(4)), float(m.group(6)), m.group(7), m.group(8), m.group(10), m.group(11)))
for s, v in sorted(st.items()):
    dist = sum(((a[1]-b[1])**2 + (a[2]-b[2])**2)**.5 for a, b in zip(v, v[1:]))
    print("slot %d: samples %d moved %.0f states %d health %s -> %s/%s targets %d ko-last %s" % (
        s, len(v), dist, len({x[0] for x in v}), v[0][3], v[-1][3], v[-1][4], len({x[5] for x in v}), v[-1][6]))
print("guard lines", len(re.findall(r"^\[8WAY-GUARD\]", t, re.M)), "text manager remade", len(re.findall(r"TRACE\] text manager made", t)))
for l in [l for l in t.splitlines() if "CRASH" in l or "WATCHDOG" in l][:6]: print(l[:200])
