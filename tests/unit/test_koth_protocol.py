"""King of the Hill (docs/research/king-of-the-hill.md): the game client (src/hooks/netplay.c, netplay.h)
and the relay (server/relay/protocol_koth.go) must agree on the message types, the mode values, the
room size, the line states and the HILL phases. The two are written in different languages, so this
reads both sources and compares the numbers."""
import re
from pathlib import Path
import pytest

from server_src import RELAY as RELAY_SRC, SKIP

if RELAY_SRC is None:
    pytest.skip(SKIP, allow_module_level=True)

ROOT = Path(__file__).resolve().parents[2]
NETPLAY_C = (ROOT / 'src/hooks/netplay.c').read_text(encoding='utf-8')
NETPLAY_H = (ROOT / 'src/hooks/netplay.h').read_text(encoding='utf-8')
VOICE_C = (ROOT / 'src/hooks/voice.c').read_text(encoding='utf-8')
GO = (RELAY_SRC / 'protocol_koth.go').read_text(encoding='utf-8')


def c_define(text, name):
    m = re.search(r'^#define\s+%s\s+(0x[0-9A-Fa-f]+|\d+)u?\b' % re.escape(name), text, re.M)
    assert m, name
    return int(m.group(1), 0)


def go_const(name):
    m = re.search(r'^\s*%s\s+(?:\w+\s+)?=\s+(?:\w+\()?(0x[0-9A-Fa-f]+|\d+)' % re.escape(name), GO, re.M)
    assert m, name
    return int(m.group(1), 0)


def c_enum(text, enum_name):
    m = re.search(r'enum\s+%s\s*\{([^}]*)\}' % re.escape(enum_name), text)
    assert m, enum_name
    values, next_value = {}, 0
    for item in m.group(1).split(','):
        item = item.strip()
        if not item:
            continue
        name, _, value = item.partition('=')
        if value.strip():
            next_value = int(value.strip(), 0)
        values[name.strip()] = next_value
        next_value += 1
    return values


def test_message_types_match_the_relay():
    assert c_define(NETPLAY_C, 'T_CAPS') == go_const('TypeCaps')
    assert c_define(NETPLAY_C, 'T_HILL') == go_const('TypeHill')
    assert c_define(NETPLAY_C, 'T_RESULT') == go_const('TypeResult')
    assert c_define(NETPLAY_C, 'T_WATCH') == go_const('TypeWatch')


def test_modes_room_size_and_caps_match_the_relay():
    assert c_define(NETPLAY_H, 'NETPLAY_MODE_KOTH') == go_const('ModeKoth')
    assert c_define(NETPLAY_H, 'NETPLAY_MODE_KOTH_RANDOM') == go_const('ModeKothRandom')
    assert c_define(NETPLAY_H, 'NETPLAY_ROOM_SLOTS') == go_const('MaxKothSlots')
    assert c_define(NETPLAY_C, 'CAPS_KOTH') == 1 << 0 == c_define(NETPLAY_H, 'NETPLAY_CAP_KOTH')
    assert c_define(NETPLAY_C, 'WINNER_DRAW') == go_const('WinnerDraw')


def test_ffa_rotation_matches_the_relay():
    # build 66: FFA rotation rooms (mode 0x42, up to eight, CAPS bit 13; RESULT may carry the order)
    if 'ModeFFARot' not in GO:
        pytest.skip('the relay source checked out has no FFA rotation yet (server branch feat/ffa-rotation)')
    assert c_define(NETPLAY_H, 'NETPLAY_MODE_FFAROT') == go_const('ModeFFARot')
    assert c_define(NETPLAY_H, 'NETPLAY_FFAROT_SLOTS') == go_const('MaxFFARotSlots')
    assert re.search(r'^\s*CapFFARot uint32 = 1 << 13$', GO, re.M)
    assert c_define(NETPLAY_C, 'CAPS_FFAROT') == 1 << 13 == c_define(NETPLAY_H, 'NETPLAY_CAP_FFAROT')
    assert 'CAPS_TSET | CAPS_FFAROT' in NETPLAY_C                # announced in CAPS
    assert 'N.rot_match = NETPLAY_IS_FFAROT(N.roomv.settings.mode);' in NETPLAY_C
    assert 'rb[n++] = (uint8_t)N.koth_order_n;' in NETPLAY_C      # RESULT's finishing order
    assert '(N.koth_match && !N.rot_match)' in NETPLAY_C          # a leaver: the others fight on


