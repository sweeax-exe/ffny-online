"""defjam-mcp v2 (tools/defjam-mcp/djlib): the lock, data roots and log parsing, on synthetic data.

No game, no game data: the logs here are written by hand in the formats the game prints.
"""
import json
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "defjam-mcp"))
from djlib import logparse, machine, roots, scenarios  # noqa: E402


# ---- the lock ------------------------------------------------------------------------------------

def test_parse_lock_by_hand_and_by_tool():
    assert machine.parse_lock("agent-x (hotfix) 2026-10-27T22:00:15 online8\n") == {
        "who": "agent-x (hotfix) 2026-10-27T22:00:15 online8", "pid": None, "started": None}
    info = machine.parse_lock("agent-y 2026 note\npid=123 started=456 token=ab host=pc\n")
    assert info["pid"] == 123 and info["started"] == 456


def test_stale_only_with_a_dead_or_reused_pid():
    assert not machine.lock_is_stale({"pid": None})                      # by hand: never stale
    assert machine.lock_is_stale({"pid": 5, "started": 9}, started_of=lambda p: None)     # gone
    assert machine.lock_is_stale({"pid": 5, "started": 9}, started_of=lambda p: 10)       # pid reused
    assert not machine.lock_is_stale({"pid": 5, "started": 9}, started_of=lambda p: 9)    # alive


def test_priority_file_lets_only_its_agent_through():
    text = "agent-addebee (build-32 release checklist) has priority since 2026-10-27T22:12:07; others wait\n"
    assert machine.priority_holder(text) == "agent-addebee"
    assert not machine.priority_blocks(None, "agent-me")
    assert machine.priority_blocks(text, "agent-me")
    assert not machine.priority_blocks(text, "agent-addebee")


@pytest.fixture
def no_games(monkeypatch):
    monkeypatch.setattr(machine, "games", lambda exclude=(): [])


def test_lock_take_release_and_wait(tmp_path, no_games):
    path = str(tmp_path / "test-lock.txt")
    a = machine.MachineLock(path=path, agent="agent-a", log=lambda m: None)
    assert a.acquire(timeout=0)
    text = open(path).read()
    assert text.startswith("agent-a ") and "pid=%d" % os.getpid() in text
    b = machine.MachineLock(path=path, agent="agent-b", log=lambda m: None)
    assert not b.acquire(timeout=0, poll=0.01)          # held by a live process
    a.release()
    assert not os.path.exists(path)
    assert b.acquire(timeout=0)
    b.release()


def test_lock_removes_a_stale_lock(tmp_path, no_games, monkeypatch):
    path = tmp_path / "test-lock.txt"
    path.write_text("agent-gone 2026-10-27 x\npid=999999 started=1 token=zz host=pc\n")
    real = machine.process_started
    monkeypatch.setattr(machine, "process_started", lambda pid: None if pid == 999999 else real(pid))
    lock = machine.MachineLock(path=str(path), agent="agent-a", log=lambda m: None)
    assert lock.acquire(timeout=0)
    assert "agent-a" in path.read_text()
    lock.release()


def test_lock_waits_for_a_hand_written_lock_and_for_games(tmp_path, monkeypatch):
    path = tmp_path / "test-lock.txt"
    path.write_text("agent-other (by hand) 2026-10-27T22:00\n")
    monkeypatch.setattr(machine, "games", lambda exclude=(): [])
    assert not machine.MachineLock(path=str(path), agent="a", log=lambda m: None).acquire(timeout=0, poll=0.01)
    path.unlink()
    monkeypatch.setattr(machine, "games", lambda exclude=(): [(4242, r"C:\Users\x\Desktop\DefJam\app\defjam_recomp.exe")])
    msgs = []
    assert not machine.MachineLock(path=str(path), agent="a", log=msgs.append).acquire(timeout=0, poll=0.01)
    assert "another game copy runs" in msgs[0] and not path.exists()


def test_lock_honours_the_priority_file(tmp_path, no_games):
    lock_path = tmp_path / "test-lock.txt"
    (tmp_path / "test-priority.txt").write_text("agent-hotfix (release) has priority\n")
    msgs = []
    other = machine.MachineLock(path=str(lock_path), agent="agent-me", log=msgs.append)
    assert not other.acquire(timeout=0, poll=0.01)
    assert "priority to agent-hotfix" in msgs[0]
    mine = machine.MachineLock(path=str(lock_path), agent="agent-hotfix", log=msgs.append)
    assert mine.acquire(timeout=0)
    mine.release()


