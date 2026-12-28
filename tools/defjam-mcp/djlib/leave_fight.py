# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""dj scenario leavefight: leaving an online fight for the room (netplay_leave_fight.h; relay leavefight.go), two copies
and a watcher on a local relay and account service, the holds simulated at fixed steps (RECOMP_TEST_LEAVE).

set      a tournament set, best of 3: (1) a short press does nothing, then both hold: the game does not count, the same
         stage again; (2) copy 0 asks, calls it off, asks again and loses game 1; (3) copy 1 asks and the knockout comes
         first: it counts, 1-1; (4) copy 1 leaves alone: the set is copy 0's, 2-1
quick    a quick match room: (1) both hold, the same stage again; (2) copy 1 leaves alone; (3) a knockout as ever
private  the same in a private room
ranked   copy 1 holds: the set is copy 0's at once
old      as quick's (2), copy 0 a game without it: refused, the fight goes on to its knockout
gone     both players close their games while the first fight still loads: the watcher goes back to the room by itself
         (seconds_to_the_room, from the closing), not after the 90 s it waits for a fight's first steps"""
import datetime
import os
import re
import time

from . import copies, logparse, machine
from . import scenarios as sc

LEFT = "[NETPLAY] leave: the fight is over at step"
BACK = "[NETPLAY] Match over; back in the room."
START = "[NETPLAY] START: seed"
TEST_HOLD = "[NETPLAY] tests: SELECT + START held from step"
ASKED = "[NETPLAY] leave: a player asks to stop this fight"
WLEFT = "[NETPLAY] watching: left the fight for the room"
KO = 1500
PLANS = {
    "set": ("1:200:1500,1:500,2:300,2:480,2:800", "1:660,3:1330,4:300", 4),
    "quick": ("1:300", "1:460,2:300", 3),
    "private": ("1:300", "1:460,2:300", 3),
    "ranked": ("", "1:200:1500,1:500", 1),
    "old": ("", "1:300", 1),
    "gone": ("", "", 1),
}
WANT = {        # per fight: how it ends on copy 0 and copy 1
    "set": [("void", "void"), ("me", "other"), ("ko", "ko"), ("other", "me")],
    "quick": [("void", "void"), ("other", "me"), ("ko", "ko")],
    "private": [("void", "void"), ("other", "me"), ("ko", "ko")],
    "ranked": [("other", "me")],
    "old": [("ko", "ko")],
    "gone": [],
}


def _set_match(base, tokens, players, steps):
    """The host's tournament with one best-of-3 match of the two players (as scenarios.tset); its id."""
    start = (datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(hours=2)).strftime("%Y-%m-%dT%H:%M")
    st, loc, text, _ = sc._web_form(base, tokens["Host"], "/tournaments/new?preset=tyf", "/tournaments/new",
                                    {"name": "Local Test Cup", "start": start, "region": "eu"})
    tid = loc.split("?")[0].rsplit("/", 1)[-1] if st == 303 else ""
    if not tid.isdigit():
        raise RuntimeError("the tournament was not made: %d %s" % (st, loc or text[:200]))
    page = "/tournaments/" + tid
    for n in players:
        sc._web_form(base, tokens[n], page, "/signup")
    rd = sc._FormReader()
    rd.feed(sc._web(base, "GET", page, tokens["Host"])[2])
    for act in sorted({f["action"] for f in rd.forms if "/entrants/" in f["action"]}):
        sc._web_form(base, tokens["Host"], page, act, {"status": "accepted"})
    rd = sc._FormReader()
    rd.feed(sc._web(base, "GET", page, tokens["Host"])[2])
    mf = next(f for f in rd.forms if f["action"].endswith("/matches"))
    ids = {o[1]: o[0] for o in mf["options"]["p1"]}
    p = [next(v for k, v in ids.items() if n in k) for n in players]
    st, loc, text, _ = sc._web_form(base, tokens["Host"], page, "/matches",
                                    {"p1": p[0], "p2": p[1], "round": "Winners round 1", "kind": "set"})
    steps["match"] = "%d %s" % (st, loc or text[:160])
    if "error=" in loc or st != 303:
        raise RuntimeError("the match was not made: " + steps["match"])


def _ends(text):
    """How each fight of this log ended: void, me, other (netplay_leave_fight.h) or ko (its result)."""
    out = []
    for l in text.splitlines():
        if LEFT in l:
            out.append("void" if "both players" in l else "me" if "this PC" in l else "other")
        elif "[NETPLAY] match result:" in l:
            out.append("ko")
    return out


