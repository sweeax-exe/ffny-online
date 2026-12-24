"""8-way rooms played through the online screens (dj.py scenario eightrooms): every copy is driven by pad presses on the
control channel, like a player, and the "screen" block of its state (online_test_state_json) says what they did.

quick:  one copy opens the QUICK MATCH of 8-way, a second joins; both ready starts the wait for more players; a third
        comes in during it; the fight starts by itself, the computer takes the free places; summary; back in the room; one
        leaves; the other two fight again after the short wait.
rooms:  CREATE A ROOM in teams, two copies join by typing the code, one takes a seat in the other team, one is removed; the
        fight, the summary, the room; the host leaves and another player is host; the next fight.
old:    one copy on a relay without the mode (RECOMP_TEST_NO_8WAY): neither QUICK MATCH nor CREATE A ROOM offers it.
offline: CREATE A ROOM's X: a fighter, then the same fight against the computer, without a room.
then: offline, and right after it a match for four from the game's own menus (no automatch): it must have four.
again: offline, and a Rematch from the results menu: still eight."""
import glob
import os
import re
import time

from . import copies, logparse, nav, scenarios

HUB, ROOMS, SETTINGS, FIGHTERS, CODE = 0, 1, 2, 3, 4
HUB_QUICK, HUB_ROOMS, HUB_CREATE = 0, 2, 3
FFA, TEAM, CPU, OPEN = 0x45, 0x46, -2, -1
CODE_CHARS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
SUMMARY = "[FUNCCALL] Game.GetMatchSummary(0)"


class Step(Exception):
    pass


class Player:
    def __init__(self, s, i):
        self.s, self.i = s, i

    def raw(self):
        return self.s.control(self.i, "state")

    def ui(self):
        return ((self.raw().get("online") or {}).get("screen")) or {}

    def press(self, ctl, n=1, ms=90):
        for _ in range(n):
            self.s.control(self.i, "press 0 %s %d" % (ctl, ms))
            time.sleep(ms / 1000 + 0.12)

    def until(self, what, test, secs=15):
        end = time.time() + secs
        ui = {}
        while time.time() < end:
            self.s.poll()
            ui = self.ui()
            if ui and test(ui):
                return ui
            if not self.s.copies[self.i].alive():
                raise Step("copy %d ended while waiting for %s" % (self.i, what))
            time.sleep(0.2)
        raise Step("copy %d: %s not within %d s: %s" % (self.i, what, secs, ui))

    def press_until(self, what, ctl, test, tries=20):
        for _ in range(tries):
            ui = self.ui()
            if ui and test(ui):
                return ui
            self.press(ctl)
            time.sleep(0.15)
        raise Step("copy %d: %s not after %d presses of %s: %s" % (self.i, what, tries, ctl, self.ui()))

    def hub_to(self, item):
        """The tile, by the pad: along the rows, then down."""
        for ctl in ("dpad_right", "dpad_down", "dpad_right", "dpad_down", "dpad_left", "dpad_down", "dpad_right", "dpad_up"):
            for _ in range(5):
                before = self.ui().get("hub_sel")
                if before == item:
                    return
                self.press(ctl)
                time.sleep(0.1)
                if self.ui().get("hub_sel") == before:
                    break
        raise Step("copy %d: tile %d not reached: %s" % (self.i, item, self.ui()))

    def join_by_code(self, code, watch=False):
        self.hub_to(HUB_ROOMS)
        self.press("a")
        self.until("FIND A ROOM", lambda u: u["page"] == ROOMS)
        self.press("y")
        self.until("the code page", lambda u: u["page"] == CODE)
        for pos, want in enumerate(code):
            self.press_until("letter %d" % pos, "dpad_right", lambda u: u["code_pos"] == pos, 8)
            for _ in range(40):
                have = self.ui()["typed"][pos]
                if have == want:
                    break
                d = (CODE_CHARS.index(want) - (CODE_CHARS.index(have) if have in CODE_CHARS else 0)) % len(CODE_CHARS)
                self.press("dpad_up" if d <= 16 else "dpad_down", ms=60)
        self.press("white" if watch else "a")

    def ready(self):
        me = lambda u: next((p for p in u.get("players", []) if p[0] == u.get("you")), None)
        for _ in range(4):
            u = self.ui()
            if u.get("phase") != 0 or (me(u) and me(u)[1]):
                return
            self.press("a")
            time.sleep(1.2)
        raise Step("copy %d is not ready: %s" % (self.i, self.ui()))