def test_env_rules():
    assert machine.check_env({"RECOMP_GUEST_CORES": "all"})
    assert machine.check_env({"RECOMP_ACCOUNT_SERVER": "accounts.defjam.online:443"})
    assert machine.check_env({"RECOMP_NETPLAY_SERVER": "play.defjam.online:27777"})
    assert not machine.check_env({"RECOMP_NETPLAY_SERVER": "127.0.0.1:27900", "RECOMP_ACCOUNT_SERVER": "127.0.0.1:9"})
    e = machine.safe_env(4, r"D:\x", {"RECOMP_WINDOW_BACKGROUND": None})
    assert e["RECOMP_GUEST_CORE"] == "4" and e["RECOMP_ACCOUNT_SERVER"] == "127.0.0.1:9"
    assert "RECOMP_WINDOW_BACKGROUND" not in e and e["RECOMP_NETPLAY_SERVER_EU"].startswith("127.0.0.1")
    with pytest.raises(ValueError):
        machine.safe_env(2, r"D:\x", {"RECOMP_GUEST_CORES": "all"})


def test_preflight_refuses_a_copy_without_its_game_folder(tmp_path):
    bad = machine.preflight(str(tmp_path / "missing.exe"), str(tmp_path / "root"), cwd=str(tmp_path))
    assert len(bad) == 4 and "not built" in bad[0] and "game" in bad[1]


# ---- data roots ----------------------------------------------------------------------------------

@pytest.fixture
def fake_data(tmp_path, monkeypatch):
    data = tmp_path / "data"
    (data / "extracted").mkdir(parents=True)
    (data / "extracted" / "default.xbe").write_bytes(b"XBEH")
    (data / "online-art").mkdir()
    (data / "save" / "UserData").mkdir(parents=True)
    (data / "save" / "UserData" / "Options").write_bytes(b"opts")
    (data / "save" / "Partition1.img").write_bytes(b"\0" * 64)
    (data / "save" / "Partition0.img").write_bytes(b"p0")
    monkeypatch.setattr(machine, "DATA", str(data))
    monkeypatch.setattr(machine, "agent_id", lambda: "agent-test1234")
    return data


def test_root_create_and_destroy_keeps_the_dump(fake_data, tmp_path):
    fixture = tmp_path / "fixture" / "save" / "UserData"
    fixture.mkdir(parents=True)
    (fixture / "Fighter").write_bytes(b"made")
    root = roots.create("c0", fixture=str(tmp_path / "fixture"))
    assert os.path.basename(root) == "data-dj-test1234-c0"
    assert roots.is_link(os.path.join(root, "extracted"))
    assert os.path.isfile(os.path.join(root, "extracted", "default.xbe"))
    assert os.path.isfile(os.path.join(root, "save", "UserData", "Options"))
    assert os.path.isfile(os.path.join(root, "save", "UserData", "Fighter"))         # the fixture
    assert os.path.isfile(os.path.join(root, "save", "Partition0.img"))
    assert not os.path.exists(os.path.join(root, "save", "Partition1.img"))         # no cache images
    assert [p for p, _ in roots.listing()] == [root]
    roots.destroy(root)
    assert not os.path.exists(root)
    assert (fake_data / "extracted" / "default.xbe").read_bytes() == b"XBEH"
    assert (fake_data / "save" / "UserData" / "Options").read_bytes() == b"opts"


def test_a_test_override_is_laid_over_the_data_override(fake_data, tmp_path, monkeypatch):
    (fake_data / "override" / "screens").mkdir(parents=True)
    (fake_data / "override" / "screens" / "a.big").write_bytes(b"port")
    studio = tmp_path / "studio-override"
    (studio / "assets").mkdir(parents=True)
    (studio / "assets" / "v2ip.viv").write_bytes(b"BIGF new body")
    monkeypatch.setenv("DJ_OVERRIDE", str(studio))
    root = roots.create("ov")
    over = os.path.join(root, "override")
    assert not roots.is_link(over)                                                   # a real folder
    assert open(os.path.join(over, "assets", "v2ip.viv"), "rb").read() == b"BIGF new body"
    assert open(os.path.join(over, "screens", "a.big"), "rb").read() == b"port"
    roots.destroy(root)
    assert (studio / "assets" / "v2ip.viv").read_bytes() == b"BIGF new body"         # links only removed
    assert (fake_data / "override" / "screens" / "a.big").read_bytes() == b"port"