def run(case="set", rollback="off", watch=True, timeout=None, relay_port=27900, lock_timeout=None, log=None,
        keep_roots=False, extra_env=None, out_dir=None):
    t0 = time.time()
    timeout = timeout or 420
    s = copies.Session("leavefight", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "leavefight", "case": case, "rollback": rollback, "ok": False}
    shots = []
    names = ["Copy 0", "Copy 1"] if case != "set" else sc.TSET_PLAYERS[:2]
    plan, fights = PLANS[case][:2], PLANS[case][2]
    watch = watch and case not in ("ranked", "old")
    try:
        h = sc.harness()
        acc_port = relay_port + 100
        base = "http://127.0.0.1:%d" % acc_port
        tokens = s.accounts(acc_port, ["Host"] + names, extra=["-tournaments", "-social"])
        extra = ["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)]
        s.relay(relay_port, rollback=rollback != "off", extra=extra + sc._rb_relay_extra(rollback))
        setup = {}
        if case == "set":
            _set_match(base, tokens, names, setup)
        marks = sc.WATCH + [LEFT, BACK, TEST_HOLD, ASKED, WLEFT, "over, winner slot", "[NETPLAY] match result:", START]

        def code():
            for r in range(len(s.relays)):
                p = os.path.join(s.dir, "relay%d.err" % r)
                m = re.search(r"\broom ([A-Z0-9]{6})\b", logparse.read_text(p)) if os.path.isfile(p) else None
                if m:
                    return m.group(1)
            return None

        for i in range(2):
            env = dict(sc.VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": {"set": "tset", "ranked": "ranked"}.get(case, "quick"),
                "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_QUICK": "0,2", "RECOMP_NETPLAY_FIGHTER": str([55, 22][i]), "RECOMP_NETPLAY_NAME": names[i],
                "RECOMP_ROLLBACK": sc._rb_env(rollback), "RECOMP_SCRIPT_ANCHOR": sc.TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], sc.online_tail(3, 2, i == 1)),
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port, "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                "RECOMP_TEST_OPEN_ONLINE": "1", "RECOMP_TEST_TSET_PICK": "7,8", "RECOMP_TEST_KO_STEP": "%d,0" % KO,
                "RECOMP_TEST_LEAVE": plan[i],
            })
            if case == "ranked":
                env.update({"RECOMP_RANKED": "1", "RECOMP_TEST_RANKED_MODES": "classic"})
            if case == "private":
                env["RECOMP_TEST_CREATE_ROOM" if i == 0 else "RECOMP_TEST_JOIN_CODE"] = \
                    "private" if i == 0 else sc._created_room(s, 0, 180)
            if case == "old" and i == 0:
                env["RECOMP_TEST_NO_LEAVE"] = "1"
            if watch:
                env["RECOMP_TEST_READY_SPECTATORS"] = "1"
            env.update(extra_env or {})
            s.launch(i, env=env, core=2 + 2 * i, watch=marks)
            time.sleep(3)
        deadline = time.time() + timeout
        stop, due, foreign, closed = None, [], 0, 0
        own = {c.proc.pid for c in s.copies.values()}
        while time.time() < deadline:
            s.poll()
            if watch and len(s.copies) == 2 and code():
                env = dict(sc.VIRTUAL_PAD_ENV)
                env.update({
                    "RECOMP_INPUT_VIRTUAL_PADS": "1", "RECOMP_NETPLAY": "spectate", "RECOMP_NETPLAY_SPECTATE": code(),
                    "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_NAME": "Watcher",
                    "RECOMP_ROLLBACK": "off", "RECOMP_SCRIPT_ANCHOR": sc.TITLE_ANCHOR,
                    "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"]),
                    "RECOMP_TEST_KO_STEP": "%d,0" % KO})
                s.launch(2, env=env, core=6, watch=marks)
                own.add(s.copies[2].proc.pid)
            cs = list(s.copies.values())
            if [p for p, _ in machine.games(exclude=own)]:
                stop = "another game started on this PC (the owner's goes first)"
                break
            if case == "gone":
                if not closed and len(cs) == 3 and all(c.watch.count(START) for c in cs):
                    closed = time.time()
                    for i in (0, 1):
                        s.post(i, 0x0010)       # WM_CLOSE
                    time.sleep(2)
                    for c in cs[:2]:
                        if c.alive():
                            c.proc.terminate()
                    result["closed_with_step"] = [bool(re.search(r"pre-fight state [45] after", logparse.read_text(c.log))) for c in cs[:2]]
                if closed and cs[2].watch.count(WLEFT):
                    result["watcher_seconds"] = round(time.time() - closed, 1)
                    time.sleep(8)
                    stop = "done"
                    break
                if closed:
                    if not cs[2].alive():
                        stop = "the watcher crashed or exited"
                        break
                    time.sleep(0.2)
                    continue
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                time.sleep(3)
                stop = "desync or gave up"
                break
            # pictures: the hold's bar, and what each copy shows once somebody asked
            for c in cs[:2]:
                for mark, wait in ((TEST_HOLD, 1.2), (ASKED, 1.0), (LEFT, 4.0)):
                    n = c.watch.count(mark)
                    if n and (c.index, mark, n) not in due:
                        due.append((c.index, mark, n))
                        for k in ([c.index] if mark == TEST_HOLD else [c.index]):
                            shots.append([time.time() + wait, k, {TEST_HOLD: "hold", ASKED: "asked", LEFT: "left"}[mark], n])
            for q in [q for q in shots if q[0] and time.time() >= q[0]]:
                q[0] = 0
                p = os.path.join(s.dir, "copy%d-%s-%d.png" % (q[1], q[2], q[3]))
                q.append(os.path.basename(p) if s.screenshot(q[1], p, 0.5)[0] else "failed")
            done = all(c.watch.count(LEFT) + c.watch.count("[NETPLAY] match result:") >= fights for c in cs[:2])
            if done and all(c.watch.count(BACK) >= fights for c in cs[:2]):
                stop = "done"
                break
            time.sleep(0.2)
        else:
            stop = "timeout after %d s" % timeout
        time.sleep(4)
        s.poll()
        for i in list(s.copies):
            s.screenshot(i, os.path.join(s.dir, "copy%d-end.png" % i), 0.5)
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}
        relay_text = logparse.read_text(os.path.join(s.dir, "relay1.err"))
        ends = {i: _ends(texts[i]) for i in (0, 1)}
        want = {i: [w[i] for w in WANT[case]] for i in (0, 1)}
        starts = {i: re.findall(r"START: seed (\w+), .* venue (\d+)", texts[i]) for i in (0, 1)}
        first = {i: [round(b - a, 1) for a, b in zip(
            [s.copies[i].watch.first.get(LEFT + "#%d" % k, 0) for k in range(1, 9)],
            [min([t for t in [s.copies[i].watch.first.get(BACK + "#%d" % j) for j in range(1, 9)] if t and t >= a] or [0])
             for a in [s.copies[i].watch.first.get(LEFT + "#%d" % k, 0) for k in range(1, 9)]]) if a] for i in (0, 1)}
        checks = {
            "ends": ends == want,
            "starts": all(len(starts[i]) >= fights for i in starts) and starts[0][:fights] == starts[1][:fights],
            "no_desync": not any("desync in" in t for t in texts.values()),
            "nobody_dropped": not any("gave up" in t or "stopped answering" in t for t in texts.values()),
        }
        if case == "gone":
            checks = {"watcher_back": result.get("watcher_seconds", 999) < 60, "no_step": not any(result.get("closed_with_step", [1]))}
        if case in ("set", "quick", "private"):
            checks["same_stage_after_void"] = len(starts[0]) > 1 and starts[0][0][1] == starts[0][1][1]
        if case == "set":
            over = re.findall(r"tournament set \d+ over, winner slot (\d), (\d-\d)", texts[0])
            checks["set_score"] = over[-1:] == [("0", "2-1")]
            result["set"] = over
        if case == "old":
            checks["refused"] = "leave: refused" in texts[1]
        if case == "ranked":
            checks["forfeit"] = "a forfeit" in relay_text
        if watch and 2 in texts and case != "gone":
            t = texts[2]
            result["watcher"] = {"fights": len(re.findall(r"since the START \(watching\)", t)), "left": t.count(WLEFT),
                                 "feed_stopped": t.count("the feed stopped"), "back": t.count(BACK),
                                 "sums": len(re.findall(r"checksums compared", t))}
            checks["watcher"] = result["watcher"]["left"] >= 1 and not result["watcher"]["feed_stopped"]
        result.update({"stop": stop, "checks": checks, "ends_seen": ends, "ends_wanted": want, "starts": starts[0],
                       "seconds_to_the_room": first, "setup": setup,
                       "relay": [l.split(" ", 2)[-1][:160] for l in relay_text.splitlines() if "leave: " in l][:30],
                       "faults": {i: sc._faults(t) for i, t in texts.items() if sc._faults(t)},
                       "rollbacks": {i: (re.findall(r"\[ROLLBACK\] off for the rest .*?(\d+) rollbacks", t) or ["-"]) for i, t in texts.items()},
                       "captures": [q[-1] for q in shots if len(q) > 4], "dir": s.dir,
                       "logs": [sc._relpath(c.log) for c in s.copies.values()]})
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    except Exception as e:      # noqa: BLE001
        result["error"] = "%s: %s" % (type(e).__name__, str(e)[:400])
    finally:
        sc._finish(s, result, t0)
    return result