def accept_summaries(players, code, secs=90):
    """A through every copy's summary until each is back on the room screen."""
    end = time.time() + secs
    left = list(players)
    while left and time.time() < end:
        for x in list(left):
            st = x.raw()
            u = (st.get("online") or {}).get("screen") or {}
            if u.get("code") == code and u.get("phase") == 0 and st.get("overlay") == "online":
                left.remove(x)
            elif st.get("overlay") != "online":
                x.press("a")
        time.sleep(1.2)
    if left:
        raise Step("copies %s: not back in the room: %s" % ([x.i for x in left], left[0].raw()))


# Free for All with a player and three CPU fighters, as the menus set it up (two lists: a rule holds 383 bytes)
MENU_FIGHT = [["Game.StartBattleMode()", "Game.ResetMatchTypeList()", "Game.ResetMatchData()", "Game.SetMatchType(3)",
               "Game.SetMatchRules(0)", "Controller.ControllerBind(-1)", "Controller.ControllerBind(0)",
               "Battle.LoadCreatePlayerData(1)", "Controller.ControllerSetup(-1,0,0,0)", "Game.ResetFighterList()"],
              ["Controller.ControllerSetup(0,0,55,0)", "Controller.ControllerSetup(1,-1,22,1)",
               "Controller.ControllerSetup(2,-1,72,2)", "Controller.ControllerSetup(3,-1,77,3)", "Game.ResetVenueList(0)",
               "Game.ChooseVenue(1)", "Game.GetMatchInfo()", "Game.StartGame()"]]