def test_a_content_root_gives_each_copy_its_packs(fake_data, tmp_path, monkeypatch):
    content = tmp_path / "content-root"
    (content / "mods" / "pack-a").mkdir(parents=True)
    (content / "mods" / "pack-a" / "manifest.ini").write_text("[pack]")
    (content / "mod-manager" / "content-files" / "assets").mkdir(parents=True)
    (content / "mod-manager" / "content.ini").write_text("[content]")
    (content / "mod-manager" / "content-files" / "assets" / "v2ip.viv").write_bytes(b"BIGF composed")
    monkeypatch.setenv("DJ_CONTENT", str(content) + ",")
    assert roots.content_for(0) == str(content) and roots.content_for(1) is None
    root = roots.create("ct", content=roots.content_for(0))
    assert not roots.is_link(os.path.join(root, "mods"))                             # copies
    assert open(os.path.join(root, "mod-manager", "content.ini")).read() == "[content]"
    files = os.path.join(root, "mod-manager", "content-files")
    assert roots.is_link(files)                                                      # the big files: a junction
    assert open(os.path.join(files, "assets", "v2ip.viv"), "rb").read() == b"BIGF composed"
    roots.destroy(root)
    assert (content / "mod-manager" / "content-files" / "assets" / "v2ip.viv").read_bytes() == b"BIGF composed"


def test_a_linked_pack_in_the_content_root_is_linked_not_copied(fake_data, tmp_path, monkeypatch):
    """The HD texture packs of a content root are junctions to <data>'s: each disposable root copied their 6 GB.
    Destroying the root takes the link out and leaves the pack it points at alone."""
    hd = tmp_path / "real" / "hd-pack"
    (hd / "textures").mkdir(parents=True)
    (hd / "textures" / "a.png").write_bytes(b"png")
    content = tmp_path / "content"
    (content / "mods" / "studio-a").mkdir(parents=True)
    (content / "mods" / "studio-a" / "manifest.json").write_text("{}")
    (content / "mod-manager").mkdir()
    (content / "mod-manager" / "content.ini").write_text("[content]\n")
    roots.make_junction(str(content / "mods" / "hd-pack"), str(hd))
    root = roots.create("hd", content=str(content))
    link = os.path.join(root, "mods", "hd-pack")
    assert roots.is_link(link) and os.path.samefile(link, hd)
    assert os.path.realpath(link) == os.path.realpath(hd)                            # the pack itself, not the link to it
    assert os.path.isfile(os.path.join(link, "textures", "a.png"))
    pack = os.path.join(root, "mods", "studio-a")
    assert not roots.is_link(pack) and os.path.isfile(os.path.join(pack, "manifest.json"))     # a real folder: a copy
    roots.destroy(root)
    assert not os.path.exists(root)
    assert (hd / "textures" / "a.png").read_bytes() == b"png"
    assert roots.is_link(str(content / "mods" / "hd-pack"))                          # and the content root as it was
    roots.remove_link(str(content / "mods" / "hd-pack"))


def test_destroy_refuses_unmanaged_folders(fake_data, tmp_path):
    with pytest.raises(PermissionError):
        roots.destroy(str(fake_data))
    other = tmp_path / "data-other"
    other.mkdir()
    with pytest.raises(PermissionError):
        roots.destroy(str(other))


# ---- log parsing ---------------------------------------------------------------------------------

CRASH = """[CRASH] Access violation at RIP=0x140D999BB, fault addr=0x10A3BB98C (read)
  Xbox regs: eax=0xFA3BB98C ecx=0x003BB8F4 edx=0xFE800000 esp=0x01485B38
  Xbox VA of fault: 0xFA3BB98C
  in sub_001BBC10+0x8B
  guest stack (scan, not a walk -- includes stale frames):
    [esp+0   ] 0x001B2671
    [esp+4   ] 0x003BB8F4
    [esp+56  ] 0x001B3778
  Native stack (exe base 0x140000000, words pointing into it):
    [rip] 0x140D999BB
    [1] 0x140D8B726
"""

