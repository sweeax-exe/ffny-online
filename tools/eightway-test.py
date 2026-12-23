"""FFNY 8-Way: one offline fight with N fighters (4..8), started without the menus.
    python tools/eightway-test.py N [ko step, 0 = fight it out] [venue feID] [seconds] [options]
      --chars a,b,...    the fighter ids of slots 0.. (slots 4.. without one are copies of the first four)
      --humans 0,4,...   the slots a scripted player drives (test_bot.c), default none: slot 0 stands still
      --bot SPEC         RECOMP_TEST_BOT for them (default: balanced)
      --team             4 against 4 (slots 0, 1, 4, 5 against 2, 3, 6, 7), else everyone for himself
      --sides a,b,c,d    team fights: the sides (0/1) of slots 4..7
      --skins a,b,c,d    skins of slots 4..7
      --winner SLOT      who stands (teams: whose side) at the ko step (0)
      --matches N        more than 1: Rematches (slot 0 has to win)
      --shots SECONDS    a picture every so many seconds (12)
      --env NAME=VALUE   more environment, repeatable"""
import argparse, json, os, re, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "defjam-mcp"))
from djlib import scenarios
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("n", type=int); ap.add_argument("ko", type=int, nargs="?", default=3600)
ap.add_argument("venue", type=int, nargs="?", default=1); ap.add_argument("secs", type=int, nargs="?", default=300)
ap.add_argument("--chars", default=""); ap.add_argument("--humans", default=""); ap.add_argument("--bot", default="balanced")
ap.add_argument("--team", action="store_true"); ap.add_argument("--sides"); ap.add_argument("--skins")
ap.add_argument("--winner", type=int, default=0)
ap.add_argument("--matches", type=int, default=1)
ap.add_argument("--shots", type=float, default=12); ap.add_argument("--env", action="append", default=[])
a = ap.parse_args()
n, ko, venue, secs = a.n, a.ko, a.venue, a.secs
f = [55, 22, 58, 56]
chars = [int(x) for x in a.chars.split(",") if x != ""]
f[:min(4, len(chars))] = chars[:4]
humans = [int(x) for x in a.humans.split(",") if x != ""]
mtype = 1 if a.team else 3
spec = "type=%d,venue=%d," % (mtype, venue) + ",".join("f%d=%d,p%d=%d" % (i, x, i, 0 if i == 0 else i if i in humans else -1)
                                                       for i, x in enumerate(f))
env = {"RECOMP_AUTOMATCH": spec, "RECOMP_8WAY_FIGHTERS": str(n), "RECOMP_8WAY_GUARD": "1"}
if chars[4:]:
    env["RECOMP_8WAY_CHARS"] = ",".join(map(str, chars[4:]))
if any(h >= 4 for h in humans):
    env["RECOMP_8WAY_HUMANS"] = ",".join("1" if s in humans else "0" for s in range(4, 8))
if humans:
    env.update({"RECOMP_TEST_BOT": a.bot, "RECOMP_TEST_BOT_SLOTS": ",".join(map(str, humans))})
if a.sides: env["RECOMP_8WAY_SIDES"] = a.sides
if a.skins: env["RECOMP_8WAY_SKINS"] = a.skins
if a.winner and ko: env["RECOMP_TEST_KO_STEP"] = "%d,%d" % (ko, a.winner)
env.update(x.split("=", 1) for x in a.env)
r = scenarios.offline(type=mtype, venue=venue, fast_ko=ko, timeout=secs, shots_every=a.shots, shots_from=4, lock_timeout=1500,
                      extra_env=env, matches=a.matches)
log = r.get("log") or ""
t = open(log, encoding="utf-8", errors="ignore").read() if os.path.exists(log) else ""
r["shots"] = r.get("shots", [])
print(json.dumps(r, indent=1)[:3500])
print("--- 8way lines")
for l in [l for l in t.splitlines() if l.startswith(("[8WAY]", "[NEWFIGHTER]", "[SKINS]", "[TEST-BOT] summary", "[TEST-KO]"))][:50]: print(l[:240])
st = {}
for m in re.finditer(r"slot (\d): rec\+0x28 (-?\d+) state (\S+) pos (\S+) (\S+) (\S+) yaw \S+ health (\S+)/(\S+) cpu (\d) target (\S+).*?ko (\d)", t):
    st.setdefault(int(m.group(1)), []).append((m.group(3), float(m.group(4)), float(m.group(6)), m.group(7), m.group(8), m.group(10), m.group(11), m.group(9)))
for s, v in sorted(st.items()):
    dist = sum(((a[1]-b[1])**2 + (a[2]-b[2])**2)**.5 for a, b in zip(v, v[1:]))
    print("slot %d: samples %d cpu %s moved %.0f states %d health %s -> %s/%s targets %d ko-last %s" % (
        s, len(v), v[-1][7], dist, len({x[0] for x in v}), v[0][3], v[-1][3], v[-1][4], len({x[5] for x in v}), v[-1][6]))
heap = [(int(m.group(1)), int(m.group(2))) for m in re.finditer(r"heap: (\d+) KB free in \d+ blocks, the largest (\d+) KB", t)]
if heap: print("heap free KB: first %d, lowest %d (largest block at the lowest %d), last %d" % ((heap[0][0],) + min(heap) + (heap[-1][0],)))
print("guard lines", len(re.findall(r"^\[8WAY-GUARD\]", t, re.M)), "text manager remade", len(re.findall(r"TRACE\] text manager made", t)))
for l in [l for l in t.splitlines() if "CRASH" in l or "WATCHDOG" in l or "STUCK" in l][:6]: print(l[:300])