def test_cpu_level_matches_the_relay():
    # build 67: the room's CPU level (CAPS bit 15; 0 Hard, 1 Normal, 2 Easy; 3-Way and Free for All only)
    path = RELAY_SRC / 'protocol_cpu.go'
    if not path.exists():
        pytest.skip('the relay source checked out has no CPU level yet (server branch feat/cpu-level)')
    go = path.read_text(encoding='utf-8')
    def const(name):
        m = re.search(r'^\s*%s\s+(?:\w+\s+)?=\s+(\d+)(?:\s*<<\s*(\d+))?' % name, go, re.M)
        assert m, name
        return int(m.group(1)) << int(m.group(2) or 0)
    assert c_define(NETPLAY_C, 'CAPS_CPULEVEL') == const('CapCPULevel') == c_define(NETPLAY_H, 'NETPLAY_CAP_CPULEVEL')
    assert [c_define(NETPLAY_H, 'NETPLAY_CPU_' + k) for k in ('HARD', 'NORMAL', 'EASY')] ==         [const('CPU' + k) for k in ('Hard', 'Normal', 'Easy')]
    # build 86: Run the Streets rooms (0x43) are filled as a Free for All; START tells the game type 3
    # the 8-way modes are filled too (a relay source from before them ends the line at ModeRTS)
    fill = 'func cpuFill(mode uint8) bool { return mode == 2 || mode == 3 || mode == ModeRTS'
    assert fill + ' || Is8Way(mode) }' in go or (fill + ' }' in go and 'Is8Way' not in go)
    assert '#define NETPLAY_CPU_FILL(mode) ((mode) == 2 || (mode) == 3 || NETPLAY_IS_8WAY(mode))' in NETPLAY_H
    assert "CAPS_SPEC_LATE | CAPS_CPULEVEL |" in NETPLAY_C       # announced in CAPS


def test_team_cpu_matches_the_relay():
    # build 113: Team rooms for two or three with CPU partners (CAPS extension bit 1, relay team_cpu.go)
    path = RELAY_SRC / 'team_cpu.go'
    if not path.exists():
        pytest.skip('the relay source checked out has no Team rooms with CPUs yet (server branch feat/team-cpu)')
    go = path.read_text(encoding='utf-8')
    m = re.search(r'^const ExtTeamCPU uint32 = 1 << (\d+)', go, re.M)
    assert m
    assert c_define(NETPLAY_C, 'EXT_TEAM_CPU') == 1 << int(m.group(1))
    assert 'func teamCPURoom(s RoomSettings) bool { return s.Mode == ModeTeam && int(s.Max) < TeamPlayers }' in go
    lobby = (RELAY_SRC / 'protocol_lobby.go').read_text(encoding='utf-8')
    assert re.search(r'^\s*TeamPlayers\s+= 4\b', lobby, re.M) and c_define(NETPLAY_H, 'NETPLAY_TEAM_PLAYERS') == 4
    assert '#define NETPLAY_CPU_FILL_ROOM(mode, max) (NETPLAY_CPU_FILL(mode) || ((mode) == 1 && (max) < NETPLAY_TEAM_PLAYERS))' in NETPLAY_H


def test_room_rules_match_the_relay():
    # build 68: room rules (CAPS bit 16; FIGHTER RULES 0..3, MAX PING u16, ERROR 13 ping too high)
    path = RELAY_SRC / 'protocol_rules.go'
    if not path.exists():
        pytest.skip('the relay source checked out has no room rules yet (server branch feat/room-rules)')
    go = path.read_text(encoding='utf-8')
    def const(name):
        m = re.search(r'^\s*%s\s+(?:\w+\s+)?=\s+(\d+)(?:\s*<<\s*(\d+))?' % name, go, re.M)
        assert m, name
        return int(m.group(1)) << int(m.group(2) or 0)
    assert c_define(NETPLAY_C, 'CAPS_ROOMRULES') == const('CapRoomRules') == c_define(NETPLAY_H, 'NETPLAY_CAP_ROOMRULES')
    assert [c_define(NETPLAY_H, 'NETPLAY_RULES_' + k) for k in ('ALL', 'NO_BANNED', 'NO_CREATED')] ==         [const('Rules' + k) for k in ('All', 'NoBanned', 'NoCreated')]
    assert c_define(NETPLAY_H, 'NETPLAY_RULES_STOCK') == 3 and 'RulesStock     uint8 = RulesNoBanned | RulesNoCreated' in go
    assert c_define(NETPLAY_H, 'NETPLAY_MAX_BLOCKED') == const('MaxBlocked')
    assert const('ErrPingTooHigh') == 13 and 'code == 13' in NETPLAY_C
    assert 'CAPS_CPULEVEL | CAPS_ROOMRULES |' in NETPLAY_C      # announced in CAPS