ONLINE = """[SETTINGS] defaults only (RECOMP_SETTINGS=none)
D3D8: graphics card Test GPU (vendor 10DE, device 1, 8000 MB), feature level B000
[INPUT] Virtual test pad is player 1
[FUNCCALL] Control.GetScreenInfo(intMain/mainMenu.swf)
[NETPLAY] START: seed AAAA0001, type 0, rules 0, venue 7, 2 players, this PC is player 1
[NETPLAY] input delay 2 steps (pings 0/0/-1/-1 ms)
[NETPLAY] rollback off for this match: King of the Hill fights play in lockstep
[AUTOMATCH] Game.StartBattleMode() -> ok
[AUTOMATCH] Game.StartGame() -> ok
[AUTOMATCH] sequence done
[NETPLAY] match 11111111 starts in lockstep (2 players, delay 2); loaded in 26.0 s since the START
[TEST-EVENT] {"event":"match_start","match":1,"step":1,"host_ms":1000,"fighters":[{"slot":0,"character":55},{"slot":1,"character":22}]}
[TEST-EVENT] {"event":"attack","match":1,"step":90,"slot":0,"target_slot":1}
[TEST-EVENT] {"event":"damage","match":1,"step":91,"slot":1,"health_before":300,"health_after":290}
[TEST-EVENT] {"event":"attack","match":1,"step":120,"slot":1,"target_slot":0}
[TEST-EVENT] {"event":"damage","match":1,"step":121,"slot":0,"health_before":300,"health_after":280}
[NETPLAY] in step: 10 checksums compared and equal (match 11111111, step 600)
[TEST-KO] match 1 step 600: slot 1 knocked out
[TEST-EVENT] {"event":"result","match":1,"step":601,"host_ms":11000,"winners":[0],"code":33}
[NETPLAY] match result: winners 0x1, code 0x1; reporting it when signed in
[FE-RESULT] Game.GetMatchSummary(0) = win=1&isAI=0&fighter=Doc&fid=55&cid=0&total=1
[FE-RESULT] Game.GetMatchSummary(1) = win=0&isAI=0&fighter=Magic&fid=22&cid=1&total=1
[FUNCCALL] Game.UpdateMatchRewardsPoints()
[FUNCCALL] Control.GetScreenInfo(battle/cmtype.swf)
[FUNCCALL] Audio.PlayMusic()
[FUNCCALL] Game.ResetMatchTypeList()
[FUNCCALL] Game.ResetMatchData()
[NETPLAY] START: seed AAAA0002, type 0, rules 0, venue 4, 2 players, this PC is player 1
[AUTOMATCH] Game.StartBattleMode() -> ok
[AUTOMATCH] Game.StartGame() -> ok
[AUTOMATCH] sequence done
[NETPLAY] match 22222222 starts in lockstep (2 players, delay 2); loaded in 1.1 s since the START
[TEST-EVENT] {"event":"match_start","match":2,"step":1,"host_ms":20000}
[NETPLAY] in step: 30 checksums compared and equal (match 22222222, step 1200)
[NETPLAY] desync in match 22222222 at step 1234 (local 0000AAAA, remote 0000BBBB)
[NETPLAY] desync detail: fighter 1 health differs; the CPU fighters' generators agree; the shared generator and time scale agree
[NETPLAY] gave up at step 1300 waiting for the entries up to 1300 (final 0, phase 1)
[FE-RESULT] Game.GetMatchSummary(0) = win=1&cid=-99&total=1
""" + CRASH


def test_parse_matches():
    ms = logparse.parse_matches(ONLINE.splitlines())
    assert [m["id"] for m in ms] == ["11111111", "22222222"]
    assert ms[0]["mode"] == "lockstep" and ms[0]["delay"] == 2 and ms[0]["load_s"] == 26.0
    assert ms[0]["checks"] == 10 and ms[1]["checks"] == 20
    assert ms[1]["desync"]["step"] == 1234 and "fighter 1 health" in ms[1]["desync_detail"]
    assert ms[1]["gave_up"] and ms[0]["result"] == "winners 0x1, code 0x1"