def run(case="quick", timeout=900, relay_port=27900, lock_timeout=None, log=None, keep_roots=False, extra_env=None, fast_ko=1500):
    t0 = time.time()
    n = 1 if case in ("old", "offline", "then", "again") else 3
    s = copies.Session("eightrooms", lock_timeout=lock_timeout, log=log, keep_roots=keep_roots).open()
    result = {"scenario": "eightrooms", "case": case, "ok": False}
    done, facts = [], {}
    try:
        acc_port = relay_port + 100
        names = ["Copy %d" % i for i in range(n)]
        tokens = s.accounts(acc_port, names)
        s.relay(relay_port, extra=["-accounts-internal", "http://127.0.0.1:%d" % (acc_port + 1)])
        relay_log = os.path.join(s.dir, "relay%d.err" % (len(s.relays) - 1))
        fighters = [55, 22, 9]
        for i in range(n):
            shots = os.path.join(s.dir, "shots%d" % i)
            os.makedirs(shots, exist_ok=True)
            ini = os.path.join(s.dir, "copy%d-settings.ini" % i)
            with open(ini, "w", encoding="utf-8") as f:
                f.write("[launcher]\nskip = on\n[online]\nfighter = %d\nfighter_mode = 0\n" % fighters[i])
            env = dict(scenarios.VIRTUAL_PAD_ENV)
            env.pop("RECOMP_PAD_SCRIPT_VIRTUAL", None)      # every press comes from the control channel (overlay_room)
            env.update({"RECOMP_INPUT_VIRTUAL_PADS": "1", "RECOMP_NETPLAY": "lobby",
                        "RECOMP_NETPLAY_SERVER": "127.0.0.1:%d" % relay_port, "RECOMP_NETPLAY_NAME": names[i],
                        "RECOMP_ACCOUNT_SERVER": "127.0.0.1:%d" % acc_port, "RECOMP_ACCOUNT_TEST_TOKEN": tokens[names[i]],
                        "RECOMP_SETTINGS": ini, "RECOMP_TEST_OPEN_ONLINE": "1", "RECOMP_TEST_KO_STEP": "%d,alt" % fast_ko,
                        "RECOMP_SCRIPT_ANCHOR": scenarios.TITLE_ANCHOR,
                        "RECOMP_OVERLAY_SHOT_DIR": shots, "RECOMP_OVERLAY_SHOT_MS": "1000"})
            if case == "old":
                env["RECOMP_TEST_NO_8WAY"] = "1"
            if case == "then":              # the match type screen after the results: what its own menus would call
                env["RECOMP_FE_INJECT"] = "|".join("game.resetmatchdata#1=>" + ";".join(c) for c in MENU_FIGHT)
            env.update(extra_env or {})
            s.launch(i, env=env, watch=scenarios.WATCH)
            time.sleep(3)
        p = [Player(s, i) for i in range(n)]
        text = lambda i: logparse.read_text(s.copies[i].log)
        rtext = lambda: logparse.read_text(relay_log)

        def ok(name, **more):
            done.append("%s (%.0f s)" % (name, time.time() - t0))
            facts.update(more)

        def fight_over(k, who, secs=240):
            end = time.time() + secs
            while time.time() < end:
                s.poll()
                if all(s.copies[i].watch.count(SUMMARY) >= k for i in who):
                    return
                bad = [i for i in who if not s.copies[i].alive()]
                if bad:
                    raise Step("copy %s ended in fight %d" % (bad, k))
                if case in ("offline", "then", "again") and "match_start" in text(0):      # help cards and the winner's scene wait for a press
                    p[0].press("a")
                    time.sleep(3)
                time.sleep(0.5)
            raise Step("fight %d not over within %d s" % (k, secs))

        def vote(who, code):
            """The first venue for everyone, once the vote is up."""
            for i in who:
                u = p[i].until("the vote", lambda u: u.get("phase", 0) >= 1, 60)
                if u["phase"] == 1:
                    time.sleep(0.8)
                    p[i].press("a")

        for i in range(n):
            nav.to_menu(s.control, i, timeout=150)
        for x in p:
            x.until("the hub", lambda u: u["page"] == HUB and u["offers_8way"] == (case != "old"), 60)
            time.sleep(1)
        ok("hub")
        if case == "old":
            time.sleep(4)
            seen = []
            for _ in range(12):
                seen.append(p[0].ui()["quick_type"])
                p[0].press("right_trigger")
            p[0].hub_to(HUB_CREATE)
            p[0].press("a")
            p[0].until("CREATE A ROOM", lambda u: u["page"] == SETTINGS)
            for _ in range(12):
                seen.append(p[0].ui()["settings_mode"])
                p[0].press("dpad_right")
            if {FFA, TEAM} & set(seen):
                raise Step("8-way is offered: %s" % seen)
            ok("not offered", modes=sorted(set(seen)))
        elif case in ("offline", "then", "again"):
            p[0].hub_to(HUB_CREATE)
            p[0].press("a")
            p[0].until("CREATE A ROOM", lambda u: u["page"] == SETTINGS)
            p[0].press_until("MODE 8-way", "dpad_right", lambda u: u["settings_mode"] == FFA)
            time.sleep(1.5)
            p[0].press("x")
            p[0].until("the fighters", lambda u: u["page"] == FIGHTERS)
            time.sleep(2)
            p[0].press("a")
            fight_over(1, (0,))
            ok("offline fight of 8")
            if case == "again":
                # the Rematch menu follows the reward screen's save, with No chosen; left is Rematch
                end = time.time() + 90
                while "MemCard.Save( battle/rewardun" not in text(0):
                    if time.time() > end:
                        raise Step("no rematch menu")
                    p[0].press("a")
                    time.sleep(1.2)
                time.sleep(3)
                at = len(text(0))
                p[0].press("dpad_left")
                time.sleep(1.5)
                p[0].press("a")
                end = time.time() + 40
                while "Game.Rematch(" not in text(0)[at:]:
                    if time.time() > end or "Game.Quit()" in text(0)[at:]:
                        raise Step("Rematch was not chosen")
                    time.sleep(0.5)
                fight_over(2, (0,))
                if "draw loops run 8" not in text(0)[at:]:
                    raise Step("the rematch is not a fight of 8")
                ok("rematch of 8")
            if case == "then":
                end = time.time() + 90
                while "[FE-INJECT]" not in text(0).split("rule(s) armed", 1)[-1]:
                    if time.time() > end:
                        raise Step("the match type screen did not come back")
                    p[0].press("a")
                    time.sleep(1.2)
                at = len(text(0))
                fight_over(2, (0,))
                after = text(0)[at:]
                more = [x for x in after.splitlines() if x.startswith("[8WAY]")]
                facts["later_8way_lines"] = more[:10]
                if any("slot 4" in x or "panels built" in x or "set up for" in x for x in more) or "GetMatchSummary(4)" in after:
                    raise Step("the next match from the menus has fighters 5..8: %s" % more[:6])
                ok("the next match from the menus has 4 fighters")
        elif case == "quick":
            for i in (0, 1):
                p[i].press_until("QUICK MATCH's 8-way", "right_trigger", lambda u: u["quick_type"] == FFA)
                p[i].press("a")
                u = p[i].until("the quick room", lambda u: u.get("mode") == FFA, 20)
                time.sleep(1.5)
            code = u["code"]
            if p[0].ui().get("code") != code:
                raise Step("two rooms: %s and %s" % (p[0].ui().get("code"), code))
            ok("quick room of two", quick_code=code, seats=u["seats"])
            p[0].ready()
            time.sleep(1)
            if p[0].ui().get("ms_left"):
                raise Step("a wait began with one player ready")
            p[1].ready()
            u = p[1].until("the wait", lambda u: u.get("ms_left", 0) > 15000, 6)
            began = time.time()
            ok("wait for more players", wait_ms=u["ms_left"])
            time.sleep(6)
            p[2].press_until("QUICK MATCH's 8-way", "right_trigger", lambda u: u["quick_type"] == FFA)
            p[2].press("a")
            p[2].until("the same room", lambda u: u.get("code") == code, 20)
            ok("third player during the wait")
            p[2].ready()
            vote((0, 1, 2), code)
            facts["vote_after_s"] = round(time.time() - began, 1)
            ok("vote")
            fight_over(1, (0, 1, 2))
            ok("fight of 8 with 5 CPU")
            time.sleep(3)
            accept_summaries([p[i] for i in (0, 1, 2)], code)
            ok("back in the room")
            time.sleep(2)
            p[2].press("b")
            p[2].until("the hub again", lambda u: "code" not in u, 15)
            u = p[0].until("two left", lambda u: len(u["players"]) == 2, 10)
            ok("a player left the room", seats_after_leave=u["seats"])
            for i in (0, 1):
                p[i].ready()
            u = p[0].until("the short wait", lambda u: u.get("ms_left", 0) > 0 or u.get("phase") == 1, 6)
            facts["wait2_ms"] = u.get("ms_left")
            vote((0, 1), code)
            fight_over(2, (0, 1))
            ok("second fight")
            time.sleep(3)
            accept_summaries([p[i] for i in (0, 1)], code)
            ok("back in the room again")
        else:
            p[0].hub_to(HUB_CREATE)
            p[0].press("a")
            p[0].until("CREATE A ROOM", lambda u: u["page"] == SETTINGS)
            p[0].press_until("MODE 8-way teams", "dpad_right", lambda u: u["settings_mode"] == TEAM)
            time.sleep(1.5)
            p[0].press("dpad_up")           # OPEN THE ROOM is the last row
            time.sleep(1.5)
            p[0].press("a")
            u = p[0].until("the room", lambda u: u.get("mode") == TEAM, 15)
            code = u["code"]
            ok("team room created", code=code, seats=u["seats"])
            for i in (1, 2):
                p[i].join_by_code(code)
                p[i].until("the room by its code", lambda u: u.get("code") == code, 15)
            ok("two joined by typing the code", seats_joined=p[0].ui()["seats"])
            time.sleep(2)
            me = p[1].ui()
            at = me["seats"].index(me["you"])
            free = next(k for k in ((4, 5, 6, 7) if at < 4 else (0, 1, 2, 3)) if me["seats"][k] == OPEN)
            p[1].press("dpad_down" if at < 4 else "dpad_up")
            for _ in range(8):
                sel = p[1].ui()["seat_sel"]
                if sel == free:
                    break
                p[1].press("dpad_right" if sel < free else "dpad_left")
            time.sleep(2)
            p[1].press("a")
            u = p[1].until("the other team's seat", lambda u: u["seats"][free] == u["you"], 8)
            ok("seat changed", seats_moved=u["seats"])
            p[0].press("black")
            p[0].until("REMOVE?", lambda u: u["kick"] >= 0, 5)
            time.sleep(1.5)
            gone = p[0].ui()["kick"]
            p[0].press_until("YES", "dpad_left", lambda u: u["kick_yes"] == 1, 3)
            p[0].press("a")
            out = next(i for i in (1, 2) if p[i].ui().get("you", gone) == gone)
            stay = 3 - out
            p[out].until("removed", lambda u: "code" not in u, 10)
            ok("host removed a player", removed_copy=out)
            time.sleep(2)
            for i in (0, stay):
                p[i].ready()
            vote((0, stay), code)
            fight_over(1, (0, stay))
            ok("team fight of 8 with 6 CPU")
            time.sleep(3)
            accept_summaries([p[i] for i in (0, stay)], code)
            ok("back in the room")
            time.sleep(2)
            p[0].press("b")
            p[0].until("the hub again", lambda u: "code" not in u, 15)
            u = p[stay].until("host now", lambda u: u["host"] == u["you"] and len(u["players"]) == 1, 10)
            ok("the host left, the next player is host", seats_after_host=u["seats"])
            p[0].join_by_code(code)
            p[0].until("the room again", lambda u: u.get("code") == code, 15)
            ok("the old host came back by the code")
            for i in (stay, 0):
                p[i].ready()
            vote((0, stay), code)
            fight_over(2, (0, stay))
            ok("second fight")
            time.sleep(3)
            accept_summaries([p[i] for i in (0, stay)], code)
            ok("back in the room again")
        result["ok"] = True
    except Step as error:
        result["stopped_at"] = str(error)
        time.sleep(2)
    finally:
        try:
            s.poll()
            texts = [logparse.read_text(c.log) for c in s.copies.values()]
            result["faults"] = [f for t in texts for f in scenarios._faults(t)]
            result["desync"] = [i for i, t in enumerate(texts) if "[NETPLAY] desync in" in t or "[NETPLAY] gave up" in t]
            result["starts"] = [t.count("[NETPLAY] START: fighters") for t in texts]
            result["ok"] = result["ok"] and not result["faults"] and not result["desync"]
            result["relay"] = re.findall(r"(room \S+ .*)", rtext())[:40]
        except (OSError, NameError):
            pass
        result.update({"steps": done, "facts": facts})
        scenarios._finish(s, result, t0)
        try:
            from PIL import Image
            for k, b in enumerate(sorted(glob.glob(os.path.join(s.dir, "shots*", "*.bmp")))):
                try:
                    if "-" in os.path.basename(b) and ("fightchat" not in b or k % 15 == 0):    # few of the fights
                        im = Image.open(b).convert("RGB")
                        im.thumbnail((1280, 720))
                        im.save(b[:-4] + ".png", compress_level=1)
                except OSError:
                    pass
                os.remove(b)
        except ImportError:
            pass
    return result