def test_hill_phases_line_states_and_results_match_the_relay():
    phases = c_enum(NETPLAY_H, 'NetHillPhase')
    assert [phases[k] for k in ('NETHILL_WAITING', 'NETHILL_CALLING', 'NETHILL_VOTING', 'NETHILL_FIGHTING')] == \
        [go_const(k) for k in ('HillWaiting', 'HillCalling', 'HillVoting', 'HillFighting')]
    states = c_enum(NETPLAY_H, 'NetLineState')
    assert [states[k] for k in ('NETLINE_WAITING', 'NETLINE_CALLED', 'NETLINE_READY', 'NETLINE_FIGHTING', 'NETLINE_AWAY')] == \
        [go_const(k) for k in ('LineWaiting', 'LineCalled', 'LineReady', 'LineFighting', 'LineAway')]
    how = c_enum(NETPLAY_H, 'NetHillHow')
    assert [how[k] for k in ('NETHOW_NONE', 'NETHOW_WON', 'NETHOW_DRAW', 'NETHOW_LEFT', 'NETHOW_VOID')] == \
        [go_const(k) for k in ('HowNone', 'HowWin', 'HowDraw', 'HowLeft', 'HowVoid')]


def test_room_slots_are_apart_from_match_fighters():
    # a fighter in room slot 9 must still be routed (pos_of_slot) and heard (voice)
    # (four in every mode but 8-way, whose fights have up to eight)
    assert c_define(NETPLAY_H, 'NETPLAY_FOUR_PLAYERS') == 4 and c_define(NETPLAY_H, 'NETPLAY_MAX_PLAYERS') == 8
    assert re.search(r'pos_of_slot\[ROOMSLOTS\]', NETPLAY_C)
    assert re.search(r'b\[6\] < ROOMSLOTS \? N\.pos_of_slot\[b\[6\]\]', NETPLAY_C)
    assert re.search(r'#define SLOTS\s+NETPLAY_ROOM_SLOTS', VOICE_C)
    init = re.search(r's_slot_pct\[SLOTS\] = \{([^}]*)\}', VOICE_C).group(1)
    assert init.count('100') == c_define(NETPLAY_H, 'NETPLAY_ROOM_SLOTS')