def test_rematch_without_a_start_line_is_its_own_match():
    lines = ["[NETPLAY] START: seed A, type 0, rules 0, venue 1, 2 players, this PC is player 2",
             "[NETPLAY] match 0000000A starts in lockstep (2 players, delay 5); loaded in 0.3 s since the START",
             "[NETPLAY] match 0000000B starts in lockstep (2 players, delay 5); loaded in 95.7 s since the START"]
    ms = logparse.parse_matches(lines)
    assert len(ms) == 2 and ms[1]["start"] is None and ms[1]["id"] == "0000000B"


def test_condense_crash_with_and_without_callers():
    block = logparse.crash_blocks(CRASH.splitlines())[0][1]
    plain = logparse.condense_crash(block)
    assert plain[0].startswith("[CRASH] Access violation") and "sub_001BBC10+0x8B" in plain[1]
    assert "001B2671" in plain[2] and "native: 2 words" in plain[3]
    sites = {0x001B2671: ("sub_001B2480", "sub_001BBC10"), 0x001B3778: ("sub_001B3490", "sub_001B2480")}
    named = logparse.condense_crash(block, sites)
    assert "sub_001B2480->sub_001BBC10 | sub_001B3490->sub_001B2480" in named[2]


def test_digest_is_short_and_keeps_what_matters():
    noise = "\n".join("[GPU] flip %d" % i for i in range(5000)) + "\n"
    many = "".join("[NETPLAY] notice: Loading the match... %d\n[MEM] contiguous memory at the match start: %d MB\n" % (i, i)
                   for i in range(200))
    out = logparse.digest(noise + many + ONLINE, max_lines=40)
    text = "\n".join(out)
    assert len(out) <= 41
    assert "[CRASH] Access violation" in text and "sub_001BBC10" in text
    assert "desync in match 22222222" in text and "fighter 1 health differs" in text
    assert "gave up at step 1300" in text
    assert "match: START type 0 venue 7" in text and "11111111 lockstep d2 load 26.0s" in text
    assert "graphics card Test GPU" in text
    assert "screens: mainMenu > cmtype" in text


def test_dj_output_survives_a_cp1252_console(tmp_path):
    """dj.py digest of a log with an emoji name on a cp1252 console: no UnicodeEncodeError."""
    import io
    import subprocess
    log = tmp_path / "log.txt"
    log.write_text("[NETPLAY] notice: \U0001f525Fire™ wants a rematch! Choose Rematch to accept.\n"
                   "[NETPLAY] gave up at step 1300 waiting for the entries up to 1300\n", encoding="utf-8")
    env = {k: v for k, v in os.environ.items() if k not in ("PYTHONIOENCODING", "PYTHONUTF8")}
    env["PYTHONIOENCODING"] = "cp1252"
    dj = os.path.join(os.path.dirname(__file__), "..", "..", "tools", "defjam-mcp", "dj.py")
    r = subprocess.run([sys.executable, dj, "digest", str(log), "--no-callers"], env=env, capture_output=True)
    assert r.returncode == 0, r.stderr.decode("cp1252", "replace")
    out = r.stdout.decode("cp1252")
    assert "\\U0001f525Fire" in out and "gave up at step 1300" in out
    # the helper itself: a UTF-8 stream is left alone, a cp1252 one escapes
    sys.path.insert(0, os.path.dirname(dj))
    import importlib
    djmod = importlib.import_module("dj")
    s = io.TextIOWrapper(io.BytesIO(), encoding="cp1252")
    djmod.safe_output([s])
    s.write("\U0001f525")
    s.flush()
    assert s.buffer.getvalue() == b"\\U0001f525"


def test_fe_order_ok_menu_and_bad():
    seqs = logparse.fe_sequences(ONLINE.splitlines())
    assert [s["order"] for s in seqs] == ["menu", "ok"]
    bad = ["[FUNCCALL] Control.GetScreenInfo(battle/cmtype.swf)", "[FUNCCALL] Audio.PlayMusic()",
           "[AUTOMATCH] Game.StartBattleMode() -> ok", "[AUTOMATCH] Game.StartGame() -> ok", "[AUTOMATCH] sequence done",
           "[FUNCCALL] Game.ResetMatchTypeList()", "[FUNCCALL] Game.ResetMatchData()",
           "[NETPLAY] match 33333333 starts in lockstep (2 players, delay 2); loaded in 1.0 s since the START"]
    assert logparse.fe_sequences(bad)[0]["order"].startswith("BAD: the screen's reset came after")


