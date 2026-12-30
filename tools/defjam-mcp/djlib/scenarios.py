# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 sweeax-exe (FFNY Online)
"""High-level scenarios, each ending in one compact JSON result (the main token saver).

    boot      one copy to the main menu: boot time, faults, a picture
    offline   one copy, a match started without the menus (automatch), fought to the summary
    online    a local relay and 2..4 copies in one quick-match room, N room matches in a row
    gallery   one copy, the online screens' sample pages captured one by one

Every scenario runs under the machine lock on disposable data roots (copies.Session) and returns a
dict whose 'ok' is False on any failure; dj.py exits non-zero then. format_result() prints it with
one line per match, so a result stays under ~40 lines.
"""
import glob
import html.parser
import importlib.util
import json
import re
import os
import shutil
import subprocess
import threading
import time
import urllib.request

from . import copies, logparse, machine, nav

_harness = None


def harness():
    """scripts/harness.py, for its pad-script builder and the fight presses (FIGHT_TAIL)."""
    global _harness
    if _harness is None:
        spec = importlib.util.spec_from_file_location("harness_dj", os.path.join(machine.REPO, "scripts", "harness.py"))
        _harness = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(_harness)
    return _harness


MAIN_MENU = "Control.GetScreenInfo(intMain/mainMenu"
HANG_MARK = "interrupts masked for 2 s"     # [OHCI0]: the game thread has stopped polling the pad


def capture_hang(s, c):
    """A copy whose game thread stopped: where its threads are, before anything kills it
    (scripts/sample-threads.py, guest-stack.py, native-stacks.py into hang-copyN.txt)."""
    import subprocess, sys
    out = os.path.join(s.dir, "hang-copy%d.txt" % c.index)
    pid = str(c.proc.pid)
    cmds = [["sample-threads.py", "--preset", "win-x64-release", "--pid", pid, "--samples", "6"],
            ["guest-stack.py", "--preset", "win-x64-release", "--pid", pid],
            ["native-stacks.py", "--pid", pid, "--depth", "40"],
            ["icall-window.py", "--preset", "win-x64-release", "--pid", pid, "--samples", "2"],
            # the USB host controller driver's extension (OHCI deferred routine context; its pending
            # URB list head/tail at +0x41C/+0x420) and the pad's interrupt URB, TDs around it
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x80000784", "0x4A0"],
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x80000784", "0x4A0", "--diff", "3"],
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x80002800", "0x400"],
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x80003E00", "0x200"],
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x003CC800", "0x300"],
            # the TD pool's counters (0x3CD0A0..) and the four pads' rumble blocks (XINPUT_FEEDBACK at
            # 0x3C92E0 + 0x90 * port, their request block at +0x10)
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x003CD080", "0x60"],
            ["peek-guest.py", "--preset", "win-x64-release", "--pid", pid, "0x003C92B0", "0x250"]]
    with open(out, "w", encoding="utf-8") as f:
        for cmd in cmds:
            f.write("==== %s\n" % " ".join(cmd))
            f.flush()
            try:
                subprocess.run([sys.executable, os.path.join(machine.REPO, "scripts", cmd[0])] + cmd[1:],
                               stdout=f, stderr=subprocess.STDOUT, timeout=180)
            except Exception as e:      # a diagnostic must never end the test
                f.write("failed: %r\n" % (e,))
    return out


TITLE_ANCHOR = "feflow.xml#2"
VIRTUAL_PAD_ENV = {"RECOMP_INPUT_HOST": "1", "RECOMP_INPUT_IGNORE_FOCUS": "1", "RECOMP_PAD_HOST": "1",
                   "RECOMP_INPUT_NO_PADS": "1", "RECOMP_PAD_SCRIPT_VIRTUAL": "1"}
# Faster tests that keep the simulation honest: no flip pacing and no vsync wait. The fight itself
# runs on the guest's PTIMER (real time), so its length is set by the knockout step, not by these.
TURBO_ENV = {"RECOMP_FLIP_HZ": "0", "RECOMP_PRESENT_VSYNC": "0"}

MODES = {   # name: (match type for the quick match, summaries per match = fighters in it)
    "1v1": (0, 2), "team": (1, 4), "ffa": (3, 4), "koth": (64, 2),
    # FFA rotation (build 66): a room with a line, up to four fight a Free for All, the winner stays on
    "ffarot": (0x42, 4),
    # 8-way (relay eightway.go): one fight of eight, Free for All or 4 vs 4 (--eight: another size, CPU seats); the
    # computer takes the places no copy has. The game's summary asks for its first four fighters
    "8ffa": (0x45, 4), "8team": (0x46, 4),
}
EIGHT = ("8ffa", "8team")

PAD_SCRIPT_MAX = 4095   # src/hooks: a longer RECOMP_PAD_SCRIPT is ignored ("[PAD] script: ... ignored")


def _koth_script(matches, per, p2):
    """A hill copy's script: presses for up to `matches` + 4 fights (a king fights more than the count),
    as many as fit the game's script limit."""
    best = None
    for n in range(matches, matches + 5):
        script = harness().build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], online_tail(n, per, p2))
        if len(script) > PAD_SCRIPT_MAX:
            break
        best = script
    if best is None:
        raise ValueError("the pad script for %d hill fights is over %d characters" % (matches, PAD_SCRIPT_MAX))
    return best


def _rb_env(rollback):
    """RECOMP_ROLLBACK for a player copy: on, off, or (mandatory) "server": the audio arena without an opt-in.
    first (build 120): not set at all, as for a player; the settings decide (online() gives every copy a new file)."""
    if rollback == "first":
        return None
    return {"on": "on", "mandatory": "server"}.get(rollback, "off")


def _rb_relay_extra(rollback, modes=None):
    """The relay's rollback-everywhere switch for tests (-rollback-modes), with --rollback mandatory."""
    if rollback == "first":     # as the live relays
        return ["-rollback-modes", modes or "1v1,ranked"]
    return ["-rollback-modes", modes or "all"] if rollback == "mandatory" else []


HILL_LIVE_UP = "since the START (watching)"   # netplay.c: a watched fight under way (in hill rooms, build 70)
# build 73, the room menu between hill fights (netplay.c hill_room_tick): the room screen reached from the results,
# and the room left from them
HILL_ROOM_UP = "[NETPLAY] hill: on the room screen (asked for on the results)"
HILL_ROOM_LEFT = "[NETPLAY] hill: leaving the room ("
NOTE_SENT = "[REPORT] note after the match for report "     # ... sent: HTTP <status> (bug_report.c, the note after the match)


def _bug_reports(folder):
    """The local account service's reports (online --reports): folder, files, the note.txt added after the match."""
    out = []
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        d = os.path.join(folder, name)
        if not os.path.isdir(d):
            continue
        item = {"folder": name, "files": sorted(f for f in os.listdir(d) if not f.startswith("."))}
        note = os.path.join(d, "note.txt")
        if os.path.isfile(note):
            item["note_after_match"] = open(note, encoding="utf-8", errors="replace").read().strip()
        out.append(item)
    return out


WATCH = ["[CRASH]", "[WATCHDOG]", "[NETPLAY] desync in", "[NETPLAY] gave up", " starts in ",
         "[FUNCCALL] Game.UpdateMatchRewardsPoints()", "[FUNCCALL] Game.GetMatchSummary(", MAIN_MENU,
         "[FUNCCALL] Game.GetMatchSummary(0)",
         '"event":"match_start"', '"event":"result"', '"event":"match_over"', "[AUTOMATCH] Game.StartGame()",
         "[NETPLAY] START:", "[TEST-KO] match", HANG_MARK]


def compact_json(obj):
    """JSON with one top-level key per line and one line per list item: short and greppable."""
    out = ["{"]
    items = list(obj.items())
    for n, (k, v) in enumerate(items):
        comma = "," if n < len(items) - 1 else ""
        if isinstance(v, list) and v and all(isinstance(x, (dict, list, str)) for x in v):
            out.append('  "%s": [' % k)
            for m, x in enumerate(v):
                out.append("    " + json.dumps(x, separators=(",", ":")) + ("," if m < len(v) - 1 else ""))
            out.append("  ]" + comma)
        else:
            out.append('  "%s": %s%s' % (k, json.dumps(v, separators=(",", ":")), comma))
    out.append("}")
    return "\n".join(out)


def _bot_env(bot):
    """--bot: True/'' -> aggression 60; a number -> that aggression; 'p1=..,p2=..' -> per slot (the
    behaviours land with the bot's playbook; until then each name maps to an aggression)."""
    if bot in (None, False, 0, "0", "off"):
        return {}
    if bot is True or bot == "" or bot == "on":
        return {"RECOMP_TEST_BOT": "1,60"}
    s = str(bot)
    if s.isdigit():
        return {"RECOMP_TEST_BOT": "1,%d" % max(0, min(100, int(s)))}
    return {"RECOMP_TEST_BOT": "1,60", "RECOMP_TEST_BOT_PLAN": s}   # src/hooks/test_bot.c behaviours


def _png(session, i, name, shots):
    path = os.path.join(session.dir, name + ".png")
    got, err = session.screenshot(i, path)
    if got:
        shots.append(os.path.relpath(path, machine.REPO))
    return got


def _relpath(p):
    try:
        return os.path.relpath(p, machine.REPO)
    except ValueError:
        return p


def _finish(session, result, t0):
    closed = session.close()
    result["elapsed_s"] = round(time.time() - t0, 1)
    result["lock_wait_s"] = session.lock.waited_s
    if session.dir:
        result["dir"] = _relpath(session.dir)
    return result


def _faults(text):
    return [c[0] for _, c in ((i, logparse.condense_crash(b)) for i, b in logparse.crash_blocks(text.splitlines()))]


# ---- boot -----------------------------------------------------------------------------------------

EXIT_OPEN, EXIT_NO, EXIT_YES = "[UI] exit prompt opened", "[UI] exit prompt: no", "[UI] exit prompt: yes"
EXIT_CHIP, WINDOW_CLOSED, PRESTART = "[UI] exit chip at ", "[TRANS] window closed by the user", "intMain/preStart"
EXIT_WATCH = [EXIT_OPEN, EXIT_NO, EXIT_YES, EXIT_CHIP, WINDOW_CLOSED, PRESTART]


def _wait_count(s, c, text, n, secs):
    deadline = time.time() + secs
    while time.time() < deadline:
        s.poll()
        if c.watch.count(text) >= n:
            return True
        if not c.alive():
            return False
        time.sleep(0.25)
    return False


def exit_check(s, c, shots):
    """The main menu's EXIT (online_screen.cpp): VIEW opens the prompt and B says NO, ESC opens and
    closes it, a click on the chip opens it and B closes it; the menu stays where it was through all of
    it (no title screen, the same cursor). Then VIEW, YES: the process ends with code 0 through the
    window's own close, with no crash and no dump."""
    WM_KEYDOWN, WM_KEYUP, WM_LBUTTONDOWN, WM_LBUTTONUP, VK_ESCAPE = 0x100, 0x101, 0x201, 0x202, 0x1B
    steps = []

    def step(name, ok):
        steps.append(name + (" ok" if ok else " FAILED"))
        return ok

    def key(vk):
        s.post(0, WM_KEYDOWN, vk, 1)
        time.sleep(0.12)
        s.post(0, WM_KEYUP, vk, 1 | (1 << 30) | (1 << 31))

    r = nav.to_menu(s.control, 0, timeout=60)
    if not r.get("ok"):
        return {"ok": False, "error": r.get("error"), "steps": steps}
    time.sleep(3.0)                 # the menu takes presses once its music runs; the chip is drawn
    before = s.control(0, "state")
    s.poll()
    focus0, prestart0 = nav.focus_of(before), c.watch.count(PRESTART)
    ok = step("chip drawn", c.watch.count(EXIT_CHIP) > 0)
    # 1. VIEW opens, B closes
    s.control(0, "press 0 back 150")
    ok &= step("view opens", _wait_count(s, c, EXIT_OPEN, 1, 6))
    time.sleep(0.8)
    _png(s, 0, "exit-prompt", shots)
    s.control(0, "press 0 b 150")
    ok &= step("b says no", _wait_count(s, c, EXIT_NO, 1, 6))
    time.sleep(2.0)
    # 2. ESC opens, ESC closes
    key(VK_ESCAPE)
    ok &= step("esc opens", _wait_count(s, c, EXIT_OPEN, 2, 6))
    time.sleep(0.8)
    key(VK_ESCAPE)
    ok &= step("esc says no", _wait_count(s, c, EXIT_NO, 2, 6))
    time.sleep(2.0)
    # 3. a click on the chip opens, B closes
    chip = None
    for line in logparse.read_text(c.log).splitlines():
        if line.startswith(EXIT_CHIP):
            a, b = line[len(EXIT_CHIP):].split("-")
            (x0, y0), (x1, y1) = (map(int, a.split(",")), map(int, b.split(",")))
            chip = ((x0 + x1) // 2, (y0 + y1) // 2)
    if chip:
        lp = (chip[1] << 16) | chip[0]
        s.post(0, WM_LBUTTONDOWN, 1, lp)
        time.sleep(0.12)
        s.post(0, WM_LBUTTONUP, 0, lp)
        ok &= step("click opens", _wait_count(s, c, EXIT_OPEN, 3, 6))
        time.sleep(0.8)
        s.control(0, "press 0 b 150")
        ok &= step("b says no", _wait_count(s, c, EXIT_NO, 3, 6))
    else:
        ok &= step("click opens (no chip line)", False)
    time.sleep(2.5)
    after = s.control(0, "state")
    _png(s, 0, "exit-no", shots)
    same = "mainmenu" in after.get("screen", "").lower() and c.watch.count(PRESTART) == prestart0 and         nav.focus_of(after) == focus0
    ok &= step("menu unchanged", same)
    # 4. VIEW, left to YES, A: the game ends
    s.control(0, "press 0 back 150")
    ok &= step("view opens", _wait_count(s, c, EXIT_OPEN, 4, 6))
    time.sleep(0.8)
    s.control(0, "press 0 dpad_left 150")
    time.sleep(0.6)
    s.control(0, "press 0 a 150")
    ok &= step("yes", _wait_count(s, c, EXIT_YES, 1, 6))
    deadline = time.time() + 20
    while c.alive() and time.time() < deadline:
        time.sleep(0.25)
    s.poll()
    code = None if c.alive() else c.proc.returncode
    # a crash writes process.dmp into its bug bundle (src/hooks/recorder.c, logs/sessions/<start>/)
    dumps = [_relpath(p) for p in glob.glob(os.path.join(machine.REPO, "logs", "sessions", "*", "*.dmp"))
             if os.path.getmtime(p) >= s.t0]
    crashed = c.watch.count("[CRASH]") > 0
    ok &= step("exit code 0", code == 0)
    ok &= step("window close path", c.watch.count(WINDOW_CLOSED) > 0)
    ok &= step("no crash, no dump", not dumps and not crashed)
    return {"ok": bool(ok), "exit_code": code, "dumps": dumps, "steps": steps}


def boot(timeout=240, turbo=False, extra_env=None, lock_timeout=None, log=None, keep_roots=False, goto=None,
         fixture=None):
    """To the main menu; with goto (story, battle, rewards, online, slotN) on to that entry by name, or
    with goto 'exit' through the menu's EXIT prompt (exit_check) until the game quits. fixture: a folder of
    save files copied over the copy's saves (as offline's)."""
    t0 = time.time()
    s = copies.Session("boot", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "boot", "ok": False}
    shots = []
    try:
        h = harness()
        env = {"RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
               "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"])}
        if turbo:
            env.update(TURBO_ENV)
        if goto:
            env.update(VIRTUAL_PAD_ENV)
            env["RECOMP_INPUT_VIRTUAL_PADS"] = "1"
        if goto == "exit":
            # the title presses go into the report, not onto the virtual pad: there they would undo the
            # control channel's presses, and the overlay reads VIEW from the pad itself
            env.pop("RECOMP_PAD_SCRIPT_VIRTUAL", None)
        env.update(extra_env or {})
        c = s.launch(0, env=env, watch=WATCH + (EXIT_WATCH if goto == "exit" else []), fixture=fixture)
        deadline = time.time() + timeout
        while time.time() < deadline and c.alive():
            s.poll()
            if c.watch.count(MAIN_MENU) or c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]"):
                break
            time.sleep(0.5)
        nav_result = None
        if c.watch.count(MAIN_MENU):
            time.sleep(3)
            _png(s, 0, "menu", shots)
            if goto == "exit":
                nav_result = exit_check(s, c, shots)
                result["goto"] = nav_result
            elif goto:
                nav_result = nav.goto(s.control, goto, 0, timeout=90)
                time.sleep(2)
                _png(s, 0, "goto-" + goto, shots)
                result["goto"] = nav_result
        s.poll()
        text = logparse.read_text(c.log)
        result.update({"ok": bool(c.watch.count(MAIN_MENU)) and not _faults(text) and (not goto or bool(nav_result and nav_result.get("ok"))),
                       "menu_s": c.watch.first.get(MAIN_MENU), "exited": None if c.alive() else c.proc.returncode,
                       "faults": _faults(text), "gpu": next((l[7:90] for l in text.splitlines() if l.startswith("D3D8: graphics card")), None),
                       "log": _relpath(c.log), "shots": shots})
    finally:
        _finish(s, result, t0)
    return result


# ---- social (the chat window, Social Update stage 2a) ----------------------------------------------

SOCIAL_NET = [
    # copy 0: asks copy 1 to be friends, writes to it, then a line in global chat; stage 2c: once copy 1
    # is in its crew (made and invited through the window, SOCIAL_UI) makes it a Lieutenant and reports
    # its global line
    "wait:4;friend:Copy 1;dm:Copy 1:hey Copy 1, run it back?;wait:6;global:eu:anyone on Europe for a quick one?;"
    "wait:42;log;wait:56;crewrole:Copy 1:lieutenant;wait:3;report:Copy 1;wait:3;log;wait:24;log",
    # copy 1: accepts once the request has been on screen a moment, answers, then a global line; stage
    # 2c: joins copy 0's crew, lets everyone message it, blocks copy 0 and lifts the block again
    "wait:9;accept;wait:3;dm:Copy 0:yo, best of 3?;wait:3;global:eu:gg all, rematch later;wait:40;log;"
    "crewjoin;wait:8;dms:everyone;wait:3;log;wait:10;block:Copy 0;wait:5;log;unblock:Copy 0;wait:3;log",
]
# The window's pages for the captures, then the real input paths: copy 1 opens a room (its friends see
# it), types on the keyboard (ENTER opens, text, ENTER sends, ESC closes); copy 0 uses the pad (BACK
# opens, Y the on-screen keyboard, A types K, left and A types J, START sends "kj", B closes) and then
# joins copy 1's room from FRIENDS (A on JOIN ROOM).
SOCIAL_UI = [
    "3:chat=friends;19:dm=Copy 1;25:chat=global;30:keyboard=yeah lets run it bac;35:close;40:chat=friends;42:hubcrew;43:pad=a;44:chat=crew;"
    "46:chat=global;47:type=;48:close;50:pad=back;51:pad=y;52:pad=a;53:pad=left;54:pad=a;55:pad=start;57:pad=b;58:chat=friends;"
    "59:pad=a;64:chat=room;66:type=hello room from copy 0;67:send;76:mute=Copy 1;92:close;"
    "94:chat=crew;95:crewcreate=Bronx Kings:BXK;100:crewinvite=Copy 1;110:mycrew;113:chat=crew;117:menu=Copy 1;119:close;"
    "120:chat=global;121:menu=Copy 1;123:close;124:chat=messages;128:close",
    "5:chat=friends;12:quickedit=8:See you next round;16:dm=Copy 0;22:chat=global;27:friend=Tavo;32:close;33:room=create;36:chat=room;40:chat=global;41:close;"
    "44:key=enter;45:text=typed on a keyboard;46:key=enter;47:key=escape;62:chat=room;65:type=hey copy 0, gl;66:send;"
    "70:reportroom=Copy 0;"
    "82:type=copy 0 should not see this;83:send;90:close;104:chat=crew;110:chat=messages;114:close;116:chat=friends;"
    "118:chat=global;124:chat=friends;126:chat=friends;130:close",
]
# The quick-chat wheel (RECOMP_TEST_QUICK_CHAT, the pad's L3 through the overlay's pad input): copy 0 a
# second after it came into copy 1's room (the window shut), line 2 "Run it back?" (hold, point, let go);
# copy 1 on GLOBAL (open from 118), line 4 "Nice!" (a tap, point, A).
SOCIAL_QUICK = ["room:1:2", "chat:119:4:a"]
# --stress: more accounts (no game) whose names and lines are what the live chat has: flag emoji
# (regional-indicator pairs, 4-byte UTF-8), Arabic, combining marks, a ZWJ family, a very long word, format
# characters, near-empty text. They become friends of both copies (copy 0 also keeps two requests open),
# write to both copies (both let everyone message them) and to global chat, before the copies start and
# again while they run (the long-poll's events). Build 52's chat closed the game (2026-11-04).
STRESS_NAMES = ["faroukleboucher69\U0001F1EB\U0001F1F7\U0001F1E9\U0001F1FF", "محمد الفارس",
                "Z̴̡̛͓a̷͚͐l̶̰̓g̸̱̈́o̵̘͠",
                "Averyveryveryveryveryveryverylongnamewithoutanyspaces",
                "\U0001F468‍\U0001F469‍\U0001F467‍\U0001F466 família"]
STRESS_TEXTS = ["\U0001F1EB\U0001F1F7\U0001F1E9\U0001F1FF\U0001F1EB\U0001F1F7 allez \U0001F525\U0001F525\U0001F525",
                "مرحبا بالجميع، من يريد القتال؟",
                "Z̴̡̛͓a̷͚͐l̶̰̓g̸̱̈́o̵̘͠ t̸e̵x̷t̶",
                "A" * 260, "\U0001F600" * 70, "100% %s %n %d {x} \\ \" \t tab", "a​‎‮ reversed ‬ end",
                "é́́́ \U0001F44D\U0001F3FD \U0001F3F3️‍\U0001F308", " ", "x"]


def _stress_social(port, tokens, copy_names, rnd):
    """One round of the --stress accounts' lines (rnd 0: also the friendships and the settings)."""
    import urllib.request

    def call(name, method, path, body=None):
        req = urllib.request.Request("http://127.0.0.1:%d%s" % (port, path), method=method,
                                     data=None if body is None else json.dumps(body).encode("utf-8"),
                                     headers={"Authorization": "Bearer " + tokens[name], "Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, json.loads(r.read() or b"null")
        except Exception as e:      # a rejected line (empty, too fast) is part of the test
            return getattr(e, "code", 0), None

    ids = {}
    if rnd == 0:
        for c in copy_names:
            call(c, "POST", "/api/social/settings", {"dms": "everyone"})
        for k, w in enumerate(STRESS_NAMES):
            for c in copy_names:
                if c == copy_names[-1] and k >= 3:
                    continue        # copy 1 accepts its first request in the script: none of these may be first
                st, out = call(w, "POST", "/api/social/friends/request", {"name": c})
                if out and out.get("account"):
                    ids[c] = out["account"]
                if k < 3:
                    call(c, "POST", "/api/social/friends/accept", {"name": w})
        _stress_social.ids = ids
    ids = getattr(_stress_social, "ids", {})
    sent = 0
    for k, w in enumerate(STRESS_NAMES):
        t = STRESS_TEXTS[(k + rnd * 3) % len(STRESS_TEXTS)]
        st, _ = call(w, "POST", "/api/social/global", {"region": "eu", "text": t + ("" if rnd == 0 else " r%d" % rnd)})
        sent += st // 100 == 2
        for c, cid in ids.items():
            st, _ = call(w, "POST", "/api/social/messages/%d" % cid, {"text": STRESS_TEXTS[(k + rnd) % len(STRESS_TEXTS)] + " %d" % rnd})
            sent += st // 100 == 2
    return sent


# Build 76: the chat window's ONLINE tab and the crew wait times. Copy 0 opens a room, then its ONLINE tab
# (copy 1, a friend, on the hub) and the player menu on copy 1 (INVITE TO MY ROOM); it makes a crew, presses
# LEAVE once (the warning), leaves, then accepts copy 1's crew invite too soon and makes a crew again too
# soon (both refusals with the time). Copy 1 opens its ONLINE tab (copy 0 in a room).
SOCIAL_ONLINE_NET = [
    "wait:3;friend:Copy 1;wait:4;crew:Bronx Kings:BXK;wait:20;crewleave;wait:4;crewjoin;wait:5;crew:Again Crew:AGN;"
    "wait:4;log",
    "wait:5;accept;wait:30;crew:Queens Crew:QNS;wait:3;crewinvite:Copy 0;wait:30;log",
]
SOCIAL_ONLINE_UI = [
    "6:room=create;12:chat=online;18:onlinemenu=Copy 1;21:close;22:crewleave1;27:chat=online;31:chat=crew;75:close",
    "14:chat=online;30:close",
]


def social_online(timeout=200, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
                  out_dir=None):
    """Two copies at the online hub with a local account service (-social) and relay: the ONLINE tab, the
    LEAVE CREW warning and the crew wait refusals (build 76). out_dir: copy 0's and copy 1's chat captures
    as PNG (every one: pick the shots by eye)."""
    t0 = time.time()
    s = copies.Session("social-online", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "socialonline", "ok": False}
    try:
        h = harness()
        acc_port = relay_port + 100
        names = ["Copy 0", "Copy 1"]
        tokens = s.accounts(acc_port, names, extra=["-social"])
        s.relay(relay_port, extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)])
        watch = WATCH + ["[SOCIAL-TEST] state:", "[SOCIAL] ready", "[SOCIAL-UI] close"]
        shots = {}
        for i in range(2):
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"]),
                "RECOMP_TEST_OPEN_ONLINE": "1",
                "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_NAME": names[i],
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": "1000",
                "RECOMP_SOCIAL": "on",
                "RECOMP_TEST_SOCIAL": SOCIAL_ONLINE_NET[i],
                "RECOMP_TEST_SOCIAL_UI": SOCIAL_ONLINE_UI[i],
            })
            env.update(extra_env or {})
            s.launch(i, env=env, core=2 + 2 * i, watch=watch)
            time.sleep(3)
        deadline = time.time() + timeout
        stop = None
        while time.time() < deadline:
            s.poll()
            cs = list(s.copies.values())
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if cs[0].watch.count("[SOCIAL-TEST] state:") >= 1 and cs[1].watch.count("[SOCIAL-TEST] state:") >= 1 \
                    and cs[0].watch.count("[SOCIAL-UI] close") >= 2:
                stop = "done"
                break
            time.sleep(1)
        s.poll()
        time.sleep(2)
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}
        lines = {i: [l for l in t.splitlines() if "[SOCIAL" in l] for i, t in texts.items()}

        def has(i, text):
            return any(text in l for l in lines[i])

        def online_has(i, text):
            return any("[SOCIAL-UI] online tab:" in l and text in l for l in lines[i])
        checks = {
            "ready": has(0, "[SOCIAL] ready") and has(1, "[SOCIAL] ready"),
            "online_list_from_service": has(0, "[SOCIAL] online list:") and has(1, "[SOCIAL] online list:"),
            "copy0_sees_copy1_hub_friend": online_has(0, "Copy 1=menu(friend)"),
            "copy1_sees_copy0_in_room": online_has(1, "Copy 0=room"),
            "online_menu": has(0, "onlinemenu=Copy 1 (tab ONLINE"),
            "leave_warning": has(0, "crew: leave pressed once (asks to be sure)"),
            "join_too_early": has(0, "HTTP 429 You left a crew") and has(0, "You can join another one in 24 h."),
            "create_too_early": has(0, "HTTP 429 You made a crew") and has(0, "You can make a new one in 7 days."),
        }
        result["checks"] = checks
        result["refusals"] = [l.split("HTTP 429 ", 1)[1] for l in lines[0] if "HTTP 429 " in l]
        result["online_lines"] = {i: [l.split("] ", 1)[-1] for l in lines[i] if "online tab:" in l][-2:] for i in lines}
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        if out_dir and Image:
            os.makedirs(out_dir, exist_ok=True)
            for i, d in shots.items():
                for p in sorted(glob.glob(os.path.join(d, "*-social-*.bmp"))):
                    name = "copy%d-%s.png" % (i, os.path.splitext(os.path.basename(p))[0])
                    Image.open(p).convert("RGB").save(os.path.join(out_dir, name))
                    picked.append(name)
        result["captures"] = len(picked)
        result["stop"] = stop
        result["faults"] = {i: _faults(t) for i, t in texts.items() if _faults(t)}
        result["logs"] = [_relpath(c.log) for c in s.copies.values()]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    finally:
        _finish(s, result, t0)
    return result


def social(timeout=300, relay_port=27900, off=False, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
           out_dir=None, stress=False):
    """Two copies at the online hub, signed in to a local account service with the social features
    on (accounts -social -test-accounts) and a local relay: copy 0 asks copy 1 to be friends, copy 1
    accepts, both write a private message and a global line (RECOMP_TEST_SOCIAL), and the chat
    window's tabs, the keyboard and the friends list are captured (RECOMP_TEST_SOCIAL_UI and the
    overlay's own captures). off: one copy against a service whose switch file is missing and without
    RECOMP_SOCIAL: nothing new may show. out_dir: the chosen captures as PNG there too."""
    t0 = time.time()
    s = copies.Session("social-off" if off else "social", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "social", "ok": False, "params": {"off": off, "stress": stress}}
    try:
        h = harness()
        acc_port = relay_port + 100
        n = 1 if off else 2
        names = ["Copy %d" % i for i in range(n)]
        flags = ["-social-switch", os.path.join(s.dir, "social-enabled")] if off else ["-social"]
        # avatars (stage 2c): a fake picture source, never Discord; Copy 0 (account 1) has a picture,
        # Copy 1 none (its initials show)
        avatars = os.path.join(s.dir, "avatar-source")
        os.makedirs(avatars, exist_ok=True)
        try:
            from PIL import Image, ImageDraw
            im = Image.new("RGB", (128, 128), (40, 90, 200))
            d = ImageDraw.Draw(im)
            d.ellipse((24, 14, 104, 94), fill=(250, 205, 60))
            d.rectangle((14, 96, 114, 128), fill=(200, 16, 46))
            im.save(os.path.join(avatars, "1.png"))
        except ImportError:
            pass
        flags += ["-avatar-source", avatars]
        tokens = s.accounts(acc_port, names + (STRESS_NAMES if stress and not off else []), extra=flags)
        # DJ_RENAME="Copy 0=New Name[,Copy 1=...]": the FFNY name (POST /api/me/name) before the copies start;
        # the room and the chats then show the new name (the checks below still look for "Copy N")
        for pair in filter(None, os.environ.get("DJ_RENAME", "").split(",")):
            who, new = pair.split("=", 1)
            import urllib.request
            req = urllib.request.Request("http://127.0.0.1:%d/api/me/name" % acc_port, method="POST",
                                         data=json.dumps({"name": new}).encode(),
                                         headers={"Authorization": "Bearer " + tokens[who], "Content-Type": "application/json"})
            with urllib.request.urlopen(req, timeout=5) as r:
                result.setdefault("renamed", {})[who] = json.loads(r.read())["account"]["name"]
        stress_sent, stress_rounds = [], [60, 120]
        if stress and not off:
            stress_sent.append(_stress_social(acc_port, tokens, names, 0))
        # the relay asks the account service who writes in a room (room chat's IDENT, stage 2b)
        s.relay(relay_port, extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)])
        watch = WATCH + ["[SOCIAL-TEST] state:", "[SOCIAL] ready", "[SOCIAL-UI] close", "[SOCIAL-UI] key=escape",
                         "[SOCIAL] the service has the social"]
        shots = {}
        for i in range(n):
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"]),
                "RECOMP_TEST_OPEN_ONLINE": "1",
                # the local relay stands in for Europe (a copy beside another needs local addresses only)
                "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_NAME": names[i],
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": "1000",
                "RECOMP_TEST_SOCIAL_UI": "3:chat=global;6:chat=friends" if off else SOCIAL_UI[i],
            })
            if not off:
                env["RECOMP_TEST_QUICK_CHAT"] = SOCIAL_QUICK[i]
            if not off:
                env["RECOMP_SOCIAL"] = "on"
                env["RECOMP_TEST_SOCIAL"] = SOCIAL_NET[i]
            env.update(extra_env or {})
            s.launch(i, env=env, core=2 + 2 * i, watch=watch)
            time.sleep(3)
        deadline = time.time() + timeout
        stop = None
        while time.time() < deadline:
            s.poll()
            if stress and not off and stress_rounds and s.elapsed() > stress_rounds[0]:
                stress_rounds.pop(0)
                stress_sent.append(_stress_social(acc_port, tokens, names, len(stress_sent)))
            cs = list(s.copies.values())
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if off:
                menu = cs[0].watch.first.get(MAIN_MENU)
                if menu and s.elapsed() > menu + 30:
                    stop = "done"
                    break
            elif (cs[0].watch.count("[SOCIAL-TEST] state:") >= 3 and cs[1].watch.count("[SOCIAL-TEST] state:") >= 4
                  and cs[0].watch.count("[SOCIAL-UI] close") >= 6 and cs[1].watch.count("[SOCIAL-UI] close") >= 4
                  and cs[1].watch.count("[SOCIAL-UI] key=escape")):
                stop = "done"
                break
            time.sleep(1)
        s.poll()
        time.sleep(2)
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}
        lines = {i: [l for l in t.splitlines() if "[SOCIAL" in l] for i, t in texts.items()}

        def has(i, text):
            return any(text in l for l in lines[i])
        checks = {}
        if off:
            checks = {"service_said_off": has(0, "the service has the social features off"),
                      "no_ready": not has(0, "[SOCIAL] ready"), "no_chat_ui": not has(0, "[SOCIAL-UI]"),
                      "no_social_captures": not glob.glob(os.path.join(shots[0], "*-social-*.bmp"))}
        else:
            state = {i: next((l for l in reversed(lines[i]) if "[SOCIAL-TEST] state:" in l), "") for i in lines}
            first = {i: next((l for l in lines[i] if "[SOCIAL-TEST] state:" in l), "") for i in lines}
            checks = {
                "ready": has(0, "[SOCIAL] ready") and has(1, "[SOCIAL] ready"),
                "request_arrived": has(1, "friend request from Copy 0"),
                "friends_both": has(0, "friend added: Copy 1") and has(1, "friend added: Copy 0"),
                "dm_0_to_1": has(1, "dm from Copy 0") and has(0, "dm sent to"),
                "dm_1_to_0": has(0, "dm from Copy 1"),
                "global_sent": has(0, "sent to global eu") and has(1, "sent to global eu"),
                "global_seen": all(any("global %d" % n in state[i] for n in (2, 3, 4, 5)) for i in state),
                # both online in the menu at first; copy 1's room reaches copy 0 as a presence change
                # (the first state: stage 2c's block ends the friendship before the last one)
                "presence": "Copy 0=" in first[1] and "Copy 0=offline" not in first[1] and
                            any("[SOCIAL] presence" in l and ": room" in l for l in lines[0]) and "Copy 1=room" in first[0],
                "pad_back_opens": has(0, "chat opened (Back)"),
                "pad_keyboard_send": has(0, "sent to global eu: kj") and has(1, "global eu from Copy 0: kj"),
                "keyboard_enter_opens": has(1, "chat opened (Enter)"),
                "keyboard_typing_send": has(1, "sent to global eu: typed on a keyboard") and
                                        has(0, "global eu from Copy 1: typed on a keyboard"),
                "join_from_friends": has(0, "joining Copy 1's room"),
                # room chat (stage 2b): through the relay, which knows the accounts (IDENT)
                "room_ident": all("room chat: the relay knows this account" in texts[i] for i in texts),
                "room_0_to_1": "room chat from Copy 0: hello room from copy 0" in texts[1],
                "room_1_to_0": "room chat from Copy 1: hey copy 0, gl" in texts[0],
                "room_mute": has(0, "room chat: muted Copy 1") and has(0, "hidden (muted): Copy 1"),
                # stage 2c: avatars from the service (never Discord), initials without one
                "avatar_picture": has(1, "avatar 1: picture") and has(0, "avatar 1: picture"),
                "avatar_initials": has(0, "avatar 2: none, initials"),
                # crews through the window: create (two keyboards), invite, join, role
                "crew_created": has(0, "crew: create Bronx Kings [BXK]") and has(0, "crew: created"),
                "crew_invited": has(0, "crew: invite Copy 1") and has(0, "crew: invite sent"),
                "crew_joined": any("[BXK] member" in l or "[BXK] lieutenant" in l for l in lines[1]
                                   if "[SOCIAL-TEST] state:" in l),
                "crew_role_seen": "[BXK] lieutenant" in state[1],
                "crew_role": any("Copy 1=lieutenant" in l for l in lines[0] if "[SOCIAL-TEST] state:" in l),
                # build 77: MY CREW in the hub (hubcrew, then A) opens the CREW tab with no crew yet; in the room (no hub)
                # its opener alone (mycrew) shows the crew's page
                "hub_my_crew_none": has(0, "chat opened (MY CREW, no crew)"),
                "hub_my_crew_page": has(0, "chat opened (MY CREW, the crew's page)"),
                "report_sent": has(0, "reported 2 ("),
                # the quick-chat wheel: copy 0's pad in the room reaches copy 1; copy 1's on GLOBAL goes out
                # a room line's report carries the room's code
                "report_room_code": any("reported 1 (room, message 0," in l and ", room " in l for l in lines[1]),
                "quick_room_wheel_opened": has(0, "quick chat: wheel opened (room)"),
                "quick_room_sent": has(0, "quick chat 2 sent to room: Run it back?"),
                "quick_room_received": "room chat from Copy 0: Run it back?" in texts[1],
                "quick_global_sent": has(1, "quick chat 4 sent to global: Nice!") and has(1, "sent to global eu: Nice!"),
                # a line changed with the keyboard (the QUICK CHAT page's) is kept in the settings
                "quick_line_edited": has(1, "quick chat line 8 set: See you next round") and
                                     has(1, "quick chat line 8 is now: See you next round"),
                "dms_everyone": has(1, "messages from: everyone") and any("dms everyone" in l for l in lines[1]),
                "block_both_ways": has(1, "blocked 1") and any("blocked [Copy 0 ]" in l for l in lines[1]) and
                                   "Copy 1=" not in state[0].split("friends [", 1)[-1].split("]", 1)[0],
                "unblock": has(1, "unblocked 1") and "blocked []" in state[1],
            }
            result["state"] = {i: state[i].split("state: ", 1)[-1] for i in state}
        if stress and not off:
            result["stress_sent"] = stress_sent
            checks["stress_lines_sent"] = len(stress_sent) >= 2 and all(n > 0 for n in stress_sent)
            checks["no_caught_exception"] = not any("[SOCIAL] caught:" in t for t in texts.values())
            checks["stress_names_shown"] = all(any("faroukleboucher69" in l for l in lines[i]) for i in lines)
        result["checks"] = checks
        # the captures: per copy and label the last one (the most filled in) and the first (a request, a
        # toast), as PNG
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        for i, d in shots.items():
            files = sorted(glob.glob(os.path.join(d, "*.bmp")))
            last, first = {}, {}
            for p in files:
                base = os.path.splitext(os.path.basename(p))[0]
                label = base.split("-", 1)[1] if "-" in base else "plain"
                last[label] = p
                first.setdefault(label + "-first", p)
            last.update({k: v for k, v in first.items() if k != "plain-first" and v != last[k[:-6]]})
            for label, p in sorted(last.items()):
                name = "copy%d-%s.png" % (i, label)
                if Image:
                    for target in [os.path.join(s.dir, name)] + ([os.path.join(out_dir, name)] if out_dir else []):
                        os.makedirs(os.path.dirname(target), exist_ok=True)
                        Image.open(p).convert("RGB").save(target)
                picked.append(name)
        result["captures"] = picked
        result["stop"] = stop
        result["social_lines"] = {i: len(v) for i, v in lines.items()}
        result["faults"] = {i: _faults(t) for i, t in texts.items() if _faults(t)}
        result["logs"] = [_relpath(c.log) for c in s.copies.values()]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    finally:
        _finish(s, result, t0)
    return result


# ---- room chat (social stage 2b) ------------------------------------------------------------------

def room_chat(timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
              out_dir=None, rollback="off"):
    """Room chat through the relay, no account service (the social features off: room chat is the
    relay's own): a quick match of two copies watched by a third (spectator mode, scenario online with
    one match and one spectator). In the room each copy writes a line (RECOMP_TEST_ROOM_CHAT); during
    the fight the spectator opens its chat bar, types and sends a line (RECOMP_TEST_FIGHT_CHAT), which
    must show on both fighters' overlay while the fight runs. The match's checks are scenario online's
    (checksums equal, winners, summary); the fighters never open the bar. out_dir: the overlay's
    captures of the fight with the line (PNG)."""
    shots = {}
    copy_env = {}
    session_dir = {}
    # copy 1 joins copy 0's room about 3 s after it opened it, the spectator 3 s later, and the match
    # starts as soon as the spectator is in: room lines before that, "fight" lines once START came
    # (the match loads; every copy is in the room)
    # stage 2c: copy 0's first line comes before anyone else is in: copy 1 and the spectator get it
    # from the relay's room memory when they come in (flag 8, "(earlier)"), once each
    # (copy 1's "still here" comes into the fight: copy 0's overlay draws while it shows, so copy 0's
    # quick-chat press there is seen, and refused)
    say = {0: "room:1:first line before anyone;room:5:ready when you are;fight:2:good luck",
           1: "fight:3:lets go;fight:24:still here",
           2: "room:1:hi from the stands"}
    import tempfile
    # under logs/dj (git-ignored), not the system temp folder, which other cleanups empty
    os.makedirs(os.path.join(machine.REPO, "logs", "dj"), exist_ok=True)
    base = tempfile.mkdtemp(prefix="roomchat-shots-", dir=os.path.join(machine.REPO, "logs", "dj"))
    for i in range(3):
        shots[i] = os.path.join(base, "shots%d" % i)
        os.makedirs(shots[i], exist_ok=True)
        copy_env[i] = {"RECOMP_TEST_ROOM_CHAT": say[i], "RECOMP_OVERLAY_SHOT_DIR": shots[i],
                       "RECOMP_OVERLAY_SHOT_MS": "700"}
    copy_env[2]["RECOMP_TEST_FIGHT_CHAT"] = "3:nice from the stands"
    # stage 2c: the spectator opens the bar with the pad's BACK; the on-screen keyboard comes up and sends
    copy_env[2]["RECOMP_TEST_FIGHT_CHAT_PAD"] = "1"
    # the spectator's overlay draws through the whole match (its ENTER opens the bar): fewer captures,
    # each one reads the picture back and slows that copy (it lags the players already)
    copy_env[2]["RECOMP_OVERLAY_SHOT_MS"] = "1500"
    # the quick-chat wheel (the pad's L3): the spectator's during the fight, line 2 "Run it back?" (a tap,
    # point, A); copy 0, a fighter, presses it in its fight: the wheel must stay shut
    copy_env[2]["RECOMP_TEST_QUICK_CHAT"] = "fight:5.5:2:a"
    copy_env[2]["RECOMP_TEST_QUICK_CHAT_HOLD_MS"] = "4000"     # the spectator lags: long enough for a capture
    # (copy 0 presses while copy 1's line "lets go" shows, so its overlay runs and sees the press)
    copy_env[0]["RECOMP_TEST_QUICK_CHAT"] = "fight:3:3;fight:6:3"
    r = online(matches=1, spectators=1, timeout=timeout, relay_port=relay_port, lock_timeout=lock_timeout, log=log,
               keep_roots=keep_roots, extra_env=extra_env, copy_env=copy_env, rollback=rollback)
    texts = {}
    for i, p in enumerate(r.get("logs", [])):
        path = p if os.path.isabs(p) else os.path.join(machine.REPO, p)
        texts[i] = logparse.read_text(path) if os.path.isfile(path) else ""

    def lines(i, mark):
        return [l for l in texts.get(i, "").splitlines() if mark in l]

    def during_fight(i, mark):
        """mark is logged between the copy's fight start and its result."""
        t = texts.get(i, "").splitlines()
        start = next((k for k, l in enumerate(t) if '"event":"match_start"' in l), None)
        end = next((k for k, l in enumerate(t) if start is not None and k > start and
                    ('"event":"result"' in l or '"event":"match_over"' in l)), None)
        hit = next((k for k, l in enumerate(t) if mark in l), None)
        return start is not None and hit is not None and hit > start and (end is None or hit < end)
    checks = {
        "relay_has_chat": all(lines(i, "(room chat)") for i in range(3)),
        "no_service_ident": all(lines(i, "this relay checks no accounts") for i in range(3)),
        "room_0_to_1": bool(lines(1, "room chat from Copy 0: ready when you are")),
        "players_to_spectator": bool(lines(2, "room chat from Copy 0: good luck")) and bool(lines(2, "room chat from Copy 1: lets go")),
        "player_to_player": bool(lines(0, "room chat from Copy 1: lets go")) and bool(lines(1, "room chat from Copy 0: good luck")),
        "room_spectator_to_players": all(lines(i, "room chat from Spectator 0 (spectator): hi from the stands") for i in (0, 1)),
        "echo_to_sender": bool(lines(0, "room chat from Copy 0 (this PC): ready when you are")),
        "spectator_bar_opened": bool(lines(2, "[UI] fight chat: typing, game input held")),
        "spectator_sent_in_fight": bool(lines(2, "fight chat sent: nice from the stands")),
        "fighters_got_it_in_fight": all(during_fight(i, "room chat from Spectator 0 (spectator): nice from the stands")
                                        for i in (0, 1)),
        "fighters_never_typed": not any(lines(i, "fight chat: typing") for i in (0, 1)),
        # stage 2c: the room's earlier lines for who comes later, once each (a return to the room after
        # the match brings them again: the game drops the repeats)
        "history_late_joiner": len(lines(1, "room chat (earlier) from Copy 0: first line before anyone")) == 1,
        "history_spectator": len(lines(2, "room chat (earlier) from Copy 0: first line before anyone")) == 1,
        "history_not_to_sayer": not lines(0, "(earlier) from Copy 0: first line before anyone"),
        "spectator_pad_keyboard": bool(lines(2, "bar opened (spectator, pad: on-screen keyboard)")),
        "quick_spectator_wheel": bool(lines(2, "quick chat: wheel opened (over the fight)")),
        "quick_spectator_sent": bool(lines(2, "quick chat 2 sent to room: Run it back?")),
        "quick_fighters_got_it": all(during_fight(i, "room chat from Spectator 0 (spectator): Run it back?") for i in (0, 1)),
        "quick_fighter_refused": bool(lines(0, "quick chat: not in a fighter's own fight")) and
                                 not any(lines(i, "quick chat: wheel opened") for i in (0, 1)) and
                                 not any(lines(i, "quick chat 3 sent") for i in (0, 1)),
    }
    picked = []
    try:
        from PIL import Image
    except ImportError:
        Image = None
    for i, d in shots.items():
        files = sorted(glob.glob(os.path.join(d, "*-fightchat*.bmp")))
        if not files or not Image:
            continue
        wheel = sorted(glob.glob(os.path.join(d, "*-fightchat-quickchat.bmp")))
        if wheel:       # the wheel over the fight (the spectator's)
            name = "copy%d-fightchat-quickchat.png" % i
            if out_dir:
                os.makedirs(out_dir, exist_ok=True)
                Image.open(wheel[len(wheel) // 2]).convert("RGB").save(os.path.join(out_dir, name))
            picked.append(name)
        # the capture where the spectator's line shows: the first after it arrived is enough; keep two
        for k, p in enumerate([files[0], files[len(files) // 2], files[-1]]):
            name = "copy%d-fightchat-%d.png" % (i, k)
            if out_dir:
                os.makedirs(out_dir, exist_ok=True)
                Image.open(p).convert("RGB").save(os.path.join(out_dir, name))
            picked.append(name)
    r["room_chat"] = {"checks": checks, "captures": picked, "shots_dir": base}
    r["ok"] = bool(r.get("ok")) and all(checks.values())
    return r


# ---- mute (build 92): voice and text of a muted player stop, and stay stopped ---------------------------------

def mute(timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None, via="voice",
         matches=2, rollback="off"):
    """Two copies in a quick match with accounts (-social); both send the voice test tone all along and write a line
    in the room. Copy 0 mutes copy 1 early, copy 1 mutes nobody (the control). via "voice": the VOICE CHAT page's
    call (RECOMP_TEST_VOICE_MUTE, slot 1 to 0 %); via "chat": the chat window's MUTE IN ROOM
    (RECOMP_TEST_SOCIAL_UI mute=Copy 1, the name; copy 1's first line then teaches its account). Each copy logs
    each second, per room slot, the loudest sample that came in and the loudest that went to the speakers after the
    mutes ("[VOICE] level slot N: in A out B"). Checks: copy 0 hears copy 1 at out 0 with in > 0, in the room, in match 1
    and in match 2 (the mute holds across matches); copy 1 hears copy 0 at out > 0 all along; and copy 1's room
    lines are hidden on copy 0 (chat via) or its voice only is muted (voice via: the text check is then left out)."""
    copy_env = {
        0: {"RECOMP_VOICE_TEST_TONE": "1", "RECOMP_VOICE_LEVELS": "1", "RECOMP_TEST_ROOM_CHAT": "room:1:hello from copy 0"},
        1: {"RECOMP_VOICE_TEST_TONE": "1", "RECOMP_VOICE_LEVELS": "1", "RECOMP_TEST_ROOM_CHAT": "room:1:hello from copy 1;room:6:and again"},
    }
    if via == "chat":
        # what the chat window's MUTE IN ROOM does, by account once copy 1's first line has named it (the window itself
        # comes up only between a quick match's fights; scenario social presses it, and checks the hidden lines)
        copy_env[0]["RECOMP_TEST_VOICE_MUTE_NAME"] = "1:Copy 1"
    else:
        copy_env[0]["RECOMP_TEST_VOICE_MUTE"] = "0.5:1:0"
    r = online(matches=matches, social=True, timeout=timeout, relay_port=relay_port, lock_timeout=lock_timeout, log=log,
               keep_roots=keep_roots, extra_env=extra_env, copy_env=copy_env, rollback=rollback)
    texts = {}
    for i, p in enumerate(r.get("logs", [])):
        path = p if os.path.isabs(p) else os.path.join(machine.REPO, p)
        texts[i] = logparse.read_text(path) if os.path.isfile(path) else ""

    def levels(i, slot):
        """[(line index, in, out)] of the copy's level lines for that slot."""
        out = []
        for k, l in enumerate(texts.get(i, "").splitlines()):
            m = re.search(r"\[VOICE\] level slot %d: in (\d+) out (\d+)" % slot, l)
            if m:
                out.append((k, int(m.group(1)), int(m.group(2))))
        return out

    def marks(i, mark):
        return [k for k, l in enumerate(texts.get(i, "").splitlines()) if mark in l]
    l0, l1 = levels(0, 1), levels(1, 0)
    starts = marks(0, '"event":"match_start"')
    muted_at = (marks(0, "Copy 1 muted by account") or marks(0, "0 % (muted)"))[:1]
    # the first level line after the mute covers the second the mute came in (part of it before): left out
    after_mute = [x for x in l0 if muted_at and x[0] > muted_at[0]][1:]
    in_fight = lambda x, n: len(starts) > n and starts[n] < x[0] < (starts[n + 1] if len(starts) > n + 1 else 10 ** 9)
    in_m1 = [x for x in after_mute if in_fight(x, 0)]
    in_m2 = [x for x in after_mute if in_fight(x, 1)]
    in_room = [x for x in after_mute if not starts or x[0] < starts[0] or (len(starts) > 1 and x[0] < starts[1] and not in_fight(x, 0))]
    checks = {
        "muted_logged": bool(muted_at),
        "heard_after_mute": bool(after_mute),
        "muted_out_zero": bool(after_mute) and all(x[2] == 0 for x in after_mute),
        "muted_in_nonzero": bool(after_mute) and all(x[1] > 0 for x in after_mute),
        "muted_out_zero_in_room": bool(in_room) and all(x[2] == 0 for x in in_room),
        "muted_out_zero_match1": bool(in_m1) and all(x[2] == 0 for x in in_m1),
        "muted_out_zero_match2": matches < 2 or (bool(in_m2) and all(x[2] == 0 for x in in_m2)),
        "control_still_hears": bool(l1) and all(x[2] > 0 for x in l1 if x[1] > 0),
    }
    r["mute"] = {"via": via, "checks": checks, "levels_copy0_slot1": [x[1:] for x in l0][-12:],
                 "levels_copy1_slot0": [x[1:] for x in l1][-6:]}
    r["ok"] = bool(r.get("ok")) and all(checks.values())
    return r


# ---- crew battles (social stage 3) ----------------------------------------------------------------

# Copies 0 and 1 are Bronx Kings [BXK] (copy 0 the Boss), copies 2 and 3 Red Hook Riders [RHR] (copy 2 the
# Boss). Copy 0 challenges RHR to a 2 v 2 (a test-only format, -social-test-battles) once RHR has two
# members; copy 2 accepts. Every copy then joins the battle (RECOMP_NETPLAY=crew: the room's CREWJOIN once the
# social features show the battle accepted) and its fights run as on the hill, the knockout winner the lower
# room slot. Each copy logs its state when the battle is over and loads the ladder.
CREW_NET = [
    "wait:3;crew:Bronx Kings:BXK;wait:4;crewinvite:Copy 1;wait:8;challenge:RHR:2;log;battledone;wait:3;"
    "ui:crewpage;wait:4;ui:crewladder;wait:4;ui:crewpicker=RHR;wait:4;ui:close;log",
    "crewjoin;log;battledone;wait:4;log",
    "wait:3;crew:Red Hook Riders:RHR;wait:4;crewinvite:Copy 3;battlewait;ui:crewpage;wait:6;battleaccept;log;battledone;wait:3;"
    "ui:crewpage;wait:4;ui:crewladder;wait:4;ui:close;log",
    "crewjoin;log;battledone;wait:4;log",
]
# copy 0's chat window on the crew page while it challenges; copy 2's crew page opens when the challenge is
# there (ui:crewpage, its first capture: ACCEPT CHALLENGE / DECLINE); after the battle the ui: steps show the
# crew page, the ladder and CHALLENGE A CREW's format picker
CREW_UI = {
    0: "8:chat=crew;40:close",
}


def crew_battle(timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
                out_dir=None, fast_ko=600, rollback="off", rollback_modes=None):
    """rollback: as online() ("mandatory": the relay's rollback-everywhere switch). Crew battles end to end (social stage 3): a local account service (-social -social-test-battles) and a
    relay that asks it (-accounts-internal), four copies in two crews of two: crews made and joined
    (RECOMP_TEST_SOCIAL), the challenge and its acceptance, every copy into the battle's room (CREWJOIN), the
    fights (knockout at a step, the lower room slot wins) until a crew has nobody left; then the relay's
    result, the rating, W/L, XP and the ladder must show on the service and in the games. out_dir: the chosen
    captures (the crew page, the challenge picker, the ladder, the battle screen, the result) as PNG."""
    t0 = time.time()
    n = 4
    timeout = timeout or 1200
    s = copies.Session("crewbattle", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "crewbattle", "ok": False}
    shots = {}
    try:
        h = harness()
        acc_port = relay_port + 100
        names = ["Copy %d" % i for i in range(n)]
        tokens = s.accounts(acc_port, names, extra=["-social", "-social-test-battles"])
        s.relay(relay_port, rollback=(rollback != "off"),
                extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)] + _rb_relay_extra(rollback, rollback_modes))
        watch = WATCH + ["[SOCIAL-TEST] step", "[SOCIAL] ready", "[NETPLAY] crew battle", "[SOCIAL] crew battle",
                         "[SOCIAL] crew battle 1: proposed"]
        for i in range(n):
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            p2 = i >= 2     # the challenged crew comes in later: mostly the higher room slots, on the right
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "crew", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_FIGHTER": str([55, 22, 9, 31][i]),
                "RECOMP_NETPLAY_NAME": names[i],
                "RECOMP_ROLLBACK": _rb_env(rollback),
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], online_tail(2, 2, p2)),
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                "RECOMP_SOCIAL": "on",
                "RECOMP_TEST_OPEN_ONLINE": "1",     # the online screens (the chat window, the battle screen)
                "RECOMP_TEST_SOCIAL": CREW_NET[i],
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": "1500",
            })
            if i in CREW_UI:
                env["RECOMP_TEST_SOCIAL_UI"] = CREW_UI[i]
            if fast_ko:
                env["RECOMP_TEST_KO_STEP"] = "%d,0" % int(fast_ko)
            env.update(extra_env or {})
            s.launch(i, env=env, core=2 + 2 * i, watch=watch)
            time.sleep(3)
        deadline = time.time() + timeout
        stop = None
        while time.time() < deadline:
            s.poll()
            cs = list(s.copies.values())
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                time.sleep(5)
                stop = "desync or gave up"
                break
            # each copy's last step (the log after battledone) written
            if all(c.watch.count("[SOCIAL-TEST] step") >= len(CREW_NET[c.index].split(";")) for c in cs):
                stop = "done"
                break
            time.sleep(1)
        else:
            stop = "timeout after %d s" % timeout
        time.sleep(4)       # the result screen a moment longer for the captures
        s.poll()
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}

        def lines(i, mark):
            return [l for l in texts[i].splitlines() if mark in l]
        last_state = {i: (lines(i, "[SOCIAL-TEST] crew:") or [""])[-1] for i in texts}
        results = {i: (lines(i, "[SOCIAL] crew battle") and [l for l in lines(i, "result: winner")] or [""])[-1] for i in texts}
        crew_lines = {i: lines(i, "[NETPLAY] crew battle") for i in texts}
        ladder = {i: (lines(i, "[SOCIAL] crew ladder:") or [""])[-1] for i in texts}
        # the service's own view: the ladder through the bot's internal route
        service = {}
        try:
            import urllib.request
            with urllib.request.urlopen("http://127.0.0.1:%d/internal/social/ladder?n=5" % (acc_port + 1), timeout=5) as r:
                service = json.loads(r.read().decode())
        except Exception as e:      # noqa: BLE001
            service = {"error": str(e)}
        crews = {c.get("tag"): c for c in service.get("crews") or []}
        winner_tag = None
        if crews.get("BXK") and crews.get("RHR"):
            winner_tag = "BXK" if crews["BXK"].get("wins") else "RHR" if crews["RHR"].get("wins") else None
        checks = {
            "crews_made": all("[BXK]" in l or "[RHR]" in l for l in [" ".join(lines(i, "[SOCIAL-TEST] state:")) for i in texts]),
            "challenged": bool(lines(0, "crew battle: challenged crew")) or bool(lines(0, "crew battle 1: proposed")),
            "accepted": bool(lines(2, "crew battle 1: accept")) or bool(lines(2, "[SOCIAL] crew battle 1: accepted")),
            "all_notified": all(lines(i, "[SOCIAL] crew battle (") for i in texts),
            "relay_caps": all(lines(i, "(crew battles)") for i in texts),
            "all_joined": all(lines(i, "[NETPLAY] crew battle 1: joining its room") for i in texts),
            "battle_ran": all(any("state 1" in l for l in crew_lines[i]) for i in texts),
            "battle_over": all(any("state 2" in l for l in crew_lines[i]) for i in texts),
            "result_in_games": all("result: winner" in results[i] for i in texts),
            "rated": all("rating +" in results[i] or "rating -" in results[i] for i in texts) and
                     not any("not rated" in results[i] for i in texts),
            "service_ladder": winner_tag is not None and len(crews) == 2 and
                              crews[winner_tag].get("rating", 0) > 1300 and
                              crews["RHR" if winner_tag == "BXK" else "BXK"].get("rating", 9999) < 1300 and
                              crews[winner_tag].get("place") == 1,
            "xp_and_wl": all(("%d-%d" % (1, 0)) in last_state[i] or ("%d-%d" % (0, 1)) in last_state[i] for i in texts) and
                         all("xp 150" in last_state[i] or "xp 50" in last_state[i] for i in texts),
            "ladder_in_games": all(ladder[i] and "2 crews" in ladder[i] for i in texts),
        }
        result["checks"] = checks
        result["service_ladder"] = [{k: c.get(k) for k in ("place", "tag", "rating", "wins", "losses", "league")}
                                    for c in service.get("crews") or []] or service
        result["results"] = {i: results[i].split("] ", 1)[-1][:160] for i in results}
        result["state"] = {i: last_state[i].split("crew: ", 1)[-1][:200] for i in last_state}
        # the captures: per copy and label the last one, the battle screen's first and last
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        want = ("social-crew", "social-crewchallenge", "social-crewladder", "crewbattle", "crewbattle-forming", "crewbattle-over")
        for i, d in shots.items():
            files = sorted(glob.glob(os.path.join(d, "*.bmp")))
            last = {}
            for p in files:
                base = os.path.splitext(os.path.basename(p))[0]
                label = base.split("-", 1)[1] if "-" in base else "plain"
                if label in want:
                    last[label] = p
                    if label in ("crewbattle", "social-crew"):
                        last.setdefault(label + "-first", p)
            for label, p in sorted(last.items()):
                name = "copy%d-%s.png" % (i, label)
                if Image:
                    for target in [os.path.join(s.dir, name)] + ([os.path.join(out_dir, name)] if out_dir else []):
                        os.makedirs(os.path.dirname(target), exist_ok=True)
                        Image.open(p).convert("RGB").save(target)
                picked.append(name)
        result["captures"] = picked
        result["stop"] = stop
        result["faults"] = {i: _faults(t) for i, t in texts.items() if _faults(t)}
        result["logs"] = [_relpath(c.log) for c in s.copies.values()]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    finally:
        _finish(s, result, t0)
    return result


# ---- tournament set ---------------------------------------------------------------------------------

class _FormReader(html.parser.HTMLParser):
    """The forms of a page as a browser sees them: action, and each field's name and value (checked
    boxes, selected options, text), plus every select's options (value, text)."""

    def __init__(self):
        super().__init__()
        self.forms, self._form, self._select, self._option, self._text = [], None, None, None, None

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag == "form":
            self._form = {"action": a.get("action") or "", "fields": [], "options": {}}
            self.forms.append(self._form)
        if self._form is None:
            return
        if tag == "input" and a.get("name"):
            kind = (a.get("type") or "text").lower()
            if kind in ("checkbox", "radio") and "checked" not in a:
                return
            if kind in ("submit", "button", "image", "file"):
                return
            self._form["fields"].append((a["name"], a.get("value") or ("on" if kind == "checkbox" else "")))
        elif tag == "select" and a.get("name"):
            self._select = {"name": a["name"], "chosen": None, "first": None}
            self._form["options"][a["name"]] = []
        elif tag == "option" and self._select is not None:
            self._option = [a.get("value") or "", "", "selected" in a]
        elif tag == "textarea" and a.get("name"):
            self._text = [a["name"], ""]

    def handle_data(self, data):
        if self._option is not None:
            self._option[1] += data
        if self._text is not None:
            self._text[1] += data

    def handle_endtag(self, tag):
        if tag == "option" and self._option is not None and self._select is not None:
            v, t, sel = self._option
            self._form["options"][self._select["name"]].append((v, t.strip()))
            if self._select["first"] is None:
                self._select["first"] = v
            if sel:
                self._select["chosen"] = v
            self._option = None
        elif tag == "select" and self._select is not None and self._form is not None:
            v = self._select["chosen"] if self._select["chosen"] is not None else self._select["first"]
            if v is not None:
                self._form["fields"].append((self._select["name"], v))
            self._select = None
        elif tag == "textarea" and self._text is not None and self._form is not None:
            self._form["fields"].append(tuple(self._text))
            self._text = None
        elif tag == "form":
            self._form = None


def _web(base, method, path, cookie, form=None):
    """(status, location, text) of a request to the account service's pages as a signed-in browser
    (the game's session token as the session cookie; no redirects followed)."""
    import urllib.error
    import urllib.parse
    import urllib.request

    class NoRedirect(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *a, **k):
            return None
    data = urllib.parse.urlencode(form, doseq=True).encode() if form is not None else None
    req = urllib.request.Request(base + path, method=method, data=data)
    req.add_header("Cookie", "ffny_session=" + cookie)
    if data is not None:
        req.add_header("Content-Type", "application/x-www-form-urlencoded")
        req.add_header("Origin", "null")
    opener = urllib.request.build_opener(NoRedirect)
    try:
        with opener.open(req, timeout=10) as r:
            return r.status, r.headers.get("Location") or "", r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("Location") or "", e.read().decode("utf-8", "replace")


def _web_form(base, cookie, page, action_end, set_fields=None):
    """Posts the form on `page` whose action ends with action_end, as a browser would (its own fields,
    its CSRF token among them), with set_fields replacing values. Returns (status, location, text, form)."""
    st, _, text = _web(base, "GET", page, cookie)
    rd = _FormReader()
    rd.feed(text)
    form = next((f for f in rd.forms if f["action"].endswith(action_end)), None)
    if not form:
        return st, "", "no form %s on %s (%d)" % (action_end, page, st), None
    fields = [(k, v) for k, v in form["fields"] if k not in (set_fields or {})]
    for k, v in (set_fields or {}).items():
        for one in (v if isinstance(v, list) else [v]):
            fields.append((k, one))
    st, loc, text = _web(base, "POST", form["action"], cookie, fields)
    return st, loc, text, form


TSET_PLAYERS = ["Copy 0", "Copy 1"]


def tset(timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None, out_dir=None,
         fast_ko=600, rollback="off", rollback_modes=None, picks="7;8"):
    """A tournament set end to end: a local account service (tournaments on) and a relay that asks it; the
    host (test account "Host", the service's admin) makes a tournament with the TYF preset through its pages,
    both players sign up and the host makes their match (best of 3). Both copies enter it from the game
    (RECOMP_NETPLAY=tset: TJOIN 0), play with knockouts at a step that alternate the winner (slot 0, 1, 0),
    and the game-2 and game-3 losers pick their stage (RECOMP_TEST_TSET_PICK, `picks` per copy). Checked:
    both seated with TSET, a TPICK taken, Dave's rule (game 3's choices lack the stage its picker won), the
    set over 2-1 in both games, and the result reported on the service."""
    t0 = time.time()
    timeout = timeout or 900
    s = copies.Session("tset", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "tset", "ok": False}
    shots = {}
    try:
        h = harness()
        acc_port = relay_port + 100
        base = "http://127.0.0.1:%d" % acc_port
        names = ["Host"] + TSET_PLAYERS
        tokens = s.accounts(acc_port, names, extra=["-tournaments", "-social"])
        s.relay(relay_port, rollback=(rollback != "off"),
                extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)] + _rb_relay_extra(rollback, rollback_modes))
        steps = {}
        # the host's tournament: the TYF preset's form, a name and a start in two hours
        import datetime
        start = (datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(hours=2)).strftime("%Y-%m-%dT%H:%M")
        st, loc, text, form = _web_form(base, tokens["Host"], "/tournaments/new?preset=tyf", "/tournaments/new",
                                        {"name": "Local Test Cup", "start": start, "region": "eu"})
        steps["create"] = "%d %s" % (st, loc or text[:200])
        tid = loc.split("?")[0].rsplit("/", 1)[-1] if st == 303 and loc.startswith("/tournaments/") else ""
        if not tid.isdigit():
            raise RuntimeError("the tournament was not made: " + steps["create"])
        page = "/tournaments/" + tid
        for n in TSET_PLAYERS:
            st, loc, text, _ = _web_form(base, tokens[n], page, "/signup")
            steps["signup " + n] = "%d %s" % (st, loc or text[:160])
        # the host accepts both sign-ups (the preset's sign-up asks the host), then makes the match
        st, _, text = _web(base, "GET", page, tokens["Host"])
        rd = _FormReader()
        rd.feed(text)
        for act in sorted({f["action"] for f in rd.forms if "/entrants/" in f["action"]}):
            st, loc, text, _ = _web_form(base, tokens["Host"], page, act, {"status": "accepted"})
            steps["accept " + act.rsplit("/", 1)[-1]] = "%d %s" % (st, loc or text[:120])
        # the host's match form: the two players by name, round, kind set
        st, _, text = _web(base, "GET", page, tokens["Host"])
        rd = _FormReader()
        rd.feed(text)
        mf = next((f for f in rd.forms if f["action"].endswith("/matches")), None)
        ids = {}
        for opt in (mf or {}).get("options", {}).get("p1", []):
            ids[opt[1]] = opt[0]
        p1 = next((v for k, v in ids.items() if TSET_PLAYERS[0] in k), None)
        p2 = next((v for k, v in ids.items() if TSET_PLAYERS[1] in k), None)
        st, loc, text, _ = _web_form(base, tokens["Host"], page, "/matches",
                                     {"p1": p1 or "", "p2": p2 or "", "round": "Winners round 1", "kind": "set"})
        steps["match"] = "%d %s" % (st, loc or text[:160])
        result["setup"] = steps
        if "error=" in loc or st != 303:
            raise RuntimeError("the match was not made: " + steps["match"])

        watch = WATCH + ["[NETPLAY] tournament", "over, winner slot"]
        pick_list = (picks or "7;8").split(";")
        for i in range(2):
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "tset", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_FIGHTER": str([55, 22][i]),
                "RECOMP_NETPLAY_NAME": TSET_PLAYERS[i],
                "RECOMP_ROLLBACK": _rb_env(rollback),
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], online_tail(3, 2, i == 1)),
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[TSET_PLAYERS[i]],
                "RECOMP_TEST_OPEN_ONLINE": "1",     # the online screens: the set page in the captures
                "RECOMP_TEST_TSET_PICK": pick_list[i % len(pick_list)] + "," + pick_list[(i + 1) % len(pick_list)],
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": "1500",
            })
            if fast_ko:
                env["RECOMP_TEST_KO_STEP"] = "%d,alt" % int(fast_ko)
            env.update(extra_env or {})
            s.launch(i, env=env, core=2 + 2 * i, watch=watch)
            time.sleep(3)
        deadline = time.time() + timeout
        stop = None
        while time.time() < deadline:
            s.poll()
            cs = list(s.copies.values())
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                time.sleep(5)
                stop = "desync or gave up"
                break
            if all(c.watch.count("over, winner slot") for c in cs):
                stop = "done"
                break
            time.sleep(1)
        else:
            stop = "timeout after %d s" % timeout
        time.sleep(5)       # the set page a moment longer for the captures, the report on its way
        s.poll()
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}

        def lines(i, mark):
            return [l for l in texts[i].splitlines() if mark in l]
        tsets = {i: lines(i, "[NETPLAY] tournament set ") for i in texts}
        picks_made = {i: lines(i, "[NETPLAY] tournament set: picking venue") for i in texts}     # the page's A or the tests' pick
        over = {i: (lines(i, "[NETPLAY] tests: tournament set") and [l for l in lines(i, "[NETPLAY] tests: tournament set") if " over" in l] or [""])[-1]
                for i in texts}
        # Dave's rule: the game-3 pick offered no stage its picker had won (game 1's stage, 10, the start)
        dave = False
        for i in texts:
            for l in tsets[i]:
                if "game 3" in l and "state 2" in l and "choices [" in l:
                    ch = l.split("choices [", 1)[1].split("]", 1)[0].split(",")
                    dave = dave or (len(ch) > 1 and "10" not in ch)
        service = {}
        st, _, text = _web(base, "GET", "/api/tournaments/" + tid, tokens["Host"])
        try:
            service = json.loads(text)
        except ValueError:
            service = {"error": "%d %s" % (st, text[:200])}
        matches = service.get("matches") or []
        m0 = matches[0] if matches else {}
        checks = {
            "relay_caps": all(lines(i, "the relay offers tournament sets") for i in texts),
            "joined": all(lines(i, "joining its room") for i in texts),
            "tset_shown": all(tsets[i] for i in texts),
            "picked": sum(len(picks_made[i]) for i in texts) >= 2,      # games 2 and 3
            "daves_rule": dave,
            "set_over": all(" over, winner slot " in over[i] for i in texts),
            "reported": m0.get("state") in ("reported", "confirmed"),
        }
        result["checks"] = checks
        result["service_match"] = {k: m0.get(k) for k in ("id", "round", "state", "winner", "score", "best_of")} if m0 else service
        result["tset_last"] = {i: (tsets[i] or [""])[-1].split("] ", 1)[-1][:260] for i in texts}
        result["picks"] = {i: [l.split("] ", 1)[-1][:100] for l in picks_made[i]] for i in texts}
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        for i, d in shots.items():
            files = sorted(glob.glob(os.path.join(d, "*.bmp")))
            keep = {}
            for p in files:
                base_name = os.path.splitext(os.path.basename(p))[0]
                label = base_name.split("-", 1)[1] if "-" in base_name else "plain"
                keep.setdefault(label, []).append(p)
            for label, ps in sorted(keep.items()):
                for k, p in enumerate([ps[0], ps[-1]] if len(ps) > 1 else ps):
                    name = "copy%d-%s-%d.png" % (i, label, k)
                    if Image:
                        for target in [os.path.join(s.dir, name)] + ([os.path.join(out_dir, name)] if out_dir else []):
                            os.makedirs(os.path.dirname(target), exist_ok=True)
                            Image.open(p).convert("RGB").save(target)
                    picked.append(name)
        result["captures"] = picked[:40]
        result["stop"] = stop
        result["faults"] = {i: _faults(t) for i, t in texts.items() if _faults(t)}
        result["logs"] = [_relpath(c.log) for c in s.copies.values()]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    except Exception as e:      # noqa: BLE001
        result["error"] = str(e)[:400]
    finally:
        _finish(s, result, t0)
    return result


# ---- a tournament's bracket -------------------------------------------------------------------------

def _shrink_shots(folder):
    """The raw captures of a copy as small JPEGs; the .bmp files go (they are megabytes each)."""
    n = 0
    try:
        from PIL import Image
    except ImportError:
        Image = None
    for p in sorted(glob.glob(os.path.join(folder, "*.bmp"))):
        try:
            if Image:
                im = Image.open(p).convert("RGB")
                im.thumbnail((1280, 720))
                im.save(os.path.splitext(p)[0] + ".jpg", quality=82)
                n += 1
        except OSError:
            pass
        os.remove(p)
    return n


def bracket(players=4, watchers=0, timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False,
            extra_env=None, copy_env=None, fast_ko=600, winner=1, best_of=3, region="any", watch_how="0", watch_log=True, cases=False, rollback="off", rollback_modes=None):
    """A whole bracket through the game's TOURNAMENTS menu, on two local relays (eu and na) and a local account
    service: the host makes a double elimination through the web pages, everyone signs up and the host starts it.
    The players' hubs are on eu and na by turns; each copy enters every match of its own as PLAY MY MATCH does
    (RECOMP_TEST_TOURNAMENT_AUTO), so one side of a match has to move to the other relay. Knockouts at a step, side
    `winner` (0 or 1) wins every game: with 1 the losers' side wins the grand final, so the reset is played too.
    watchers: further copies that open the bracket and watch as WATCH LIVE does (RECOMP_TEST_TOURNAMENT_WATCH=watch_how:
    0 the first live match, late (or late:SECS) while a game is being played (since then), gone the room of a match that is over). watch_log False:
    the relays keep no log of a running fight, so who comes during one waits for the next.
    Checked: the tournament finished with a winner, every match entered and counted, a move between the relays, no
    copy left behind on a refusal; with cases (4 players): copy 3 leaves match 1 after a game and comes back, copy 2 never
    comes to match 2 until the host decides it for the one who waits, and the host presses "Play again" on match 3 after
    its first game, with both in the room; a watcher saw a fight, the set's result and came back to the bracket."""
    t0 = time.time()
    timeout = timeout or 2400
    s = copies.Session("bracket", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "bracket", "ok": False}
    shots = {}
    try:
        h = harness()
        acc_port = relay_port + 100
        base = "http://127.0.0.1:%d" % acc_port
        everyone = ["Copy %d" % i for i in range(players + watchers)]
        entrants = everyone[:players]
        tokens = s.accounts(acc_port, ["Host"] + everyone, extra=["-tournaments", "-social"])
        for k, name in enumerate(("eu", "na")):
            updates = os.path.join(s.dir, "updates-" + name)
            os.makedirs(updates, exist_ok=True)
            if not watch_log:       # the relays' switch: no log of the running fight, watchers see the next one
                open(os.path.join(updates, "late-watch-off"), "w").close()
            s.relay(relay_port + k, rollback=(rollback != "off"),
                    extra=["-updates-dir", updates, "-relay-name", name, "-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)] +
                    _rb_relay_extra(rollback, rollback_modes))
        steps = {}
        import datetime
        start = (datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(hours=2)).strftime("%Y-%m-%dT%H:%M")
        n = str(int(best_of))
        st, loc, text, _ = _web_form(base, tokens["Host"], "/tournaments/new?preset=tyf", "/tournaments/new",
                                     {"name": "Local Bracket Cup", "start": start, "region": region, "format": "double",
                                      "set_length": n, "top8_length": n, "gf_length": n, "gf_reset": "on"})
        steps["create"] = "%d %s" % (st, loc or text[:200])
        tid = loc.split("?")[0].rsplit("/", 1)[-1] if st == 303 and loc.startswith("/tournaments/") else ""
        if not tid.isdigit():
            raise RuntimeError("the tournament was not made: " + steps["create"])
        page = "/tournaments/" + tid
        for name in entrants:
            st, loc, text, _ = _web_form(base, tokens[name], page, "/signup")
            steps["signup " + name] = "%d %s" % (st, loc or text[:160])
        st, _, text = _web(base, "GET", page, tokens["Host"])
        rd = _FormReader()
        rd.feed(text)
        for act in sorted({f["action"] for f in rd.forms if "/entrants/" in f["action"]}):
            _web_form(base, tokens["Host"], page, act, {"status": "accepted"})

        def start_bracket():
            out = {}
            _, _, page_text = _web(base, "GET", page, tokens["Host"])
            if 'value="checkin"' in page_text:
                st, loc, text = _bracket_post(base, tokens["Host"], page, "checkin")
                out["checkin"] = "%d %s" % (st, loc or text[:160])
            st, loc, text = _bracket_post(base, tokens["Host"], page, "start")
            out["start"] = "%d %s" % (st, loc or text[:160])
            return out

        watch = WATCH + ["[TOURNAMENT] list:", "over, winner slot", "[NETPLAY] tournament"]
        # A through each fight's summary, in the short form: a script over 4095 characters or 32 anchors is no good
        presses = ",".join("@game.getmatchsummary(0%s,a:4:37:3:0.3" % ("#%d" % k if k > 1 else "") for k in range(1, 23))
        for i, name in enumerate(everyone):
            watcher = i >= players
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "lobby" if watcher else "tset", "RECOMP_NETPLAY_SERVER": ("eu", "na")[(i + watcher) % 2],
                "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_SERVER_NA": "127.0.0.1:%d" % (relay_port + 1),
                "RECOMP_NETPLAY_FIGHTER": str([55, 22, 30, 41][i % 4]),
                "RECOMP_NETPLAY_NAME": name,
                "RECOMP_ROLLBACK": _rb_env(rollback),
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                        "" if watcher else presses),
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[name],
                "RECOMP_TEST_OPEN_ONLINE": "1",
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": ("800" if watch_how.startswith("late") else "2500") if watcher else "6000",
            })
            env["RECOMP_TEST_TOURNAMENT_WATCH" if watcher else "RECOMP_TEST_TOURNAMENT_AUTO"] = watch_how if watcher else "1"
            if cases and i in (2, 3):
                env.update({"RECOMP_TEST_TOURNAMENT_SKIP": "2"} if i == 2 else {"RECOMP_TEST_TOURNAMENT_LEAVE": "1"})
            if fast_ko:
                env["RECOMP_TEST_KO_STEP"] = "%d,%d" % (int(fast_ko), int(winner))
            env.update(extra_env or {})
            env.update((copy_env or {}).get(i, {}))
            s.launch(i, env=env, core=2 + 2 * i, watch=watch)
            time.sleep(3)
        deadline = time.time() + timeout
        decided_at = 0
        stop, started, service, finished_at = None, False, {}, 0
        while time.time() < deadline:
            s.poll()
            cs = list(s.copies.values())
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                time.sleep(5)
                stop = "desync or gave up"
                break
            if not started and all(c.watch.count("[TOURNAMENT] list:") for c in cs):
                steps.update(start_bracket())       # everyone is in the hub and has read the list
                started = True
                if not steps["start"].startswith("303"):
                    stop = "the bracket did not start"
                    break
            for i in shots:
                _shrink_shots(shots[i])
            if started:
                st, _, text = _web(base, "GET", "/api/tournaments/" + tid, tokens["Host"])
                try:
                    service = json.loads(text)
                except ValueError:
                    service = {"error": "%d %s" % (st, text[:200])}
                by_id = {m.get("id"): m for m in service.get("matches") or []}
                if cases and "decide 2" not in steps and by_id.get(2, {}).get("state") == "live":
                    decided_at = decided_at or time.time()
                    if time.time() - decided_at > 25:       # copy 1 has waited alone for a while
                        st, loc, text = _bracket_post(base, tokens["Host"], page, "p1", match=2)
                        steps["decide 2"] = "%d %s" % (st, loc or text[:160])
                if cases and "again 3" not in steps and by_id.get(3, {}).get("state") == "live" and sum(by_id[3].get("score") or [0]) == 1:
                    st, loc, text = _bracket_post(base, tokens["Host"], page, "reopen", match=3)
                    steps["again 3"] = "%d %s" % (st, loc or text[:160])
                if str(service.get("status", service.get("state", ""))) == "finished":
                    finished_at = finished_at or time.time()
                    # the service counts the last set at its KO; the copies see it after the end scene and the summary,
                    # then the players and the watchers go back to the bracket
                    if time.time() - finished_at > 75:
                        stop = "done"
                        break
            time.sleep(2)
        else:
            stop = "timeout after %d s" % timeout
        s.poll()
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}

        def lines(i, *marks):
            return [l for l in texts[i].splitlines() if all(m in l for m in marks)]
        matches = service.get("matches") or []
        played = [m for m in matches if m.get("state") == "confirmed"]
        checks = {
            "started": started and steps.get("start", "").startswith("303"),
            "finished": bool(finished_at),
            "all_confirmed": bool(played) and all(m.get("state") in ("confirmed", "void", "bye") for m in matches),
            "moved_relays": sum(len(lines(i, "[TOURNAMENT] match", "moving to")) for i in range(players)) > 0,
            "entered": sum(len(lines(i, "[NETPLAY] tests: tournament set", " over, winner slot")) for i in range(players)) == 2 * len(played),
            "no_refusals": not any(lines(i, "[TOURNAMENT] match", "refused") for i in range(players)),
        }
        if cases:
            del checks["entered"]       # match 2 is not played, match 3 is entered twice
            checks["host_posts"] = steps.get("decide 2", "").startswith("303") and steps.get("again 3", "").startswith("303")
            checks["left_and_back"] = bool(lines(3, "tournament set 1: leaving in the middle")) and bool(lines(3, "tournament set 1 over, winner slot"))
            checks["waiting_player_told"] = bool(lines(1, "[TOURNAMENT] match 2: the host has decided it"))
            checks["played_again"] = all(len(lines(i, "tournament set 3 over, winner slot")) == 2 for i in range(4)
                                         if lines(i, "tournament set 3 over")) and any(lines(i, "tournament set 3 over") for i in range(4))
        for i in range(players, players + watchers):
            if watch_how == "gone":
                checks["watcher%d_told" % i] = bool(lines(i, "[TOURNAMENT] watch match", "refused", "This match is over"))
                continue
            if watch_how.startswith("late"):
                checks["watcher%d_late" % i] = bool(lines(i, "[TOURNAMENT] watch match", "in its room (phase 2)"))
                caught = [l.split("late watching: ", 1)[1][:170] for l in lines(i, "[NETPLAY] late watching: caught up")]
                result.setdefault("caught_up", {})[i] = caught + [l.split("late watching: ", 1)[1][:170] for l in lines(i, "late watching: given up")]
                checks["watcher%d_%s" % (i, "caught_up" if watch_log else "waited")] = bool(caught) == bool(watch_log)
            checks["watcher%d_in_room" % i] = bool(lines(i, "[TOURNAMENT] watch match", "in its room"))
            checks["watcher%d_saw_fight" % i] = bool(lines(i, "[NETPLAY] watching: the match's summary"))
            checks["watcher%d_back" % i] = bool(lines(i, "[TOURNAMENT] watch match", "back from its room"))
        result["setup"] = steps
        result["checks"] = checks
        result["matches"] = [{k: m.get(k) for k in ("id", "round", "label", "state", "p1", "p2", "names", "winner", "score", "relay") if k in m} for m in matches]
        result["status"] = {k: v for k, v in service.items() if k in ("status", "state", "winner", "placements", "error")}
        result["moves"] = {i: [l.split("[TOURNAMENT] ", 1)[-1][:110] for l in lines(i, "[TOURNAMENT]", "match ")][:40] for i in texts}
        result["stop"] = stop
        result["faults"] = {i: _faults(t) for i, t in texts.items() if _faults(t)}
        result["logs"] = [_relpath(c.log) for c in s.copies.values()]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    except Exception as e:      # noqa: BLE001
        result["error"] = str(e)[:400]
    finally:
        _finish(s, result, t0)
        for d in shots.values():
            _shrink_shots(d)
    return result


def _bracket_post(base, cookie, page, action, match=0):
    """A press of the host's /bracket form with this action (the page has one form an action), or of a match's
    (p1, p2, reopen)."""
    _, _, text = _web(base, "GET", page, cookie)
    rd = _FormReader()
    rd.feed(text)
    form = next((f for f in rd.forms if f["action"].endswith("/matches/%d" % match if match else "/bracket")), None)
    if not form:
        return 0, "", "no bracket form on the page"
    fields = [(k, v) for k, v in form["fields"] if k not in ("action", "confirm")] + [("action", action), ("confirm", "yes")]
    st, loc, text = _web(base, "POST", form["action"], cookie, fields)
    return st, loc, text


# ---- turf -----------------------------------------------------------------------------------------

TURF_VENUE = 6      # The Terror Dome (the Bronx): open at the start, a plain venue of the relay's pool
# after the battle: out of its room, then the TURF page with the new holder. The second leaveroom must find no
# room ("room_stays_left"): on 2026-11-08 the ROOM answering the last fight's OVER reached the fighters after their
# LEAVE and brought the room (and the battle screen) back. The fighters' LEAVE reaches the relay some 20-25 s after
# the knockout because their game is on the fight's results and Rematch until then (the steps wait for the
# online screens), not because the LEAVE is late.
_TURF_AFTER = "wait:5;ui:leaveroom;wait:6;ui:leaveroom;wait:4;ui:turf;wait:3;ui:turfsel=%d;wait:4;ui:turflog=%d;wait:3;log" % (TURF_VENUE, TURF_VENUE)
TURF_NET = [
    # the BXK Boss: both crews full (the ladder), then the hub's TURF WAR with A, the venue, CLAIM, RHR, A
    "wait:3;crew:Bronx Kings:BXK;wait:4;crewinvite:Copy 1;ladderwait:RHR:2;ladderwait:BXK:2;ui:close;ui:turfhub;wait:1;"
    "ui:pad=a;wait:4;ui:turfsel=%d;wait:3;ui:turflog=%d;ui:pad=a;wait:3;ui:turfpick=RHR;wait:2;ui:pad=a;wait:4;"
    "ui:turflog=%d;log;battledone;" % (TURF_VENUE, TURF_VENUE, TURF_VENUE) + _TURF_AFTER,
    "crewjoin;log;battledone;" + _TURF_AFTER,
    # the RHR Boss accepts the claim battle; afterwards its map must say why it may not challenge (protection)
    "wait:3;crew:Red Hook Riders:RHR;wait:4;crewinvite:Copy 3;battlewait;battleaccept;log;battledone;" + _TURF_AFTER,
    # an RHR member (copy 1 the BXK one): the page read-only; the losing crew's Boss: protection
    "crewjoin;log;battledone;" + _TURF_AFTER,
]
TURF_OFF_NET = "wait:10;ui:close;ui:turfhub;wait:3;log"


def _http(method, url, token=None, body=None):
    """(status, text) of a request to the local account service."""
    import urllib.error
    import urllib.request
    req = urllib.request.Request(url, method=method, data=body.encode() if body is not None else None)
    if token:
        req.add_header("Authorization", "Bearer " + token)
    if body is not None:
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")
    except Exception as e:      # noqa: BLE001
        return 0, str(e)


def _turf_venue(text, venue):
    """The fields of the map text's venue=<venue>|... line (docs/turf-war.md section 4), [] none."""
    for line in (text or "").splitlines():
        if line.startswith("venue=%d|" % venue):
            return line.split("=", 1)[1].split("|")
    return []


def turf(timeout=None, relay_port=27900, off=False, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
         out_dir=None, fast_ko=600, rollback="off", rollback_modes=None):
    """Turf War end to end (social stage 4): a local account service with Turf War on (-turf-switch with
    fresh_hours=0, -social -social-test-battles: crews of two play 2 v 2) and a relay that asks it; four copies
    in two crews of two (BXK: copies 0 and 1, RHR: 2 and 3, the first of each the Boss). Copy 0 opens TURF WAR
    from the hub with A, picks The Terror Dome (open), CLAIM, RHR, A (the page's POST); copy 2 accepts the crew
    battle, every copy joins it and fights it at that venue (knockout at a step); the relay reports it and the
    winner holds the venue: the map text (GET /api/turf?format=text), the turf events and each copy's TURF
    page after it. Then: RHR's Boss may not challenge again (why_not on its page and a 409 on the POST), RHR's
    member sees the page read-only. off: Turf War off, one copy: the hub hides TURF WAR, /api/turf is 404.
    out_dir: the chosen captures (the TURF page before and after, the crew picker, the battle) as PNG."""
    t0 = time.time()
    n = 1 if off else 4
    timeout = timeout or (300 if off else 1200)
    s = copies.Session("turf", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "turf" + (" off" if off else ""), "ok": False}
    shots = {}
    steps = [TURF_OFF_NET] if off else TURF_NET
    try:
        h = harness()
        acc_port = relay_port + 100
        names = ["Copy %d" % i for i in range(n)]
        flags = ["-social", "-social-test-battles"]
        if not off:
            switch = os.path.join(s.dir, "turf-enabled")
            with open(switch, "w") as f:
                f.write("fresh_hours=0\n")      # crews made a minute ago: their battle still counts
            flags += ["-turf-switch", switch]
        tokens = s.accounts(acc_port, names, extra=flags)
        s.relay(relay_port, rollback=(rollback != "off"),
                extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)] + _rb_relay_extra(rollback, rollback_modes))
        watch = WATCH + ["[SOCIAL-TEST] step", "[SOCIAL-UI] turf", "[ONLINE] turf", "[NETPLAY] crew battle"]
        for i in range(n):
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "crew", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_FIGHTER": str([55, 22, 9, 31][i]),
                "RECOMP_NETPLAY_NAME": names[i],
                "RECOMP_ROLLBACK": _rb_env(rollback),
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], crew_tail(3, i >= 2)),
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                "RECOMP_SOCIAL": "on",
                "RECOMP_TEST_OPEN_ONLINE": "1",
                "RECOMP_TEST_SOCIAL": steps[i],
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": "1500",
            })
            if fast_ko:
                env["RECOMP_TEST_KO_STEP"] = "%d,0" % int(fast_ko)
            env.update(extra_env or {})
            s.launch(i, env=env, core=2 + 2 * i, watch=watch)
            time.sleep(3)
        deadline = time.time() + timeout
        stop = None
        while time.time() < deadline:
            s.poll()
            cs = list(s.copies.values())
            if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                stop = "a copy crashed or exited"
                break
            if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                time.sleep(5)
                stop = "desync or gave up"
                break
            if all(c.watch.count("[SOCIAL-TEST] step") >= len(steps[c.index].split(";")) for c in cs):
                stop = "done"
                break
            time.sleep(1)
        else:
            stop = "timeout after %d s" % timeout
        time.sleep(3)
        s.poll()
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}

        def lines(i, mark):
            return [l for l in texts[i].splitlines() if mark in l]

        def venue_log(i):       # the copy's last turflog line for the venue
            return (lines(i, "[SOCIAL-UI] turf venue %d " % TURF_VENUE) or [""])[-1]
        api = "http://127.0.0.1:%d" % acc_port
        if off:
            status, body = _http("GET", api + "/api/turf?format=text")
            checks = {
                "service_404": status == 404,
                "game_off": bool(lines(0, "[ONLINE] turf map: off (HTTP 404)")),
                "hub_hidden": bool(lines(0, "[SOCIAL-UI] turf: hub entry hidden")) and not lines(0, "hub entry shown"),
            }
            result["api"] = "HTTP %d" % status
        else:
            status, public = _http("GET", api + "/api/turf?format=text")
            pub = _turf_venue(public, TURF_VENUE)
            winner = pub[5] if len(pub) > 5 else ""
            lb, lm = (0, 1) if winner == "RHR" else (2, 3)     # the losing crew's Boss and member
            _, rhr_map = _http("GET", api + "/api/turf?format=text", tokens[names[lb]])
            rhr = _turf_venue(rhr_map, TURF_VENUE)
            post_status, post_body = _http("POST", api + "/api/turf/challenge", tokens[names[lb]], json.dumps({"venue": TURF_VENUE}))
            _, ev = _http("GET", "http://127.0.0.1:%d/internal/turf/events?after=0&n=50" % (acc_port + 1))
            try:
                events = json.loads(ev).get("events") or []
            except ValueError:
                events = []
            kinds = [e.get("kind") for e in events]
            before = lines(0, "[SOCIAL-UI] turf venue %d " % TURF_VENUE)[:1]
            results = {i: (lines(i, "result: winner") or [""])[-1] for i in texts}
            checks = {
                "hub_entry": bool(lines(0, "[SOCIAL-UI] turf: hub entry shown")),
                "page_map": bool(lines(0, "[ONLINE] turf map: season")) and bool(before) and "owner 0 []" in before[0]
                            and "officer 1" in before[0] and "CLAIM: PICK A CREW" in before[0],
                "picker_rhr": bool(lines(0, "[SOCIAL-UI] turf: picker up, crews [RHR")),
                "claim_posted": any('/api/turf/challenge {"venue":%d,"crew":' % TURF_VENUE in l and "-> HTTP 200" in l
                                    for l in lines(0, "[ONLINE] turf: POST")),
                "all_joined": all(lines(i, "joining its room") for i in texts),
                "battle_over": all(any("state 2" in l for l in lines(i, "[NETPLAY] crew battle")) for i in texts),
                "result_in_games": all("result: winner" in results[i] for i in texts),
                "map_holder": status == 200 and winner in ("BXK", "RHR") and len(pub) > 8 and pub[8] != "0",
                "claimed_event": "claimed" in kinds,
                # every copy still on the online screens after the battle (some go on into the game's own menus
                # with the pad script, where the ui: steps time out) shows the holder; both Bosses always do
                "pages_show_holder": bool(winner) and all(("[%s]" % winner) in venue_log(i) for i in range(4) if venue_log(i))
                                     and all(venue_log(i) for i in (0, 2)),
                "protection_why": len(rhr) > 19 and rhr[18] == "0" and ("protected" in rhr[19] or "again from" in rhr[19]) and "can 0" in venue_log(lb)
                                  and "actions []" in venue_log(lb) and rhr[19].lower() in venue_log(lb).lower(),
                "protection_post": post_status == 409,
                # left once, out for good: every copy's later leaveroom finds no room (no stale ROOM brought it back)
                "room_stays_left": all(len(lines(i, "[SOCIAL-UI] leaveroom: ")) >= 2 and
                                       lines(i, "[SOCIAL-UI] leaveroom: ")[-1].endswith("not in a room") for i in texts),
                "member_readonly": any(venue_log(i) for i in (1, 3)) and
                                   all("officer 0" in venue_log(i) and "actions []" in venue_log(i) for i in (1, 3) if venue_log(i))
                                   and ("Boss or a Lieutenant" in venue_log(lm) or not venue_log(lm)),
            }
            result["map"] = "|".join(pub[:11])
            result["loser_boss"] = "copy %d" % lb
            result["loser_why"] = rhr[19] if len(rhr) > 19 else None
            result["loser_post"] = "HTTP %d %s" % (post_status, post_body.strip()[:140])
            result["events"] = [e.get("text", "")[:140] for e in events]
            result["results"] = {i: results[i].split("] ", 1)[-1][:200] for i in results}
            result["venue_logs"] = {i: venue_log(i).split("] ", 1)[-1][:260] for i in range(4)}
        result["checks"] = checks
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        want = ("turf", "turf-claim", "crewbattle", "crewbattle-over", "plain")
        for i, d in shots.items():
            last = {}
            for p in sorted(glob.glob(os.path.join(d, "*.bmp"))):
                base = os.path.splitext(os.path.basename(p))[0]
                label = base.split("-", 1)[1] if "-" in base else "plain"
                if label in want and (label != "plain" or off):
                    last[label] = p
                    if label == "turf":
                        last.setdefault("turf-first", p)
            for label, p in sorted(last.items()):
                name = "copy%d-%s.png" % (i, label)
                if Image:
                    for target in [os.path.join(s.dir, name)] + ([os.path.join(out_dir, name)] if out_dir else []):
                        os.makedirs(os.path.dirname(target), exist_ok=True)
                        Image.open(p).convert("RGB").save(target)
                picked.append(name)
        if not off:     # the TURF page captured after the battle (the new holder), on the Boss and on a member
            def after(i):
                names = [os.path.basename(p) for p in sorted(glob.glob(os.path.join(shots[i], "*.bmp")))]
                fight = [k for k, b in enumerate(names) if "crewbattle" in b or "fightchat" in b or "versus" in b]
                return any(b.endswith("-turf.bmp") and k > (fight[-1] if fight else -1) for k, b in enumerate(names))
            result["turf_page_after"] = {i: after(i) for i in range(4)}
            checks["turf_page_after"] = any(result["turf_page_after"].values())
        result["captures"] = picked
        result["stop"] = stop
        result["faults"] = {i: _faults(t) for i, t in texts.items() if _faults(t)}
        result["logs"] = [_relpath(c.log) for c in s.copies.values()]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    finally:
        _finish(s, result, t0)
    return result


# ---- offline --------------------------------------------------------------------------------------

REWARDS = "[FUNCCALL] Game.UpdateMatchRewardsPoints()"      # a fight's reward screen, accepted: that fight is finished


def offline_refuses(matches, fast_ko, summary=True):
    """Why offline cannot play so many fights in a row, None when it can."""
    if matches < 1:
        return "matches %d: at least 1" % matches
    if matches > 1 and not (fast_ko and summary):
        return ("matches %d needs a fast KO and the summary: Rematch comes after the reward screen, which shows only when "
                "the first fighter wins" % matches)
    return None


def offline(type=0, venue=1, f0=55, f1=22, cpu=True, bot=None, fast_ko=600, turbo=False, timeout=420,
            extra_env=None, lock_timeout=None, log=None, fixture=None, keep_roots=False, summary=True,
            shots_every=0, shots_from=6, matches=1):
    """One match from the main menu by automatch: type (0 One on One, 1 Tag, 2/3 FFA), venue (feID),
    fighters f0/f1 (fighter.xml IDs), the second one a CPU unless cpu=False (then the bot or a second
    virtual pad plays it). fast_ko: the knockout step (0: fight it out). Ends after the summary.
    shots_from: the first fight capture this many seconds after the match starts (the start countdown
    is over by 6 s; 0.5 catches its 3). matches: more than 1 plays Rematches from the results menu (the first
    fighter has to win: a lost match shows no reward screen); the result is the first match's, and fewer
    finished fights than asked for are a failure."""
    refused = offline_refuses(matches, fast_ko, summary)
    if refused:
        raise ValueError(refused)
    t0 = time.time()
    s = copies.Session("offline", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "offline", "ok": False,
              "params": {"type": type, "venue": venue, "f0": f0, "f1": f1, "cpu": cpu, "bot": bot,
                         "fast_ko": fast_ko, "turbo": turbo}}
    shots = []
    try:
        h = harness()
        spec = "type=%d,venue=%d,f0=%d,p0=0,f1=%d,p1=%d" % (type, venue, f0, f1, -1 if cpu else 1)
        stages = ["getscreeninfo(intmain/mainmenu=lt@0.5"]
        tail = [] if bot else [h.FIGHT_TAIL]
        if summary:
            tail.append(h.raw_stages(["game.getmatchsummary(=a@4+3x12"]))
        if matches > 1:
            tail = [rematch_tail(matches, False)]
        # a first-time help card holds a fight's start until A; without presses in the fight a rematch stood there
        env = {"RECOMP_TEST_HELP_CARDS_SEEN": "1"} if matches > 1 else {}
        env.update({"RECOMP_AUTOMATCH": spec, "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                    "RECOMP_PAD_SCRIPT": h.build_pad_script(stages, ",".join(tail))})
        if not cpu:
            env.update(VIRTUAL_PAD_ENV)
            env["RECOMP_INPUT_VIRTUAL_PADS"] = "2"
            if bot:
                env["RECOMP_TEST_BOT_SLOTS"] = "0,1"
        if fast_ko:
            env["RECOMP_TEST_KO_STEP"] = "%d,0" % int(fast_ko)
        env.update(_bot_env(bot))
        if turbo:
            env.update(TURBO_ENV)
        env.update(extra_env or {})
        c = s.launch(0, env=env, watch=WATCH, fixture=fixture)
        deadline = time.time() + timeout
        shot_at = None
        done_at = None
        while time.time() < deadline and c.alive():
            s.poll()
            w = c.watch
            if w.count("[CRASH]") or w.count("[WATCHDOG]"):
                time.sleep(2)
                break
            if shot_at is None and w.count('"event":"match_start"'):
                shot_at = time.time() + shots_from
            if shot_at and time.time() >= shot_at and not shots:
                _png(s, 0, "fight", shots)
                if shots_every:
                    shot_at = time.time() + shots_every
            elif shots_every and shot_at and time.time() >= shot_at and done_at is None:
                _png(s, 0, "fight-%02d" % len(shots), shots)     # FFNY Studio: a series through the fight
                shot_at = time.time() + shots_every
            if done_at is None and (w.count(REWARDS) >= matches or
                                    (not summary and w.count('"event":"match_over"'))):
                done_at = time.time() + 2
            if done_at and time.time() >= done_at:
                break
            time.sleep(0.5)
        if c.alive():
            _png(s, 0, "end", shots)
        s.poll()
        w = c.watch
        text = logparse.read_text(c.log)
        o = logparse.offline_summary(text)
        problems = []
        if not o["started"]:
            problems.append("the match never started (screens: %s)" % ", ".join(
                logparse.analyze_copy(text)["screens"]))
        elif not o["result"]:
            problems.append("no result")
        if summary and o["result"] and not o["rewards"]:
            problems.append("summary not accepted (no UpdateMatchRewardsPoints)")
        if matches > 1:
            finished = text.count(REWARDS)
            result["fights"] = {"asked": matches, "finished": finished}
            if finished < matches:
                problems.append("only %d of %d fights finished" % (finished, matches))
        if o["crashes"]:
            problems += [cr[0] for cr in o["crashes"]]
        if not c.alive() and c.proc.returncode not in (None, 1) and not o["crashes"]:
            problems.append("exited with %s" % c.proc.returncode)
        hits = {str(k): v for k, v in sorted(o["hits"].items())}
        result.update({
            "ok": not problems,
            "times_s": {"menu": w.first.get(MAIN_MENU), "start_game": w.first.get("[AUTOMATCH] Game.StartGame()"),
                        "fight": w.first.get('"event":"match_start"'), "result": w.first.get('"event":"result"'),
                        "summary_done": w.first.get("[FUNCCALL] Game.UpdateMatchRewardsPoints()")},
            "fight": {"characters": o["fighters"], "hits": hits, "result": o["result"], "fight_s": o["fight_s"],
                      "ko": o["ko"], "summary_cids": o["summary_cids"], "rewards": o["rewards"], "bot": o["bot"]},
            "problems": problems, "log": _relpath(c.log), "shots": shots,
        })
    finally:
        _finish(s, result, t0)
    return result


# ---- online ---------------------------------------------------------------------------------------

def online_tail(matches, per, p2, last_presses=12):
    """Pad presses for N room matches: fight presses from each StartGame, A through each summary
    (anchored on the Nth GetMatchSummary(0): the summary asks once per fighter, `per` calls a match in
    One on One and King of the Hill, three or four in 3-Way, Free for All and Team, and only the one
    for fighter 0 counts the matches whatever the room's size), the last match's summary included."""
    del per     # kept for callers; the fighter-0 anchor needs no count of fighters
    h = harness()
    fight = h.FIGHT_TAIL.replace("right:", "left:") if p2 else h.FIGHT_TAIL
    parts = [fight]
    for m in range(1, matches + 1):
        nth = "#%d" % m if m > 1 else ""
        # The last match's presses can be fewer (turf: 12 ran on past the results into the hub's QUICK MATCH).
        presses = last_presses if m == matches else 12
        parts.append(h.raw_stages(["game.getmatchsummary(0%s=a@4+3x%d" % (nth, presses)]))
        if m < matches:
            parts.append(fight.replace("@game.startgame(", "@game.startgame(#%d" % (m + 1)))
    return ",".join(parts)


def towers_tail(matches):
    """online_tail for the solo towers: the A presses after each floor's summary end on the next match-type menu
    (battle/cmtype#m, which every won floor's Game.Quit opens under the climb window). The presses go into the
    game's report, past the overlay's input hold: one that reached that menu as the tower's automatch began opened
    options/battleID.swf under the fight's load and crashed it in sub_00142D20 (logs/dj/20261121-194009-towers,
    the signed-in phase; the b105 "floor 2 not started" flake). A player's pad is held while the window is up."""
    h = harness()
    fight = h.FIGHT_TAIL
    parts = [fight]
    for m in range(1, matches + 1):
        nth = "#%d" % m if m > 1 else ""
        parts.append(h.raw_stages(["game.getmatchsummary(0%s=a@4+3x12" % nth]))
        parts.append("@getscreeninfo(battle/cmtype%s" % nth)
        if m < matches:
            parts.append(fight.replace("@game.startgame(", "@game.startgame(#%d" % (m + 1)))
    return ",".join(parts)


def crew_tail(fights, p2):
    """Pad presses for a crew battle's fights (turf): crew battles run King of the Hill style, so a copy fights
    0, 1 or 2 times and online_tail's count of matches is off. After the Nth fight an A every 3 s on each of
    its screens, anchored on the screen (the summary, the rewards, the save, the tips): an entry is over once
    any later anchor is reached (usb_gamepad.c), so the next screen ends the presses of the one before, and the
    Nth Game.Quit (the tips' A back to the online screens, after every fight, the King's too) those of the
    tips. A copy out of the battle never reaches the next StartGame, so nothing presses after its Quit.
    The first Quit closing everything left the King on its second summary (20261108-085153-turf). online_tail's 12 timed A's
    after the summary ran on past the Quit into the hub's QUICK MATCH and a quick room
    (logs/dj/20261108-070806-turf: room_stays_left, pages_show_holder).
    Build 68 takes a King who sits on the Rematch menu off it after 15 s (netplay.c hill_results_tick) through the
    Rematch path, with no tips and no Game.Quit() the script sees, so the Nth tips and Quit anchors of every later
    fight came one fight late, and the last fight's presses, ended by anchors that never came, ran on past the room
    into the hub (QUICK MATCH rooms in logs/dj/20261109-231233-turf, the match-type menu and a room again in
    20261109-233542-turf: room_stays_left). Now each fight's presses after its summary are one A every 3 s,
    from the Nth summary (every fought fight has one, whichever way it is left) to the Nth
    "netplay.hill-back" event, which netplay.c notes once per fought fight when the game is back from its
    results: no A reaches the online screens after a fight."""
    h = harness()
    fight = h.FIGHT_TAIL.replace("right:", "left:") if p2 else h.FIGHT_TAIL
    parts = []
    for k in range(1, fights + 1):
        nth = "#%d" % k if k > 1 else ""
        parts.append(fight.replace("@game.startgame(", "@game.startgame(%s" % nth))
        parts.append("@game.getmatchsummary(0%s,a:4:120:3:0.3" % nth)
        parts.append("@netplay.hill-back%s" % nth)
    return ",".join(parts)


def _save_files(root):
    """{relative path: SHA-256} of a data root's save area, without the cache partitions' images."""
    import hashlib
    out = {}
    save = os.path.join(root, "save")
    for d, _, files in os.walk(save):
        for f in files:
            p = os.path.join(d, f)
            if f.lower().startswith("partition") and os.path.getsize(p) > 1 << 20:
                continue
            with open(p, "rb") as fh:
                out[os.path.relpath(p, save)] = hashlib.sha256(fh.read()).hexdigest()
    return out


# Draft sets: the log line of a step (netplay.c on_draft) -> the name of its capture
DRAFT_SHOTS = {"[NETPLAY] draft: game 1 step 1 turn": "draft-ban", "[NETPLAY] draft: game 1 step 2 turn": "draft-strike",
               "[NETPLAY] draft: game 1 step 3 turn": "draft-blind", "[NETPLAY] draft: game 1 step 8 turn": "draft-reveal",
               "[NETPLAY] draft: game 2 step 4 turn": "draft-venue-ban", "[NETPLAY] draft: game 2 step 7 turn": "draft-counterpick"}


def _created_room(s, i, timeout, pad=""):
    """The code of the room copy i opened (RECOMP_TEST_CREATE_ROOM), once its log names it and its overlay pad script
    (RECOMP_TEST_OVERLAY_PAD, `pad`) is through: nobody joins while it changes the room's settings."""
    until = time.time() + timeout
    while time.time() < until:
        s.poll()
        text = logparse.read_text(s.copies[i].log)
        m = re.search(r"\[NETPLAY\] tests: room (\w{6}) created", text)
        if m and text.count("[UI] test pad: ") >= len(pad):
            return m.group(1)
        if not s.copies[i].alive():
            break
        time.sleep(0.5)
    raise RuntimeError("copy %d opened no room (or did not finish its pad script) within %d s" % (i, timeout))


def room_venues_check(logs, relay_log, want, problems):
    """build 110: a room on a CUSTOM venue list: the votes' candidates (the relay's log) and the venue of every START."""
    rtext = logparse.read_text(relay_log) if os.path.isfile(relay_log) else ""
    votes = [[int(v) for v in re.findall(r"\d+", m)] for m in re.findall(r"voting \(\d+ candidates: \[([\d ]*)\]", rtext)]
    hill = [int(v) for v in re.findall(r"koth: fight venue=(\d+)", rtext)]      # the hill: no vote, the relay draws it
    out = {"want": want, "candidates": votes, "hill": hill, "venues": {}}
    if not votes and not hill:
        problems.append("room venues: no vote in the relay's log")
    if not set(hill) <= set(want):
        problems.append("room venues: the hill drew %s, not %s" % (hill, want))
    for v in votes:
        if not set(v) <= set(want) or len(v) != min(3, len(want)):
            problems.append("room venues: a vote offered %s, not %s" % (v, want))
    for i, path in logs.items():
        text = logparse.read_text(path)
        out["venues"][str(i)] = played = [int(v) for v in re.findall(r"\[NETPLAY\] START: [^\n]*?venue (\d+)", text)]
        if not played or not set(played) <= set(want):
            problems.append("room venues: copy %d played at %s, not %s" % (i, played, want))
    return out


def online(matches=3, mode="1v1", players=2, fighters=None, rollback="off", fast_ko=600, ko_winner=None,
           bot=None, timeout=None, relay_port=27900, base_core=2, keep_going=False, extra_env=None,
           lock_timeout=None, log=None, require_hits=False, stall=300, keep_roots=False, quick=None,
           created=False, cp_records=None, rematch=False, venues=None, cp_pick=None, cp_names=None,
           more_shots=False, spectators=0, copy_env=None, fixtures=None, ranked=None, rollback_modes=None,
           rollback_max_ping=None, leave=None, spectate_after=0, spectate_delay=0, maintenance=0, cpu_level=None,
           linger=None, reports=False, fighter_rules=None, max_ping=None, banned_tier=None, room_menu=None,
           results_leave=None, hill_pick=None, hill_idle=None, password=False, social=False, drop_downlink=None, cut=None,
           cut_expect="resume", room_venues=None, eight=None):
    """mode "8ffa" / "8team" with players 2..8: an 8-way fight, the places no copy has are computer fighters (a quick room
    of eight). eight "fighters,fill,cpu mask" (e.g. "6,1,0x20"): copy 0 opens a private room with those settings instead
    and the others join it by its code.
    mode "team" with players 2 or 3 (build 113): the quick room is a Team room for that many, the other places are CPU
    partners (relay team_cpu.go); the result's `team_cpu` (team_cpu_check) says per copy what its STARTs filled.
    room_venues (build 110): "4,14,21": no quick match; copy 0 opens a private room by CREATE A ROOM's own settings on
    that remembered CUSTOM list (RECOMP_TEST_CREATE_ROOM, RECOMP_ROOM_VENUES) and the other copies, started once it is
    there, join it by its code. Every vote's candidates (relay log) and every match's venue must be on the list
    (room_venues_check, the result's `room_venues`). The list is what is expected: with RECOMP_ROOM_VENUES@0= (empty) in
    the environment and a RECOMP_TEST_OVERLAY_PAD for copy 0, that script makes the choice in the room's own settings.
    social (build 92): a local account service with -social and test accounts "Copy N" (not ranked): the relay knows the
    copies' accounts (their room chat lines carry them) and the chat window's lists are on; copy_env can drive the chat
    window (RECOMP_TEST_SOCIAL_UI) and the room chat (RECOMP_TEST_ROOM_CHAT). See mute().
    password (sign-in without Discord): a local account service with -password; copy N makes the account PwCopyN
    with a username and password through its own sign-in code (RECOMP_TEST_PASSWORD; copy 1 signs in to an account
    made over HTTP first, so both create and sign-in run), and the room's matches are reported as those accounts.
    The result's `password` says what the service's file holds afterwards (the accounts, no Discord ids, Argon2id
    hashes, the matches counted, no password in the file or its log).
    room_menu (build 73, King of the Hill or FFA rotation): "COPY@K:F", copy COPY presses START on the results of
    its K-th fight (RECOMP_TEST_HILL_ROOM) and so goes to the room screen, where it picks fighter F (default 7);
    results_leave: "COPY@K", copy COPY holds START on the results of its K-th fight and leaves the room
    (RECOMP_TEST_HILL_LEAVE). The result's `room_menu` says what each did: the room screen reached, the pick in the
    copy's next fight and in the others' STARTs, no START for the leaver after it left, the others fighting on, and
    the gaps from a fight's decision to the next fight (no longer than HILL_GAP_LIMIT: the room keeps rotating).
    The copy's results strip and its room screen are captured (results-strip-copyN, room-menu-copyN).
    hill_pick (build 76): "COPY@K:F", copy COPY picks fighter F on the room screen it comes back to after its K-th
    fight (RECOMP_TEST_HILL_PICK; with linger the results leave by themselves); hill_idle: "COPY@K", copy COPY never
    readies from its K-th call on (RECOMP_TEST_HILL_IDLE). The result's `ready_up` (hill_ready_check) says per copy
    how often it came back to the room screen, whether anything readied it by itself, the relay's ready times
    after fights, the pick in the next START and the idle copy's skips.
    reports (build 68): a local account service with test accounts (not ranked) keeps the copies' F9 reports in
    <session>/reports; the result's `bug_reports` lists them (files, note.txt). With RECOMP_TEST_REPORT_NOTE in a
    copy's environment the run waits, after the matches, up to 45 s for that copy's note after the match to be sent.
    linger: King of the Hill or FFA rotation, the index of a copy with no presses after the main menu: it sits on
    each fight's results (summary page 1) until the game takes it off them (netplay.c hill_results_tick). The
    result's `hill_gaps` lists per copy the seconds from its last fight's decision to the next one under way.
    fighter_rules: "all", "nobanned", "nocreated" or "stock" (build 68): the room's host sets its FIGHTER RULES
    (RECOMP_TEST_FIGHTER_RULES); max_ping: MS, its MAX PING (RECOMP_TEST_MAX_PING); banned_tier: fighter IDs, the
    relay's <updates-dir>/banned-tier.txt. The result's `rules` lists, per copy, the fighters its STARTs named and
    the fighters the room blocked; a START naming a blocked fighter is a problem.
    cpu_level: "easy", "normal" or "hard" (build 67): the room's host sets its CPU level (RECOMP_TEST_CPU_LEVEL);
    the result's `cpu` says, per copy, the level its STARTs named and how often a fight ended with only CPU
    fighters left. maintenance: SECS, the relay's restart countdown from the start (<updates-dir>/maintenance "SECS Server
    update"): the relay holds every new fight; the file goes SECS + 5 s later (the restart that never comes),
    and the matches then run. Every copy must log the countdown, and copy 0 opens its online screens
    (RECOMP_TEST_OPEN_ONLINE) and captures them every 3 s into <session>/maint (the banner, the vote's HELD).
    leave: "N@STEP": copy N leaves the room at fight step STEP of the first match (RECOMP_TEST_LEAVE_STEP) and
    plays on offline; the run is done once the other copies are, it is left out of the match checks, and
    each other copy must go on in lockstep with its port at rest (P_GONE) when two or more stay.
    rollback: "off", "on" (every copy opts in, the relay allows it) or "mandatory" (build 52, rollback
    everywhere: the relay -rollback -rollback-modes <rollback_modes or all>, the copies RECOMP_ROLLBACK=server,
    so only the relay's mode mask makes a match roll back). copy_env: {copy index: {NAME: VALUE}}, extra variables for one copy only; fixtures: per copy a save
    fixture folder ('' none), so the copies' save areas can differ as two players' PCs do.
    created: the relay plays created fighters (relay -created); cp_records: per copy the profile dumps or
    user ID saves (RECOMP_CP_RECORD; several separated by ';', newest first; '' none), for fighter 99;
    cp_pick: per copy which of them it plays (RECOMP_CP_PICK, an index; '' the newest); cp_names: per copy
    the online names of its records, ';' between them in the same order ('' the user ID; RECOMP_CP_NAMES).
    more_shots: besides each copy's fight in match 1, its versus screen and its results screen. The result's `save_written` lists, per copy,
    the save files a run changed (the cache partitions left out). rematch: every match after the first is
    a Rematch from the results menu instead of a new room match. venues: "26" or "1,6": every vote
    offers these in turn (relay -test-venues). spectators: that many more copies watch the players' room
    (RECOMP_NETPLAY=spectate, docs/research/spectator-mode.md); the players ready only once they are in it,
    and every match is checked on them as on the players (checksums, winners, summary). spectate_after: N,
    the spectators start only once copy 0 has finished match N (its rewards), so they come while the
    players' match runs (with rematch: on the results or in the next fight) and the players do not wait
    for them; each must then watch at least one later fight, checked against the players' fight with the
    same id (late_spectators in the result); spectate_delay: that many seconds later still (into the
    next fight), or without spectate_after that many seconds after the first match started. ranked: "classic" or
    "open" (or "classic,open"): a ranked set instead of a quick match, against a local account service
    (accounts -ranked -test-accounts) the relay asks (-accounts-internal); the copies sign in with its test
    sessions, queue (RECOMP_NETPLAY=ranked, RECOMP_TEST_RANKED_MODES), accept and play the set's games.
    ranked "draft": a Draft set; the copies make legal choices in its pick and ban (RECOMP_TEST_DRAFT=auto),
    and each copy's draft pages are captured (game 1's bans, its blind pick, game 2's venue ban and picks)."""
    t0 = time.time()
    mode = mode.lower()
    if mode not in MODES:
        raise ValueError("mode: " + ", ".join(MODES))
    qtype, per = MODES[mode]
    # FFA rotation: three to eight copies; with five or more four fight and the others wait their turn
    players = max(2, min(10 if mode == "koth" else 8 if mode == "ffarot" or mode in EIGHT else 4, int(players)))
    if mode == "ffarot":
        players = max(3, players)
    # a copy that sits out a fight counts its matches apart from the others: the test knockout's
    # alternating winner would differ between the fighters, so slot 0 (the first fighter) wins
    rot_wait = mode == "ffarot" and players > 4
    leaver = None
    if leave:
        who, _, step = str(leave).partition("@")
        leaver = (int(who), int(step or 300))
    menu_copy = results_leaver = None
    if room_menu:
        who, _, rest = str(room_menu).partition("@")
        k, _, pick = rest.partition(":")
        menu_copy = (int(who), int(k or 1), int(pick or 7))
    if results_leave:
        who, _, k = str(results_leave).partition("@")
        results_leaver = (int(who), int(k or 1))
    fighters = list(fighters or ([55, 22, 9, 31, 64, 7, 11, 30] if mode in EIGHT else [55, 22, 9, 31]))
    timeout = timeout or (180 + 240 * matches * (1 if fast_ko or bot else 3))
    winner = ko_winner or ("0" if mode == "koth" or rot_wait else "alt")
    s = copies.Session("online", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    rot_relay_log = None
    result = {"scenario": "online", "ok": False,
              "params": {"matches": matches, "mode": mode, "players": players, "fighters": fighters[:players],
                         "rollback": rollback, "fast_ko": fast_ko, "bot": bot, "spectators": spectators,
                         "spectate_after": spectate_after, "spectate_delay": spectate_delay}}
    if room_menu or results_leave:
        result["params"].update({"room_menu": room_menu, "results_leave": results_leave})
    pick_copy = idle_copy = None
    if hill_pick:
        who, _, rest = str(hill_pick).partition("@")
        k, _, f = rest.partition(":")
        pick_copy = (int(who), int(k or 1), int(f or 7))
    if hill_idle:
        who, _, k = str(hill_idle).partition("@")
        idle_copy = (int(who), int(k or 1))
    if eight:
        result["params"]["eight"] = eight
    if room_venues:
        room_venues = [int(v) for v in str(room_venues).split(",") if v.strip()]
        result["params"]["room_venues"] = room_venues
    if hill_pick or hill_idle:
        result["params"].update({"hill_pick": hill_pick, "hill_idle": hill_idle})
    shots, problems = [], []
    stop_reason = None
    logs = {}
    try:
        relay_extra = (["-created"] if created else []) + (["-test-venues", str(venues)] if venues else [])
        # DJ_RELAY_ARGS (tests): more relay flags, space-separated (Run the Streets: "-rts-open")
        relay_extra += os.environ.get("DJ_RELAY_ARGS", "").split()
        if drop_downlink:       # build 109: the forced stall, one copy's downlink cut by the relay (stall_check)
            relay_extra += ["-test-drop-downlink", str(drop_downlink)]
            result["params"]["drop_downlink"] = str(drop_downlink)
        cutter = None
        if cut:                 # build 110: the fight resume, one copy's connection cut (resume_check)
            who, _, spec = str(cut).partition("@")
            cutter = (int(who), spec)
            result["params"].update({"cut": str(cut), "cut_expect": cut_expect})
        if rollback_max_ping:   # build 54: the relay's rollback ping limit (else the game's default)
            relay_extra += ["-rollback-max-ping", str(int(rollback_max_ping))]
            result["params"]["rollback_max_ping"] = int(rollback_max_ping)
        tokens = {}
        note_copies = []
        pw_secrets = {}
        if password:
            acc_port = relay_port + 100
            s.accounts(acc_port, [], extra=["-password", "-official-ua", "FFNY-Online-Launcher/"])
            relay_extra += ["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)]
            pw_secrets = {i: "pw-e2e secret %d %d" % (i, int(time.time()) % 100000) for i in range(players)}
            import urllib.request
            for i in range(1, players):     # made over HTTP: these copies sign in, copy 0 makes its own
                req = urllib.request.Request("http://127.0.0.1:%d/auth/password/create" % acc_port, method="POST",
                                             data=json.dumps({"username": "PwCopy%d" % i, "password": pw_secrets[i]}).encode(),
                                             headers={"Content-Type": "application/json",
                                                      "User-Agent": "FFNY-Online-Launcher/1"})
                urllib.request.urlopen(req, timeout=10).read()
            result["params"]["password"] = True
        if ranked or reports or social:
            acc_port = relay_port + 100
            tokens = s.accounts(acc_port, ["Copy %d" % i for i in range(players)], extra=["-social"] if social else [])
            relay_extra += ["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)]
            if ranked:
                result["params"]["ranked"] = ranked
            elif social:
                result["params"]["social"] = True
            else:
                result["params"]["reports"] = True
        maint_timer = None
        if banned_tier is not None:     # build 68: the relay's banned tier (room FIGHTER RULES)
            updates = os.path.join(s.dir, "updates")
            os.makedirs(updates, exist_ok=True)
            with open(os.path.join(updates, "banned-tier.txt"), "w") as f:
                f.write("".join("%d\n" % int(x) for x in banned_tier))
            relay_extra += ["-updates-dir", updates]
            result["params"]["banned_tier"] = [int(x) for x in banned_tier]
        if maintenance:     # build 64: the relay's restart countdown holds every new fight until the file goes
            updates = os.path.join(s.dir, "updates")
            os.makedirs(updates, exist_ok=True)
            maint_file = os.path.join(updates, "maintenance")
            with open(maint_file, "w") as f:
                f.write("%d Server update" % int(maintenance))
            if "-updates-dir" not in relay_extra:
                relay_extra += ["-updates-dir", updates]
            result["params"]["maintenance"] = int(maintenance)
            def end_maintenance():
                try:
                    os.remove(maint_file)
                except OSError:
                    pass
            maint_timer = threading.Timer(int(maintenance) + 5, end_maintenance)
            maint_timer.daemon = True
            maint_timer.start()
            timeout += int(maintenance) + 5
        if rollback == "first":
            # a player goes online from the menu, long after the sound engine's start; the copies' quick match asks at
            # once and a relay on this PC answers before it, so the relay comes up later
            late = threading.Timer(10, lambda: s.closed or s.relay(relay_port, rollback=True, extra=relay_extra
                                                                   + _rb_relay_extra(rollback, rollback_modes)))
            late.daemon = True
            late.start()
        else:
            s.relay(relay_port, rollback=(rollback != "off"), extra=relay_extra + _rb_relay_extra(rollback, rollback_modes))
        rot_relay_log = os.path.join(s.dir, "relay%d.err" % (len(s.relays) - 1))
        # DJ_EXTRA_RELAYS (build 91, tests): more local relays of the relay table, "name:port[:lag ms]" separated by
        # spaces (e.g. "sa:27912 dfw:27913:40"): each runs with the first relay's flags and its -relay-name; the
        # copies reach them with --env RECOMP_NETPLAY_SERVER=auto and RECOMP_NETPLAY_SERVER_<NAME>=127.0.0.1:<port>
        # (-public-addr too: a ranked set's players are sent to the relay's address; give the first relay its own
        # in DJ_RELAY_ARGS)
        for spec in os.environ.get("DJ_EXTRA_RELAYS", "").split():
            rname, rport, rlag = (spec.split(":") + ["", ""])[:3]
            s.relay(int(rport), rollback=(rollback != "off"),
                    extra=relay_extra + _rb_relay_extra(rollback, rollback_modes) + ["-relay-name", rname, "-public-addr", "127.0.0.1:%d" % int(rport)] +
                          (["-test-lag", "%dms" % int(rlag)] if rlag else []))
        before = {}
        koth = mode == "koth"
        draft = bool(ranked) and "draft" in ranked
        watch = WATCH + list(DRAFT_SHOTS) if draft else WATCH
        if reports:
            watch = watch + [NOTE_SENT]
        if mode in ("koth", "ffarot"):
            # build 70: a waiting copy runs the fight it watches; build 73: the room menu's marks
            watch = watch + [HILL_LIVE_UP, HILL_ROOM_UP, HILL_ROOM_LEFT, HILL_READYUP_BACK]
        for i in range(players):
            # which way the copy's fighter approaches: Team puts room slots 0 and 1 on the left and 2 and
            # 3 on the right; on the hill (the KO winner is slot 0) copy 0 stays king on the left and
            # the others come in as player 2 on the right
            p2 = i >= 2 if mode == "team" else i % 2 == 1 if mode in EIGHT else i >= 1 if koth else i % 2 == 1
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "quick", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_QUICK": quick or "%d,%d" % (qtype, 8 if mode in EIGHT else players),
                "RECOMP_NETPLAY_FIGHTER": str(fighters[i % len(fighters)]),
                "RECOMP_NETPLAY_NAME": "Copy %d" % i,
                "RECOMP_ROLLBACK": _rb_env(rollback),
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                # on the hill a copy that keeps winning (or keeps being called) fights more than `matches`
                # fights before the others reach that count: presses for a few more, or it sat on its last
                # results and the other fighter gave up waiting (a test artefact, 2026-11-03); the game
                # ignores a script over 4095 characters, so no more than that
                "RECOMP_PAD_SCRIPT": harness().build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"])
                                     if linger is not None and i == int(linger) else
                                     _koth_script(matches, per, p2) if koth or rot_wait else
                                     harness().build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                                online_tail(matches, per, p2)),
            })
            if rollback == "first":     # a fresh install: a settings file with nothing kept yet
                env["RECOMP_SETTINGS"] = os.path.join(s.dir, "copy%d-settings.ini" % i)
                with open(env["RECOMP_SETTINGS"], "w", encoding="utf-8") as f:
                    f.write("[launcher]\nskip = on\n")     # straight into the game: nobody presses PLAY here
            if ranked:
                env.update({"RECOMP_NETPLAY": "ranked", "RECOMP_RANKED": "1", "RECOMP_TEST_RANKED_MODES": ranked,
                            "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % (relay_port + 100),
                            "RECOMP_ACCOUNT_TEST_TOKEN": tokens["Copy %d" % i]})
                if draft:
                    env["RECOMP_TEST_DRAFT"] = "auto"
            if players > 2:
                # ready only once every copy is in the room: the relay starts a vote (or calls the hill's
                # first pair) as soon as two are there and ready, and a later copy then opened a room of
                # its own (src/hooks/netplay.c autostart_thread)
                env["RECOMP_TEST_READY_PLAYERS"] = str(players)
            if spectators and not (spectate_after or spectate_delay):   # the spectators watch from the first match on
                env["RECOMP_TEST_READY_SPECTATORS"] = str(spectators)
            if fast_ko:
                env["RECOMP_TEST_KO_STEP"] = "%d,%s" % (int(fast_ko), winner)
            if cpu_level:
                env["RECOMP_TEST_CPU_LEVEL"] = cpu_level
            if fighter_rules:
                env["RECOMP_TEST_FIGHTER_RULES"] = fighter_rules
            if max_ping:
                env["RECOMP_TEST_MAX_PING"] = str(int(max_ping))
            env.update(_bot_env(bot))
            if cp_records and i < len(cp_records) and cp_records[i]:
                recs = [os.path.abspath(r) for r in cp_records[i].split(";") if r]
                env["RECOMP_CP_RECORD"] = ";".join(recs)
                names = cp_names[i].split(";") if cp_names and i < len(cp_names) and cp_names[i] else []
                if any(names):      # the setting online.created_names, keyed by each record's path
                    esc = lambda s: s.replace("%", "%25").replace(";", "%3B").replace("=", "%3D")
                    env["RECOMP_CP_NAMES"] = ";".join("%s=%s" % (esc(r), esc(n)) for r, n in zip(recs, names) if n)
            if cp_pick and i < len(cp_pick) and str(cp_pick[i]).strip():
                env["RECOMP_CP_PICK"] = str(int(cp_pick[i]))
            if rematch:
                env["RECOMP_PAD_SCRIPT"] = harness().build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                                       rematch_tail(matches, p2))
            if (reports or social) and not ranked:
                env.update({"RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % (relay_port + 100),
                            "RECOMP_ACCOUNT_TEST_TOKEN": tokens["Copy %d" % i]})
            if password:
                env.update({"RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % (relay_port + 100),
                            "RECOMP_TEST_PASSWORD": "%s:PwCopy%d:%s" % ("create" if i == 0 else "signin", i, pw_secrets[i])})
            if eight and i == 0:
                env.update({"RECOMP_TEST_CREATE_ROOM": "private", "RECOMP_TEST_8WAY": str(eight)})
            elif eight and not room_venues:
                env["RECOMP_TEST_JOIN_CODE"] = _created_room(s, 0, 180, pad0)
            if room_venues and i == 0:
                env.update({"RECOMP_TEST_CREATE_ROOM": "private", "RECOMP_ROOM_VENUES_ON": "1",
                            "RECOMP_ROOM_VENUES": ",".join(str(v) for v in room_venues)})
            elif room_venues:
                env["RECOMP_TEST_JOIN_CODE"] = _created_room(s, 0, 180, pad0)
            for k, v in (extra_env or {}).items():     # NAME@N: only copy N gets it
                name, _, only = k.partition("@")
                if not only or (only.isdigit() and int(only) == i):
                    env[name] = v
            env.update((copy_env or {}).get(i, {}))
            if (room_venues or eight) and i == 0:
                pad0 = re.sub(r"[, ]", "", env.get("RECOMP_TEST_OVERLAY_PAD", ""))
            if reports and env.get("RECOMP_TEST_REPORT_NOTE"):
                note_copies.append(i)
            if maintenance and i == 0:
                env.update({"RECOMP_OVERLAY_SHOT_DIR": os.path.join(s.dir, "maint"), "RECOMP_OVERLAY_SHOT_MS": "3000",
                            "RECOMP_TEST_OPEN_ONLINE": "1"})     # the online screens up: the room, the vote, the banner
                os.makedirs(os.path.join(s.dir, "maint"), exist_ok=True)
            if cutter and i == cutter[0]:
                env["RECOMP_TEST_NET_CUT"] = cutter[1]
            if leaver and i == leaver[0]:
                env["RECOMP_TEST_LEAVE_STEP"] = str(leaver[1])
            if menu_copy and i == menu_copy[0]:
                env["RECOMP_TEST_HILL_ROOM"] = "%d:%d" % (menu_copy[1], menu_copy[2])
                # its room screen ("YOU'RE UP") stays up a while before it readies, for its capture
                env.setdefault("RECOMP_NETPLAY_READY_DELAY_MS", "4000")
            if results_leaver and i == results_leaver[0]:
                env["RECOMP_TEST_HILL_LEAVE"] = str(results_leaver[1])
            if pick_copy and i == pick_copy[0]:
                env["RECOMP_TEST_HILL_PICK"] = "%d:%d" % (pick_copy[1], pick_copy[2])
                # its "YOU'RE UP" screen stays up a while before it readies (the capture; the pick goes first)
                env.setdefault("RECOMP_NETPLAY_READY_DELAY_MS", "6000")
            if idle_copy and i == idle_copy[0]:
                env["RECOMP_TEST_HILL_IDLE"] = str(idle_copy[1])
            fx = fixtures[i] if fixtures and i < len(fixtures) and fixtures[i] else None
            root = s.make_root(i, fixture=os.path.abspath(fx) if fx else None)
            before[i] = _save_files(root)
            s.launch(i, env=env, root=root, core=base_core + 2 * i, watch=watch)
            time.sleep(3)           # the first copy opens the room and is player 1
        def launch_spectator(k):
            # a spectator: no fighter, no presses after the main menu (its game goes through the results by
            # itself); the same test knockout as the players, since that is applied on every PC
            i = players + k
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "spectate", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_NAME": "Spectator %d" % k,
                "RECOMP_ROLLBACK": "off",
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": harness().build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"]),
            })
            if fast_ko:
                env["RECOMP_TEST_KO_STEP"] = "%d,%s" % (int(fast_ko), winner)
            for k, v in (extra_env or {}).items():     # NAME@N: only copy N gets it
                name, _, only = k.partition("@")
                if not only or (only.isdigit() and int(only) == i):
                    env[name] = v
            env.update((copy_env or {}).get(i, {}))
            root = s.make_root(i)
            before[i] = _save_files(root)
            s.launch(i, env=env, root=root, core=base_core + 2 * i, watch=WATCH)
        # late: they come while a fight runs, spectate_delay s after match spectate_after is over (0: after the first starts)
        came_late = bool(spectators and (spectate_after or spectate_delay))
        late = set(range(players, players + spectators)) if came_late else set()
        spectate_due = None
        if not came_late:
            for k in range(spectators):
                launch_spectator(k)
        deadline = time.time() + timeout
        shot_due = None
        more_done = {}
        while time.time() < deadline:
            s.poll()
            cs = list(s.copies.values())
            rewards = [c.watch.count("[FUNCCALL] Game.UpdateMatchRewardsPoints()") for c in cs]
            if linger is not None or menu_copy or results_leaver or pick_copy or idle_copy:
                # a copy taken off its results by the game may skip the rewards (and the lingering one always
                # does; so does one that went to the room screen or left from them): each fight's summary counts
                rewards = [c.watch.count("[FUNCCALL] Game.GetMatchSummary(0)") for c in cs]
            gone = set([leaver[0]] if leaver else []) | set([results_leaver[0]] if results_leaver else []) | set([idle_copy[0]] if idle_copy else [])
            if came_late and len(cs) == players and not spectate_due and \
                    (rewards[0] >= spectate_after if spectate_after else cs[0].watch.count(" starts in ")):
                spectate_due = time.time() + float(spectate_delay or 0)
            if spectate_due and len(cs) == players and time.time() >= spectate_due:
                log("copy 0 finished match %d: the spectators start" % spectate_after) if log else None
                for k in range(spectators):
                    launch_spectator(k)
                continue
            if came_late and len(cs) == players:
                done = False
            elif came_late:    # the players' matches, and a watched fight on every late spectator
                done = all(n >= matches for c, n in zip(cs, rewards) if c.index not in late) and \
                    all(n >= 1 for c, n in zip(cs, rewards) if c.index in late)
            elif koth and len(cs) > 2:
                # the hill: copy 0 (the knockout winner's slot) fights every match, the others take turns
                # as the challenger, so the matches are done when the king's and the challengers' are
                done = rewards[0] >= matches and sum(rewards[1:]) >= matches
            elif rot_wait:
                # FFA rotation with copies waiting: four fight each match, so the matches are done once
                # the copies' summaries add up to four a match and every copy has fought
                done = sum(rewards) >= 4 * matches and min(n for c, n in zip(cs, rewards) if c.index not in gone) >= 1
            else:
                done = all(n >= matches for c, n in zip(cs, rewards) if c.index not in gone)
            if done:
                time.sleep(3)
                stop_reason = "done"
                break
            dead = [c for c in cs if not c.alive()]
            crashed = [c for c in cs if c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]")]
            if dead or crashed:
                time.sleep(3)
                stop_reason = "copy %s %s" % ((dead or crashed)[0].index, "exited" if dead else "crashed")
                break
            for c in cs:      # before the stop below: the other copy gives up on a hung one
                if c.watch.count(HANG_MARK) >= 2 and not getattr(c, "hang_captured", False):
                    c.hang_captured = True
                    problems.append("copy %d hung; threads in %s" % (c.index, _relpath(capture_hang(s, c))))
            if not keep_going and any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                time.sleep(5)
                stop_reason = "desync or gave up"
                break
            if draft:       # the draft's pages, a second into each captured step
                for mark, name in DRAFT_SHOTS.items():
                    if cs[0].watch.count(mark) and ("draft", name) not in more_done:
                        more_done[("draft", name)] = time.time() + 1.0
                    due = more_done.get(("draft", name))
                    if isinstance(due, float) and time.time() >= due:
                        more_done[("draft", name)] = True
                        for k in range(len(cs)):
                            _png(s, k, "%s-copy%d" % (name, k), shots)
            if mode in ("koth", "ffarot"):
                # build 70: each copy's first two watched fights, 6 s after they are under way on it (mid-fight:
                # the test knockout comes at step 600, 10 s in)
                for c in cs:
                    for n in (1, 2):
                        key = ("watch", c.index, n)
                        if c.watch.count(HILL_LIVE_UP) >= n and key not in more_done:
                            more_done[key] = time.time() + 6
                        due = more_done.get(key)
                        if isinstance(due, float) and time.time() >= due:
                            more_done[key] = True
                            _png(s, c.index, "watch-w%d-copy%d" % (n, c.index), shots)
            if pick_copy and pick_copy[0] < len(cs):
                # build 76: the picking copy's room screen while the fight waits for its READY
                c = cs[pick_copy[0]]
                if c.watch.count(HILL_READYUP_BACK) and "readyup" not in more_done:
                    more_done["readyup"] = time.time() + 3.0
                due = more_done.get("readyup")
                if isinstance(due, float) and time.time() >= due:
                    more_done["readyup"] = True
                    _png(s, c.index, "room-wait-copy%d" % c.index, shots)
            if menu_copy and menu_copy[0] < len(cs):
                # build 73: the room-menu copy's results strip (just into its K-th fight's summary, before the
                # test's START), then its room screen
                c = cs[menu_copy[0]]
                if c.watch.count("[FUNCCALL] Game.GetMatchSummary(0)") >= menu_copy[1] and "strip" not in more_done:
                    more_done["strip"] = time.time() + 0.3
                if c.watch.count(HILL_ROOM_UP) and "roommenu" not in more_done:
                    more_done["roommenu"] = time.time() + 2.5
                for key, name in (("strip", "results-strip"), ("roommenu", "room-menu")):
                    due = more_done.get(key)
                    if isinstance(due, float) and time.time() >= due:
                        more_done[key] = True
                        _png(s, c.index, "%s-copy%d" % (name, c.index), shots)
            if shot_due is None and cs[0].watch.count(" starts in "):
                shot_due = time.time() + 8
            if more_shots and shot_due and not more_done.get("versus") and time.time() >= shot_due - 7:
                more_done["versus"] = True      # the versus screen while the match loads
                for k in range(len(cs)):
                    _png(s, k, "versus-m1-copy%d" % k, shots)
            if shot_due and time.time() >= shot_due and not any("fight-m1" in p for p in shots):
                for k in range(len(cs)):
                    _png(s, k, "fight-m1-copy%d" % k, shots)
            if more_shots:      # the results: three seconds after each copy's match summary is asked for
                for k, c in enumerate(cs):
                    if c.watch.count("[FUNCCALL] Game.GetMatchSummary(") and ("summary", k) not in more_done:
                        more_done[("summary", k)] = time.time() + 3
                    due = more_done.get(("summary", k))
                    if isinstance(due, float) and time.time() >= due:
                        more_done[("summary", k)] = True
                        _png(s, k, "summary-m1-copy%d" % k, shots)
            if stall and time.time() - max(c.watch.last_change for c in cs) > stall:
                stop_reason = "stalled: no front-end, netplay or telemetry line for %d s" % stall
                break
            time.sleep(1.0)
        else:
            stop_reason = "timeout after %d s" % timeout
        if note_copies and stop_reason == "done":
            # the note offer comes once the room's match is over: give the copies time to type and send it
            until = time.time() + 45
            while time.time() < until and not all(s.copies[i].watch.count(NOTE_SENT) for i in note_copies):
                s.poll()
                time.sleep(1)
            if not all(s.copies[i].watch.count(NOTE_SENT) for i in note_copies):
                problems.append("no note after the match was sent within 45 s (copies %s)" % note_copies)
        if reports:
            result["bug_reports"] = _bug_reports(os.path.join(s.dir, "reports"))
        if ranked and stop_reason == "done":
            # the set is rated once the last game's reports are in (the account service's report window,
            # 45 s): wait for ranked-sets.jsonl, then each copy's results page and its MY STATS tab
            sets = os.path.join(s.dir, "ranked-sets.jsonl")
            until = time.time() + 150
            while time.time() < until and not (os.path.isfile(sets) and os.path.getsize(sets) > 0):
                s.poll()
                time.sleep(2)
            rated = os.path.isfile(sets) and os.path.getsize(sets) > 0
            result["ranked_sets"] = open(sets, encoding="utf-8").read().strip().splitlines() if rated else []
            if not rated:
                problems.append("the set was not rated within 150 s of its last game")
            time.sleep(8)       # the results page asks the account service again every 3 s
            for k in range(len(s.copies)):
                _png(s, k, "results-copy%d" % k, shots)
        if stop_reason != "done":
            for c in s.copies.values():
                if c.alive():
                    st = s.control(c.index, "state")
                    problems.append("copy %d at stop: screen %s, %s" % (c.index, st.get("screen", "?"),
                                                                        (st.get("online") or {}).get("status", st.get("error", ""))[:80]))
                    _png(s, c.index, "stop-copy%d" % c.index, shots)
        s.poll()
        logs = {i: c.log for i, c in s.copies.items()}
        for c in s.copies.values():
            if c.alive():
                c.proc.kill()
                c.proc.wait(60)
        written = {}
        for i, c in s.copies.items():
            after = _save_files(c.root)
            changed = sorted(k for k in set(after) | set(before.get(i, {})) if after.get(k) != before.get(i, {}).get(k))
            written[str(i)] = changed
        result["save_written"] = written
    finally:
        _finish(s, result, t0)
    analyses = {i: logparse.analyze_copy(logparse.read_text(p)) for i, p in logs.items()}
    if password:
        result["password"] = password_check(s.dir, logs, players, pw_secrets, problems)
    if spectators and (spectate_after or spectate_delay):
        result["late_spectators"] = late_spectator_check(analyses, players, spectators, problems)
    if drop_downlink:
        result["stall"] = stall_check(logs, rot_relay_log or "", problems)
    if cut:
        result["resume"] = resume_check(logs, rot_relay_log or "", cutter, cut_expect, problems)
    if room_venues:
        result["room_venues"] = room_venues_check(logs, rot_relay_log or "", room_venues, problems)
    if leaver:
        result["leave"] = leave_check(logs, leaver, players, problems)
        analyses.pop(leaver[0], None)
    if menu_copy or results_leaver:
        result["room_menu"] = room_menu_check(logs, menu_copy, results_leaver, problems)
    if results_leaver:
        analyses.pop(results_leaver[0], None)
    rows, ok = online_rows(analyses, matches, require_hits, problems)
    if cpu_level or winner == "humans":
        result["cpu"] = cpu_check(logs, cpu_level, winner == "humans", leaver, problems, players)
    if mode == "team" and players < 4:
        result["team_cpu"] = team_cpu_check(logs, players, leaver, problems)
    if fighter_rules or max_ping or banned_tier is not None:
        result["rules"] = rules_check(logs, fighter_rules, banned_tier, problems)
        ok = ok and not any(p.startswith("cpu:") for p in problems)
    if mode in ("koth", "ffarot"):
        result["hill_gaps"], result["hill_forced"], result["hill_gaps_watched"] = hill_gap_check(logs, linger, problems)
        if idle_copy:   # build 76: a fight that waited for the idle copy's ready time (50 s after a fight) is longer
            problems[:] = [p for p in problems if "between a fight's decision and the next fight" not in p]
        result["hill_watch"] = hill_watch_check(analyses, logs, problems)
        if linger is not None or menu_copy:     # taken off the summary by the game: no rewards step (expected)
            problems[:] = [p for p in problems if not re.match(r"m\d+ copy \d+: summary not accepted", p)]
            ok = not problems       # online_rows failed on those alone otherwise
    if pick_copy or idle_copy:
        result["ready_up"] = hill_ready_check(logs, rot_relay_log, pick_copy, idle_copy, problems)
        if idle_copy:   # it fights no more after it went idle: not a match row
            analyses.pop(idle_copy[0], None)
            problems[:] = [p for p in problems if not p.startswith("m") or " copy %d" % idle_copy[0] not in p]
            ok = not problems   # online_rows failed on the idle copy's rows alone otherwise
    if mode == "ffarot":
        result["rotation"] = rotation_check(logs, rot_relay_log, matches, players, problems,
                                            leaver or ((results_leaver[0], None) if results_leaver else None) or
                                            ((idle_copy[0], idle_copy[1], "idle") if idle_copy else None))
    if maintenance:
        told = [i for i, p in logs.items() if "the relay restarts in" in logparse.read_text(p)]
        result["maintenance_told"] = told
        if len(told) < len(logs):
            problems.append("copies %s never logged the restart countdown" % sorted(set(logs) - set(told)))
        shots_dir = os.path.join(s.dir, "maint")
        result["maint_shots"] = _relpath(shots_dir) if os.path.isdir(shots_dir) else None
    if stop_reason != "done":
        problems.insert(0, "stopped: " + stop_reason)
        ok = False
    result.update({"ok": ok and not problems, "stop": stop_reason, "matches": rows, "problems": problems,
                   "logs": [_relpath(p) for p in logs.values()], "shots": shots})
    return result


def password_check(folder, logs, players, secrets, problems):
    """After a password run: each copy signed in without Discord (its log), and the account service's file holds
    the accounts PwCopyN without Discord ids, with Argon2id hashes and matches counted; no password anywhere in the
    file, the service's log or the copies' logs."""
    out = {"signed_in": [], "accounts": {}}
    for i, p in logs.items():
        text = logparse.read_text(p)
        if "[ACCOUNT] signed in without Discord" in text:
            out["signed_in"].append(i)
        else:
            problems.append("password: copy %d never signed in without Discord" % i)
        if any(v in text for v in secrets.values()):
            problems.append("password: a password is in copy %d's log" % i)
    data, raw = None, ""
    for _ in range(20):     # the service saves a moment after the last report
        try:
            raw = open(os.path.join(folder, "accounts.json"), encoding="utf-8").read()
            data = json.loads(raw)
        except (OSError, ValueError):
            data = None
        accs = {a.get("pw", {}).get("login"): a for a in (data or {}).get("accounts", []) if a.get("pw")}
        if data and all(((accs.get("PwCopy%d" % i) or {}).get("stats") or {}).get("matches") for i in range(players)):
            break
        time.sleep(2)
    for i in range(players):
        a = accs.get("PwCopy%d" % i) if data else None
        if not a:
            problems.append("password: no account PwCopy%d in the service's file" % i)
            continue
        st = a.get("stats") or {}
        out["accounts"]["PwCopy%d" % i] = {"id": a["id"], "discord_id": a.get("discord_id", ""),
                                           "hash": a["pw"]["hash"].split("$")[1], "matches": st.get("matches", 0),
                                           "wins": st.get("wins", 0), "nets": len(a.get("nets") or [])}
        if a.get("discord_id") or not a["pw"]["hash"].startswith("$argon2id$") or not st.get("matches"):
            problems.append("password: PwCopy%d has %s" % (i, out["accounts"]["PwCopy%d" % i]))
    svc = ""
    for name in os.listdir(folder):
        if name.startswith("accounts") and name.endswith((".err", ".out")):
            svc += open(os.path.join(folder, name), encoding="utf-8", errors="replace").read()
    if any(v in raw or v in svc for v in secrets.values()):
        problems.append("password: a password is in the service's file or log")
    out["service_lines"] = [l for l in svc.splitlines() if "without Discord" in l][:6]
    return out


def cpu_check(logs, level, humans_out, leaver, problems, players=2):
    """Build 67: per copy the CPU level its STARTs named, the slots' difficulty words it set, and the fights
    that ended with only CPU fighters left (with the --ko-winner humans knockout: every fight must)."""
    out = {}
    want = (level or "hard").capitalize()
    for i, path in logs.items():
        if leaver and i == leaver[0]:
            continue
        text = logparse.read_text(path)
        levels = re.findall(r"START: \d+ CPU fighters at level (\w+)", text)
        words = re.findall(r"CPU level \w+: the slots' difficulty words are now ([\d ]+)", text)
        ends = re.findall(r"only CPU fighters are left: fighter (\d+) knocked out at step (\d+); fighter (\d+)", text)
        results = [int(w, 16) for w in re.findall(r"match result: winners 0x([0-9A-Fa-f]+)", text)]
        humans = len(re.findall(r"\[TEST-KO\] match \d+ step \d+: slot \d+ \(human\) knocked out", text))
        out[str(i)] = {"levels": sorted(set(levels)), "difficulty_words": sorted(set(w.strip() for w in words)),
                       "cpu_end_knockouts": len(ends), "winners": sorted(set(int(e[2]) for e in ends)),
                       "humans_knocked_out": humans, "reported_winners": results}
        if level and (not levels or set(levels) != {want}):
            problems.append("cpu: copy %d's STARTs named levels %s, not %s" % (i, sorted(set(levels)), want))
        if level and level != "hard" and not words:
            problems.append("cpu: copy %d never set the CPU slots' difficulty" % i)
        if humans_out and not ends:
            problems.append("cpu: copy %d never ended a fight of CPU fighters only" % i)
        if humans_out and any(w & ((1 << players) - 1) or not w for w in results):
            problems.append("cpu: copy %d reported a fight won by a human or nobody: %s" % (i, results))
    return out


def team_cpu_check(logs, players, leaver, problems):
    """Build 113, Team rooms with CPU partners (`--mode team --players 2|3`: the quick room is for that many): every
    copy heard the relay take them (its extension word), every START named the players and filled the other places
    with 4 - players CPU fighters, and every reported decision is a whole side (places 1 and 2, or 3 and 4)."""
    out = {}
    for i, path in logs.items():
        if leaver and i == leaver[0]:
            continue
        text = logparse.read_text(path)
        ext = "(Team rooms with CPUs)" in text
        starts = [int(n) for n in re.findall(r"START: seed [0-9A-F]+, type 1, rules \d+, venue \d+, (\d+) players, this PC", text)]
        cpus = [int(n) for n in re.findall(r"START: (\d+) CPU fighters at level", text)]
        results = [int(w, 16) for w in re.findall(r"match result: winners 0x([0-9A-Fa-f]+)", text)]
        out[str(i)] = {"relay_ext": ext, "starts": starts, "cpus": cpus, "reported_winners": results}
        if not ext:
            problems.append("team_cpu: copy %d never heard the relay take Team rooms with CPUs" % i)
        if not starts or any(n != players for n in starts):
            problems.append("team_cpu: copy %d's Team STARTs named %s players, not %d" % (i, starts, players))
        if len(cpus) != len(starts) or any(n != 4 - players for n in cpus):
            problems.append("team_cpu: copy %d's STARTs filled %s CPU fighters, not %d each" % (i, cpus, 4 - players))
        if any(w not in (0, 3, 12) for w in results):     # 0: a draw
            problems.append("team_cpu: copy %d reported a decision that is not a side: %s" % (i, results))
    return out


HILL_READYUP_BACK = "[NETPLAY] hill: on the room screen after this PC's fight"


def hill_ready_check(logs, relay_log, pick_copy, idle_copy, problems):
    """Build 76, the room screen between hill fights: every copy hears that the relay waits for READY there, and
    nothing readies a copy by itself (build 73's auto-ready); every copy comes back to the room screen after its
    fights (never from its results straight into the next one); the relay's calls after a fight get the longer
    ready time; pick_copy (COPY, K, F): the copy picked F on the room screen after its K-th fight, the next START
    names F for it (on every copy), and that START came only after the copy readied; idle_copy (COPY, K): the copy
    stayed idle from its K-th call and the relay skipped it."""
    out = {"copies": {}}
    for i, p in sorted(logs.items()):
        text = logparse.read_text(p)
        c = {"relay_waits": "the relay waits for READY on the room screen" in text,
             "backs": text.count(HILL_READYUP_BACK),
             "decided": len(re.findall(r"\[NETPLAY\] \S.*?: the fight is decided", text)),
             "auto_ready": text.count("hill: called again straight after the fight"),
             # build 70's live watch: a fight that starts while this copy (not called) is on its results takes
             # it from them into watching that fight; only a fight of its own straight from its results counts
             "watched_in": len(re.findall(r"back from the last fight's results: setting up .*\(watched\)", text)),
             "straight_in": len(re.findall(r"back from the last fight's results: setting up (?!.*\(watched\))", text)),
             "left_by_itself": text.count("the results' time is up")}
        out["copies"][str(i)] = c
        if not c["relay_waits"]:
            problems.append("ready-up: copy %d never heard that the relay waits for READY on the room screen" % i)
        if c["auto_ready"]:
            problems.append("ready-up: copy %d readied itself %d times" % (i, c["auto_ready"]))
        if c["straight_in"]:
            problems.append("ready-up: copy %d went from its results straight into the next fight %d times" % (i, c["straight_in"]))
        if c["decided"] and c["backs"] + c["watched_in"] < c["decided"] - 1:   # the last way back may be cut by the stop
            problems.append("ready-up: copy %d back on the room screen %d times after %d fights" % (i, c["backs"], c["decided"]))
    rtext = logparse.read_text(relay_log) if relay_log and os.path.isfile(relay_log) else ""
    times = [float(t) for t in re.findall(r"koth: calling (?:c=\S+(?: and )?)+ \(ready time ([\d.]+) s\)", rtext)]
    out["relay_ready_times"] = times
    if not any(t > 30 for t in times):
        problems.append("ready-up: the relay never gave a call after a fight the longer ready time: %s" % times)
    if pick_copy:
        i, k, f = pick_copy
        text = logparse.read_text(logs[i]) if i in logs else ""
        at = text.find("tests: fighter %d picked on the room screen (RECOMP_TEST_HILL_PICK)" % f)
        after = text[at:] if at >= 0 else ""
        ready_at = after.find("tests: called on the hill; ready with fighter")
        start_at = after.find("[NETPLAY] START: seed")
        m = re.search(r"\[NETPLAY\] START: seed \w+, .* this PC is player (\d+)[^\n]*\n(?:.*\n){0,6}?.*START: fighters ([\d ]+)", after)
        mine = None
        if m:
            fs = [int(x) for x in m.group(2).split()]
            pos = int(m.group(1)) - 1
            mine = fs[pos] if 0 <= pos < len(fs) else None
        others = sorted(j for j, p in logs.items() if j != i and str(f) in
                        [x for st in re.findall(r"START: fighters ([\d ]+)", logparse.read_text(p)) for x in st.split()])
        c = {"picked": at >= 0, "readied_before_start": 0 <= ready_at < start_at if start_at >= 0 else False,
             "next_fighter": mine, "others_saw_pick": others}
        out["pick"] = c
        if not c["picked"]:
            problems.append("ready-up: copy %d never picked fighter %d on the room screen" % (i, f))
        elif start_at < 0:
            problems.append("ready-up: copy %d fought no fight after its pick" % i)
        else:
            if not c["readied_before_start"]:
                problems.append("ready-up: copy %d's next fight started before it pressed READY" % i)
            if mine != f:
                problems.append("ready-up: copy %d fought its next fight with %s, not the pick %d" % (i, mine, f))
            if not others:
                problems.append("ready-up: no other copy's START named the pick %d" % f)
    if idle_copy:
        i, k = idle_copy
        text = logparse.read_text(logs[i]) if i in logs else ""
        skips = re.findall(r"koth: c=\S+ skipped \(not ready, (\d+) in a row, away=(\w+)\)", rtext)
        c = {"idle": "staying idle on the room screen (RECOMP_TEST_HILL_IDLE)" in text, "relay_skips": len(skips),
             "away": any(a == "true" for _, a in skips)}
        out["idle"] = c
        if not c["idle"]:
            problems.append("ready-up: copy %d never stayed idle when called" % i)
        elif not skips:
            problems.append("ready-up: the relay never skipped the idle copy %d" % i)
    return out


HILL_GAP_LIMIT = 35.0     # s from a fight's decision to the next one under way, with one copy idle on its results


def hill_gap_check(logs, linger, problems):
    """King of the Hill, FFA rotation: per copy the seconds from its last fight's decision to its next fight under
    way (netplay.c), and how often its results were left by themselves. With a lingering copy, a gap of that copy
    over HILL_GAP_LIMIT is a problem (the cap did not hold), and so is a lingering copy never taken off its results.
    (Only that copy's.) A gap with a watched fight in it (WATCH between the decision and the next fight: on the hill a
    challenger who lost waits through the next pair's fight) does not measure the cap and goes to `watched` instead
    of the gaps: build 68's release run counted 39.3 and 40.9 s that were a 34 s watched fight, then the copy taken
    off its results at once when its START came and the fight under way 5.4 s later."""
    import re
    gaps, forced, watched = {}, {}, {}
    for i, p in sorted(logs.items()):
        text = logparse.read_text(p)
        gaps[i], watched[i], saw_watch = [], [], False
        for m in re.finditer(r"\[NETPLAY\] (?:\S.*?: the fight is decided|WATCH: seed|hill: this fight is under way ([\d.]+) s after)",
                             text):
            line = m.group(0)
            if "the fight is decided" in line:
                saw_watch = False
            elif "WATCH: seed" in line:
                saw_watch = True
            else:
                (watched if saw_watch else gaps)[i].append(float(m.group(1)))
        # build 76: with the room screen between fights the results leave for it by themselves (hill_readyup_tick)
        forced[i] = len(re.findall(r"hill: still on the results|the results' time is up", text))
    if linger is not None:
        worst = max(gaps.get(int(linger)) or [0.0])
        if worst > HILL_GAP_LIMIT:
            problems.append("hill: %.1f s between a fight's decision and the next fight (limit %.0f)" % (worst, HILL_GAP_LIMIT))
        if not forced.get(int(linger)):
            problems.append("hill: copy %s was never taken off its results" % linger)
    return gaps, forced, watched


def room_menu_check(logs, menu_copy, results_leaver, problems):
    """Build 73, the room menu between hill fights. menu_copy (COPY, K, F): the copy pressed START on the results
    of its K-th fight, reached the room screen and picked fighter F there; its next fight names F for it and the
    other copies' STARTs name F too; its gap from that fight's decision to the next fight stays within
    HILL_GAP_LIMIT (the others did not wait for it). results_leaver (COPY, K): the copy held START on the results
    of its K-th fight, left the room, got back to the menus and started no fight after it; the others fought on."""
    import re
    out = {}
    if menu_copy:
        i, k, pick = menu_copy
        text = logparse.read_text(logs[i]) if i in logs else ""
        at = text.find("tests: START on the results of this PC's fight %d" % k)
        after = text[at:] if at >= 0 else ""
        # this copy's own STARTs after the press: its position, then the fighters by position
        mine = []
        pos = None
        for line in after.splitlines():
            m = re.search(r"\[NETPLAY\] START: seed \w+, .* this PC is player (\d+)", line)
            if m:
                pos = int(m.group(1)) - 1
                continue
            m = re.search(r"\[NETPLAY\] START: fighters ([\d ]+)", line)
            if m and pos is not None:
                fs = [int(x) for x in m.group(1).split()]
                if pos < len(fs):
                    mine.append(fs[pos])
                pos = None
        gaps = [float(g) for g in re.findall(r"hill: this fight is under way ([\d.]+) s after", after)]
        others = sorted(j for j, p in logs.items() if j != i and pick in
                        [int(x) for st in re.findall(r"START: fighters ([\d ]+)", logparse.read_text(p)) for x in st.split()])
        c = {"asked": at >= 0, "to_room": "to the room screen" in after, "room_screen": HILL_ROOM_UP in after,
             "picked": ("tests: fighter %d picked on the room screen" % pick) in after,
             "next_fighters": mine[:3], "others_saw_pick": others, "gaps_after": gaps[:3]}
        out["menu_copy"] = c
        tag = "room menu: copy %d " % i
        if not c["asked"]:
            problems.append(tag + "never pressed START on the results of its fight %d" % k)
        elif not c["room_screen"]:
            problems.append(tag + "never reached the room screen")
        elif not c["picked"]:
            problems.append(tag + "never picked fighter %d there" % pick)
        elif not mine or mine[0] != pick:
            problems.append(tag + "fought its next fight with %s, not the pick %d" % (mine[:1] or "nothing", pick))
        if c["room_screen"] and not others:
            problems.append(tag + "picked %d, but no other copy's START named it" % pick)
        if gaps and gaps[0] > HILL_GAP_LIMIT:
            problems.append(tag + "next fight %.1f s after the last one was decided (limit %.0f)" % (gaps[0], HILL_GAP_LIMIT))
    if results_leaver:
        i, k = results_leaver
        text = logparse.read_text(logs[i]) if i in logs else ""
        at = text.find(HILL_ROOM_LEFT)
        after = text[at:] if at >= 0 else ""
        fights = {}
        for j, p in logs.items():
            if j != i:
                t = logparse.read_text(p)
                fights[j] = t.count("(an FFA rotation fight)") + t.count("(a King of the Hill fight)")
        c = {"left": at >= 0, "line": after.split("\n", 1)[0][:120], "menus_after": "back from the last fight's results" in after,
             "starts_after": after.count("[NETPLAY] START: seed"), "others_fights": fights}
        out["results_leaver"] = c
        tag = "results leave: copy %d " % i
        if not c["left"]:
            problems.append(tag + "never left the room from its results")
        else:
            if not c["menus_after"]:
                problems.append(tag + "never got back to the menus after leaving")
            if c["starts_after"]:
                problems.append(tag + "had %d STARTs after leaving the room" % c["starts_after"])
    return out


def hill_watch_check(analyses, logs, problems):
    """Build 70: the hill fights each copy watched live (it ran them from the fighters' entries): steps played,
    checksums compared and equal with the fighters', any desync, how it went back to the hill screen; and per copy
    its own fights' lockstep waits mid-fight (a watcher must never hold the fighters up). A copy that announced
    live watching but played no step of any watched fight it left, a watched fight's desync, and a fighter's wait of ten
    seconds or more mid-fight are problems (shorter ones are listed). A copy whose log never ran one (an
    older build: its WATCH lines say "not running the fight") is listed as old."""
    out = {}
    for i, a in sorted(analyses.items()):
        text = logparse.read_text(logs[i]) if i in logs else ""
        live = text.count("(watching live: the fight runs here)")
        old = text.count("(watching, not running the fight)")
        fights = [{"seed": (m.get("start") or {}).get("seed"), "id": m.get("id"), "steps": m.get("watch_steps", 0),
                   "stops": m.get("watch_stops", 0), "checks": m.get("checks", 0),
                   "desync": (m.get("desync") or {}).get("step"), "back": m.get("watch_end")}
                  for m in a.get("watched", [])]
        waits = [(m.get("fight_waits"), m.get("fight_wait_max_ms")) for m in a.get("started", [])
                 if m.get("fight_waits") is not None]
        out[str(i)] = {"live_watches": live, "old_watches": old, "watched": fights,
                       "fight_waits": [w[0] for w in waits], "fight_wait_max_ms": max([w[1] for w in waits] or [0])}
        for f in fights:
            if f["desync"] is not None:
                problems.append("hill watch: copy %d's watched fight %s went out of sync at step %s" % (i, f["seed"], f["desync"]))
        # a fight left early (this copy called for the next one) may end before its first logged checksums, and
        # the run may stop while a watched fight loads: only the watched fights that ended count
        ended = [f for f in fights if f["back"] and f["id"]]     # set up and under way on this copy
        if ended and not any(f["steps"] > 0 for f in ended):
            problems.append("hill watch: copy %d left %d watched fights but played no step of any" % (i, len(ended)))
        # a wait mid-fight is listed, not a problem: runs of build 69 (no watcher) show 1-3 s waits on this machine
        # too (logs/dj/20261110-01*-online, "Waited ... (connection)"), when a copy's whole game stalls ~4.5 s
        if waits and max(w[1] for w in waits) >= 10000:
            problems.append("hill watch: copy %d waited %d ms mid-fight for another fighter" % (i, max(w[1] for w in waits)))
    return out


def rules_check(logs, fighter_rules, banned_tier, problems):
    """Build 68: per copy the room's rules as its host set them, the fighters its STARTs named, the RANDOM
    re-draws and MAX PING refusals; a START naming a fighter the rules leave out is a problem."""
    rules = fighter_rules or "all"
    bits = {"all": 0, "nobanned": 1, "nocreated": 2, "stock": 3}.get(rules.split("+")[0], 0)
    if "standard" in rules:
        bits |= 4       # build 82: STANDARD ONLY, community content off
    if rules == "community":
        bits = 8        # build 115: COMMUNITY ONLY (a stock fighter may be there in a skin)
    blocked = set(int(x) for x in (banned_tier or [])) if bits & 1 else set()
    if bits & (2 | 8):
        blocked.add(99)
    if bits & 6:
        # new fighters' places (stock rooms and STANDARD ONLY rooms): 100..127 and the 20 low IDs
        blocked.update(list(range(100, 128)) + [5, 15, 29, 37, 39, 42, 49, 53, 63, 66, 79, 86, 87, 88, 89, 90, 94, 95,
                                                 96, 97])
    out = {}
    for i, path in logs.items():
        text = logparse.read_text(path)
        starts = [[int(x) for x in m.split()] for m in re.findall(r"\[NETPLAY\] START: fighters ([\d ]+)", text)]
        named = sorted(set(x for st in starts for x in st))
        out[str(i)] = {"start_fighters": starts, "set": re.findall(r"tests: the room's fighter rules are (\d+), its max ping (\d+)", text)[:1],
                       "random_redraws": re.findall(r"RANDOM fighter again \(the room blocks \d+ fighters\): (\d+)", text),
                       "refused": re.findall(r"refused: (Your ping[^\n]*)", text)[:3]}
        venues = [int(v) for v in re.findall(r"\[NETPLAY\] START: [^\n]*?venue (\d+)", text)]
        out[str(i)]["start_venues"] = venues
        bad = sorted(set(named) & blocked)
        if bad:
            problems.append("rules: copy %d's STARTs named blocked fighters %s" % (i, bad))
        if bits & 4 and any(28 <= v <= 63 for v in venues):
            problems.append("rules: copy %d played a new venue in a STANDARD ONLY room: %s" % (i, venues))
    return out


def rotation_check(logs, relay_log, matches, players, problems, leaver=None):
    """FFA rotation (mode ffarot): every copy fought its fights as FFA rotation fights, sent its RESULT
    with the finishing order and saw it in (the relay's HILL moved on); the relay started each fight with
    up to four copies (3-Way or 4-Way), ended it with a winner, rotated the line and called the next ones.
    With five or more copies the ones waiting must come in: every copy fights within the first two fights,
    and the winner of each fight is in the next one. With a leaver (--leave COPY@STEP, in the first
    fight) its copy is not counted and the fights after the first have one fighter fewer."""
    out = {"copies": {}, "relay": {}}
    fighting = min(players, 4)
    left = leaver[0] if leaver else None
    # the first fight with one fighter fewer: the second (a leaver in the first), or with an idle copy (build 76,
    # leaver (COPY, K, 'idle'): idle from its K-th call) the K-th
    short_from = (leaver[1] - 1) if leaver and len(leaver) > 2 else 1
    for i, p in logs.items():
        text = logparse.read_text(p)
        c = {"rot_starts": text.count("(an FFA rotation fight)"),
             "decided": text.count("[NETPLAY] FFA rotation: the fight is decided"),
             "result_in": text.count("[NETPLAY] hill: the result is in"),
             "auto_ready": text.count("[NETPLAY] hill: called again straight after the fight")}
        out["copies"][str(i)] = c
        if i == left:
            continue
        want = matches if players <= 4 else 1
        if c["rot_starts"] < want:
            problems.append("copy %d: %d FFA rotation STARTs, want %d" % (i, c["rot_starts"], want))
        if c["decided"] < want:
            problems.append("copy %d: %d FFA rotation fights decided, want %d" % (i, c["decided"], want))
    rtext = logparse.read_text(relay_log) if relay_log and os.path.isfile(relay_log) else ""
    fights = re.findall(r"koth: fight venue=\d+ mode=(\d+) slots=\[([\d ]+)\]", rtext)
    overs = re.findall(r"koth: fight over how=(\d+) winner=(\d+) loser=(\d+) streak=(\d+)", rtext)
    calls = re.findall(r"koth: calling ((?:c=\S+(?: and )?)+)", rtext)
    want_mode = "3" if fighting == 4 else "2"
    out["relay"] = {"fights": ["mode %s slots %s" % f for f in fights],
                    "over": ["how %s winner %s streak %s" % (o[0], o[1], o[3]) for o in overs],
                    "calls": len(calls)}
    if len(fights) < matches:
        problems.append("relay: %d FFA rotation fights started, want %d" % (len(fights), matches))
    for k, (mode, slots) in enumerate(fights[:matches]):
        n = fighting if k < short_from or left is None else min(players - 1, 4)
        wm = want_mode if n == fighting else ("3" if n == 4 else "2" if n == 3 else "0")
        if mode != wm or len(slots.split()) != n:
            problems.append("relay: fight %d mode %s slots [%s], want mode %s with %d" % (k + 1, mode, slots, wm, n))
    if len(overs) < matches:
        problems.append("relay: %d fights over, want %d" % (len(overs), matches))
    for k, o in enumerate(overs[:matches]):
        if o[0] != "1":
            problems.append("relay: fight %d ended how=%s (want 1, won)" % (k + 1, o[0]))
        elif k + 1 < len(fights) and o[1] not in fights[k + 1][1].split() and not (left is not None and o[1] == str(left)):
            # (a winner who left the room since, --results-leave, is not in the next fight: copy N has room slot N)
            problems.append("relay: fight %d's winner (slot %s) is not in fight %d" % (k + 1, o[1], k + 2))
    if players > 4 and len(fights) >= 2:
        seen = set(fights[0][1].split()) | set(fights[1][1].split())
        out["relay"]["fought_in_two"] = sorted(seen, key=int)
        if len(seen) < players:
            problems.append("relay: only slots %s fought in the first two fights of %d copies" % (sorted(seen), players))
    return out


def late_spectator_check(analyses, players, spectators, problems):
    """Spectators that came while the players' match ran (spectate_after): each watched fight against the
    players' fight with the same id (checksums compared and equal, the same winners, no desync); the
    spectators are taken out of the per-match rows."""
    out = {}
    ref = analyses.get(0, {}).get("started", [])
    for i in range(players, players + spectators):
        a = analyses.pop(i, None)
        if a is None:
            problems.append("late spectator copy %d: no log" % i)
            continue
        rows = []
        for m in a["started"]:
            p = next((x for x in ref if x.get("id") == m.get("id")), None)
            row = {"id": m.get("id"), "players_match": ref.index(p) + 1 if p else None, "checks": m.get("checks", 0),
                   "winners": m.get("winners"), "desync": (m.get("desync") or {}).get("step")}
            rows.append(row)
            if m.get("late"):
                row["late"] = m["late"]
            tag = "late spectator copy %d, fight %s: " % (i, m.get("id"))
            given_up = (m.get("late") or "").startswith("given up")     # too late or too slow: the next fight counts
            if p is None:
                problems.append(tag + "no player fight has its id")
            elif p.get("winners") != m.get("winners") and not given_up:
                problems.append(tag + "winners %s, the players' %s" % (m.get("winners"), p.get("winners")))
            if m.get("desync"):
                problems.append(tag + "desync at step %d (%s)" % (m["desync"]["step"], (m.get("desync_detail") or "")[:110]))
            if not m.get("checks") and not given_up:
                problems.append(tag + "no checksum compared")
            for g in m.get("gave_up", []):
                problems.append(tag + g[:120])
        if rows and (rows[-1].get("late") or "").startswith("given up"):
            problems.append("late spectator copy %d gave a fight up and watched none after it" % i)
        if not rows:
            problems.append("late spectator copy %d watched no fight" % i)
        out[str(i)] = rows
    return out


def stall_check(logs, relay_log, problems):
    """A run with a cut downlink (--drop-downlink, build 109): the relay cut and restored it, the copies showed the
    stall notice and resent the entries the other lacked, and none gave up."""
    import re
    out = {"copies": {}}
    try:
        rl = open(relay_log, encoding="utf-8", errors="replace").read()
    except OSError:
        rl = ""
    m = re.search(r"downlink cut is over \((\d+) datagrams dropped\)", rl)
    out["relay_cut"] = "is cut for" in rl and "(c=" in rl
    out["relay_dropped"] = int(m.group(1)) if m else None
    if not out["relay_cut"] or m is None:
        problems.append("the relay never cut (or never restored) the downlink")
    resends = notices = 0
    for i, p in sorted(logs.items()):
        text = logparse.read_text(p)
        lines = text.splitlines()
        c = {"resend_lines": sum(1 for l in lines if "[NETPLAY] resend: " in l),
             "notices": [l.split("): ", 1)[-1] for l in lines if "[NETPLAY] stall notice" in l][:6],
             "waited": [l.split("notice: ", 1)[-1] for l in lines if "notice: Waited " in l][:4],
             "gave_up": text.count("[NETPLAY] gave up"),
             "first_resend": next((l.split("] ", 1)[-1] for l in lines if "[NETPLAY] resend: " in l), None)}
        out["copies"][i] = c
        resends += c["resend_lines"]
        notices += len(c["notices"])
        if c["gave_up"]:
            problems.append("copy %d gave up waiting despite the resend window" % i)
    if not resends:
        problems.append("no copy resent any entries")
    if not notices:
        problems.append("no copy showed the stall notice")
    return out


def resume_check(logs, relay_log, cutter, expect, problems):
    """A run with a cut connection (--cut, build 110, the fight resume): what the relay held, and how each copy's
    long waits ended. expect: resume (held, back, the fight goes on in sync, nobody gives up), end (the hold runs out:
    today's end, the waiting copy reports the cut one left), limit (a cut is not held: "2 holds used"), none (no hold
    at all), stop (the waiting copy stopped waiting with START)."""
    import re
    out = {"copy": cutter[0], "spec": cutter[1], "expect": expect, "copies": {}}
    try:
        rl = open(relay_log, encoding="utf-8", errors="replace").read()
    except OSError:
        rl = ""
    rlines = [l.split("resume: ", 1)[-1] for l in rl.splitlines() if "resume: c=" in l]
    out["relay"] = rlines[:12]
    held = sum(1 for l in rlines if "its seat is held" in l)
    back = sum(1 for l in rlines if "came back" in l)
    ends = sum(1 for l in rlines if " ends: " in l)
    nohold = sum(1 for l in rlines if "is not held" in l)
    out.update({"held": held, "back": back, "ended": ends, "not_held": nohold, "moved": rl.count("moved to a new address")})
    gave_any = stopped = 0
    for i, p in sorted(logs.items()):
        text = logparse.read_text(p)
        lines = text.splitlines()
        c = {"cuts": text.count("[NETPLAY] tests: the connection is cut now"),
             "on": "[NETPLAY] resume: on for this fight" in text,
             "ends": [l.split("resume: ", 1)[-1] for l in lines if "[NETPLAY] resume: a " in l and " wait for " in l][:6],
             "notices": sorted({l.split("): ", 1)[-1].split(" (")[0] for l in lines
                                if "[NETPLAY] stall notice" in l})[:6],
             "sockets": text.count("[NETPLAY] resume: a new socket"),
             "gave_up": text.count("[NETPLAY] gave up"), "lost": text.count("seat was given up"),
             "not_in_time": text.count("did not get back in time"), "stopped": text.count("stopped waiting for player"),
             "hang_blocks": text.count("[HANG] no present"),
             "desync": text.count("[NETPLAY] desync in"), "left_report": text.count("left the match before it was decided"),
             "room_left": text.count("[NETPLAY] a player left the match")}
        out["copies"][i] = c
        gave_any += c["gave_up"]
        stopped += c["stopped"]
        if i == cutter[0] and not c["cuts"]:
            problems.append("copy %d was never cut" % i)
        if expect != "none" and not c["on"] and i < 2:     # spectators get no RESUME ON, only the HELD notices
            problems.append("copy %d never heard RESUME ON" % i)
        if c["desync"]:
            problems.append("copy %d went out of sync" % i)
        if c["hang_blocks"]:    # a held fight stands still up to 22 s with its notice up: no hang (hang_watch.c)
            problems.append("copy %d: the hang watch took the hold for a hang" % i)
    if expect == "resume":
        if not held or back < held:
            problems.append("the relay held %d and %d came back" % (held, back))
        if gave_any:
            problems.append("a copy gave up although the cut one came back")
    elif expect == "end":
        if not held or not ends:
            problems.append("the relay held %d, %d holds ran out (want both)" % (held, ends))
        if not gave_any and not any(c["left_report"] or c["room_left"] for c in out["copies"].values()):
            problems.append("no copy ended the fight after the hold")
    elif expect == "limit":
        if not nohold:
            problems.append("no cut went unheld (the limit never hit)")
    elif expect == "none":
        if held:
            problems.append("the relay held a seat (%d) in a run that must not hold" % held)
    elif expect == "stop":
        if not stopped:
            problems.append("no copy stopped waiting with START")
    return out


def leave_check(logs, leaver, players, problems):
    """A run with a leaver: what each copy that stayed did after the leave (netplay.c P_GONE)."""
    import re
    out = {"copy": leaver[0], "step": leaver[1], "copies": {}}
    rest = set()
    for i, p in sorted(logs.items()):
        text = logparse.read_text(p)
        if i == leaver[0]:
            out["left"] = "RECOMP_TEST_LEAVE_STEP" in text
            continue
        offline = text.count("it finishes offline") + text.count("[NETPLAY] gave up")
        m = re.search(r"\[NETPLAY\] player (\d+)'s port rests from step (\d+)", text)
        out["copies"][i] = {"offline": offline, "gone": text.count("[NETPLAY] player %d is gone" % (leaver[0] + 1)),
                            "rests_from": int(m.group(2)) if m else None,
                            "desync": text.count("[NETPLAY] desync in")}
        if m:
            rest.add(int(m.group(2)))
        if players - 1 >= 2:
            if offline:
                problems.append("copy %d went offline after the leave" % i)
            if not m:
                problems.append("copy %d never agreed the leaver's rest step" % i)
    if len(rest) > 1:
        problems.append("the copies agreed different rest steps: %s" % sorted(rest))
    if not out.get("left"):
        problems.append("copy %d never left" % leaver[0])
    return out


def rematch_tail(matches, p2):
    """The fights of an online rematch series: the first match, then Rematch from the results menu
    for each further one. The menu (battle/rematch) comes after the reward screen's save
    (MemCard.Save(battle/rewardun.swf)) with No chosen; left moves to Rematch (the menu reads left and right, not up and down). Player 1 chooses
    at 5 s, player 2 at 9 s, so player 1's choice is held and starts by itself once player 2's arrives
    (netplay_rematch_tick). The presses are anchored on the screen they are for and held 0.05 s: a
    0.3 s A on an unpaced copy (RECOMP_FLIP_HZ=0) went through two or three screens and chose No, and
    the old route's downs never moved the menu (2026-11-02)."""
    h = harness()
    tail = h.FIGHT_TAIL.replace("right:", "left:") if p2 else h.FIGHT_TAIL
    parts = [tail]
    # build 113: anchored on GetMatchSummary(0), once a match whatever the fighters (it asks once per fighter: two
    # calls a match in One on One, four in a Team room with CPU partners, where the old count of all calls fell behind).
    # A match every player lost (a Team room's CPUs won) saves no rewardun: such a series needs --ko-winner 0.
    for k in range(2, matches + 1):
        prev = "#%d" % (k - 1) if k > 2 else ""
        choose = "left:3:3.3,a:9:9.05" if p2 else "left:3:3.3,a:5:5.05"
        parts.append("@game.getmatchsummary(0%s,a:4:4.05,a:7:7.05" % prev)
        parts.append("@game.updatematchrewardspoints(%s,a:3:3.05" % prev)
        parts.append("@memcard.save( battle/rewardun%s,%s" % (prev, choose))
        parts.append(tail.replace("@game.startgame(", "@game.startgame(#%d" % k))
    if matches > 1:     # the last match's summary too (the run is done once every copy accepted it)
        parts.append("@game.getmatchsummary(0#%d,a:4:4.05,a:7:7.05,a:10:10.05" % matches)
    return ",".join(parts)


def online_rows(analyses, matches, require_hits=False, problems=None):
    """The per-match rows of an online result from each copy's analyze_copy(); appends problems."""
    problems = problems if problems is not None else []
    rows = []
    for i, a in analyses.items():
        for cr in a["crashes"]:
            problems.append("copy %d: %s" % (i, cr[1][0]))
    n = matches
    # King of the Hill with more than two copies: each match is fought by two of them (the others
    # watch), so a copy's k-th match is not the room's k-th; the matches go by their START seed, in
    # the order the copies saw them, each checked on the copies that fought it.
    by_seed = None
    if len(analyses) > 2 and any(m.get("koth") or (m.get("rot") and len(analyses) > 4)
                                 for a in analyses.values() for m in a["started"]):
        by_seed = []
        for i in sorted(analyses):
            for m in analyses[i]["started"]:
                seed = (m.get("start") or {}).get("seed")
                if seed and seed not in by_seed:
                    by_seed.append(seed)
    for k in range(n):
        if by_seed is not None:
            if k >= len(by_seed):
                problems.append("m%d: never started" % (k + 1))
                rows.append({"n": k + 1, "started": False})
                continue
            per = {i: m for i, a in analyses.items() for m in a["started"]
                   if (m.get("start") or {}).get("seed") == by_seed[k]}
            row = {"n": k + 1, "copies": sorted(per)}
            if len(per) < 2:
                problems.append("m%d: started on copy %s only" % (k + 1, ",".join(map(str, sorted(per)))))
        else:
            per = {i: a["started"][k] for i, a in analyses.items() if k < len(a["started"])}
            row = {"n": k + 1}
        if by_seed is None and len(per) < len(analyses):
            missing = [i for i in analyses if i not in per]
            problems.append("m%d: never started on copy %s" % (k + 1, ",".join(map(str, missing))))
            row["started"] = False
            if not per:
                rows.append(row)
                continue
        m0 = per[min(per)]
        st = m0.get("start") or {}
        row["start"] = "%s d%s%s" % (m0.get("mode") or "?", m0.get("delay"), " rematch" if not st else "")
        if st:
            row["venue"] = st.get("venue")
        row["load_s"] = [m.get("load_s") for m in per.values()]
        row["fe"] = [m.get("fe") or "?" for m in per.values()]
        hits = m0.get("hits") or {}
        row["hits"] = [hits.get(sl, 0) for sl in range(max([1] + [x + 1 for x in hits]))] if hits else []
        row["winners"] = m0.get("winners")
        row["ko"] = m0.get("ko")
        row["checks"] = min(m.get("checks", 0) for m in per.values())
        bots = [b for m in per.values() for b in m.get("bot", [])]
        if bots:
            row["bot"] = bots
        row["summary"] = ["%s%s" % ("cid " + ",".join(str(v) for _, v in sorted(m["summary"].items())) if m.get("summary") else "none",
                                    "" if m.get("rewards") else " NOT accepted") for m in per.values()]
        for i, m in per.items():
            tag = "m%d copy %d: " % (k + 1, i)
            if m.get("desync"):
                d = m["desync"]
                problems.append(tag + "desync at step %d (%s)" % (d["step"], (m.get("desync_detail") or "no detail")[:110]))
                if m.get("desync_fields"):
                    problems.append(tag + "desync fields: " + m["desync_fields"][:200])
                row["desync"] = d["step"]
            for g in m.get("gave_up", []):
                problems.append(tag + g[:120])
            if (m.get("fe") or "").startswith("BAD"):
                problems.append(tag + "front-end order " + m["fe"])
            if k < matches and not m.get("rewards"):
                problems.append(tag + "summary not accepted (no UpdateMatchRewardsPoints)")
            if any(v is None or v <= -99 for v in (m.get("summary") or {}).values()):
                problems.append(tag + "summary controller ids %s" % m["summary"])
            if m.get("crash"):
                row["crash"] = m["crash"][:100]
            for u in m.get("unplugged", []) + [r for r in m.get("refused", []) if "game files differ" in r]:
                problems.append(tag + u[:120])
            if any("game files differ" not in r for r in m.get("refused", [])):
                row["refused"] = row.get("refused", 0) + 1
        wins = {json.dumps(m.get("winners")) for m in per.values() if m.get("winners") is not None}
        if len(wins) > 1:
            problems.append("m%d: the copies disagree on the winners: %s" % (k + 1, ", ".join(sorted(wins))))
        # what each game reports to the accounts service ("match result: winners 0x..."): the same on
        # every copy, and in Team the whole winning side
        reported = {json.dumps(m.get("reported")) for m in per.values() if m.get("reported") is not None}
        if reported:
            row["reported"] = m0.get("reported") if m0.get("reported") is not None else json.loads(sorted(reported)[0])
        if len(reported) > 1:
            problems.append("m%d: the copies report different winners: %s" % (k + 1, ", ".join(sorted(reported))))
        if (st.get("type") == 1 and st.get("players") == 4 and row.get("reported") is not None
                and row["reported"] not in ([0, 1], [2, 3], [0, 1, 4, 5], [2, 3, 6, 7], [0, 1, 4], [2, 3, 5])   # 8-way sides too
                and not any(m.get("desync") for m in per.values())):
            problems.append("m%d: a Team result names %s, not a whole side" % (k + 1, row["reported"]))
        landed = [x for x in row["hits"] if x]
        if not landed:
            msg = "m%d: no hits landed (telemetry)" % (k + 1)
            if require_hits:
                problems.append(msg)
            else:
                row["note"] = "no hits landed"
        elif len(landed) < min(2, len(row["hits"])):
            row["note"] = "one slot landed no hits"
            if require_hits:
                problems.append("m%d: only one slot landed hits" % (k + 1))
        rows.append(row)
    more = (len(by_seed) - matches if by_seed is not None
            else max([0] + [len(a["started"]) - matches for a in analyses.values()]))
    if more > 0 and rows:
        rows[-1]["then"] = "%d more match(es) started (not checked)" % more
    return rows, not problems


def format_result(r):
    return compact_json(r)


# ---- gallery --------------------------------------------------------------------------------------

def gallery(page_ms=1500, timeout=300, lock_timeout=None, log=None, keep_roots=False, extra_env=None):
    """The online screens' sample pages (RECOMP_TEST_ONLINE_GALLERY), one PNG each. extra_env adds
    switches, e.g. RECOMP_TEST_ONLINE_GALLERY_ONLY=stats or RECOMP_BUTTON_ICONS=playstation."""
    t0 = time.time()
    s = copies.Session("gallery", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "gallery", "ok": False}
    try:
        out = os.path.join(s.dir, "gallery")
        os.makedirs(out, exist_ok=True)
        h = harness()
        env = {"RECOMP_TEST_OPEN_ONLINE": "1", "RECOMP_TEST_ONLINE_GALLERY": str(int(page_ms)),
               "RECOMP_OVERLAY_SHOT_DIR": out, "RECOMP_OVERLAY_SHOT_MS": str(int(page_ms)),
               "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
               "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"])}
        env.update(extra_env or {})
        c = s.launch(0, env=env, watch=WATCH)
        deadline = time.time() + timeout
        last_n, last_t = 0, time.time()
        while time.time() < deadline and c.alive():
            n = len(glob.glob(os.path.join(out, "*.bmp")))
            if n != last_n:
                last_n, last_t = n, time.time()
            elif n and time.time() - last_t > max(6.0, 4 * page_ms / 1000.0):
                break
            time.sleep(1.0)
        s.poll()
        pngs = []
        try:
            from PIL import Image
            for b in sorted(glob.glob(os.path.join(out, "*.bmp"))):
                p = b[:-4] + ".png"
                Image.open(b).convert("RGB").save(p)
                os.remove(b)
                pngs.append(os.path.basename(p))
        except ImportError:
            pngs = [os.path.basename(b) for b in sorted(glob.glob(os.path.join(out, "*.bmp")))]
        text = logparse.read_text(c.log)
        result.update({"ok": bool(pngs) and not _faults(text), "pages": len(pngs), "dir": _relpath(out),
                       "first": pngs[:3], "faults": _faults(text), "log": _relpath(c.log)})
    finally:
        _finish(s, result, t0)
    return result


# ---- build 97: host kick, the quick ping limits, AFK in rooms ----------------------------------------

LOBBY97_CASES = ("kick", "quick", "quickmax", "afk")


def lobby97(case="kick", timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None):
    """Build 97's lobby features with a local relay and two copies in the quick-match hub (RECOMP_NETPLAY=quick),
    which never ready (RECOMP_TEST_READY_PLAYERS=3), so their room stays in its lobby:
      kick      copy 0 hosts and removes copy 1 after 5 s (RECOMP_TEST_KICK_AFTER_S); copy 1 JOINs that room again
                (refused, ERROR 16) and then quick-matches, which must not put it back there (RECOMP_TEST_REJOIN)
      quick     simulated relay pings 150 ms apart (RECOMP_TEST_RELAY_PINGS): two rooms at first, one once the
                limit widens at 20 s (the relay moves the younger room's player)
      quickmax  the same, copy 1 with a Quick Match max ping of 100 ms: still apart after 55 s (never widened)
      afk       the relay's AFK limit 40 s, warning 15 s (-room-afk, -room-afk-warn): both copies are warned, removed,
                and the room closes; copy 1 has the online screens open for a capture of the warning
    The checks read the copies' and the relay's logs."""
    t0 = time.time()
    if case not in LOBBY97_CASES:
        raise SystemExit("lobby97: --case is one of %s" % ", ".join(LOBBY97_CASES))
    timeout = timeout or {"kick": 150, "quick": 150, "quickmax": 160, "afk": 170}[case]
    s = copies.Session("lobby97-" + case, lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "lobby97", "case": case, "ok": False}
    try:
        extra = ["-ping-sum"]
        if case == "afk":
            extra += ["-room-afk", "40s", "-room-afk-warn", "15s"]
        s.relay(relay_port, extra=extra)
        relay_log = os.path.join(s.dir, "relay%d.err" % (len(s.relays) - 1))
        shots = os.path.join(s.dir, "shots")
        os.makedirs(shots, exist_ok=True)
        for i in range(2):
            env = {"RECOMP_NETPLAY": "quick", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                   "RECOMP_NETPLAY_QUICK": "0,2", "RECOMP_NETPLAY_NAME": "Copy %d" % i, "RECOMP_TEST_READY_PLAYERS": "3",
                   "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                   # a branch before the release commit still says 96 in config/remaster-version.txt; the relay gates
                   # the new behaviour on the HELLO's build number
                   "RECOMP_TEST_LOCAL_BUILD": "97"}
            if i == 1:
                env["RECOMP_TEST_QUICK_DELAY_MS"] = "3000"      # copy 0's room first: it hosts
            if case == "kick":
                env["RECOMP_TEST_KICK_AFTER_S" if i == 0 else "RECOMP_TEST_REJOIN"] = "5" if i == 0 else "1"
            if case in ("quick", "quickmax"):
                env["RECOMP_TEST_RELAY_PINGS"] = "70,0,0" if i == 0 else "80,0,0"   # 150 ms apart on Europe
            if case == "quickmax" and i == 1:
                env["RECOMP_TEST_QUICK_MAX_PING"] = "100"
            if case == "afk" and i == 1:
                env.update({"RECOMP_TEST_OPEN_ONLINE": "1", "RECOMP_OVERLAY_SHOT_DIR": shots, "RECOMP_OVERLAY_SHOT_MS": "2000"})
            for k, v in (extra_env or {}).items():
                name, _, only = k.partition("@")
                if not only or (only.isdigit() and int(only) == i):
                    env[name] = v
            s.launch(i, env=env, watch=WATCH)
        deadline = time.time() + timeout
        while time.time() < deadline and all(c.alive() for c in s.copies.values()):
            s.poll()
            relay = logparse.read_text(relay_log) if os.path.isfile(relay_log) else ""
            texts = [logparse.read_text(s.copies[i].log) for i in range(2)]
            done = {"kick": "after the quick match in room" in texts[1],
                    "quick": "moved from room" in relay,
                    "quickmax": False,
                    "afk": relay.count("(afk, limit") >= 2 and "closed (empty)" in relay}[case]
            if done:
                time.sleep(2)
                break
            time.sleep(1.0)
        s.poll()
        relay = logparse.read_text(relay_log) if os.path.isfile(relay_log) else ""
        texts = [logparse.read_text(s.copies[i].log) for i in range(2)]
        if case == "kick":
            checks = {
                "host_kicked": "the host removes Copy 1" in texts[0],
                "relay_logged_kick": " kick: c=" in relay and "removed by the host" in relay,
                "guest_told": "You were removed from the room by its host. (ERROR 16)" in texts[1],
                "rejoin_refused": "You were removed from that room by its host: you can join it again in" in texts[1]
                                  and "refused c=" in relay,
                "quick_not_back": "(not the room it was removed from)" in texts[1],
            }
        elif case == "quick":
            checks = {
                "apart_at_first": "pair ping 150 ms over 120 ms" in relay,
                "merged_at_20s": "moved from room" in relay and "stage limit 180 ms" in relay,
                "copy_followed": "quick match: the relay put this PC into room" in texts[0] + texts[1],
            }
        elif case == "quickmax":
            checks = {
                "refused_by_own_limit": "over a player's max ping 100 ms" in relay,
                "never_merged": "moved from room" not in relay,
            }
        else:
            pngs = sorted(glob.glob(os.path.join(shots, "*.bmp")))
            checks = {
                "warned": relay.count("afk warning to c=") >= 2 and "AFK warning, the relay removes this PC" in texts[1],
                "removed_both": relay.count("(afk, limit 40 s)") >= 2,
                "room_closed": "closed (empty)" in relay,
                "game_told": "You were removed from the room: no activity for a long time. (ERROR 17)" in texts[1],
            }
            try:
                from PIL import Image
                out = []
                for b in pngs:
                    p = b[:-4] + ".png"
                    Image.open(b).convert("RGB").save(p)
                    os.remove(b)
                    out.append(os.path.basename(p))
                result["shots"] = _relpath(shots)
                result["shot_count"] = len(out)
            except ImportError:
                result["shots"] = _relpath(shots)
        faults = [f for t in texts for f in _faults(t)]
        result.update({"ok": all(checks.values()) and not faults, "checks": checks, "faults": faults,
                       "logs": [_relpath(s.copies[i].log) for i in range(2)], "relay_log": _relpath(relay_log)})
    finally:
        _finish(s, result, t0)
    return result


# ---- build 112 (#227): the overlay key over an online room --------------------------------------------
# Pad presses while the settings panel is over the room: every one of them would move the game's main menu
# (Online.Focus) or open one of its screens if it reached the game. A is left out: on the panel it would change
# whichever setting has the focus.
OVERLAY_ROOM_PRESSES = ["dpad_down", "dpad_down", "dpad_right", "dpad_left", "dpad_up", "x", "y", "start", "back"]


def overlay_room(timeout=150, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None):
    """One copy opens its own room (RECOMP_TEST_CREATE_ROOM, nobody joins) with the online screens up
    (RECOMP_TEST_OPEN_ONLINE), then through the control channel: the overlay key (as F1) opens the settings
    over the room and B goes back to the room; the key again, pad presses on the panel, and the key goes back
    to the room. Checks: the overlay says online+settings / online at each step (the room is never
    shut), and the game's own front end shows no new screen and no cursor move (GetScreenInfo, Online.Focus)
    from the first key on. Overlay pictures every second in <session>/shots."""
    t0 = time.time()
    s = copies.Session("overlayroom", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "overlayroom", "ok": False}
    try:
        s.relay(relay_port)
        shots = os.path.join(s.dir, "shots")
        os.makedirs(shots, exist_ok=True)
        env = dict(VIRTUAL_PAD_ENV)
        env.update({"RECOMP_INPUT_VIRTUAL_PADS": "1",
                    "RECOMP_NETPLAY": "quick", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                    "RECOMP_NETPLAY_QUICK": "0,2", "RECOMP_NETPLAY_NAME": "Copy 0", "RECOMP_TEST_READY_PLAYERS": "3",
                    "RECOMP_TEST_CREATE_ROOM": "private", "RECOMP_TEST_OPEN_ONLINE": "1",
                    "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                    "RECOMP_OVERLAY_SHOT_DIR": shots, "RECOMP_OVERLAY_SHOT_MS": "1000"})
        # No pad script here: every press comes from the control channel. With RECOMP_PAD_SCRIPT_VIRTUAL the
        # empty script still writes "nothing held" to the virtual pad at each of the game's pad reads
        # (usb_gamepad.c pad_script_apply), so a control press was often released before the input thread
        # sampled it, and B on the settings panel was never seen (3 of 4 runs).
        env.pop("RECOMP_PAD_SCRIPT_VIRTUAL", None)
        env.update(extra_env or {})
        c = s.launch(0, env=env, watch=WATCH)
        steps = []

        def overlay_now():
            st = s.control(0, "state")
            return st.get("overlay") if "error" not in st else None

        def step(name, want, wait=8.0):
            # 1.5 s to settle, then up to `wait` more for the wanted state: a frame standstill of a few
            # seconds (no overlay frames, so no key taken) must not send the next press before this one landed
            time.sleep(1.5)
            t1 = time.time()
            got = overlay_now()
            while got != want and time.time() - t1 < wait:
                time.sleep(0.25)
                got = overlay_now()
            steps.append({"step": name, "overlay": got, "want": want, "ok": got == want,
                          "waited_s": round(time.time() - t1, 1)})

        deadline = time.time() + timeout
        ready = False
        result["to_menu"] = nav.to_menu(s.control, 0, timeout=max(30, timeout - 30))     # the title's START and A
        while time.time() < deadline and c.alive():
            s.poll()
            text = logparse.read_text(c.log)
            if "[NETPLAY] tests: room " in text and " created (" in text and overlay_now() == "online":
                ready = True
                break
            time.sleep(1.0)
        checks = {"room_up": ready}
        if ready:
            time.sleep(3)
            mark = len(logparse.read_text(c.log))
            s.control(0, "overlay")
            step("key: settings over the room", "online+settings")
            s.control(0, "press 0 b 150")
            step("B: back to the room", "online")
            s.control(0, "overlay")
            step("key: settings again", "online+settings")
            for ctl in OVERLAY_ROOM_PRESSES:
                s.control(0, "press 0 %s 150" % ctl)
                time.sleep(0.6)
            step("pad presses on the panel", "online+settings")
            s.control(0, "overlay")
            step("key again: back to the room", "online")
            time.sleep(1.0)
            s.poll()
            after = logparse.read_text(c.log)[mark:]
            game_calls = [l for l in after.splitlines()
                          if "Control.GetScreenInfo(" in l or "Online.Focus(" in l or "Game.FEScreenLoaded(" in l]
            st = s.control(0, "state")
            checks.update({
                "overlay_steps": all(x["ok"] for x in steps),
                "game_menu_unchanged": not game_calls,
                "never_shut": "[UI] overlay closed" not in after,
                "settings_over_room": after.count("[UI] settings opened over the online screen") == 2,
            })
            result.update({"steps": steps, "game_calls": game_calls[:10], "screen": st.get("screen"),
                           "online_status": (st.get("online") or {}).get("status")})
        text = logparse.read_text(c.log)
        faults = _faults(text)
        try:
            from PIL import Image
            for b in sorted(glob.glob(os.path.join(shots, "*.bmp"))):
                Image.open(b).convert("RGB").save(b[:-4] + ".png")
                os.remove(b)
        except ImportError:
            pass
        result.update({"ok": all(checks.values()) and not faults, "checks": checks, "faults": faults,
                       "log": _relpath(c.log), "shots": _relpath(shots)})
    finally:
        _finish(s, result, t0)
    return result


# ---- towers (T0) -----------------------------------------------------------------------------------

TOWERS_WATCH = ["[CRASH]", "[WATCHDOG]", "[TOWERS] window:", "decided at step", "[SOCIAL-UI] locker=", "[SOCIAL-UI] hub", "[TOWERS] run saved", " won (", " lost: the run",
                "save and quit", "set up: slot levels", "[TOWERS] run start", "[TOWERS] run resumed",
                "the game ends in floor 3", "[TOWERS] board (month)", "fight?format=text floor 3",
                "test pad: r", "test pad: y", "test pad: x", "[TOWERS] board (week)", "page: the Weekly's card", "test pad: a", "test pad: u",
                # build 108: the Team Tower's player 2 sign-in
                "partner sign-in: code", "waiting for player 2's confirm", "player 2 confirmed"]


# ---- build 115: STANDARD and COMMUNITY, the offer to switch modes ------------------------------------

MODE_OFFER = "waits on EU: offering to switch"


def mode_offer(timeout=420, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None):
    """One player searches COMMUNITY, another STANDARD (both with --content-root: community fighters and skins, whose screens.viv was composed over <data>/override: the
    menu starts the match by its Online.Tick()).
    Copy 0 waits in its COMMUNITY quick room (fighter 100, the test session). Copy 1 is driven like a player through
    the control channel: A on QUICK MATCH, then it waits in a STANDARD room of its own. Checks: they are in two rooms;
    the offer comes no sooner than 20 s after copy 1's search and is there by 45 s; LB takes it; both are then in one
    COMMUNITY room; copy 1's remembered COMMUNITY pick (settings: fighter 55 in its skin 1) is what A readies there; one
    match ends without a desync. Overlay pictures of copy 1 every second in <session>/shots."""
    t0 = time.time()
    s = copies.Session("modeoffer", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "modeoffer", "ok": False}
    try:
        s.relay(relay_port, extra=["-ping-sum"])
        names = ["Copy 0", "Copy 1"]
        acc_port = relay_port + 100         # QUICK MATCH on the hub asks for a signed-in player
        tokens = s.accounts(acc_port, names)
        relay_log = os.path.join(s.dir, "relay0.err")
        shots = os.path.join(s.dir, "shots")
        os.makedirs(shots, exist_ok=True)
        ini = os.path.join(s.dir, "copy1-settings.ini")
        with open(ini, "w", encoding="utf-8") as f:
            f.write("[launcher]\nskip = 1\n[online]\nfighter = 22\ncommunity_fighter = 55\ncommunity_skin = 1\nfighter_mode = 0\n")
        for i in range(2):
            env = dict(VIRTUAL_PAD_ENV)
            env.update({"RECOMP_INPUT_VIRTUAL_PADS": "1", "RECOMP_NETPLAY_SERVER": "eu",
                        "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_NAME": "Copy %d" % i,
                        "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port, "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                        "RECOMP_ROLLBACK": "off", "RECOMP_TEST_KO_STEP": "600,0", "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR})
            if i == 0:
                env.update({"RECOMP_NETPLAY": "quick", "RECOMP_NETPLAY_QUICK": "0,2", "RECOMP_TEST_QUICK_MODE": "community",
                            "RECOMP_NETPLAY_FIGHTER": "100",
                            "RECOMP_PAD_SCRIPT": harness().build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                                            online_tail(1, 2, False))})
            else:
                env.pop("RECOMP_PAD_SCRIPT_VIRTUAL", None)      # every press comes from the control channel (overlay_room)
                env.update({"RECOMP_NETPLAY": "lobby", "RECOMP_SETTINGS": ini, "RECOMP_TEST_OPEN_ONLINE": "1",
                            "RECOMP_OVERLAY_SHOT_DIR": shots, "RECOMP_OVERLAY_SHOT_MS": "1000"})
            for k, v in (extra_env or {}).items():
                name, _, only = k.partition("@")
                if not only or (only.isdigit() and int(only) == i):
                    env[name] = v
            s.launch(i, env=env, watch=WATCH)
            time.sleep(3)
        text = lambda i: logparse.read_text(s.copies[i].log)
        deadline = time.time() + timeout

        def until(done, secs):
            end = min(deadline, time.time() + secs)
            while time.time() < end and all(c.alive() for c in s.copies.values()):
                s.poll()
                if done():
                    return True
                time.sleep(0.5)
            return False

        checks, steps = {}, {}
        overlay = lambda: s.control(1, "state").get("overlay")
        nav.to_menu(s.control, 1, timeout=120)
        checks["hub_up"] = until(lambda: overlay() == "online", 60)
        checks["copy0_searches_community"] = until(lambda: "COMMUNITY" in "".join(re.findall(r"quick match: mode .*", text(0))), 60)
        time.sleep(3)
        s.control(1, "press 0 a 150")
        searched = time.time()
        checks["copy1_searches_standard"] = until(lambda: "STANDARD" in "".join(re.findall(r"quick match: mode .*", text(1))), 20)
        checks["offered"] = until(lambda: MODE_OFFER in text(1), 45)
        steps["offer_after_s"] = round(time.time() - searched, 1)
        checks["not_before_20_s"] = steps["offer_after_s"] >= 19.5
        relay = logparse.read_text(relay_log)
        checks["two_rooms"] = len(set(re.findall(r"quick: c=\S+ \([^)]*\) opened room (\S+)", relay))) >= 2
        time.sleep(3)                                       # the pictures of the offer
        steps["lb"] = s.control(1, "press 0 black 150")     # LB is the pad's black button there
        checks["switched"] = until(lambda: "quick: switching to COMMUNITY" in text(1), 15)
        time.sleep(6)
        for _ in range(3):                                  # READY with the remembered pick
            if " starts in " in text(1) or "[NETPLAY] START" in text(1):
                break
            s.control(1, "press 0 a 150")
            if until(lambda: " starts in " in text(1) or " starts in " in text(0), 45):
                break
        checks["match_started"] = all("[NETPLAY] START: fighters" in text(i) for i in range(2))
        over = lambda i: "Game.GetMatchSummary(" in text(i)
        checks["match_over"] = until(lambda: over(0) and over(1), 240)
        time.sleep(2)
        s.poll()
        texts = [text(0), text(1)]
        checks["no_desync"] = not any("[NETPLAY] desync in" in t or "[NETPLAY] gave up" in t for t in texts)
        checks["skin_played"] = "[SKINS] START: skins" in texts[1]
        faults = [f for t in texts for f in _faults(t)]
        steps["relay"] = re.findall(r"(quick: c=.*|room \S+ (?:joined|started|settings changed).*)", logparse.read_text(relay_log))[:20]
        try:
            from PIL import Image
            for b in sorted(glob.glob(os.path.join(shots, "*.bmp"))):
                Image.open(b).convert("RGB").save(b[:-4] + ".png")
                os.remove(b)
        except ImportError:
            pass
        result.update({"ok": all(checks.values()) and not faults, "checks": checks, "steps": steps, "faults": faults,
                       "logs": [_relpath(s.copies[i].log) for i in range(2)], "relay_log": _relpath(relay_log),
                       "shots": _relpath(shots)})
    finally:
        _finish(s, result, t0)
    return result


def _towers_overlay_pngs(folder, prefix, out_dir, shots, per_label=3):
    """The overlay's own pictures (RECOMP_OVERLAY_SHOT_DIR: <ms>-<label>.bmp, the overlay included, which a window
    capture is not) of the TOWERS labels as PNGs: per_label of each label, spread over its run."""
    try:
        from PIL import Image
    except ImportError:
        return
    by = {}
    for f in sorted(glob.glob(os.path.join(folder, "*-towers*.bmp"))):
        by.setdefault(os.path.basename(f).split("-", 1)[1][:-4], []).append(f)
    for label, files in sorted(by.items()):
        if len(files) > per_label:
            files = [files[k * (len(files) - 1) // (per_label - 1)] for k in range(per_label)]
        for n, f in enumerate(files):
            path = os.path.join(out_dir, "%s-%s-%d.png" % (prefix, label, n))
            try:        # the last capture may be cut short when the copy is stopped while it writes it
                im = Image.open(f)
                im.thumbnail((1280, 720))
                im.save(path)
            except OSError:
                continue
            shots.append(_relpath(path))


def _towers_phase(s, i, env, until, shots, shot_plan, timeout, hook=None, fixture=None):
    """One copy of the towers test: runs until the log has `until` (count, text) or the timeout; pictures by
    shot_plan: (log text, its nth time, seconds after, name), and the overlay's own pictures of each TOWERS screen.
    hook(copy), when given, runs on every poll (build 108: player 2's phone claims the sign-in code). fixture: a save
    fixture folder for the copy."""
    env = dict(env)
    env["RECOMP_OVERLAY_SHOT_DIR"] = os.path.join(s.dir, "overlay%d" % i)
    os.makedirs(env["RECOMP_OVERLAY_SHOT_DIR"], exist_ok=True)
    c = s.launch(i, env=env, watch=TOWERS_WATCH, fixture=fixture)
    deadline = time.time() + timeout
    due = []
    done = set()
    reached = False
    while time.time() < deadline and c.alive():
        s.poll()
        w = c.watch
        if w.count("[CRASH]") or w.count("[WATCHDOG]"):
            time.sleep(2)
            break
        if hook:
            hook(c)
        for k, (text, nth, after, name) in enumerate(shot_plan):
            if k not in done and w.count(text) >= nth:
                done.add(k)
                due.append((time.time() + after, name))
        for item in list(due):
            if time.time() >= item[0]:
                due.remove(item)
                _png(s, i, item[1], shots)
        n, text = until
        if w.count(text) >= n and not due:
            reached = True
            time.sleep(1)
            break
        time.sleep(0.25)
    if c.alive():
        c.proc.kill()
        try:
            c.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            pass
    _towers_overlay_pngs(env["RECOMP_OVERLAY_SHOT_DIR"], "p%d" % (i + 1), s.dir, shots)
    return c, reached


def _towers_signed_in(s, h, base, script, extra_env, shots, phases, problems, timeout):
    """T1 (build 97), signed in against a local account service with Towers on (accounts -towers, a test session):
    5. Uptown: the service deals the seed and the run; two floors won (15 s knockouts, past the plausibility check),
       then the game ends 4 s into floor 3's fight (RECOMP_TEST_TOWERS_EXIT_IN_FIGHT: a closed or crashed game).
    6. The next start opens TOWERS: the fight left open is a loss (the run ends with 2 floors, its "left" report goes
       to the service), the page's note, and the BOARD (X) with the player's place: pictures. The service's board is
       read back: Copy 0 on Uptown with 2 floors, the run ended."""
    import urllib.request
    acc_port = 18900 + (os.getpid() % 50) * 2
    name = "Copy 0"
    try:
        tokens = s.accounts(acc_port, [name], extra=["-towers"])
    except (OSError, RuntimeError, SystemExit) as error:
        phases.append({"phase": "signed-in", "skipped": str(error)})
        return
    towers_file = os.path.join(s.dir, "towers-signed.json")
    signed = dict(base, RECOMP_TOWERS_FILE=towers_file, RECOMP_ACCOUNT_SERVER="127.0.0.1:%d" % acc_port,
                  RECOMP_ACCOUNT_TEST_TOKEN=tokens[name])
    signed.pop("RECOMP_TEST_TOWERS_SEED", None)
    # 5: two floors won, the game ends in floor 3's fight
    env = dict(signed, RECOMP_TEST_TOWERS="1,55", RECOMP_TEST_KO_STEP="900,0", RECOMP_PAD_SCRIPT=script(4),
               RECOMP_TEST_TOWERS_EXIT_IN_FIGHT="3")
    env.update(extra_env or {})
    c, ok = _towers_phase(s, 4, env, (1, "the game ends in floor 3"), shots, [("set up: slot levels", 1, 8, "p5-fight1")],
                          timeout or 900)
    text = logparse.read_text(c.log)
    run = re.search(r"service: run (\w+), seed ([0-9A-F]+), (\d+) floors[^\n]*?(on the board|off the board: \w*)", text)
    reports = re.findall(r"service /api/towers/fight\?format=text floor (\d+): HTTP (\d+)", text)
    phases.append({"phase": "signed-in-climb", "reached": ok or "the game ends in floor 3's fight" in text,
                   "run": run and run.group(1), "board": run and run.group(4), "reports": reports,
                   "input_logs": re.findall(r"input log of floor (\d+) \(\d+ bytes\): HTTP (\d+)", text), "log": _relpath(c.log)})
    if not run:
        problems.append("signed in: the service dealt no run")
    elif "on the board" not in run.group(4):
        problems.append("signed in: the Uptown run is off the board (%s)" % run.group(4))
    if "the game ends in floor 3's fight" not in text:     # (the copy is gone at once: read the log, not the watch)
        problems.append("signed in: the game did not end in floor 3's fight")
    if [r for r in reports if r[1] != "200"]:
        problems.append("signed in: a report was refused: %s" % reports)
    # 6: the next start: the fight left open is a loss; TOWERS with the note and the board
    env = dict(signed, RECOMP_TEST_OPEN_ONLINE="towers", RECOMP_TEST_TOWERS_BOARD="1",
               RECOMP_PAD_SCRIPT=h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"]))
    env.update(extra_env or {})
    c, ok = _towers_phase(s, 5, env, (1, "fight?format=text floor 3"), shots,
                          [("[TOWERS] board (month)", 1, 3.0, "p6-board")], timeout or 300)
    time.sleep(1)
    text = logparse.read_text(c.log)
    left = re.search(r"UPTOWN: the game closed during floor (\d+)'s fight: a loss, the run ends with (\d+)", text)
    sent = re.findall(r"service /api/towers/fight\?format=text floor 3: HTTP (\d+)[^\n]*", text)
    board = ""
    try:
        with urllib.request.urlopen("http://127.0.0.1:%d/api/towers/board?format=text&tower=1&season=all" % acc_port,
                                    timeout=5) as r:
            board = r.read().decode("utf-8", "replace")
    except OSError as error:
        board = "unreachable: %s" % error
    row = re.search(r"row=1\|1\|\d+\|%s\|(\d+)\|" % re.escape(name), board)
    phases.append({"phase": "left-open-is-a-loss", "reached": ok, "left": left and left.groups(), "sent": sent,
                   "board": board.strip().splitlines()[:8], "log": _relpath(c.log)})
    if not left or left.group(1) != "3" or left.group(2) != "2":
        problems.append("signed in: the fight left open was not a loss on floor 3")
    if not sent or not sent[0].startswith("200"):
        problems.append("signed in: the left fight's report did not reach the service (%s)" % sent)
    if not row or row.group(1) != "2":
        problems.append("signed in: the service's board has not Copy 0 with 2 floors (%s)" % board.strip()[:200])


def towers(timeout=None, lock_timeout=None, log=None, keep_roots=False, extra_env=None, content=None):
    """Towers (T0), offline, four copies one after the other on one run file (RECOMP_TOWERS_FILE in the run's folder):
    1. Uptown (seed 1234, Doc): three floors won by the test knockout (winner slot 0), every one a save point; the
       climb's pictures; the game then closes mid-climb.
    2. Five Boroughs with chapters of 2 (RECOMP_TEST_TOWERS_CHAPTER), a community fighter on floor 3 when the content
       root has one: two floors won, SAVE AND QUIT on the climb after floor 2; the hub opens on TOWERS (picture).
    3. Five Boroughs resumed: floor 3 against the community fighter (a bank), won.
    4. Uptown resumed on floor 4 and lost (the CPU's test knockout): the run ends, the end screen (picture), A back
       to TOWERS. The run file is checked after each copy.
    4b. Build 101 (report #204): a won and a lost floor whose REMATCH? prompt gets no press at all: the run must go on
       by itself (the prompt answered from the game's update). content: a content root with community fighters
       (DJ_CONTENT, e.g. one setup/mods.py filled; ffny_fighters.bin in its composed files)."""
    t0 = time.time()
    s = copies.Session("towers", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "towers", "ok": False, "params": {"content": content}}
    shots, problems, phases = [], [], []
    try:
        h = harness()
        towers_file = os.path.join(s.dir, "towers-run.json")      # (the account service keeps its own towers.json here)
        base = {"RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR, "RECOMP_TOWERS_FILE": towers_file,
                "RECOMP_TEST_TOWERS_SEED": "1234", "RECOMP_OVERLAY_SHOT_MS": "500"}

        def script(matches):
            return h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], towers_tail(matches))

        def read_file():
            try:
                with open(towers_file, encoding="utf-8") as f:
                    return json.load(f)
            except (OSError, ValueError):
                return None

        def run_of(data, tower):
            for r in (data or {}).get("runs", []):
                if r.get("tower") == tower:
                    return r
            return None

        if os.environ.get("DJ_TOWERS_SIGNED_ONLY"):     # only the signed-in phases (5 and 6)
            _towers_signed_in(s, h, base, script, extra_env, shots, phases, problems, timeout)
            result.update({"ok": not problems, "phases": phases, "problems": problems, "shots": shots})
            return result
        old_content = os.environ.get("DJ_CONTENT")
        # 1: Uptown, three floors
        env = dict(base, RECOMP_TEST_TOWERS="1,55", RECOMP_TEST_KO_STEP="600,0", RECOMP_PAD_SCRIPT=script(4))
        env.update(extra_env or {})
        c, ok = _towers_phase(s, 0, env, (3, " won ("), shots, [("set up: slot levels", 1, 8, "p1-fight1")],
                              timeout or 900)
        text = logparse.read_text(c.log)
        data = read_file()
        r1 = run_of(data, 1)
        levels = re.findall(r"floor (\d+) set up: slot levels (\d+) (\d+)", text)
        phases.append({"phase": "uptown-climb", "reached": ok, "won": len(re.findall(r"floor \d+ won \(", text)),
                       "levels": levels, "saved_floor": r1 and r1.get("floor"), "best": data and data.get("best"),
                       "log": _relpath(c.log)})
        if not ok or not r1 or r1.get("floor") != 4:
            problems.append("uptown: three floors were not climbed and saved (file floor %s)" % (r1 and r1.get("floor")))
        if levels and any(l[1] != "1" for l in levels):
            problems.append("uptown: the climber's slot word was not Normal")
        content = content or os.environ.get("DJ_CONTENT")
        if content:
            os.environ["DJ_CONTENT"] = content
        # 2: Five Boroughs, chapters of 2, save and quit after floor 2
        env = dict(base, RECOMP_TEST_TOWERS="2,55", RECOMP_TEST_KO_STEP="600,0", RECOMP_PAD_SCRIPT=script(3),
                   RECOMP_TEST_TOWERS_CHAPTER="2", RECOMP_TEST_TOWERS_QUIT="2", RECOMP_TEST_TOWERS_OPPONENT="3:community")
        env.update(extra_env or {})
        c, ok = _towers_phase(s, 1, env, (1, "save and quit"), shots, [("save and quit", 1, 4.0, "p2-towers-page")],
                              timeout or 600)
        text = logparse.read_text(c.log)
        r2 = run_of(read_file(), 2)
        community = re.findall(r"test: fighter (\d+) on floor 3", text)
        phases.append({"phase": "five-boroughs-quit", "reached": ok, "saved_floor": r2 and r2.get("floor"),
                       "community": community, "floors": r2 and r2.get("floors"), "log": _relpath(c.log)})
        if not ok or not r2 or r2.get("floor") != 3:
            problems.append("five boroughs: no save and quit at floor 2 (file floor %s)" % (r2 and r2.get("floor")))
        # 3: Five Boroughs resumed: floor 3
        env = dict(base, RECOMP_TEST_TOWERS="2,resume", RECOMP_TEST_KO_STEP="600,0", RECOMP_PAD_SCRIPT=script(2),
                   RECOMP_TEST_TOWERS_CHAPTER="2")
        env.update(extra_env or {})
        c, ok = _towers_phase(s, 2, env, (1, " won ("), shots, [("set up: slot levels", 1, 8, "p3-fight-floor3")],
                              timeout or 600)
        text = logparse.read_text(c.log)
        m = re.search(r"floor 3 of \d+: fighter \d+ against (\d+)", text)
        bank = re.findall(r"\[BANKS\][^\n]*", text)
        phases.append({"phase": "five-boroughs-resume", "reached": ok, "opponent": m and int(m.group(1)),
                       "banks": bank[:3], "resumed": "run resumed: FIVE BOROUGHS" in text, "log": _relpath(c.log)})
        if not ok or "run resumed: FIVE BOROUGHS, seed" not in text:
            problems.append("five boroughs: the saved climb was not resumed and won")
        if community and m and int(m.group(1)) != int(community[0]):
            problems.append("five boroughs: floor 3 was not the community fighter")
        if old_content is None:
            os.environ.pop("DJ_CONTENT", None)
        else:
            os.environ["DJ_CONTENT"] = old_content
        # 4: Uptown resumed and lost
        env = dict(base, RECOMP_TEST_TOWERS="1,resume", RECOMP_TEST_KO_STEP="600,1", RECOMP_PAD_SCRIPT=script(2),
                   RECOMP_TEST_TOWERS_END="a")
        env.update(extra_env or {})
        c, ok = _towers_phase(s, 3, env, (1, " lost: the run"), shots, [(" lost: the run", 1, 10.0, "p4-back")],
                              timeout or 600)
        text = logparse.read_text(c.log)
        data = read_file()
        phases.append({"phase": "uptown-loss", "reached": ok, "uptown_run_left": bool(run_of(data, 1)),
                       "best": data and data.get("best"), "log": _relpath(c.log)})
        if not ok or run_of(data, 1):
            problems.append("uptown: the loss did not end the run")
        if not data or data.get("best", [0])[0] != 3:
            problems.append("uptown: best floor is not 3 (%s)" % (data and data.get("best")))
        # 4b (build 101, report #204): the results' REMATCH? prompt with NO press on it: the pad presses only through
        # the summary and the rewards (a win: the earnings page and its save, 3 presses; a loss opens the rewards
        # screen on the prompt, 2 presses) and then nothing; the run must go on by itself (win: floor 2's window,
        # loss: the run over), the prompt answered from the game's update
        for k, (winner, presses, until) in enumerate((("0", 3, " won ("), ("1", 2, " lost: the run"))):
            idle_file = os.path.join(s.dir, "towers-idle-%d.json" % k)
            keys = ";".join("a@%d" % (4 + 3 * n) for n in range(presses))
            env = dict(base, RECOMP_TOWERS_FILE=idle_file, RECOMP_TEST_TOWERS="1,55", RECOMP_TEST_KO_STEP="600," + winner,
                       RECOMP_PAD_SCRIPT=h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5",
                                                             "game.getmatchsummary(0=" + keys], ""))
            env.update(extra_env or {})
            c, ok = _towers_phase(s, 6 + k, env, (1, until), shots, [("answered by itself", 1, 0.5, "p4b-idle-%d" % k)],
                                  timeout or 420)
            text = logparse.read_text(c.log)
            a = text.find("Game.GetMatchSummary(0)")
            presses_after = len(re.findall(r"\[PAD\] script: a sampled", text[a:])) if a >= 0 else -1
            answered = "no rematch prompt in a run: answered by itself" in text
            phases.append({"phase": "rematch-idle-" + ("win" if winner == "0" else "loss"), "reached": ok,
                           "answered": answered, "presses": presses_after, "log": _relpath(c.log)})
            if not ok or not answered:
                problems.append("rematch prompt (%s, no press on it): the run did not go on by itself" %
                                ("win" if winner == "0" else "loss"))
            if presses_after > presses:
                problems.append("rematch prompt: the pad pressed %d times after the summary (only %d meant)" %
                                (presses_after, presses))
        # 4c (build 103, crash reports of builds 100-102): Five Boroughs, three floors in a row, and on each floor's
        # results the player's own YES on the REMATCH? prompt right after it was answered by itself (it stays up while
        # the game goes to the menu; RECOMP_TEST_TOWERS_DOUBLE_REMATCH sends it, a timed press cannot hit that frame):
        # the second Rematch must be dropped, never a second Game.Quit() during the screen load (the next floor's fight
        # load crashed in sub_00087AF0)
        if not os.environ.get("DJ_TOWERS_SKIP_DOUBLE"):
            dbl_file = os.path.join(s.dir, "towers-double.json")
            fight_presses = h.build_pad_script(
                ["getscreeninfo(intmain/mainmenu=lt@0.5"] +
                ["game.getmatchsummary(0%s=a@4;a@7;a@10" % ("#%d" % m if m > 1 else "") for m in (1, 2, 3)], "")
            env = dict(base, RECOMP_TOWERS_FILE=dbl_file, RECOMP_TEST_TOWERS="2,55", RECOMP_TEST_KO_STEP="600,0",
                       RECOMP_PAD_SCRIPT=fight_presses, RECOMP_TEST_TOWERS_DOUBLE_REMATCH="1",
                       RECOMP_TEST_HELP_CARDS_SEEN="1")     # a first-time help card holds a fight until A
            env.update(extra_env or {})
            c, ok = _towers_phase(s, 8, env, (4, "set up: slot levels"), shots, [], timeout or 600)
            text = logparse.read_text(c.log)
            dropped = text.count("Rematch on the results dropped")
            quits = len(re.findall(r"MemCard\.QuerySave -> [0-9A-F]+; Game\.Quit\(\)", text))
            won = len(re.findall(r"floor \d+ won \(", text))
            phases.append({"phase": "five-boroughs-double-rematch", "reached": ok, "won": won, "quits": quits,
                           "dropped": dropped, "log": _relpath(c.log)})
            if dropped < 3:
                problems.append("five boroughs: the player's second Rematch was not dropped (%d of 3)" % dropped)
            if not ok or won < 3:
                problems.append("five boroughs, A on the answered prompt: the climb did not reach floor 4 (won %d)" % won)
            if quits > won:
                problems.append("five boroughs: %d Game.Quit() for %d results (one per results)" % (quits, won))
        if not os.environ.get("DJ_TOWERS_NO_SERVER"):
            _towers_signed_in(s, h, base, script, extra_env, shots, phases, problems, timeout)
        for p in phases:
            crashes = _faults(logparse.read_text(os.path.join(machine.REPO, p["log"])))
            if crashes:
                problems += ["%s: %s" % (p["phase"], cr) for cr in crashes]
        result.update({"ok": not problems, "phases": phases, "problems": problems, "shots": shots})
    finally:
        _finish(s, result, t0)
    return result


# ---- the Team Tower (build 106) ----------------------------------------------------------------------

TEAM_WATCH = TOWERS_WATCH + ["team floor", "[TOWERS] team run"]
PAIR_USER, PAIR_PASS = "PairTwo", "pair two's long password"


def _pair_claimer(acc_port, claims, delay=0.0):
    """Build 108: player 2's phone. Once the copy's log shows the partner sign-in code, type it on the service's
    /auth/pair page and sign in there with PAIR_USER's username and password (POST /auth/pair/password, as the phone's form
    does), delay seconds after the code showed. claims gets one dict per code: the code and what the page said."""
    import urllib.parse
    import urllib.request

    seen = {}

    def hook(c):
        if c.watch.count("partner sign-in: code") <= len(claims):
            return
        if time.time() - seen.setdefault(len(claims), time.time()) < delay:     # the code's picture first
            return
        m = re.findall(r"partner sign-in: code ([A-Z0-9]{3}-[A-Z0-9]{3}) on (\S+)", logparse.read_text(c.log))
        if len(m) <= len(claims):
            return
        code, url = m[len(claims)]
        page = urllib.request.urlopen(url, timeout=5).read().decode("utf-8", "replace")     # the address shown: /pair
        body = urllib.parse.urlencode({"code": code.lower().replace("-", ""), "username": PAIR_USER,
                                       "password": PAIR_PASS}).encode()
        req = urllib.request.Request("http://127.0.0.1:%d/auth/pair/password" % acc_port, data=body,
                                     headers={"Content-Type": "application/x-www-form-urlencoded",
                                              "User-Agent": "Mozilla/5.0 (Linux; Android 14) Mobile"})
        done = urllib.request.urlopen(req, timeout=10).read().decode("utf-8", "replace")
        claims.append({"code": code, "url": url, "form": 'action="/auth/pair"' in page,
                       "signed": "You're player 2: %s" % PAIR_USER in done})
    return hook


def towers_team(timeout=None, lock_timeout=None, log=None, keep_roots=False, extra_env=None, out_dir=None):
    """The Team Tower (towers 4 and 5), two players on one PC: pad 1 (the scripted pad) and pad 2 (a second virtual
    pad), 2 vs 2 against two CPUs, signed in against a local account service with Towers on (FFNY_SERVER_DIR: a
    server checkout with towers 4 and 5); player 2's account rides along (RECOMP_TOWERS_PARTNER_TOKEN). One copy after
    the other on one run file:
    1. Team Tower (standard): three floors won by the test knockout (slots 0 and 1 stand, 2 and 3 fall), every one
       saved; B SAVE AND QUIT on the climb after floor 3.
    2. Resumed on floor 4 and lost (the CPU team's knockout): the run ends with 3 floors, nothing saved.
    3. A new standard climb: floor 1 again (one loss sent it back), won.
    4. The community Team Tower: floor 1 won (its own board).
    5. Build 108, player 2 signs in on a phone: a new standard climb whose start first runs the partner sign-in
       (RECOMP_TEST_TOWERS_PAIR); the test reads the code off the log, types it on the local service's /auth/pair page and
       signs in there as PairTwo (a password account), player 2 confirms (RECOMP_TEST_TOWERS_P2_CONFIRM); the
       service records PairTwo as player 2; floor 1 won.
    6. The sign-in card itself (RECOMP_TEST_TOWERS_PAIR_CARD): the code and the page, then PairTwo's name to confirm,
       player 2's A (RECOMP_TEST_TOWERS_P2_CONFIRM_UI), the start card with PLAYER 2: PairTwo: pictures.
    7. TOWERS with the Team Tower card chosen and its BOARD: pictures. Both boards are read back from the service:
       Copy 0 + Copy 1 on each, and Copy 0 + PairTwo on the standard one. Pictures (the overlay's own) go to out_dir
       too."""
    import shutil
    import urllib.request
    t0 = time.time()
    s = copies.Session("towersteam", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "towersteam", "ok": False}
    shots, problems, phases = [], [], []
    try:
        h = harness()
        acc_port = 18960 + (os.getpid() % 20) * 2
        tokens = s.accounts(acc_port, ["Copy 0", "Copy 1"], extra=["-towers", "-password"])
        # build 108: player 2's own account, made with a username and password (the phone signs in with it)
        req = urllib.request.Request("http://127.0.0.1:%d/auth/password/create" % acc_port,
                                     data=json.dumps({"username": PAIR_USER, "password": PAIR_PASS}).encode(),
                                     headers={"Content-Type": "application/json"})
        try:
            urllib.request.urlopen(req, timeout=10).read()
        except OSError as error:
            problems.append("pair: the password account was not made (%s)" % error)
        towers_file = os.path.join(s.dir, "towers-team.json")
        base = dict(VIRTUAL_PAD_ENV, RECOMP_INPUT_VIRTUAL_PADS="2", RECOMP_SCRIPT_ANCHOR=TITLE_ANCHOR,
                    RECOMP_TOWERS_FILE=towers_file, RECOMP_OVERLAY_SHOT_MS="500",
                    RECOMP_ACCOUNT_SERVER="127.0.0.1:%d" % acc_port, RECOMP_ACCOUNT_TEST_TOKEN=tokens["Copy 0"],
                    RECOMP_TOWERS_PARTNER_TOKEN=tokens["Copy 1"])

        def script(matches):
            return h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], online_tail(matches, 4, False))

        def saved(tower):
            try:
                with open(towers_file, encoding="utf-8") as f:
                    data = json.load(f)
            except (OSError, ValueError):
                return None, None
            return next((r for r in data.get("runs", []) if r.get("tower") == tower), None), data.get("best")

        def phase(i, name, env, until, plan, hook=None):
            e = dict(base, **env)
            e.update(extra_env or {})
            c, ok = _towers_phase(s, i, e, until, shots, plan, timeout or 900, hook)
            text = logparse.read_text(c.log)
            p = {"phase": name, "reached": ok, "log": _relpath(c.log),
                 "levels": re.findall(r"team floor (\d+) set up: slot levels (\d+ \d+ \d+ \d+)", text),
                 "teams": re.findall(r"floor (\d+): team (\d+) \+ (\d+) against (\d+) \+ (\d+)", text),
                 "ai": sorted(set(re.findall(r"\[TOWERS-AI\] floor \d+: CPU (\d) AI block", text))),
                 "reports": [r for r in re.findall(r"service /api/towers/fight\?format=text floor (\d+): HTTP (\d+)", text)]}
            phases.append(p)
            for r in p["reports"]:
                if r[1] != "200":
                    problems.append("%s: a report was refused (floor %s: HTTP %s)" % (name, r[0], r[1]))
            if not re.search(r"service: run \w+, seed [0-9A-F]+, \d+ floors[^\n]*on the board", text) and "resume" not in name:
                problems.append("%s: the service dealt no run on the board" % name)
            for f, lv in p["levels"]:
                if lv.split()[:2] != ["1", "1"]:
                    problems.append("%s: floor %s: the players' slot words are %s" % (name, f, lv))
            if p["levels"] and p["ai"] != ["2", "3"]:
                problems.append("%s: the AI ramp did not take both CPU slots (%s)" % (name, p["ai"]))
            return ok, text

        ok, text = phase(0, "team-climb", {"RECOMP_TEST_TOWERS": "4,55,0,22,0", "RECOMP_TEST_KO_STEP": "900,0",
                                           "RECOMP_PAD_SCRIPT": script(4), "RECOMP_TEST_TOWERS_QUIT": "3"},
                         (1, "save and quit"), [("set up: slot levels", 1, 10, "t1-fight-floor1"),
                                                ("save and quit", 1, 4.0, "t1-towers-page")])
        r4, best = saved(4)
        phases[-1].update({"saved_floor": r4 and r4.get("floor"), "fighter2": r4 and r4.get("fighter2"), "best": best})
        if not ok or not r4 or r4.get("floor") != 4 or r4.get("fighter2") != 22 or r4.get("roster_n") != 2 * r4.get("floors", 0):
            problems.append("team: three floors were not won and saved (file %s)" % (r4 and {k: r4.get(k) for k in ("floor", "fighter2", "roster_n")}))
        if len(phases[-1]["teams"]) < 3:
            problems.append("team: not three 2 vs 2 floors (%s)" % phases[-1]["teams"])
        ok, text = phase(1, "team-resume-loss", {"RECOMP_TEST_TOWERS": "4,resume", "RECOMP_TEST_KO_STEP": "900,2",
                                                 "RECOMP_PAD_SCRIPT": script(2), "RECOMP_TEST_TOWERS_END": "a"},
                         (1, " lost: the run"), [("set up: slot levels", 1, 10, "t2-fight-floor4"),
                                                 (" lost: the run", 1, 6.0, "t2-lost")])
        r4, best = saved(4)
        phases[-1].update({"resumed": "run resumed: TEAM TOWER" in text, "run_left": bool(r4), "best": best})
        if not ok or "run resumed: TEAM TOWER, seed" not in text or "floor 4 lost: the run ends with 3 floors beaten" not in text:
            problems.append("team: the resumed climb was not lost on floor 4")
        if r4 or not best or len(best) < 5 or best[3] != 3:
            problems.append("team: the loss did not end the run with best 3 (%s)" % best)
        ok, text = phase(2, "team-new-climb", {"RECOMP_TEST_TOWERS": "4,55,0,22,0", "RECOMP_TEST_KO_STEP": "900,0",
                                               "RECOMP_PAD_SCRIPT": script(2)},
                         (1, " won ("), [("set up: slot levels", 1, 10, "t3-fight-new")])
        if not ok or not re.search(r"TEAM TOWER floor 1 of \d+: fighter 55", text):
            problems.append("team: the new climb did not start on floor 1")
        ok, text = phase(3, "team-community", {"RECOMP_TEST_TOWERS": "5,55,0,22,0", "RECOMP_TEST_KO_STEP": "900,0",
                                               "RECOMP_PAD_SCRIPT": script(2)},
                         (1, " won ("), [("set up: slot levels", 1, 10, "t4-fight-community")])
        if not ok or "run start: TEAM TOWER COMMUNITY" not in text:
            problems.append("team community: floor 1 was not won")
        # 5 (build 108): player 2 signs in on a phone before the start
        claims = []
        ok, text = phase(4, "team-pair", {"RECOMP_TEST_TOWERS": "4,55,0,22,0", "RECOMP_TEST_TOWERS_PAIR": "1",
                                          "RECOMP_TEST_TOWERS_P2_CONFIRM": "1", "RECOMP_TOWERS_PARTNER_TOKEN": "",
                                          "RECOMP_TEST_KO_STEP": "900,0", "RECOMP_PAD_SCRIPT": script(2)},
                         (1, " won ("), [("set up: slot levels", 1, 10, "t5-fight-pair")], _pair_claimer(acc_port, claims))
        phases[-1].update({"claims": claims, "recorded": re.findall(r"service: player 2 is (\S+) \(signed in\)", text)})
        if not claims or not claims[0]["form"] or not claims[0]["signed"]:
            problems.append("pair: the phone did not sign in with the code (%s)" % claims)
        if "partner sign-in: player 2 confirmed (%s)" % PAIR_USER not in text:
            problems.append("pair: player 2's confirm did not come")
        if phases[-1]["recorded"] != [PAIR_USER]:
            problems.append("pair: the service did not record %s as player 2 (%s)" % (PAIR_USER, phases[-1]["recorded"]))
        if not ok:
            problems.append("pair: floor 1 was not won")
        # 6: the sign-in card, live
        claims2 = []
        c, ok = _towers_phase(s, 5, dict(base, RECOMP_TEST_OPEN_ONLINE="towers", RECOMP_TEST_TOWERS_PAIR_CARD="1",
                                         RECOMP_TEST_TOWERS_P2_CONFIRM_UI="1", RECOMP_TOWERS_PARTNER_TOKEN="",
                                         RECOMP_PAD_SCRIPT=h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"])),
                              (1, "player 2 confirmed"), shots,
                              [("partner sign-in: code", 1, 2.5, "t6-pair-code"),
                               ("waiting for player 2's confirm", 1, 1.5, "t6-pair-confirm"),
                               ("player 2 confirmed", 1, 2.0, "t6-start-team")], 300, _pair_claimer(acc_port, claims2, 5.0))
        text = logparse.read_text(c.log)
        phases.append({"phase": "team-pair-card", "reached": ok, "claims": claims2, "log": _relpath(c.log)})
        if not ok or not claims2 or "the sign-in card of player 2 (open)" not in text:
            problems.append("pair card: the card's sign-in did not reach player 2's confirm (%s)" % claims2)
        _towers_phase(s, 6, dict(base, RECOMP_TEST_OPEN_ONLINE="towers", RECOMP_TEST_OVERLAY_PAD="r,r,r,x",
                                 RECOMP_PAD_SCRIPT=h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"])),
                      (1, "[TOWERS] board (month)"), shots, [("[TOWERS] board (month)", 1, 6.0, "t5-team-board")], 240)
        boards = {}
        for tower in (4, 5):
            try:
                with urllib.request.urlopen("http://127.0.0.1:%d/api/towers/board?format=text&tower=%d&season=all"
                                            % (acc_port, tower), timeout=5) as r:
                    boards[tower] = [l for l in r.read().decode("utf-8", "replace").splitlines() if l.startswith("row=")]
            except OSError as error:
                boards[tower] = ["unreachable: %s" % error]
        result["boards"] = boards
        want = {4: r"row=4\|1\|\d+\|Copy 0\|3\|\d+\|55\|0\|Copy 1\|22$", 5: r"row=5\|1\|\d+\|Copy 0\|1\|\d+\|55\|0\|Copy 1\|22$"}
        for tower, pat in want.items():
            if not any(re.match(pat, l) for l in boards[tower]):
                problems.append("board %d: no Copy 0 + Copy 1 row (%s)" % (tower, boards[tower]))
        if not any(re.match(r"row=4\|\d\|\d+\|Copy 0\|1\|\d+\|55\|0\|%s\|22$" % PAIR_USER, l) for l in boards[4]):
            problems.append("board 4: no Copy 0 + %s row (%s)" % (PAIR_USER, boards[4]))
        for p in phases:
            crashes = _faults(logparse.read_text(os.path.join(machine.REPO, p["log"])))
            if crashes:
                problems += ["%s: %s" % (p["phase"], cr) for cr in crashes]
        if out_dir:
            os.makedirs(out_dir, exist_ok=True)
            for sh in shots:
                src = sh if os.path.isabs(sh) else os.path.join(machine.REPO, sh)
                if os.path.isfile(src):
                    shutil.copy2(src, os.path.join(out_dir, os.path.basename(src)))
        result.update({"ok": not problems, "phases": phases, "problems": problems, "shots": shots})
    finally:
        _finish(s, result, t0)
    return result


def towers_team_ai(timeout=None, lock_timeout=None, log=None, keep_roots=False, extra_env=None, out_dir=None):
    """Build 124, the Team Tower with an A.I. partner: one player, one pad, signed in on a local account service
    (FFNY_SERVER_DIR: a server checkout whose towers take ai2). One copy after the other on one run file:
    1. The climb made on the screens (the fighter, X for an A.I. partner, the partner's fighter, A): slot 1 is a CPU on
       Hard, two floors won by the test knockout and saved, SAVE AND QUIT.
    2. Resumed: still an A.I. partner; the player stands still, so the partner fights alone against both CPUs to the
       natural end: the CPUs must have lost health (the partner attacks them).
    3. The board: the climb's row says A.I."""
    import shutil
    import urllib.request
    t0 = time.time()
    s = copies.Session("towersteamai", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "towersteamai", "ok": False}
    shots, problems, phases = [], [], []
    try:
        h = harness()
        acc_port = 18960 + (os.getpid() % 20) * 2
        tokens = s.accounts(acc_port, ["Copy 0", "Copy 1"], extra=["-towers"])
        towers_file = os.path.join(s.dir, "towers-team-ai.json")
        base = dict(VIRTUAL_PAD_ENV, RECOMP_INPUT_VIRTUAL_PADS="1", RECOMP_SCRIPT_ANCHOR=TITLE_ANCHOR,
                    RECOMP_TOWERS_FILE=towers_file, RECOMP_OVERLAY_SHOT_MS="500",
                    RECOMP_ACCOUNT_SERVER="127.0.0.1:%d" % acc_port, RECOMP_ACCOUNT_TEST_TOKEN=tokens["Copy 0"],
                    RECOMP_TOWERS_PARTNER_TOKEN=tokens["Copy 1"])     # never sent: nobody is player 2

        def phase(i, name, env, until, plan):
            e = dict(base, **env)
            e.update(extra_env or {})
            c, ok = _towers_phase(s, i, e, until, shots, plan, timeout or 900)
            text = logparse.read_text(c.log)
            p = {"phase": name, "reached": ok, "log": _relpath(c.log),
                 "levels": re.findall(r"team floor (\d+) set up: slot levels (\d+ \d+ \d+ \d+)", text),
                 "health": re.findall(r"A\.I\. partner's fight at step (\d+): health (\d+)% (\d+)% against (\d+)% (\d+)%", text),
                 "decided": re.findall(r"floor (\d+) decided at step (\d+): ([^;]+)", text)}
            phases.append(p)
            if not ok:
                problems.append("%s: not reached: %s" % (name, until[1]))
            if not p["levels"] or any(lv.split()[:2] != ["1", "2"] for _, lv in p["levels"]):
                problems.append("%s: the partner is not on Hard (%s)" % (name, p["levels"]))
            problems.extend("%s: %s" % (name, f) for f in _faults(text))
            return text

        text = phase(0, "ai-pick", {"RECOMP_TEST_OPEN_ONLINE": "towers", "RECOMP_TEST_OVERLAY_PAD": "r,r,r,a,a,x,r,r,a,u,u,a",
                                    "RECOMP_TEST_KO_STEP": "900,0", "RECOMP_TEST_TOWERS_QUIT": "2",
                                    "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                                            online_tail(4, 4, False))},
                     (1, "save and quit"), [("test pad: u", 1, 0.8, "a1-start-card"), ("set up: slot levels", 1, 10, "a1-fight")])
        if "service: an A.I. partner plays" not in text:
            problems.append("ai-pick: the start did not name an A.I. partner")
        try:
            with open(towers_file, encoding="utf-8") as f:
                run = next((r for r in json.load(f).get("runs", []) if r.get("tower") == 4), {})
        except (OSError, ValueError):
            run = {}
        if run.get("ai2") != 1 or run.get("floor") != 3:
            problems.append("ai-pick: the saved climb is ai2 %s, floor %s" % (run.get("ai2"), run.get("floor")))
        phase(1, "ai-resume", {"RECOMP_TEST_TOWERS": "4,resume", "RECOMP_TEST_TOWERS_END": "a",
                               "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                                     # A closes the game's first-time hints (WEAPON)
                                                                     h.raw_stages(["game.startgame(=a@25+15x40"]))},
              (1, "decided at step"), [("set up: slot levels", 1, 20, "a2-fight-20s"), ("set up: slot levels", 1, 45, "a2-fight-45s")])
        hurt = [x for x in phases[-1]["health"] if int(x[3]) < 100 or int(x[4]) < 100]
        if not hurt:
            problems.append("ai-resume: the partner never hurt a CPU (%s)" % phases[-1]["health"])
        with urllib.request.urlopen("http://127.0.0.1:%d/api/towers/board?format=text&tower=4&season=all" % acc_port, timeout=5) as r:
            board = [l for l in r.read().decode("utf-8", "replace").splitlines() if l.startswith("row=")]
        result["board"] = board
        if not any(re.match(r"row=4\|1\|\d+\|Copy 0\|[23]\|.*\|A\.I\.\|%s$" % run.get("fighter2"), l) for l in board):
            problems.append("board: no Copy 0 + A.I. row")
        if out_dir:
            os.makedirs(out_dir, exist_ok=True)
            for sh in shots:
                src = sh if os.path.isabs(sh) else os.path.join(machine.REPO, sh)
                if os.path.isfile(src):
                    shutil.copy2(src, os.path.join(out_dir, os.path.basename(src)))
        result.update({"ok": not problems, "phases": phases, "problems": problems, "shots": shots})
    finally:
        _finish(s, result, t0)
    return result


def _created_saves(fixture):
    """The save fixture's created fighters, newest first as the game lists them: (key, name, folder of the save)."""
    top = os.path.join(fixture, "save") if os.path.isdir(os.path.join(fixture, "save")) else fixture
    out = []
    for f in glob.glob(os.path.join(top, "UserData", "45410049", "*", "*")):
        if os.path.getsize(f) != 0x5990:
            continue
        with open(f, "rb") as h:
            profile = h.read()[0x80:]
        if profile[0x4D8A] == 1:
            folder = os.path.basename(os.path.dirname(f))
            out.append((os.path.getmtime(f), "%s/%s" % (folder, os.path.basename(f)),
                        profile[0xC:0x2C].split(b"\0")[0].decode("ascii", "replace"), folder))
    return [x[1:] for x in sorted(out, key=lambda x: -x[0])], top


def towers_created(fixture, timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None, out_dir=None):
    """Created fighters in the offline towers (ticket #330): each player of the community Team Tower keeps the created
    fighter they picked. fixture: a save folder with at least two created fighters (A the newest, B the next). Signed
    out, on a local relay with -created (the grid shows created fighters only in the lobby of one), one copy after the other, the picks made on the screens themselves (RECOMP_TEST_OVERLAY_PAD):
    1. Team Tower Community: player 1 picks A, player 2 picks B; floor 1 is fought again (as after a draw), floors 1
       and 2 won, SAVE AND QUIT. Every fight: pad 0 plays A, pad 1 plays B; the player's own pick (the setting
       online.created) is A, not B.
    2. Resumed after a restart with the own pick set to B: still A and B on floor 3.
    3. Resumed with B's save gone: pad 0 plays A, pad 1 the game's own fighter 55, no crash.
    4. The run file as older builds wrote it (no created fighters in it): both pads play the own pick.
    5. Both players pick A: both pads play A.
    6. Five Boroughs alone with B; 7. resumed with the own pick set to A: still B."""
    import shutil
    t0 = time.time()
    saves, top = _created_saves(fixture)
    if len(saves) < 2:
        raise ValueError("the fixture needs two created fighters, it has %d" % len(saves))
    (key_a, a, _), (key_b, b, folder_b) = saves[0], saves[1]
    s = copies.Session("towerscreated", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "towerscreated", "ok": False, "fighters": [a, b]}
    shots, problems, phases = [], [], []
    try:
        h = harness()
        run_file = os.path.join(s.dir, "towers-created.json")
        ini = os.path.join(s.dir, "settings.ini")
        without_b = os.path.join(s.dir, "save-without-b")
        shutil.copytree(top, without_b, ignore=shutil.ignore_patterns(folder_b, "*.img"))
        s.relay(relay_port, extra=["-created"])
        team_pick = "d,d,d,d,d,d,r,r,],a,%sa,%sa,u,u,a"       # the team card, WITH COMMUNITY, player 1's card, player 2's, A

        def phase(name, env, until, want, pick, plan=(), tail=None, save=fixture):
            """want: the (pad, name) lines of [CREATED] each fight must show, in order."""
            with open(ini, "w", encoding="utf-8") as f:
                f.write("[launcher]\nskip = 1\n[online]\nfighter_tab = 2\ncreated = %s\n" % pick)
            i = len(phases)
            e = dict(VIRTUAL_PAD_ENV, RECOMP_INPUT_VIRTUAL_PADS="2", RECOMP_SCRIPT_ANCHOR=TITLE_ANCHOR,
                     RECOMP_TOWERS_FILE=run_file, RECOMP_TOWERS_OFFLINE="1", RECOMP_SETTINGS=ini,
                     RECOMP_OVERLAY_SHOT_MS="500", RECOMP_TEST_KO_STEP="900,0", RECOMP_TEST_TOWERS_P2_JOIN="1",
                     RECOMP_PAD_SCRIPT=h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                          (tail or (lambda m: online_tail(m, 4, False)))(5)))
            e.update(env)
            e.update(extra_env or {})
            c, ok = _towers_phase(s, i, e, until, shots, list(plan), timeout or 900, fixture=save)
            text = logparse.read_text(c.log)
            fights, floor = [], None
            for line in text.splitlines():
                m = re.search(r"\[TOWERS\] .* floor (\d+) of \d+: fighter ", line)
                if m:
                    floor = int(m.group(1))
                    fights.append((floor, []))
                m = re.search(r"\[CREATED\] slot (\d) pad (\d) plays (.+?) \(archetype", line)
                if m and fights:
                    fights[-1][1].append((int(m.group(2)), m.group(3)))
            with open(ini, encoding="utf-8") as f:
                after = (re.findall(r"(?m)^created *= *(.*)$", f.read()) or [""])[0].strip()
            p = {"phase": name, "reached": ok, "fights": fights, "own_pick_after": after, "log": _relpath(c.log)}
            phases.append(p)
            if not ok:
                problems.append("%s: not reached: %s" % (name, until[1]))
            started = [x for x in fights if x[1]] if want else fights
            if not started or any(x[1] != want for x in started):
                problems.append("%s: the pads played %s, not %s" % (name, [x[1] for x in started], want))
            problems.extend("%s: %s" % (name, f) for f in _faults(text))
            return started, after, text

        both = [(0, a), (1, b)]
        page = {"RECOMP_TEST_OPEN_ONLINE": "towers", "RECOMP_NETPLAY": "lobby", "RECOMP_NETPLAY_NAME": "Copy 0",
                "RECOMP_NETPLAY_SERVER": "eu", "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port}
        f, after, _ = phase("team-pick", dict(page, RECOMP_TEST_OVERLAY_PAD=team_pick % ("", "r,"),
                                              RECOMP_TEST_TOWERS_REPEAT="1", RECOMP_TEST_TOWERS_QUIT="2"),
                            (1, "save and quit"), both, key_a,
                            [("test pad: u", 1, 0.8, "c1-start-card"), ("set up: slot levels", 1, 10, "c1-fight-floor1"),
                             ("set up: slot levels", 3, 10, "c1-fight-floor2")])
        if [x[0] for x in f] != [1, 1, 2]:
            problems.append("team-pick: floors %s, not 1, 1, 2" % [x[0] for x in f])
        if after != key_a:
            problems.append("team-pick: the player's own pick is %r after player 2 picked, not %r" % (after, key_a))
        resume = {"RECOMP_TEST_TOWERS": "5,resume"}
        f, after, _ = phase("team-resume", resume, (1, " won ("), both, key_b,
                            [("set up: slot levels", 1, 10, "c2-fight-floor3")])
        if [x[0] for x in f][:1] != [3]:
            problems.append("team-resume: not floor 3 (%s)" % [x[0] for x in f])
        if after != key_b:
            problems.append("team-resume: the player's own pick changed to %r" % after)
        phase("team-resume-gone", resume, (1, " won ("), [(0, a)], key_a,
              [("set up: slot levels", 1, 10, "c3-fight-gone")], save=without_b)
        with open(run_file, encoding="utf-8") as f:
            data = json.load(f)
        for r in data["runs"]:
            for k in [k for k in r if k.startswith("cp")]:
                del r[k]
        with open(run_file, "w", encoding="utf-8", newline="\n") as f:
            f.write(json.dumps(data, separators=(",", ":")) + "\n")
        phase("team-resume-old-file", resume, (1, " won ("), [(0, b), (1, b)], key_b)
        os.remove(run_file)
        phase("team-same", dict(page, RECOMP_TEST_OVERLAY_PAD=team_pick % ("", "")), (1, " won ("), [(0, a), (1, a)], key_a,
              [("set up: slot levels", 1, 10, "c5-fight-same")])
        os.remove(run_file)
        phase("solo-pick", dict(page, RECOMP_TEST_OVERLAY_PAD="d,d,d,d,d,d,r,a,r,a,u,u,a", RECOMP_TEST_TOWERS_QUIT="1"),
              (1, "save and quit"), [(0, b)], key_a, tail=towers_tail)
        phase("solo-resume", {"RECOMP_TEST_TOWERS": "2,resume"}, (1, " won ("), [(0, b)], key_a,
              [("set up: slot levels", 1, 10, "c7-fight-solo")], tail=towers_tail)
        if out_dir:
            os.makedirs(out_dir, exist_ok=True)
            for sh in shots:
                src = sh if os.path.isabs(sh) else os.path.join(machine.REPO, sh)
                if os.path.isfile(src):
                    shutil.copy2(src, os.path.join(out_dir, os.path.basename(src)))
        result["ok"] = not problems
    finally:
        result.update({"phases": phases, "problems": problems, "shots": shots})
        _finish(s, result, t0)
    return result


# ---- The Weekly (build 108) -------------------------------------------------------------------------

WEEKLY_TWISTS = ["all_bosses", "low_health", "double_damage", "cpu_momentum", "glass_jaw", "one_venue"]


def _weekly_last_week_runs(week, at):
    """Last week's Weekly board as the service stores it (build 108): Copy 0 (the first test account) the #1 with 14
    floors, eleven other accounts below it, rules 2, on the board."""
    def run(rid, account, beaten):
        return {"id": rid, "account": account, "tower": 3, "fighter": 55, "rules": 2, "seed": 1, "order": [1] * 20,
                "venues": [1], "start": at, "last": at, "board": True, "next": beaten + 1, "beaten": beaten,
                "steps": 30000, "reached": at, "ended": True, "end": "loss", "ended_at": at, "week": week}
    runs = [run("wk-last-copy0", 1, 14)] + [run("wk-last-%02d" % i, 1000 + i, 13 - i) for i in range(11)]
    return {"runs": {r["id"]: r for r in runs}, "open": {}, "inputs": {}}
TOWERS_WEEKLY_SHOTS = os.environ.get("DJ_TOWERS_WEEKLY_SHOTS", r"D:\DefJam\community\weekly-tower-shots")


def towers_weekly(timeout=None, lock_timeout=None, log=None, keep_roots=False, extra_env=None, out_dir=None, twists=None):
    """The Weekly (tower 3, build 108) against a local account service run from source (FFNY_SERVER_DIR, the server
    checkout with towers_weekly.go) with Towers on and its switch file (weekly=0, then weekly=1); the week's twist is
    set per phase through the service's own admin override (towers-weekly.json beside its towers.json). One copy after
    the other, signed in as Copy 0 on one run file:
    1. weekly=0: TOWERS opens with three cards, no Weekly (GET /api/towers/weekly answers 404).
    2. One phase per twist (twists, default all six): a new Weekly climb with fighter 55, two floors won by the test
       knockout; each floor's opponent and venue must be the service's floor list (GET /api/towers/weekly), every
       report HTTP 200, the run on the board, and the twist's own line in the log: IRON MAN the health carried from
       floor 1 into floor 2, HEAVY HANDS hits scaled x2, BLAZIN' HOUR the CPU's meter held full, GLASS JAW both
       maximum healths halved (still halved at the decision), BOSS RUSH a boss floor 1 with the boss AI, HOME TURF
       both floors at the week's one venue.
    3. weekly=1: TOWERS with the Weekly's card (the twist, the countdown), its rules and its board (this week, Copy 0
       on it); the service's board for tower 3 is read back: Copy 0 with 2 floors in this week's season.
    Pictures (the overlay's own) go to out_dir (default D:\\DefJam\\community\\weekly-tower-shots)."""
    import datetime
    import shutil
    import urllib.request
    t0 = time.time()
    s = copies.Session("towersweekly", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "towersweekly", "ok": False}
    shots, problems, phases = [], [], []
    twists = twists or WEEKLY_TWISTS
    try:
        h = harness()
        acc_port = 18940 + (os.getpid() % 10) * 2
        switch = os.path.join(s.dir, "towers-switch.txt")
        override = os.path.join(s.dir, "towers-weekly.json")     # beside the service's towers.json (its -data folder)

        def set_switch(weekly):
            with open(switch, "w", encoding="utf-8") as f:
                f.write("weekly=%d\n" % weekly)
            time.sleep(11)      # the service reads its switch file at most every 10 s

        iso = datetime.datetime.now(datetime.timezone.utc).isocalendar()
        week = "%04d-W%02d" % (iso[0], iso[1])

        def set_twist(twist):
            with open(override, "w", encoding="utf-8") as f:
                json.dump({week: {"twist": twist}} if twist else {}, f)

        def get(path):
            try:
                with urllib.request.urlopen("http://127.0.0.1:%d%s" % (acc_port, path), timeout=5) as r:
                    return r.status, r.read().decode("utf-8", "replace")
            except urllib.error.HTTPError as e:
                return e.code, ""
            except OSError as e:
                return 0, str(e)

        with open(switch, "w", encoding="utf-8") as f:
            f.write("weekly=0\n")
        set_twist(None)
        # build 108: last week's board as the service stored it (Copy 0 the #1 of 12): its start-up rewards pass
        # grants the week's top-10 frames and the champion's frame and title (server tower_rewards.go)
        last = datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(days=7)
        liso = last.isocalendar()
        last_week = "%04d-W%02d" % (liso[0], liso[1])
        with open(os.path.join(s.dir, "towers.json"), "w", encoding="utf-8") as fh:
            json.dump(_weekly_last_week_runs(last_week, last.strftime("%Y-%m-%dT12:00:00Z")), fh)
        tokens = s.accounts(acc_port, ["Copy 0"], extra=["-towers", "-towers-switch", switch, "-social"])
        towers_file = os.path.join(s.dir, "towers-weekly-run.json")
        base = dict(RECOMP_SCRIPT_ANCHOR=TITLE_ANCHOR, RECOMP_TOWERS_FILE=towers_file, RECOMP_OVERLAY_SHOT_MS="500",
                    RECOMP_ACCOUNT_SERVER="127.0.0.1:%d" % acc_port, RECOMP_ACCOUNT_TEST_TOKEN=tokens["Copy 0"])

        def script(matches):
            return h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], towers_tail(matches))

        page_script = h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"])
        n = 0
        # 1: the switch off: no Weekly on the page
        code, _ = get("/api/towers/weekly?format=text")
        c, ok = _towers_phase(s, n, dict(base, RECOMP_TEST_OPEN_ONLINE="towers", RECOMP_PAD_SCRIPT=page_script,
                                         RECOMP_TEST_OVERLAY_PAD="u,u,u,u,u,u,r,r,u,u"),
                              (2, "test pad: r"), shots, [("test pad: r", 2, 2.0, "w1-towers-off")], 300)
        n += 1
        text = logparse.read_text(c.log)
        phases.append({"phase": "hub-off", "service": code, "reached": ok, "log": _relpath(c.log),
                       "weekly": re.findall(r"\[TOWERS\] the Weekly: [^\n]*", text)[:2]})
        if code != 404:
            problems.append("hub-off: the service's /api/towers/weekly answered %s, not 404" % code)
        if "page: the Weekly's card shown" in text:
            problems.append("hub-off: the Weekly's card was shown with the switch off")
        if not re.search(r"\[TOWERS\] the Weekly: off \(HTTP 404\)", text):
            problems.append("hub-off: the game did not read the Weekly as off")
        # 2: the twists
        set_switch(1)
        for twist in twists:
            set_twist(twist)
            code, wtext = get("/api/towers/weekly?format=text")
            floors = {int(m[0]): (int(m[1]), int(m[2]), int(m[4])) for m in
                      re.findall(r"^floor=(\d+)\|(\d+)\|(\d+)\|(\d+)\|(\d)$", wtext, re.M)}
            env = dict(base, RECOMP_TEST_TOWERS="3,55", RECOMP_TEST_KO_STEP="900,0", RECOMP_PAD_SCRIPT=script(3))
            env.update(extra_env or {})
            c, ok = _towers_phase(s, n, env, (2, " won ("), shots, [("set up: slot levels", 1, 12, "w2-%s-fight1" % twist),
                                                                    ("decided at step", 1, 0.3, "w2-%s-ko1" % twist),
                                                                    ("set up: slot levels", 2, 12, "w2-%s-fight2" % twist)],
                                  timeout or 600)
            n += 1
            text = logparse.read_text(c.log)
            fights = [(int(a), int(b), int(v)) for a, b, v in
                      re.findall(r"THE WEEKLY floor (\d+) of 20: fighter 55 against (\d+) at venue (\d+)", text)]
            p = {"phase": twist, "service": code, "reached": ok, "log": _relpath(c.log), "fights": fights,
                 "start": (re.findall(r"run start: THE WEEKLY [^\n]*", text) or [""])[0][:160],
                 "reports": re.findall(r"service /api/towers/fight\?format=text floor (\d+): HTTP (\d+)", text),
                 "lines": [l.split("] ", 1)[-1][:150] for l in text.splitlines() if "the Weekly" in l and "[TOWERS]" in l][:8]}
            phases.append(p)
            probs = []
            if code != 200:
                probs.append("the service has no Weekly (%s)" % code)
            if ("twist %s" % twist) not in p["start"]:
                probs.append("the climb did not start with the twist")
            if not re.search(r"service: run \w+, seed [0-9A-F]+, 20 floors[^\n]*on the board", text):
                probs.append("the service dealt no run on the board")
            if [r for r in p["reports"] if r[1] != "200"]:
                probs.append("a report was refused: %s" % p["reports"])
            won = re.findall(r"floor (\d) won \([\d.]+ s, health (\d+)%", text)
            if len(won) < 2:
                probs.append("two floors were not won (%s)" % won)
            for f, opp, ven in fights[:2]:
                if floors.get(f, (None, None))[:2] != (opp, ven):
                    probs.append("floor %d: fought %d at %d, the service's floor is %s" % (f, opp, ven, floors.get(f)))
            if twist == "low_health":
                carried = re.search(r"the climber starts at (\d+)% health \(the Weekly's IRON MAN", text)
                h1 = int(won[0][1]) if won else None
                if h1 is not None and h1 < 100 and (not carried or int(carried.group(1)) != h1):
                    probs.append("floor 2 did not start with floor 1's %s%% (%s)" % (h1, carried and carried.group(1)))
                p["carried"] = [h1, carried and int(carried.group(1))]
                if "health carried" not in text:
                    probs.append("the floor rules do not carry the health")
            elif twist == "double_damage":
                hits = [int(x) for x in re.findall(r"the Weekly at the decision: (\d+) hit\(s\) scaled x2\.0", text)]
                p["hits"] = hits
                if not hits or max(hits) <= 0:
                    probs.append("no hit was doubled")
            elif twist == "cpu_momentum":
                full = re.findall(r"BLAZIN' HOUR: the CPU's meter full at step (\d+) \(([\d.]+), state (\d+)\)", text)
                refills = [int(x) for x in re.findall(r"CPU meter refilled (\d+) time", text)]
                p["meter"] = full[:2]
                p["refills"] = refills
                if not full or not refills or min(refills) < 1:
                    probs.append("the CPU's meter was not held full")
                elif any(not (int(st) & 1) for _, _, st in full):
                    probs.append("the CPU's Blazin' was not ready after the refill (%s)" % full)
            elif twist == "glass_jaw":     # weekly rules 2: the climber on half health (capped), the CPU full
                half = re.findall(r"GLASS JAW: half health at step \d+: climber ([\d.]+) of ([\d.]+) \(tank ([\d.]+)\), "
                                  r"CPU ([\d.]+) of ([\d.]+)", text)
                p["half"] = half[:2]
                p["won_health"] = [int(h) for _, h in won]
                if len(half) < 2:
                    probs.append("the climber did not start on half health on both floors (%s)" % half)
                for now, top, tank, cnow, ctop in half:
                    if abs(float(top) / 2 - float(now)) > 0.2 or float(tank) > float(now) + 0.2:
                        probs.append("not half (or healable above it): %s" % [now, top, tank])
                    if abs(float(cnow) - float(ctop)) > 0.2:
                        probs.append("the CPU did not start full: %s of %s" % (cnow, ctop))
                if any(int(h) > 50 for _, h in won):
                    probs.append("the climber ended a fight above half health: %s" % won)
            elif twist == "all_bosses":
                if not re.search(r"THE WEEKLY floor 1 of 20: [^\n]*boss floor\)", text):
                    probs.append("floor 1 was no boss floor")
                if not re.search(r"\[TOWERS-AI\] fight \{\"tower\":3,\"floor\":1,\"boss\":1", text):
                    probs.append("floor 1's AI was not a boss's")
                if not floors.get(1) or floors[1][2] != 1:
                    probs.append("the service's floor 1 is no boss floor (%s)" % floors.get(1))
            elif twist == "one_venue":
                venues = set(v for _, _, v in fights)
                srv = set(v for _, v, _ in floors.values())
                p["venues"] = sorted(venues)
                if len(srv) != 1 or venues != srv:
                    probs.append("not one venue: fought at %s, the service's %s" % (sorted(venues), sorted(srv)))
            problems += ["%s: %s" % (twist, x) for x in probs]
        # build 108: last week's rewards as the service granted them; worn as frame and title
        def call(method, path, body=None):
            req = urllib.request.Request("http://127.0.0.1:%d%s" % (acc_port, path), method=method,
                                         data=None if body is None else json.dumps(body).encode("utf-8"),
                                         headers={"Authorization": "Bearer " + tokens["Copy 0"],
                                                  "Content-Type": "application/json"})
            try:
                with urllib.request.urlopen(req, timeout=10) as r:
                    return r.status, json.loads(r.read() or b"null")
            except urllib.error.HTTPError as e:
                return e.code, None
            except OSError:
                return 0, None
        top_id, champ_id = "tw-weekly-" + last_week, "tw-weekly-champ-" + last_week
        _, locker = call("GET", "/api/social/locker")
        held = {i["id"]: i for i in (locker or {}).get("items", []) if i.get("tower") and i.get("unlocked")}
        equips = [call("POST", "/api/social/locker/equip", {"slot": "title", "id": top_id})[0],
                  call("POST", "/api/social/locker/equip", {"slot": "frame", "id": champ_id})[0],
                  call("POST", "/api/social/locker/equip", {"slot": "title", "id": champ_id})[0]]
        rewards = {"week": last_week, "held": sorted(held), "champ_title": held.get(champ_id, {}).get("title"),
                   "equip_top_as_title_frame_title": equips}
        phases.append({"phase": "rewards", **rewards})
        if top_id not in held or champ_id not in held:
            problems.append("rewards: last week's #1 holds no frame (%s)" % sorted(held))
        if rewards["champ_title"] != "Weekly Champ W%02d" % liso[1]:
            problems.append("rewards: the champion's title is %r" % rewards["champ_title"])
        if equips != [400, 200, 200]:
            problems.append("rewards: equips %s (want a top-10 frame refused as a title)" % equips)
        # ... and on the game's Locker (frame, title) and the rewards sheet: the online screens need a relay
        relay_port = acc_port + 40
        s.relay(relay_port, extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)])
        c, ok = _towers_phase(s, n, dict(base, RECOMP_TEST_OPEN_ONLINE="1", RECOMP_PAD_SCRIPT=page_script, RECOMP_SOCIAL="on",
                                         RECOMP_NETPLAY_SERVER="127.0.0.1:%d" % relay_port,
                                         RECOMP_NETPLAY_SERVER_EU="127.0.0.1:%d" % relay_port, RECOMP_NETPLAY_NAME="Copy 0",
                                         RECOMP_TEST_SOCIAL_UI="8:locker=frame;14:locker=title;20:locker=sheet;26:hub"),
                              (1, "[SOCIAL-UI] hub"), shots, [("[SOCIAL-UI] locker=frame", 1, 3.0, "w4-locker-frame"),
                                                             ("[SOCIAL-UI] locker=title", 1, 3.0, "w4-locker-title"),
                                                             ("[SOCIAL-UI] locker=sheet", 1, 3.0, "w4-rewards-sheet")], 240)
        n += 1
        phases[-1]["log"] = _relpath(c.log)
        try:
            from PIL import Image
            for kind in ("locker", "towerframes"):     # the middle of each run of the label (its end is the way out)
                files = sorted(glob.glob(os.path.join(s.dir, "overlay%d" % (n - 1), "*-%s.bmp" % kind)))
                if files:
                    out = os.path.join(s.dir, "w4-%s.png" % kind)
                    Image.open(files[len(files) // 2]).convert("RGB").save(out)
                    shots.append(_relpath(out))
        except ImportError:
            pass
        # 3: the page with the Weekly (its card, the rules, this week's board)
        set_twist("double_damage")
        c, ok = _towers_phase(s, n, dict(base, RECOMP_TEST_OPEN_ONLINE="towers", RECOMP_PAD_SCRIPT=page_script,
                                         RECOMP_TEST_OVERLAY_PAD="u,u,u,u,u,u,r,r,u,u,u,y,u,u,u,y,x,u,u,u,u,u,u"),
                              (1, "test pad: x"), shots,
                              [("test pad: r", 2, 1.5, "w3-weekly-card"), ("test pad: y", 1, 1.5, "w3-weekly-rules"),
                               ("test pad: x", 1, 3.0, "w3-weekly-board")], 300)
        text = logparse.read_text(c.log)
        bcode, board = get("/api/towers/board?format=text&tower=3")
        rows = [l for l in board.splitlines() if l.startswith("row=3|")]
        season = (re.findall(r"^season=(\S+)", board, re.M) or [""])[0]
        phases.append({"phase": "hub-on", "reached": ok, "log": _relpath(c.log), "board": rows[:3], "season": season,
                       "page": re.findall(r"\[TOWERS\] (?:page|board \(week\))[^\n]*", text)[:3]})
        if "page: the Weekly's card shown" not in text:
            problems.append("hub-on: the Weekly's card was not shown")
        if not re.search(r"board \(week\): season %s, The Weekly \d+ entries \(you #1" % re.escape(week), text):
            problems.append("hub-on: the game's week board has not Copy 0 at #1")
        if bcode != 200 or season != week or not any(re.match(r"row=3\|1\|\d+\|Copy 0\|2\|\d+\|55\|0", r) for r in rows):
            problems.append("hub-on: the service's tower 3 board has not Copy 0 with 2 floors this week (%s %s %s)"
                            % (bcode, season, rows[:2]))
        try:
            with open(towers_file, encoding="utf-8") as f:
                run = next((r for r in json.load(f).get("runs", []) if r.get("tower") == 3), None)
        except (OSError, ValueError):
            run = None
        result["saved"] = run and {k: run.get(k) for k in ("week", "twist", "floor", "run")}
        if not run or run.get("week") != week:
            problems.append("the saved Weekly run lacks its week (%s)" % result["saved"])
        for p in phases:
            if "log" in p:
                crashes = _faults(logparse.read_text(os.path.join(machine.REPO, p["log"])))
                problems += ["%s: %s" % (p["phase"], cr) for cr in crashes]
        out_dir = out_dir or TOWERS_WEEKLY_SHOTS
        os.makedirs(out_dir, exist_ok=True)
        for sh in shots:
            src = sh if os.path.isabs(sh) else os.path.join(machine.REPO, sh)
            if os.path.isfile(src):
                shutil.copy2(src, os.path.join(out_dir, os.path.basename(src)))
        result.update({"ok": not problems, "week": week, "phases": phases, "problems": problems, "shots": shots,
                       "out_dir": out_dir})
    finally:
        _finish(s, result, t0)
    return result


# ---- Towers rewards (build 104) ---------------------------------------------------------------------

TOWER_REWARDS_UI = "8:locker=frame;14:locker=title;20:locker=sheet;25:hub;27:room=create;38:hub"
TOWER_REWARDS_SHOTS = os.environ.get("DJ_TOWER_REWARDS_SHOTS", r"D:\DefJam\community\tower-rewards-shots")


def _tower_rewards_runs(account):
    """Runs as build 103's service stored them (no rewards then): an October Uptown clear (rules 1, the month's #1,
    an old "untouched" fact line on floor 22) and a November Five Boroughs clear."""
    def run(rid, tower, floors, start, beaten, rules, facts=None):
        return {"id": rid, "account": account, "tower": tower, "fighter": 3, "rules": rules, "seed": 1,
                "order": [1] * floors, "venues": [1], "start": start, "last": start, "board": True, "next": floors + 1,
                "beaten": beaten, "steps": 60000, "reached": start, "ended": True, "end": "cleared", "ended_at": start,
                "cleared": beaten == floors, "facts": facts or []}
    runs = [run("tr-uptown-oct", 1, 72, "2026-10-12T18:00:00Z", 72, 1,
                ["floor 22: 90% health or more left on 6 Hard floors in a row (now 100%)"]),
            run("tr-boroughs-nov", 2, 60, "2026-11-19T18:00:00Z", 60, 2)]
    return {"runs": {r["id"]: r for r in runs}, "open": {}, "inputs": {}}


def tower_rewards(timeout=150, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
                  out_dir=None):
    """Towers rewards (build 104): a local account service (-social -towers) starts on stored runs from before the
    rewards (its start-up pass grants them), the copy's account wears the Tower Legend frame and title (the Locker's
    equip call), and one copy opens the LOCKER on FRAME and TITLE, then a room of its own (its card). out_dir: the
    captures as PNG (default D:\\DefJam\\community\\tower-rewards-shots)."""
    import urllib.request
    t0 = time.time()
    s = copies.Session("tower-rewards", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "towerrewards", "ok": False}
    try:
        h = harness()
        acc_port = relay_port + 100
        name = "Copy 0"
        with open(os.path.join(s.dir, "towers.json"), "w", encoding="utf-8") as fh:
            json.dump(_tower_rewards_runs(1), fh)       # the first test account is account 1
        tokens = s.accounts(acc_port, [name], extra=["-social", "-towers"])
        s.relay(relay_port, extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)])

        def call(method, path, body=None):
            req = urllib.request.Request("http://127.0.0.1:%d%s" % (acc_port, path), method=method,
                                         data=None if body is None else json.dumps(body).encode("utf-8"),
                                         headers={"Authorization": "Bearer " + tokens[name], "Content-Type": "application/json"})
            try:
                with urllib.request.urlopen(req, timeout=10) as r:
                    return r.status, json.loads(r.read() or b"null")
            except Exception as e:
                return getattr(e, "code", 0), None
        legend = "tw-legend-1-2026-10"
        equips = [call("POST", "/api/social/locker/equip", {"slot": slot, "id": legend})[0] for slot in ("frame", "title")]
        _, locker = call("GET", "/api/social/locker")
        unlocked = sorted(i["id"] for i in (locker or {}).get("items", []) if i.get("tower") and i.get("unlocked"))
        result["service"] = {"equip": equips, "unlocked": unlocked}

        shots = os.path.join(s.dir, "shots0")
        os.makedirs(shots, exist_ok=True)
        env = dict(VIRTUAL_PAD_ENV)
        env.update({
            "RECOMP_INPUT_VIRTUAL_PADS": "1",
            "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
            "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"]),
            "RECOMP_TEST_OPEN_ONLINE": "1",
            "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
            "RECOMP_NETPLAY_NAME": name,
            "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
            "RECOMP_ACCOUNT_TEST_TOKEN": tokens[name],
            "RECOMP_OVERLAY_SHOT_DIR": shots, "RECOMP_OVERLAY_SHOT_MS": "1000",
            "RECOMP_SOCIAL": "on",
            "RECOMP_TEST_SOCIAL_UI": TOWER_REWARDS_UI,
        })
        env.update(extra_env or {})
        watch = WATCH + ["[SOCIAL] ready", "[SOCIAL-UI] hub", "[LOCKER] test:"]
        s.launch(0, env=env, core=2, watch=watch)
        deadline = time.time() + timeout
        stop = None
        c = s.copies[0]
        while time.time() < deadline:
            s.poll()
            if c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") or not c.alive():
                stop = "the copy crashed or exited"
                break
            if c.watch.count("[SOCIAL-UI] hub") >= 2:
                stop = "done"
                break
            time.sleep(1)
        s.poll()
        time.sleep(2)
        text = logparse.read_text(c.log)
        lines = [l for l in text.splitlines() if "[SOCIAL" in l or "[LOCKER]" in l]

        def has(t):
            return any(t in l for l in lines)
        want = ["tw-boroughs", "tw-floor25", "tw-floor50", legend, "tw-untouchable", "tw-uptown"]
        checks = {
            "service_granted_from_old_runs": unlocked == sorted(want),
            "service_equip": equips == [200, 200],
            "ready": has("[SOCIAL] ready"),
            "locker_loaded_worn": has("frame=%s title=%s" % (legend, legend)),
            "locker_frame_rows": has("[LOCKER] test: slot frame") and has("tower (6 unlocked), worn " + legend),
            "locker_title_rows": has("[LOCKER] test: slot title"),
            "locker_capture": bool(glob.glob(os.path.join(shots, "*-locker.bmp"))),
            "room_capture": bool(glob.glob(os.path.join(shots, "*-room.bmp"))),
            "sheet_capture": bool(glob.glob(os.path.join(shots, "*-towerframes.bmp"))),
        }
        result["checks"] = checks
        result["locker_lines"] = [l.split("] ", 1)[-1] for l in lines if "[LOCKER] test" in l or "] locker:" in l][-3:]
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        out_dir = out_dir or TOWER_REWARDS_SHOTS
        if Image:
            os.makedirs(out_dir, exist_ok=True)
            for kind in ("locker", "towerframes", "room"):
                files = sorted(glob.glob(os.path.join(shots, "*-%s.bmp" % kind)))
                # the Locker's FRAME page (the first ones), its TITLE page (the last ones), the room's last
                chosen = [files[len(files) // 4], files[-1]] if kind == "locker" and len(files) > 1 else files[-1:]
                for p in chosen:
                    out = os.path.join(out_dir, "%s-%s.png" % (kind, os.path.splitext(os.path.basename(p))[0].split("-")[0]))
                    Image.open(p).convert("RGB").save(out)
                    picked.append(out)
        result["captures"] = picked
        result["stop"] = stop
        result["faults"] = _faults(text)
        result["logs"] = [_relpath(c.log)]
        result["ok"] = stop == "done" and all(checks.values()) and not result["faults"]
    finally:
        _finish(s, result, t0)
    return result


# ---- Faction War (build 108) -----------------------------------------------------------------------

FACTION_SHOTS = os.environ.get("DJ_FACTION_SHOTS", r"D:\DefJam\community\faction-war-shots")
# the observer's overlay presses (0.7 s apart, from 3 s after the overlay first reads the pad; "." is a pause): wait
# for the picker, onto Crow (closed: chains), A on it (refused), back to D-Mob, A (the confirm step), A (YES)
FACTION_PICK_PAD = ".,.,.,.,.,r,.,.,a,.,.,l,.,.,a,.,.,a"


def _fw_http(port, method, path, token=None, body=None):
    import urllib.request
    import urllib.error
    req = urllib.request.Request("http://127.0.0.1:%d%s" % (port, path), method=method,
                                 data=json.dumps(body).encode() if body is not None else None,
                                 headers=dict({"Content-Type": "application/json"},
                                              **({"Authorization": "Bearer " + token} if token else {})))
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")
    except OSError as e:
        return 0, str(e)


def _fw_kv(text):
    out = {}
    for line in text.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out.setdefault(k, v)
    return out


def faction_war(size=1, matches=2, timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False,
                extra_env=None, out_dir=None, fast_ko=600):
    """Faction War (build 108) against a local account service with -factions (FFNY_SERVER_DIR: a server checkout
    with relay/accounts/factions.go) and a local relay.

    size 1: five accounts. Lock A, Lock B and Copy 2 pick Crow and Copy 1 D-Mob over HTTP, so Crow holds 3 of the 4
    active players (balance-min 3): Crow is closed for new picks. Copy 0 (the observer) opens the hub with no side:
    the picker opens by itself; it moves onto Crow (chains, a lock, the reason), A is refused, then D-Mob, A, YES:
    the banner, then the FACTION WAR page. Once that page is up, Copies 1 and 2 search 1 ON 1 (RECOMP_NETPLAY=faction):
    the service matches them, one opens the room, the other joins by code; `matches` fights (slot 0 wins by the test
    knockout). While the observer's page is open the live totals must change on it; then its BOARD opens. The
    service's board must hold both fighters and 4 points a fight (3 the win, 1 the loss).
    size 2: four fighters, Copies 1 and 2 D-Mob, 3 and 4 Crow, search 2 ON 2: one room of four, the teams by side,
    8 points a fight. The captures (the picker's frames, the page, the board) go to out_dir as PNG."""
    import shutil
    t0 = time.time()
    s = copies.Session("factionwar%d" % size, lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "factionwar", "ok": False, "params": {"size": size, "matches": matches}}
    problems = []
    try:
        h = harness()
        acc_port = relay_port + 100
        fighters = ["Copy 1", "Copy 2"] if size == 1 else ["Copy 1", "Copy 2", "Copy 3", "Copy 4"]
        observer = "Copy 0" if size == 1 else None
        names = ([observer, "Lock A", "Lock B"] if observer else []) + fighters
        tokens = s.accounts(acc_port, names, extra=["-factions", "-faction-balance-min", "3"])
        picks = ([("Lock A", "crow"), ("Lock B", "crow"), ("Copy 2", "crow"), ("Copy 1", "dmob")] if size == 1 else
                 [("Copy 1", "dmob"), ("Copy 2", "dmob"), ("Copy 3", "crow"), ("Copy 4", "crow")])
        result["picks"] = {}
        for who, fac in picks:
            st, body = _fw_http(acc_port, "POST", "/api/factions/pick?format=text", tokens[who], {"faction": fac})
            result["picks"][who] = "%s %d" % (fac, st)
            if st != 200:
                problems.append("pick %s for %s: HTTP %d %s" % (fac, who, st, body.strip()[:120]))
        if observer:
            st, body = _fw_http(acc_port, "GET", "/api/factions/me?format=text", tokens[observer])
            me0 = _fw_kv(body)
            result["observer_before"] = {k: me0.get(k) for k in ("faction", "can_pick", "locked", "lock_note")}
            if me0.get("locked") != "crow":
                problems.append("Crow is not closed for new picks before the observer starts (%s)" % result["observer_before"])
        s.relay(relay_port)
        watch = WATCH + ["[FACTION]", "[FACTION] page open", "[NETPLAY] tests: faction match:"]
        shots = {}
        board_file = os.path.join(s.dir, "open-board")

        def base_env(i, name):
            shots[i] = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots[i], exist_ok=True)
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_NAME": name,
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[name],
                "RECOMP_OVERLAY_SHOT_DIR": shots[i], "RECOMP_OVERLAY_SHOT_MS": "1500",
            })
            return env

        deadline = time.time() + (timeout or 900)
        stop = None
        if observer:
            env = base_env(0, observer)
            env.update({
                "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=back@9999"]),
                "RECOMP_TEST_OPEN_ONLINE": "1",
                "RECOMP_TEST_OVERLAY_PAD": FACTION_PICK_PAD,
                "RECOMP_OVERLAY_SHOT_FAST": "110:faction-pick|faction-confirm",
                "RECOMP_TEST_FACTION_BOARD_FILE": board_file,
            })
            env.update(extra_env or {})
            s.launch(0, env=env, core=2, watch=watch)
            while time.time() < deadline:
                s.poll()
                c = s.copies[0]
                if c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") or not c.alive():
                    stop = "the observer crashed or exited"
                    break
                if c.watch.count("[FACTION] page open"):
                    break
                time.sleep(1)
            else:
                stop = "the observer never reached the FACTION WAR page"
        if not stop:
            for k, name in enumerate(fighters):
                i = k + 1
                env = base_env(i, name)
                p2 = k % 2 == 1
                env.update({
                    "RECOMP_NETPLAY": "faction", "RECOMP_TEST_FACTION_SIZE": str(size),
                    "RECOMP_NETPLAY_FIGHTER": str([55, 22, 9, 31][k]),
                    "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], online_tail(matches, 2, p2)),
                    "RECOMP_TEST_READY_PLAYERS": str(2 * size),
                })
                if fast_ko:
                    env["RECOMP_TEST_KO_STEP"] = "%d,0" % int(fast_ko)
                env.update(extra_env or {})
                s.launch(i, env=env, core=2 + 2 * i, watch=watch)
                time.sleep(3)
            want = matches * (4 if size == 1 else 8)
            board = {}
            while time.time() < deadline:
                s.poll()
                cs = list(s.copies.values())
                if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                    stop = "a copy crashed or exited"
                    break
                if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                    stop = "desync or gave up"
                    break
                st, body = _fw_http(acc_port, "GET", "/api/factions/board?format=text&n=10")
                board = _fw_kv(body) if st == 200 else {}
                if board and int(board.get("dmob", 0) or 0) + int(board.get("crow", 0) or 0) >= want:
                    stop = "done"
                    break
                time.sleep(3)
            else:
                stop = "timeout: %s of %d points on the board" % (
                    int(board.get("dmob", 0) or 0) + int(board.get("crow", 0) or 0) if board else "none", want)
        if observer and stop == "done":
            time.sleep(6)       # the observer's live poll and its count up
            open(board_file, "w").close()
            time.sleep(5)
        s.poll()
        result["stop"] = stop
        if stop != "done":
            problems.append(stop or "stopped")
        texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}

        def flines(i, mark="[FACTION]"):
            return [l.split("] ", 1)[-1] if "] " in l else l for l in texts.get(i, "").splitlines() if mark in l]
        st, body = _fw_http(acc_port, "GET", "/api/factions/board?format=text&n=10")
        rows = [l for l in body.splitlines() if l.startswith("row=")]
        result["board"] = {"dmob": _fw_kv(body).get("dmob"), "crow": _fw_kv(body).get("crow"), "rows": rows}
        st, live_body = _fw_http(acc_port, "GET", "/api/factions/live?format=text")
        result["live"] = {k: _fw_kv(live_body).get(k) for k in ("season", "dmob", "crow", "seq", "last")}
        seats = {i: (flines(i, "[NETPLAY] tests: faction match:") or [""])[-1] for i in texts if i > 0}
        codes = {v.rsplit(" ", 1)[-1] for v in seats.values()}
        checks = {
            "all_seated": all(v and "no room" not in v for v in seats.values()) and len(seats) == len(fighters),
            "one_room": len(codes) == 1 and "room" not in codes,
            "hosted_once": sum(1 for i in texts if i > 0 and any("host, opening" in l for l in flines(i))) == 1,
            "board_points": int(result["board"]["dmob"] or 0) + int(result["board"]["crow"] or 0) == matches * (4 if size == 1 else 8),
            "board_rows": len(rows) == len(fighters) and all(any("|%s|" % n in r for r in rows) for n in fighters),
        }
        if observer:
            o = flines(0)
            page_at = next((k for k, l in enumerate(o) if "page open" in l), None)
            live_after = [l for l in o[page_at + 1:]] if page_at is not None else []
            live_after = [l for l in live_after if l.startswith("live:")]
            checks.update({
                "picker_opened_by_itself": any("picker open (faction none)" in l for l in o),
                "crow_locked_seen": any("locked crow" in l for l in o),
                "crow_refused": any("crow is closed for new picks" in l for l in o),
                "picked_dmob": any("pick dmob: HTTP 200" in l for l in o) and any("picked dmob: the banner" in l for l in o),
                "page_open": page_at is not None,
                # the owner's check: the totals change while the page is open (the live poll, then the count-up)
                "live_updates_on_page": any(sum(int(x) for x in m.groups()) > 0 for m in
                                            (re.search(r"D-Mob (\d+), Crow (\d+)", l) for l in live_after) if m),
                "board_shown": any(l.startswith("board: HTTP 200") and "rows" in l for l in o) and any("board open" in l for l in o),
            })
            result["observer"] = [l for l in o if not l.startswith("picker: ")][:40]
        for i in texts:
            crashes = _faults(texts[i])
            if crashes:
                problems += ["copy %d: %s" % (i, cr) for cr in crashes]
        problems += ["check failed: %s" % k for k, v in checks.items() if not v]
        result["checks"] = checks
        result["seats"] = seats
        result["queue"] = {i: [l for l in flines(i) if l.startswith(("queue:", "match ", "room ", "search"))][:12]
                           for i in texts if i > 0}
        # the captures: the observer's picker frames as a numbered sequence, the page and the board (the fighters run
        # without the online screens)
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        if Image:
            targets = [os.path.join(s.dir, "png")] + ([out_dir] if out_dir else [])
            for t in targets:
                os.makedirs(t, exist_ok=True)

            def save(src, name):
                try:
                    im = Image.open(src).convert("RGB")
                except OSError:
                    return
                for t in targets:
                    im.save(os.path.join(t, name))
                picked.append(name)
            for i, d in shots.items():
                files = sorted(glob.glob(os.path.join(d, "*.bmp")))
                if i == 0:
                    seq = [p for p in files if re.search(r"-faction-(pick|confirm|picked)\.bmp$", p)]
                    for k, p in enumerate(seq):
                        save(p, "picker-seq-%03d-%s.png" % (k, os.path.basename(p).split("-", 1)[1][:-4]))
                    page = [p for p in files if p.endswith("-faction-war.bmp")]
                    if page:
                        save(page[0], "mode-menu-first.png")
                        save(page[-1], "mode-menu-last.png")
                    board_shots = [p for p in files if p.endswith("-faction-board.bmp")]
                    if board_shots:
                        save(board_shots[-1], "board.png")
        result["shots"] = picked
        result.update({"ok": not problems, "problems": problems})
    finally:
        _finish(s, result, t0)
    return result


FACTION_CREW_SHOTS = os.environ.get("DJ_FACTION_CREW_SHOTS", r"D:\DefJam\community\faction-crew-shots")


def faction_crew(matches=1, timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None,
                 out_dir=None, fast_ko=600, crew_from="2026-11"):
    """Build 112: Faction War's crew-only fighters, the December rule forced (the account service's
    -faction-crew-from 2026-11: this November season plays as December will) on a local account service and relay
    (FFNY_SERVER_DIR: a server checkout with relay/accounts/faction_crews.go). Two fighters search 1 ON 1
    (RECOMP_NETPLAY=faction), Copy 1 of D-Mob's Team, Copy 2 of Crow's.

    Phase 1 (scored, then locked): Copy 1 plays Doc (55, D-Mob's crew), Copy 2 RANDOM, which must draw within Crow's
    crew. Both run the online screens with RECOMP_TEST_OPEN_ONLINE=faction-fighters: once seated in the crew-only room
    each opens CHOOSE FIGHTER (its own crew only, the line FACTION WAR: ...'S CREW ONLY) and is pictured before the test
    readies it. The first fight scores with the variety bonus on both sides (3+1 and 1+1: 6 points). Back in the room
    each opens the select again: the fighter it just played is greyed out, LOCKED with "3 MORE FIGHTS". The tests
    play it again anyway (as a changed game could): the service refuses that fight ("a locked fighter").
    Phase 2 (refused): both start again and search again, Copy 2 now on D-Mob (59), a fighter of the other crew (as a
    changed game could send it): the fight counts as a casual match, the service logs it "not scored: a fighter
    outside its crew" and the board stays. The pictures go to out_dir as PNG."""
    t0 = time.time()
    s = copies.Session("factioncrew", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "factionwar", "variant": "crew", "ok": False, "params": {"matches": matches, "crew_from": crew_from}}
    problems = []
    try:
        h = harness()
        acc_port = relay_port + 100
        names = ["Copy 1", "Copy 2"]
        tokens = s.accounts(acc_port, names, extra=["-factions", "-faction-balance-min", "100", "-faction-crew-from", crew_from])
        for who, fac in (("Copy 1", "dmob"), ("Copy 2", "crow")):
            st, body = _fw_http(acc_port, "POST", "/api/factions/pick?format=text", tokens[who], {"faction": fac})
            if st != 200:
                problems.append("pick %s for %s: HTTP %d %s" % (fac, who, st, body.strip()[:120]))
        st, body = _fw_http(acc_port, "GET", "/api/factions/live?format=text")
        live0 = _fw_kv(body)
        result["live_rule"] = {k: live0.get(k) for k in ("season", "crew_rule", "crew_from", "crew_dmob", "crew_crow")}
        if live0.get("crew_rule") != "1":
            problems.append("the service does not report the crew rule on: %s" % result["live_rule"])
        s.relay(relay_port)
        watch = WATCH + ["[FACTION]", "[NETPLAY] tests: faction match:", "[FACTION] crew-only room", "[FACTION] test: CHOOSE"]
        acc_err = os.path.join(s.dir, "accounts0.err")

        def acc_lines(mark):
            try:
                with open(acc_err, encoding="utf-8", errors="replace") as fi:
                    return [l.strip() for l in fi if mark in l]
            except OSError:
                return []

        def board_points():
            st, body = _fw_http(acc_port, "GET", "/api/factions/board?format=text&n=10")
            kv = _fw_kv(body) if st == 200 else {}
            return int(kv.get("dmob", 0) or 0) + int(kv.get("crow", 0) or 0)

        def run_phase(phase, fighters, done, secs):
            dirs = {}
            for k, name in enumerate(names):
                i = k + 1
                dirs[i] = os.path.join(s.dir, "shots%d-%s" % (i, phase))
                os.makedirs(dirs[i], exist_ok=True)
                env = dict(VIRTUAL_PAD_ENV)
                env.update({
                    "RECOMP_INPUT_VIRTUAL_PADS": "1",
                    "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                    "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                    "RECOMP_NETPLAY_NAME": name,
                    "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                    "RECOMP_ACCOUNT_TEST_TOKEN": tokens[name],
                    "RECOMP_NETPLAY": "faction", "RECOMP_TEST_FACTION_SIZE": "1",
                    "RECOMP_NETPLAY_FIGHTER": str(fighters[k]),
                    "RECOMP_PAD_SCRIPT": h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"],
                                                            online_tail(2 if phase == "scored" else 1, 2, k % 2 == 1)),
                    "RECOMP_TEST_READY_PLAYERS": "2",
                    "RECOMP_OVERLAY_SHOT_DIR": dirs[i], "RECOMP_OVERLAY_SHOT_MS": "1500",
                })
                if phase == "scored":     # the pictured select, then the room: the search waits for the main menu
                    env.update({"RECOMP_TEST_OPEN_ONLINE": "faction-fighters", "RECOMP_NETPLAY_READY_DELAY_MS": "12000",
                                "RECOMP_TEST_FACTION_AFTER_MENU": "1", "RECOMP_OVERLAY_SHOT_FAST": "700:faction-crew"})
                if fast_ko:
                    env["RECOMP_TEST_KO_STEP"] = "%d,0" % int(fast_ko)
                env.update(extra_env or {})
                s.launch(i, env=env, core=2 + 2 * i, watch=watch)
                time.sleep(3)
            deadline = time.time() + secs
            stop = "timeout after %d s" % secs
            while time.time() < deadline:
                s.poll()
                cs = list(s.copies.values())
                if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                    stop = "a copy crashed or exited"
                    break
                if any(c.watch.count("[NETPLAY] desync in") or c.watch.count("[NETPLAY] gave up") for c in cs):
                    stop = "desync or gave up"
                    break
                if done():
                    stop = "done"
                    break
                time.sleep(3)
            time.sleep(3)
            s.poll()
            texts = {}
            for i, c in list(s.copies.items()):
                texts[i] = logparse.read_text(c.log)
                saved = os.path.join(s.dir, "copy%d-%s.log.err" % (i, phase))
                try:
                    with open(saved, "w", encoding="utf-8", errors="replace") as fo:
                        fo.write(texts[i])
                except OSError:
                    pass
                if c.alive():
                    c.proc.kill()
                    try:
                        c.proc.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        pass
            return stop, texts, dirs

        deadline = time.time() + (timeout or 1500)
        want = 6        # one scored fight: 3 + 1 the winner, 1 + 1 the loser (the variety bonus, both a first character)
        stop1, texts1, dirs1 = run_phase("scored", ["55", "random"],
                                         lambda: len(acc_lines("not scored: a locked fighter")) > 0,
                                         max(180, deadline - time.time() - 300))
        time.sleep(55)      # every fight the room played settles (the report window, 45 s), then the board
        points1 = board_points()
        _, me_body = _fw_http(acc_port, "GET", "/api/factions/me?format=text", tokens["Copy 1"])
        me1 = _fw_kv(me_body)
        result["copy1_me"] = {k: me1.get(k) for k in ("points", "crew_used", "crew_locked", "crew_progress", "crew_total",
                                                       "crew_bonus")}
        scored_n = len([l for l in acc_lines("faction war: match") if " scored (fighters" in l])
        refused0 = len(acc_lines("not scored: a fighter outside its crew"))
        stop2, texts2, dirs2 = run_phase("refused", ["47", "59"],
                                         lambda: len(acc_lines("not scored: a fighter outside its crew")) > refused0,
                                         max(120, deadline - time.time()))
        time.sleep(55)
        points2 = board_points()
        result["stop"] = {"scored": stop1, "refused": stop2}

        def flines(text, mark):
            return [l.split("] ", 1)[-1] if "] " in l else l for l in text.splitlines() if mark in l]
        crew_notes = {i: flines(t, "[FACTION] crew-only room") for i, t in texts1.items()}
        chose = {i: flines(t, "[FACTION] test: CHOOSE FIGHTER") for i, t in texts1.items()}
        rnd = flines(texts1.get(2, ""), "[NETPLAY] tests: RANDOM fighter within the crew:")
        crow_ids = {int(x) for x in (live0.get("crew_crow") or "").split(",") if x.strip().isdigit()}
        rnd_id = int(re.search(r"crew: (\d+)", rnd[-1]).group(1)) if rnd and re.search(r"crew: (\d+)", rnd[-1]) else -1
        scored_lines = [l for l in acc_lines("faction war: match") if " scored (fighters" in l]
        refused_lines = acc_lines("not scored: a fighter outside its crew")
        checks = {
            "service_rule_on": live0.get("crew_rule") == "1" and live0.get("crew_from") == crew_from,
            "scored_phase_done": stop1 == "done",
            "crew_select_dmob": any("D-Mob's crew" in l for l in crew_notes.get(1, [])) and bool(chose.get(1)),
            "crew_select_crow": any("Crow's crew" in l for l in crew_notes.get(2, [])) and bool(chose.get(2)),
            "random_within_crew": rnd_id in crow_ids,
            "board_scored_with_bonus": points1 == want and scored_n == 1,
            "scored_line": scored_n >= 1 and all("1:55" in l for l in scored_lines),
            "bonus_on_me": me1.get("crew_bonus") == "1" and me1.get("crew_used") == "55" and me1.get("crew_progress") == "1",
            "locked_on_me": (me1.get("crew_locked") or "").startswith("55:3"),
            "locked_select_shown": any("CHOOSE FIGHTER again" in l for t in texts1.values() for l in t.splitlines()),
            "locked_refused": any("played fighter 55, locked for" in l for l in acc_lines("not scored: a locked fighter")),
            "refused_phase_done": stop2 == "done",
            "refused_logged": len(refused_lines) > refused0 and any("played fighter 59" in l for l in refused_lines),
            "board_unchanged": points2 == points1 and len(scored_lines) == scored_n,
        }
        result["crew_notes"] = crew_notes
        result["random"] = rnd[-1:] if rnd else []
        result["service"] = {"scored": scored_lines[-3:], "refused": refused_lines[-2:],
                             "locked": acc_lines("not scored: a locked fighter")[-2:]}
        result["board_points"] = {"after_scored": points1, "after_refused": points2}
        for texts in (texts1, texts2):
            for i, t in texts.items():
                problems += ["copy %d: %s" % (i, cr) for cr in _faults(t)]
        problems += ["check failed: %s" % k for k, v in checks.items() if not v]
        result["checks"] = checks
        picked = []
        try:
            from PIL import Image
        except ImportError:
            Image = None
        if Image:
            targets = [os.path.join(s.dir, "png")] + ([out_dir] if out_dir else [])
            for t in targets:
                os.makedirs(t, exist_ok=True)
            for i, d in dirs1.items():
                side = "dmob" if i == 1 else "crow"
                for label in ("faction-crew-fighters", "faction-crew-locked", "faction-crew-room"):
                    files = sorted(glob.glob(os.path.join(d, "*-%s.bmp" % label)))
                    if not files:
                        continue
                    name = "%s-%s.png" % (side, {"faction-crew-fighters": "select", "faction-crew-locked": "locked",
                                                 "faction-crew-room": "room"}[label])
                    # the select's middle picture; the room's last (back from the select, before the fight)
                    im = Image.open(files[-1] if label.endswith("room") else files[len(files) // 2]).convert("RGB")
                    for t in targets:
                        im.save(os.path.join(t, name))
                    picked.append(os.path.join(targets[-1], name))
        result["shots"] = picked
        if not picked:
            problems.append("no picture of the crew-only select")
        result.update({"ok": not problems, "problems": problems})
    finally:
        _finish(s, result, t0)
    return result


# ---- Team Tower Online ---------------------------------------------------------------------------------------------

TOWER_ONLINE_SHOTS = r"D:\DefJam\community\team-tower-online-shots"
TOWER_ONLINE_PLAYERS = ["Copy 0", "Copy 1"]
TOWER_ONLINE_WATCH = WATCH + ["[TOWERS] online floor", "[NETPLAY] tests: leaving the Team Tower Online room",
                              "[NETPLAY] tests: Team Tower Online climb over", "[NETPLAY] tests: Team Tower Online room:",
                              "[NETPLAY] tests: joining the listed Team Tower room", "[NETPLAY] tower floor:",
                              "[NETPLAY] tests: back into the Team Tower Online room"]


def _tower_online_pngs(folder, prefix, out_dir, shots, per_label=2):
    """The overlay's pictures of the Team Tower Online pages (toweronline-*, rooms, towers) as PNGs."""
    try:
        from PIL import Image
    except ImportError:
        return
    by = {}
    for pat in ("*-toweronline*.bmp", "*-rooms.bmp", "*-towers*.bmp"):
        for f in sorted(glob.glob(os.path.join(folder, pat))):
            by.setdefault(os.path.basename(f).split("-", 1)[1][:-4], []).append(f)
    for label, files in sorted(by.items()):
        if len(files) > per_label:
            files = [files[k * (len(files) - 1) // max(1, per_label - 1)] for k in range(per_label)]
        for n, f in enumerate(files):
            for d in [out_dir] if out_dir else []:
                os.makedirs(d, exist_ok=True)
                path = os.path.join(d, "%s-%s-%d.png" % (prefix, label, n))
                im = Image.open(f)
                im.thumbnail((1280, 720))
                im.save(path)
                shots.append(path)


def _tower_floors(text):
    """[TOWERS] online floor lines of a copy: (floor, CPUs) in order."""
    out = []
    for l in text.splitlines():
        if "[TOWERS] online floor " in l and " of " in l and "CPUs " in l and "set up" not in l and "decided" not in l:
            try:
                floor = int(l.split("[TOWERS] online floor ", 1)[1].split(" ", 1)[0])
                cpus = l.split("CPUs ", 1)[1].split(",", 1)[0].strip()
                out.append((floor, cpus))
            except (ValueError, IndexError):
                pass
    return out


def _tower_net_checks(texts, floors_played, rollback, start_floor, strict_ai=True):
    """Build 111: what every Team Tower Online run proves on both copies. checksums: each copy compared checksums
    in at least as many matches as floors were started, the same matches on both, and no desync; rollback: the
    floors really rolled back (the [ROLLBACK] match lines' counts); ai: with a start floor of 7 or more, the AI ramp
    ran on every floor on both copies, and its fight numbers (writes, hold cuts, reads) agree between the copies
    (strict_ai: in lockstep, where a decision is never seen first on a predicted step)."""
    import re as _re
    out, facts = {}, {}
    ids = []
    for i in (0, 1):
        t = texts.get(i, "")
        ids.append([m for m in _re.findall(r"checksums compared and equal \(match ([0-9A-F]{8})", t)])
    sets = [list(dict.fromkeys(x)) for x in ids]
    facts["checksum_matches"] = [len(x) for x in sets]
    facts["checksum_lines"] = [len(x) for x in ids]
    out["checksums_every_floor"] = all(len(x) >= floors_played for x in sets) and set(sets[0]) == set(sets[1])
    out["no_desync"] = not any("[NETPLAY] desync in" in texts.get(i, "") for i in (0, 1))
    if rollback:
        rb = []
        for i in (0, 1):
            n = [int(x) for x in _re.findall(r"\[ROLLBACK\] match \d+ [^:]*: (\d+) rollbacks", texts.get(i, ""))]
            rb.append(n)
        facts["rollbacks_per_match"] = rb
        out["rolled_back"] = all(sum(x) > 0 and len(x) >= floors_played for x in rb)
    if start_floor >= 7:
        fights = []
        for i in (0, 1):
            fs = []
            for l in texts.get(i, "").splitlines():
                if "[TOWERS-AI] fight {" in l:
                    try:
                        fs.append(json.loads(l.split("[TOWERS-AI] fight ", 1)[1]))
                    except ValueError:
                        pass
            fights.append(fs)
        key = ("floor", "mode", "skill", "writes", "hold_cuts", "adapt", "reads", "read_cuts")
        facts["ai_fights"] = [[{k: f.get(k) for k in key} for f in fs] for fs in fights]
        ramp = all(fs and all(f.get("mode") == "ramp" and f.get("writes", 0) > 0 for f in fs) for fs in fights)
        out["ai_ramp_on"] = ramp and all("AI block at" in texts.get(i, "") for i in (0, 1))
        if start_floor >= 12:
            out["ai_counter_on"] = all(fs and all(f.get("adapt") == 1 for f in fs) for fs in fights)
        if strict_ai:
            out["ai_numbers_agree"] = facts["ai_fights"][0] == facts["ai_fights"][1]
    return out, facts


def towers_online(variant="climb", floors=3, timeout=None, relay_port=27900, lock_timeout=None, log=None, keep_roots=False,
                  extra_env=None, out_dir=None, fast_ko=600, rollback=False, start_floor=0, lag=None, name="towersonline"):
    """Team Tower Online (community/team-tower-online-design.md): a local account service with Towers on and a relay
    that asks it (FFNY_SERVER_DIR: a server checkout with relay/tower.go); two signed-in copies.

    climb (default): copy 0 hosts a PUBLIC tower room from the Team Tower card, copy 1 finds it in FIND A ROOM and
    joins without a code; they climb `floors` floors (both games must agree on every floor's CPUs; no desync), then
    both leave (the climb is saved). Session 2: the host opens a room that resumes the saved climb (only that partner
    may join), the climb goes on from the next floor, the floor after it is lost (RECOMP_TEST_TOWERS_ONLINE_LOSE): the
    run ends; the host's NEW CLIMB starts again on floor 1 with the same partner. The board shows both names.
    leave: copy 1 leaves after floor 1 and comes back by the code 20 s later, the climb goes on; after floor 2 it
    leaves for good: 3 minutes later the relay saves the climb (the host's page says so; the service has it saved).
    desync: copy 0's checksum is parted on floor 2's first fight: the floor is void and fought again.
    soak: `floors` floors (10) with copy 1 setting each floor up 4 s late (unequal loads): no desync, no void.

    Build 111 (dj.py towersteam-online): rollback=True: the copies opt in (RECOMP_ROLLBACK=on, the relay -rollback with a
    300 ms ping limit) and both get RECOMP_NETPLAY_LAG_MS (lag, default "40,20"), so the floors really roll back;
    start_floor=N: the account service starts every new climb on floor N (-towers-test-team-floor, off the board),
    so the AI ramp's writes (and from 12 the repeat counter) run. Every variant then also checks _tower_net_checks."""
    t0 = time.time()
    floors = int(floors or (10 if variant == "soak" else 3))
    timeout = timeout or (300 + floors * 120 + (420 if variant in ("climb", "leave") else 0))
    s = copies.Session(name, lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    base_floor = int(start_floor) if start_floor and int(start_floor) > 1 else 1
    result = {"scenario": name, "variant": variant, "ok": False,
              "params": {"rollback": bool(rollback), "start_floor": base_floor, "floors": floors, "fast_ko": fast_ko}}
    tag = ("rb-" if rollback else "ls-") + ("f%d-" % base_floor if base_floor > 1 else "")
    last = base_floor + floors - 1
    shots, problems = [], []
    out_dir = out_dir or TOWER_ONLINE_SHOTS
    try:
        h = harness()
        acc_port = relay_port + 100
        base = "http://127.0.0.1:%d" % acc_port
        acc_extra = ["-towers", "-social"] + (["-towers-test-team-floor", str(base_floor)] if base_floor > 1 else [])
        tokens = s.accounts(acc_port, TOWER_ONLINE_PLAYERS, extra=acc_extra)
        s.relay(relay_port, rollback=bool(rollback), extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)] +
                (["-rollback-max-ping", "300"] if rollback else []))
        code_file = os.path.join(s.dir, "tower-code.txt")
        fight = h.FIGHT_TAIL.replace(",b:10.6:1200:0.8:0.15", "")     # no B: on the room page it is SAVE & QUIT

        def env_for(i, phase, more):
            role = "host" if i == 0 else "list" if variant == "climb" else "join"
            shot_dir = os.path.join(s.dir, "overlay%d-%s" % (i, phase))
            os.makedirs(shot_dir, exist_ok=True)
            tail = [fight.replace("right:", "left:") if i else fight]
            for m in range(1, floors + 4):
                nth = "#%d" % m if m > 1 else ""
                tail.append(h.raw_stages(["game.getmatchsummary(0%s=a@4+3x12" % nth]))
                tail.append((fight.replace("right:", "left:") if i else fight).replace("@game.startgame(", "@game.startgame(#%d" % (m + 1)))
            script = h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], ",".join(tail))
            while len(script) > PAD_SCRIPT_MAX and len(tail) > 3:
                tail = tail[:-2]
                script = h.build_pad_script(["getscreeninfo(intmain/mainmenu=lt@0.5"], ",".join(tail))
            env = dict(VIRTUAL_PAD_ENV)
            env.update({
                "RECOMP_INPUT_VIRTUAL_PADS": "1",
                "RECOMP_NETPLAY": "tower", "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_SERVER_EU": "127.0.0.1:%d" % relay_port,
                "RECOMP_NETPLAY_FIGHTER": str([55, 22][i]),
                "RECOMP_NETPLAY_NAME": TOWER_ONLINE_PLAYERS[i],
                "RECOMP_NETPLAY_CODE_FILE": code_file,
                "RECOMP_TEST_TOWER_ROLE": role,
                "RECOMP_TEST_TOWER_PUBLIC": "1" if variant == "climb" else "0",
                "RECOMP_ROLLBACK": "on" if rollback else "off",
                "RECOMP_SCRIPT_ANCHOR": TITLE_ANCHOR,
                "RECOMP_PAD_SCRIPT": script,
                "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port,
                "RECOMP_ACCOUNT_TEST_TOKEN": tokens[TOWER_ONLINE_PLAYERS[i]],
                "RECOMP_TEST_OPEN_ONLINE": ("towercard" if i == 0 else "rooms") if variant == "climb" else "1",
                "RECOMP_TEST_KO_STEP": "%d,0" % int(fast_ko or 600),
            })
            if rollback:                # a path long enough for wrong guesses: the floors roll back
                env["RECOMP_NETPLAY_LAG_MS"] = lag or "40,20"
            if variant != "soak":       # pictures of the pages, never of a soak
                env.update({"RECOMP_OVERLAY_SHOT_DIR": shot_dir, "RECOMP_OVERLAY_SHOT_MS": "1500"})
            env.update(more)
            env.update(extra_env or {})
            return env, shot_dir

        def run_phase(phase, envs, done, secs):
            if os.path.isfile(code_file):
                os.remove(code_file)
            dirs = {}
            for i in (0, 1):
                env, dirs[i] = env_for(i, phase, envs[i])
                s.launch(i, env=env, core=2 + 2 * i, watch=TOWER_ONLINE_WATCH)
                time.sleep(4)
            deadline = time.time() + secs
            stop = "timeout after %d s" % secs
            while time.time() < deadline:
                s.poll()
                cs = list(s.copies.values())
                if any(c.watch.count("[CRASH]") or c.watch.count("[WATCHDOG]") for c in cs) or any(not c.alive() for c in cs):
                    stop = "a copy crashed or exited"
                    break
                if variant != "desync" and any(c.watch.count("[NETPLAY] desync in") for c in cs):
                    time.sleep(5)
                    stop = "desync"
                    break
                if done(cs):
                    stop = "done"
                    break
                time.sleep(1)
            time.sleep(4)
            s.poll()
            texts = {i: logparse.read_text(c.log) for i, c in s.copies.items()}
            logs = [_relpath(c.log) for c in s.copies.values()]
            for i, c in list(s.copies.items()):
                saved = os.path.join(s.dir, "copy%d-%s.log.err" % (i, phase))
                try:
                    with open(saved, "w", encoding="utf-8", errors="replace") as fo:
                        fo.write(texts[i])
                    logs.append(_relpath(saved))
                except OSError:
                    pass
                if c.alive():
                    c.proc.kill()
                    try:
                        c.proc.wait(timeout=30)
                    except subprocess.TimeoutExpired:
                        pass
            for i in (0, 1):
                _tower_online_pngs(dirs[i], "%s%s-p%d" % (tag, phase, i + 1), out_dir, shots)
                shutil.rmtree(dirs[i], ignore_errors=True)      # the .bmp captures are gigabytes: only the PNGs stay
            return stop, texts, logs

        def agree(texts, label):
            f0, f1 = _tower_floors(texts[0]), _tower_floors(texts[1])
            same = f0 == f1 and len(f0) > 0
            if not same:
                problems.append("%s: the copies' floors differ: %s / %s" % (label, f0, f1))
            return f0

        def relay_log():
            return "".join(logparse.read_text(p) for p in sorted(glob.glob(os.path.join(s.dir, "relay*.*"))))
        phases = {}
        leaving = "[NETPLAY] tests: leaving the Team Tower Online room"
        if variant == "leave":
            stop, texts, logs = run_phase("leave", {0: {}, 1: {"RECOMP_TEST_TOWER_LEAVE": "%d,20" % base_floor,
                                                                 "RECOMP_TEST_TOWER_LEAVE2": str(base_floor + 1)}},
                                          lambda cs: cs[0].watch.count("[NETPLAY] tests: Team Tower Online climb over"), timeout)
            fl = agree(texts, "leave")
            over = [l for l in texts[0].splitlines() if "Team Tower Online climb over" in l]
            phases["leave"] = {"stop": stop, "floors": fl, "over": over[-1][-200:] if over else "", "logs": logs}
            rl = relay_log()
            checks = {"rejoined": "back into the Team Tower Online room" in texts[1],
                      "climb_went_on": any(f == base_floor + 1 for f, _ in _tower_floors(texts[0])),
                      "saved_after_away": bool(over) and "saved" in over[-1] and "did not come back" in over[-1],
                      "relay_saved": "climb over: saved" in rl}
        elif variant == "quit":
            # build 111: the partner quits (leaves the room) during the first floor's fight: the floor is lost for the
            # team (owner rule: a quit in a fight is a loss), the climb ends on both and on the service
            stop, texts, logs = run_phase("quit", {0: {}, 1: {"RECOMP_TEST_LEAVE_STEP": "400"}},
                                          lambda cs: cs[0].watch.count("[NETPLAY] tests: Team Tower Online climb over"), timeout)
            fl = agree(texts, "quit")
            rl = relay_log()
            over = [l for l in texts[0].splitlines() if "Team Tower Online climb over" in l]
            phases["quit"] = {"stop": stop, "floors": fl, "over": over[-1][-200:] if over else "", "logs": logs}
            checks = {"quit_mid_fight": "leaving the room mid-fight" in texts[1],
                      "relay_quit_loss": "quit during the fight: the floor is lost" in rl,
                      "climb_over_loss": "climb over: loss" in rl and bool(over) and "loss" in over[-1],
                      "one_floor": [f for f, _ in fl] == [base_floor]}
        elif variant in ("desync", "soak"):
            more0 = {"RECOMP_TEST_TOWER_LEAVE": str(last)}
            more1 = {"RECOMP_TEST_TOWER_LEAVE": str(last)}
            if variant == "desync":
                more0["RECOMP_TEST_TOWERS_ONLINE_DESYNC"] = str(base_floor + 1)
                more0["RECOMP_TEST_TOWER_VOTE_DELAY_S"] = more1["RECOMP_TEST_TOWER_VOTE_DELAY_S"] = "8"   # the summary's pictures
            else:
                more1["RECOMP_TEST_START_DELAY_MS"] = "4000"
                more0["RECOMP_TEST_TOWER_VOTE_DELAY_S"] = more1["RECOMP_TEST_TOWER_VOTE_DELAY_S"] = "6"
                more0["RECOMP_NETPLAY_STEPLOG"] = more1["RECOMP_NETPLAY_STEPLOG"] = "1"
            stop, texts, logs = run_phase(variant, {0: more0, 1: more1},
                                          lambda cs: all(c.watch.count(leaving) for c in cs), timeout)
            fl = agree(texts, variant)
            rl = relay_log()
            voids = rl.count(" void (")
            phases[variant] = {"stop": stop, "floors": fl, "voids": voids, "logs": logs,
                               "desyncs": [texts[i].count("[NETPLAY] desync in") for i in (0, 1)]}
            if variant == "desync":
                checks = {"voided": "floor %d void" % (base_floor + 1) in rl,
                          "replayed": [f for f, _ in fl].count(base_floor + 1) >= 2,
                          "climbed_on": any(f == last for f, _ in fl), "void_result": "void: this PC saw the floor desync" in texts[0]}
            else:
                checks = {"all_floors": sorted({f for f, _ in fl}) == list(range(base_floor, last + 1)), "no_desync":
                          not any(phases[variant]["desyncs"]), "no_void": voids == 0,
                          "delayed": "sets the match up 4000 ms late" in texts[1]}
        else:
            stop, texts, logs = run_phase("climb", {0: {"RECOMP_TEST_TOWER_LEAVE": str(last)},
                                                    1: {"RECOMP_TEST_TOWER_LEAVE": str(last), "RECOMP_TEST_TOWER_JOIN_DELAY_S": "40"}},
                                          lambda cs: all(c.watch.count(leaving) for c in cs), timeout)
            fl = agree(texts, "climb")
            phases["climb"] = {"stop": stop, "floors": fl, "logs": logs}
            listed = [l for l in texts[1].splitlines() if "joining the listed Team Tower room" in l]
            # session 2: resume with the same pair, a loss, then a new climb
            stop2, texts2, logs2 = run_phase("resume", {
                0: {"RECOMP_TEST_TOWER_RESUME": "1", "RECOMP_TEST_TOWERS_ONLINE_LOSE": str(last + 2), "RECOMP_TEST_TOWER_NEW": "1",
                    "RECOMP_TEST_TOWER_LEAVE": str(base_floor)},
                1: {"RECOMP_TEST_TOWERS_ONLINE_LOSE": str(last + 2), "RECOMP_TEST_TOWER_LEAVE": str(base_floor)}},
                lambda cs: all(c.watch.count(leaving) for c in cs), timeout)
            fl2 = agree(texts2, "resume")
            phases["resume"] = {"stop": stop2, "floors": fl2, "logs": logs2}
            rl = relay_log()
            board = ""
            try:
                with urllib.request.urlopen(base + "/api/towers/board?tower=4&format=text", timeout=5) as r:
                    board = r.read().decode("utf-8", "replace")
            except Exception as e:      # noqa: BLE001
                board = "error %s" % e
            phases["board"] = board[:600]
            seq = [f for f, _ in fl2]
            checks = {
                "public_listed": bool(listed),
                "climbed": sorted({f for f, _ in fl}) == list(range(base_floor, last + 1)),
                "no_desync": not any("[NETPLAY] desync in" in t for t in list(texts.values()) + list(texts2.values())),
                "resumed_next_floor": bool(seq) and seq[0] == last + 1,
                "resume_reserved": "W/ Copy 1" in rl or "W/ COPY 1" in rl,
                "lost_ends": "climb over: loss" in rl,
                "loss_ends_both": all("Team Tower Online climb over: loss" in texts2[i] for i in (0, 1)),
                "new_climb_floor_1": base_floor in seq[seq.index(last + 2) + 1:] if (last + 2) in seq else False,
            }
            if base_floor == 1:         # a test start floor keeps the climb off the board
                checks["board_both_names"] = "Copy 0" in board and "Copy 1" in board
        net_facts = {}
        if variant not in ("desync", "quit"):     # (a forced desync / a quit fight is the point there)
            runs = [(texts, [f for f, _ in _tower_floors(texts[0])])]
            if variant == "climb":
                runs.append((texts2, [f for f, _ in _tower_floors(texts2[0])]))
            for n, (tx, fl_) in enumerate(runs):
                c, fc = _tower_net_checks(tx, len(fl_), rollback, base_floor, strict_ai=not rollback)
                for k, v in c.items():
                    checks["%s%s" % (k, "" if n == 0 else "_session2")] = v
                net_facts["session%d" % (n + 1)] = fc
        result["net"] = net_facts
        result["checks"] = checks
        result["phases"] = phases
        result["problems"] = problems
        result["shots"] = shots[:60]
        result["faults"] = {}
        for ph in phases.values():
            if isinstance(ph, dict):
                for lg in ph.get("logs", []):
                    try:
                        fl_ = _faults(logparse.read_text(os.path.join(machine.REPO, lg)))
                    except OSError:
                        fl_ = []
                    if fl_:
                        result["faults"][lg] = fl_
        result["ok"] = all(checks.values()) and not problems and not result["faults"] and \
            all(p.get("stop") == "done" for p in phases.values() if isinstance(p, dict) and "stop" in p)
    except Exception as e:      # noqa: BLE001
        import traceback
        result["error"] = (str(e) + " " + traceback.format_exc()[-600:])[:900]
    finally:
        _finish(s, result, t0)
        for d in glob.glob(os.path.join(s.dir or "", "overlay*")) if s.dir else []:
            shutil.rmtree(d, ignore_errors=True)        # also after a failed or stopped phase
    return result