def test_the_results_screen_never_holds_the_next_fight():
    # build 34: a deferred START is called off once the relay ended that fight (the fight count moved
    # on), Rematch on a hill fight's results does what No does, the king hears who waits, and P_RTT
    # tells the waiting challenger why (byte 12; older builds send and read 12 bytes)
    assert re.search(r'N\.start_deferred && N\.koth_match &&\s*\(h\.fights != N\.koth_fights \|\| '
                     r'\(h\.phase == NETHILL_FIGHTING && h\.seed != N\.start_seed\)\)', NETPLAY_C)
    assert 'end_hub_match("The next fight was called off: back on the hill.")' in NETPLAY_C
    assert 'deferred = N.lobby && N.koth_results && NETPLAY_IS_HILL(N.roomv.settings.mode);' in NETPLAY_C
    assert 'defjam_fe_call("MemCard.QuerySave( battle/rewardun.swf )")' in NETPLAY_C
    assert 'defjam_fe_call("Game.Quit()")' in NETPLAY_C
    assert 'waiting for you: choose No to start the next fight (it starts by itself in %d s).' in NETPLAY_C
    assert 'p[12] = N.start_deferred ? 1 : 0;' in NETPLAY_C
    # build 40: byte 13, the agreed input delay, for spectators (docs/research/spectator-mode.md)
    assert 'p[13] = (uint8_t)(N.delay_fixed ? N.delay : 0);' in NETPLAY_C
    # build 45: byte 14, rollback also with a created fighter (rollback-plan-2026-11.md, fifth round)
    # build 52: bit 1, the server makes rollback mandatory for the match's mode on the sender
    # build 110: bit 2, the sender's player set Rollback: Off (byte 7 is 0 then)
    assert 'p[14] = (uint8_t)(1 | (N.peer_rb_must[N.pos] ? 2 : 0) | (N.peer_rb_off[N.pos] ? 4 : 0));' in NETPLAY_C
    # build 54: bytes 15-16, the sender's rollback ping limit for the match (rb_path_limit takes the lowest)
    assert 'p[15] = (uint8_t)N.peer_rb_max[N.pos];' in NETPLAY_C
    assert 'N.peer_rb_max[from] = len >= 17 ? (p[15] | (p[16] << 8)) : 0;' in NETPLAY_C
    # build 78: byte 17, the sender's R0 of the hybrid rollback delay (match_rb_r0 takes the lowest; 0: build-76 delay)
    assert 'p[17] = (uint8_t)N.peer_rb_r0[N.pos];' in NETPLAY_C
    # build 95: byte 18, the positions whose fighter the sender has no row for (netplay_lineup_rules.h)
    assert 'p[18] = (uint8_t)N.lineup_mine;' in NETPLAY_C and "int rtt, n = 25;" in NETPLAY_C
    # build 122: bytes 23-24, the sender's usual ping; a player without them: the match decides as before (rb_path_ms)
    assert 'p[23] = (uint8_t)N.peer_usual[N.pos];' in NETPLAY_C
    assert 'N.peer_usual[from] = len >= 25 ? (p[23] | (p[24] << 8)) : -1;' in NETPLAY_C
    assert 'N.peer_rb_r0[from] = len >= 18 ? p[17] : 0;' in NETPLAY_C
    assert 'N.peer_rb_cp[from] = len >= 15 && (p[14] & 1);' in NETPLAY_C
    assert "leave the last fight's results" in NETPLAY_C


def test_an_idle_player_on_the_results_holds_the_next_fight_briefly():
    # build 68 (F9 b6b79d: 75.5 s in an FFA rotation room): with the next fight agreed, the results leave by
    # themselves HILL_RESULTS_MS after the decision (HILL_SUMMARY_MS before the rewards' save), on the game
    # thread, never while a screen loads
    assert re.search(r'#define HILL_RESULTS_MS 15000u', NETPLAY_C)
    assert re.search(r'#define HILL_SUMMARY_MS 20000u', NETPLAY_C)
    tick = NETPLAY_C.split('static void hill_results_tick(void)', 1)[1].split('\n}\n', 1)[0]
    assert '!N.start_deferred || !N.koth_results' in tick
    assert 'now - N.hill_decided_at < HILL_CAP_MS()' in tick
    assert 'MEM32(sm + 0x24u) != 0) return;' in tick
    assert 'defjam_menu_call("Game.Rematch()")' in tick and 'defjam_menu_call("Game.Quit()")' in tick
    assert '    hill_results_tick();' in NETPLAY_C


def test_the_room_menu_between_hill_fights():
    # build 73 (a player report: an FFA rotation room never went back to its room screen, no CHOOSE FIGHTER, no
    # LEAVE ROOM): the call on this PC's results readies it HILL_AUTOREADY_MS later, inside the relay's ready time
    # with a margin, so the room screen can come first (crew battles keep readying at once)
    relay = (RELAY_SRC / 'relay.go').read_text(encoding='utf-8')
    m = re.search(r'c\.KothReadyTime = (\d+) \* time\.Second', relay)
    assert m
    ready_ms = int(m.group(1)) * 1000
    assert c_define(NETPLAY_C, 'HILL_AUTOREADY_MS') + c_define(NETPLAY_C, 'HILL_AUTOREADY_MARGIN_MS') <= ready_ms
    on_hill = NETPLAY_C.split('static void on_hill(const uint8_t *b, int len)', 1)[1].split('\n}\n', 1)[0]
    called = on_hill.split('N.koth_ready_for != h.fights + 1) {', 1)[1].split('\n    }\n', 1)[0]
    assert 'if (CREW_HERE()) {' in called and 'auto_ready = koth_ready_fighter();' in called
    assert 'N.koth_auto_at = now +' in called
    # the auto-ready, a pick kept until the room has it, START on the results and from a watched fight
    assert 'hill_autoready_tick(now);' in NETPLAY_C and 'hill_pick_tick(now);' in NETPLAY_C
    assert '    hill_room_tick();' in NETPLAY_C
    tick = NETPLAY_C.split('static void hill_room_tick(void)\n{', 1)[1].split('\n}\n', 1)[0]
    assert 'hill_room_request("START on the results")' in tick and 'HILL_HOLD_LEAVE_MS' in tick
    leave = NETPLAY_C.split('static void hill_leave_room(const char *why)', 1)[1].split('\n}\n', 1)[0]
    assert 'InterlockedExchange(&N.start_deferred, 0)' in leave and 'netplay_lobby_leave();' in leave
    # the overlay draws the results strip; every hill screen this PC waits on has a way out
    ui = (ROOT / 'src/hooks/online_screen.cpp').read_text(encoding='utf-8')
    pc_ui = (ROOT / 'src/hooks/pc_ui.cpp').read_text(encoding='utf-8')
    assert 'online_screen::draw_hill_results(' in pc_ui and 'netplay_hill_menu(&g_hill_menu_now)' in ui
    for screen in ('void draw_watch(', 'void draw_watch_rot(', 'void draw_up(', 'void draw_hill('):
        body = re.split(re.escape(screen) + r'[^;{]*\)\n\{', ui, maxsplit=1)[1].split('\n}\n', 1)[0]  # the definition
        assert 'LEAVE ROOM' in body and 'CHOOSE FIGHTER' in body, screen