def test_analyze_and_rows():
    a = logparse.analyze_copy(ONLINE)
    m1, m2 = a["started"]
    assert m1["hits"] == {0: 1, 1: 1} and m1["winners"] == [0] and m1["ko"]
    assert m1["summary"] == {0: 0, 1: 1} and m1["rewards"] and m1["fe"] == "menu"
    assert m2["fe"] == "ok" and m2["summary"] == {0: -99} and not m2["rewards"]
    assert m2.get("crash", "").startswith("[CRASH]")
    problems = []
    rows, ok = scenarios.online_rows({0: a, 1: a}, 2, False, problems)
    assert not ok and rows[0]["hits"] == [1, 1] and rows[0]["summary"] == ["cid 0,1", "cid 0,1"]
    joined = "\n".join(problems)
    assert "desync at step 1234" in joined and "gave up" in joined
    assert "summary not accepted" in joined and "controller ids" in joined and "[CRASH]" in joined


def test_offline_summary():
    o = logparse.offline_summary(ONLINE)
    assert o["started"] and o["fighters"] == [55, 22] and o["fight_s"] == 10.0 and o["rewards"]


def test_online_tail_counts_summaries_per_match():
    # each match's summary is anchored on its GetMatchSummary(0), whatever the number of fighters
    t2 = scenarios.online_tail(3, 2, False)
    assert "@game.getmatchsummary(0,a" in t2 and "@game.getmatchsummary(0#2," in t2 and "@game.getmatchsummary(0#3," in t2
    assert "@game.startgame(#2," in t2 and "@game.startgame(#3," in t2 and "@game.startgame(#4" not in t2
    t4 = scenarios.online_tail(2, 4, True)
    assert "@game.getmatchsummary(0#2," in t4 and "right:" not in t4 and t4 == scenarios.online_tail(2, 3, True)


def test_online_rows_koth_three_copies_by_seed():
    def started(seed, winners):
        return {"start": {"seed": seed, "type": 0, "players": 2, "venue": 1}, "koth": True, "mode": "lockstep",
                "delay": 2, "rewards": True, "summary": {0: 0, 1: 1}, "hits": {0: 1, 1: 1}, "winners": winners,
                "reported": winners, "checks": 5, "fe": "ok"}
    a0 = {"started": [started("A", [0]), started("B", [0]), started("C", [0])], "crashes": []}
    a1 = {"started": [started("A", [0]), started("C", [0])], "crashes": []}
    a2 = {"started": [started("B", [0])], "crashes": []}
    problems = []
    rows, ok = scenarios.online_rows({0: a0, 1: a1, 2: a2}, 3, False, problems)
    assert ok, problems
    assert [r["copies"] for r in rows] == [[0, 1], [0, 2], [0, 1]]
    a2["started"] = []
    rows, ok = scenarios.online_rows({0: a0, 1: a1, 2: a2}, 3, False, [])
    assert not ok and rows[1]["copies"] == [0]


def test_online_rows_team_reports_a_side():
    def started(reported):
        return {"start": {"seed": "T", "type": 1, "players": 4, "venue": 4}, "mode": "lockstep", "delay": 2,
                "rewards": True, "summary": {0: 0, 1: 1, 2: 2, 3: 3}, "hits": {0: 1, 2: 1}, "winners": [2],
                "reported": reported, "checks": 5, "fe": "ok"}
    copies = {i: {"started": [started([2, 3])], "crashes": []} for i in range(4)}
    rows, ok = scenarios.online_rows(copies, 1, False, [])
    assert ok and rows[0]["reported"] == [2, 3]
    copies[3]["started"][0]["reported"] = [2]
    problems = []
    rows, ok = scenarios.online_rows(copies, 1, False, problems)
    assert not ok and any("report different winners" in p for p in problems)


def test_bot_summary_line():
    line = ("[TEST-BOT] summary slot 0 (counter): strikes 3, grabs 0, block steps 64, counters 9 of 11 "
            "wind-ups (6 clean), held 1 (mashed 10, broke 0)")
    assert logparse.bot_line(line) == ("s0 counter: 3 strikes, 0 grabs, 64 block steps, counters 9/11 wind-ups, "
                                       "6 clean, held 1 broke 0")
    a = logparse.analyze_copy(ONLINE.replace("[TEST-KO] match 1 step 600: slot 1 knocked out", line))
    assert a["started"][0]["bot"][0].startswith("s0 counter")