def test_late_spectator_type_and_caps_match_the_relay():
    # a spectator that comes while the match runs (docs/research/spectator-mode.md section 5): WATCHLATE
    # and the client's CAPS bit 11, from the relay's protocol_spectate.go
    spec = (RELAY_SRC / 'protocol_spectate.go').read_text(encoding='utf-8')
    m = re.search(r'^\s*TypeWatchLate\s+MsgType\s+=\s+(0x[0-9A-Fa-f]+)', spec, re.M)
    assert m and c_define(NETPLAY_C, 'T_WATCHLATE') == int(m.group(1), 0)
    m = re.search(r'^\s*CapSpectateLate\s+uint32\s+=\s+1\s*<<\s*(\d+)', spec, re.M)
    assert m and c_define(NETPLAY_C, 'CAPS_SPEC_LATE') == 1 << int(m.group(1))
    m = re.search(r'^\s*CapSpectateRematch\s+uint32\s+=\s+1\s*<<\s*(\d+)', spec, re.M)
    assert m and c_define(NETPLAY_C, 'CAPS_SPEC_REMATCH') == 1 << int(m.group(1))


def test_random_venue_matches_the_relay():
    # build 67: RANDOM in the venue vote (CAPS bit 14, VOTE choice and ROOM voted 0xFE)
    rnd = RELAY_SRC / 'random_venue.go'
    if not rnd.exists():
        pytest.skip('the relay source checked out has no RANDOM vote yet (server branch feat/random-pick)')
    go = rnd.read_text(encoding='utf-8')
    m = re.search(r'^\s*CapRandomVenue\s+uint32\s+=\s+1\s*<<\s*(\d+)', go, re.M)
    assert m and c_define(NETPLAY_C, 'CAPS_RANDOM_VENUE') == 1 << int(m.group(1)) == c_define(NETPLAY_H, 'NETPLAY_CAP_RANDOM_VENUE')
    m = re.search(r'^\s*VoteRandom\s+uint8\s+=\s+(0x[0-9A-Fa-f]+)', go, re.M)
    assert m and c_define(NETPLAY_H, 'NETPLAY_VOTE_RANDOM') == int(m.group(1), 0)
    assert re.search(r'CAPS_FFAROT \| CAPS_RANDOM_VENUE[ |A-Z_\s]*\); n \+= 4;', NETPLAY_C)      # announced in CAPS
    # every other CAPS bit the client knows is a different one
    bits = [c_define(NETPLAY_C, n) for n in re.findall(r'^#define\s+(CAPS_[A-Z_]+)\s+\d+u', NETPLAY_C, re.M)]
    assert len(bits) == len(set(bits))