def test_menu_navigation_by_the_reported_cursor():
    from djlib import nav
    assert nav.path(0, 6) == ["dpad_down", "dpad_down"]
    assert nav.path(7, 1) == ["dpad_up", "dpad_up"]
    assert nav.path(2, 3) == ["dpad_down", "dpad_left", "dpad_left"]
    assert nav.focus_of({"calls": ["Online.Focus(1)", "Audio.Play(1)", "Online.Focus(4)", "Audio.Play(2)"]}) == 4
    assert nav.focus_of({"calls": ["Audio.Play(1)"]}) is None
    assert nav.target_slot("Online") == 6 and nav.target_slot("slot8") == 8
    with pytest.raises(ValueError):
        nav.target_slot("options")


def test_compact_json_is_one_line_per_match():
    r = {"scenario": "online", "ok": True, "matches": [{"n": k} for k in range(8)], "problems": []}
    text = scenarios.compact_json(r)
    assert len(text.splitlines()) == 15
    assert json.loads(text) == r


def test_turf_map_venue_line_and_steps():
    # the account service's map text (docs: venue= fields, 1-based in the docs, 0-based here)
    text = ("season=1\nmy_crew=3|1\n"
            "venue=6|The Terror Dome|bronx|0|3|BXK|Bronx Kings|1|1762500000|1762586400|0|0|0|||0|0|0|0|"
            "The Terror Dome is protected until Nov 9 12:00 UTC\n"
            "venue=16|7th Heaven|queens|0|0||||0|0|0|0|0|||0|0|0|1|\n")
    v = scenarios._turf_venue(text, 6)
    assert v[5] == "BXK" and v[8] != "0" and v[18] == "0" and "protected" in v[19]
    assert scenarios._turf_venue(text, 16)[18] == "1" and scenarios._turf_venue(text, 1) == []
    # four copies; the Boss claims through the page (the hub's entry, A, the venue, CLAIM, the crew, A)
    assert len(scenarios.TURF_NET) == 4
    boss = scenarios.TURF_NET[0].split(";")
    assert boss.index("ui:turfhub") < boss.index("ui:pad=a") < boss.index("ui:turfpick=RHR") < boss.index("battledone")
    assert "ui:turfsel=%d" % scenarios.TURF_VENUE in boss and "battleaccept" in scenarios.TURF_NET[2]
    assert all("ui:turflog=%d" % scenarios.TURF_VENUE in scenarios.TURF_NET[i] for i in range(4))


def test_hill_watch_fights_are_kept_apart(tmp_path):
    # build 70: a waiting player's game runs the hill fight it watches; it is not one of its own matches
    watched = "\n".join([
        "[NETPLAY] WATCH: seed BBBB0001, venue 3, 2 fighters, slots 0 and 1 (watching live: the fight runs here)",
        "[NETPLAY] START: seed BBBB0001, type 0, rules 0, venue 3, 2 players, this PC watches (a hill fight, live)",
        "[NETPLAY] match 33333333 starts in lockstep (2 players, delay 2); loaded in 20.0 s since the START",
        '[TEST-EVENT] {"event":"match_start","match":1,"step":1,"host_ms":500}',
        "[NETPLAY] in step: 10 checksums compared and equal (match 33333333, step 600)",
        "[NETPLAY] watching: 640 steps played, 1 stop(s) for late entries in the fight (40 ms) and 0 after the "
        "decision (0 ms), 2 buffer fill(s) of 6 steps (90 ms, 0 not full)",
        "[NETPLAY] watching: back on the hill screen (the fight is over)",
    ])
    text = watched + "\n" + ONLINE.replace("this PC is player 1", "this PC is player 2 (a King of the Hill fight)", 1) \
        .replace("[NETPLAY] match result: winners 0x1, code 0x1; reporting it when signed in",
                 "[NETPLAY] match result: winners 0x1, code 0x1; reporting it when signed in\n"
                 "[NETPLAY] fight waits: 2 of 100 ms or more mid-fight, the longest 180 ms", 1)
    a = logparse.analyze_copy(text)
    assert [m["start"]["seed"] for m in a["started"]] == ["AAAA0001", "AAAA0002"]
    assert len(a["watched"]) == 1
    w = a["watched"][0]
    assert w["start"]["seed"] == "BBBB0001" and w["watch_steps"] == 640 and w["checks"] == 10
    assert w["watch_end"] == "the fight is over"
    assert a["started"][0]["fight_waits"] == 2 and a["started"][0]["fight_wait_max_ms"] == 180
    log = tmp_path / "copy.log"
    log.write_text(text)
    problems = []
    out = scenarios.hill_watch_check({0: a}, {0: str(log)}, problems)
    assert out["0"]["live_watches"] == 1 and out["0"]["watched"][0]["steps"] == 640
    assert not [p for p in problems if "watched fight" in p or "none with steps" in p], problems