def test_hill_watch_matches_the_relay():
    # build 70: live watching in hill rooms (CAPS bit 17, both ways)
    koth = RELAY_SRC / 'protocol_koth.go'
    go = koth.read_text(encoding='utf-8')
    m = re.search(r'^\s*CapHillWatch\s+uint32\s+=\s+1\s*<<\s*(\d+)', go, re.M)
    if not m:
        pytest.skip('the relay source checked out has no live hill watching yet (server branch feat/hill-live-watch)')
    assert c_define(NETPLAY_C, 'CAPS_HILL_WATCH') == 1 << int(m.group(1)) == c_define(NETPLAY_H, 'NETPLAY_CAP_HILL_WATCH')
    assert re.search(r'CAPS_RANDOM_VENUE \| CAPS_HILL_WATCH[ |A-Z_\s]*\); n \+= 4;', NETPLAY_C)     # announced in CAPS
    relay = (RELAY_SRC / 'relay.go').read_text(encoding='utf-8')
    assert 'cl.caps&CapHillWatch != 0' in relay          # answered only to a client that has it


def test_hill_watch_fight_of_four():
    # build 84 (a player report, 2026-11-15: in FFA rotation rooms the waiting players could not watch): a
    # watcher of a fight of four puts its pad on no port (the toolkit's local slot -1), so such a fight is
    # watched live; builds 71-83 kept the names screen for it, which in a room of five or more was every fight
    body = NETPLAY_C[NETPLAY_C.index('static void assign_input(int on)'):]
    body = body[:body.index('\n}\n')]
    # the first port no player uses; with none the menus before the load keep the fourth
    assert 'for (free_port = 0; free_port < 4 && !cpu_slot(free_port); free_port++) {}' in body
    assert 'if (local < 0) local = free_port < 4 ? free_port : N.load_done ? -1 : 3;' in body
    assert 'if (N.watching && N.players >= 4 && N.lockstep) assign_input(1);' in NETPLAY_C     # off every port at the load
    runs = NETPLAY_C[NETPLAY_C.index('static int hill_watch_runs('):]
    runs = runs[:runs.index('\n}\n')]
    assert 'if (count >= 4) return 0;' not in runs and 'RECOMP_HILL_WATCH_FOUR' in runs
    host = (ROOT / 'tools/xboxrecomp/src/input/input_host.c')
    if host.is_file():      # the toolkit submodule checked out
        multi = host.read_text(encoding='utf-8')
        multi = multi[multi.index('void xbox_HostInputSetNetplayMulti('):]
        assert 'local_slot < -1' in multi[:multi.index('\n}\n')]
    # a player who came in during the fight is told when the live picture comes
    ui = (ROOT / 'src/hooks/online_screen.cpp').read_text(encoding='utf-8')
    assert 'This fight began before you came in. You watch the next one live' in ui
    assert ui.count('watch_hint(h)') == 2


def _relay_bit(name):
    m = re.search(r'^\s*%s\s+uint32\s+=\s+1\s*<<\s*(\d+)' % name, GO, re.M)
    if not m:
        pytest.skip('the relay source checked out has no %s yet (server branch feat/hill-ready-up)' % name)
    return 1 << int(m.group(1))


def test_hill_ready_up_matches_the_relay():
    # build 76: the room screen between hill fights (CAPS bit 18, both ways): announced, answered only to a client
    # that has it, and the relay's call after a fight lasts KothAfterFight
    bit = _relay_bit('CapHillReadyUp')
    assert c_define(NETPLAY_C, 'CAPS_HILL_READYUP') == bit
    assert re.search(r'\| CAPS_HILL_READYUP[ |A-Z_\s]*\); n \+= 4;', NETPLAY_C)
    relay = (RELAY_SRC / 'relay.go').read_text(encoding='utf-8')
    assert 'cl.caps&CapHillReadyUp != 0' in relay and 'c.KothAfterFight = 50 * time.Second' in relay
    # the client's room screen gets at least HILL_ROOM_PICK_MS after its results left by themselves
    assert c_define(NETPLAY_C, 'HILL_ROOM_PICK_MS') <= 50000 - c_define(NETPLAY_C, 'HILL_SUMMARY_MS')


def test_hill_created_matches_the_relay():
    # build 76: created fighters in King of the Hill and FFA rotation rooms (CAPS bit 19, both ways)
    bit = _relay_bit('CapHillCreated')
    assert c_define(NETPLAY_C, 'CAPS_HILL_CREATED') == bit == c_define(NETPLAY_H, 'NETPLAY_CAP_HILL_CREATED')
    assert re.search(r'\| CAPS_HILL_CREATED\); n \+= 4;', NETPLAY_C)
    relay = (RELAY_SRC / 'relay.go').read_text(encoding='utf-8')
    assert 'cl.caps&CapHillCreated != 0' in relay