# ---- how many fights (--matches) ------------------------------------------------------------------

def dj_module():
    import importlib
    return importlib.import_module("dj")        # its folder is on the path, above


def test_matches_is_played_or_refused_never_ignored(monkeypatch):
    dj, seen, offline = dj_module(), {}, scenarios.offline
    monkeypatch.setattr(scenarios, "offline", lambda **a: seen.update(a) or {"scenario": "offline", "ok": True})
    monkeypatch.setattr(scenarios, "boot", lambda **a: {"scenario": "boot", "ok": True})
    monkeypatch.setattr(scenarios, "online", lambda **a: seen.update(a) or {"scenario": "online", "ok": True})
    for args, played in ((["offline"], 1), (["offline", "--matches", "3"], 3), (["online"], 3), (["online", "--matches", "1"], 1)):
        seen.clear()
        dj.main(["scenario"] + args)
        assert seen["matches"] == played, args
    assert not dj.main(["scenario", "boot"])
    for args, why in ((["offline", "--matches", "3", "--fast-ko", "0"], "needs a fast KO"),
                      (["offline", "--matches", "0"], "at least 1"), (["boot", "--matches", "2"], "cannot play --matches 2")):
        seen.clear()
        with pytest.raises(SystemExit) as stopped:
            dj.main(["scenario"] + args)
        assert why in str(stopped.value) and not seen, args
    with pytest.raises(ValueError):             # the MCP server calls it directly; before any lock or copy
        offline(matches=2, fast_ko=0)


@pytest.mark.parametrize("finished, ok", [(3, True), (1, False)])
def test_offline_plays_the_rematches_and_counts_them(tmp_path, monkeypatch, finished, ok):
    """A copy that ends after `finished` of three fights: the presses go through Rematch, and one fight is not three."""
    one = ('[TEST-EVENT] {"event":"match_start","match":%d,"step":1,"host_ms":1000,"fighters":[{"slot":0,"character":9}]}\n'
           '[TEST-EVENT] {"event":"result","match":%d,"step":601,"host_ms":11000,"winners":[0],"code":33}\n' + scenarios.REWARDS + "\n")
    log, env = tmp_path / "copy0.log.err", {}
    log.write_text("".join(one % (k, k) for k in range(1, finished + 1)), encoding="utf-8")

    class Watch:
        first = {}
        def count(self, what): return log.read_text(encoding="utf-8").count(what)

    class Copy:
        watch, alive_for = Watch(), 3
        proc = type("Proc", (), {"returncode": 1})      # stopped from outside
        def alive(self): self.alive_for -= 1; return self.alive_for > 0
    Copy.log = str(log)

    class Session:
        dir, lock = None, type("Lock", (), {"waited_s": 0})
        def __init__(self, *a, **k): pass
        def open(self): return self
        def poll(self): pass
        def close(self): return []
        def launch(self, i, env, watch, fixture): Session.env = env; return Copy()

    monkeypatch.setattr(scenarios.copies, "Session", Session)
    monkeypatch.setattr(scenarios, "_png", lambda *a: None)
    monkeypatch.setattr(scenarios.time, "sleep", lambda s: None)
    r = scenarios.offline(matches=3)
    presses = Session.env["RECOMP_PAD_SCRIPT"]
    assert presses.count("@memcard.save( battle/rewardun") == 2 and "@game.startgame(#3," in presses
    assert Session.env["RECOMP_TEST_HELP_CARDS_SEEN"] == "1" and Session.env["RECOMP_TEST_KO_STEP"] == "600,0"
    assert r["fights"] == {"asked": 3, "finished": finished} and r["ok"] is ok
    assert ok or "only 1 of 3 fights finished" in r["problems"]
