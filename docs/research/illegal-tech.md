# Illegal-tech detection (build 112, stage 1; stage 2 built for 113)

The community's tournament rules (the mods morrowbound, hoodiebatman and Froukle, 2026-11-07; the clips are in
`#illegal-tech`) apply to ranked and tournament games; casual stays free. The game detects them in the fight from
the fighter records, the same on both PCs of a match, and reports them with the match report. Stage 1 (this build)
is silent: no penalty; the account service keeps every detection and posts the facts to the team's `#cheat-flags`.
Stage 2 (enforcement: the first offence in a set voids the game, a second offence or leaving after one loses the
set) comes behind its own switch once the mods have checked the false-positive rate.

| # | Rule (id in the reports) | Detected when |
|---|---|---|
| 1 | infinite (`infinite`) | a second block cancel in one combo. A block cancel: the attacker blocks (state 2) while its combo on the victim is open and the victim still reels standing (0x0E, 0x10..0x12), then its next hit lands within 40 steps. Ice-T's cancels on a victim's back (bearing bits 0xC0) do not count (his back submission loop is allowed). |
| 2 | wall redaze (`wall_redaze`) | the victim came off a wall in this combo in the long dizzy (the stun bit), and a hit leaves it standing in the dizzy (not down, not back on the wall) |
| 3 | grab off the wall (`wall_grab`) | the victim came off a wall in this combo (not down, not on the wall again; within 150 steps, or longer while it is dizzy) and the attacker's grab catches it (0x20, 0x35, 0x22, 0x33, or a wall grab 0x68 / 0x62 entered from off the wall). A grab of a victim still pinned (0x37 > 0x68) is legal. |
| 4 | chain stun reuse (`chain_stun`) | the stun bit rises a second time in one combo with the same cause: the attacker's last grapple or heavy-hit move (`+0xF50` 0x27xx; the strike strings 0x36..0x6C are no chain stuns). Not while coming off a wall (rule 2's ground). Blaze (56, 81, 82) and Comp (46) are exempt. |
| 5 | two resticks (`restick`) | the victim is pinned against a wall (0x37, 0x14, 0x1B, 0x60) for the third time in one combo (the first stick and one restick are fine). Strikes on a pinned victim keep it pinned and are no restick; a grab on the wall (0x68, 0x62) is still on it. |

A combo (ours; the game keeps none) opens on a hit that is not blocked, or when the victim is caught by a grab,
and closes when the victim is back in a free stance (1), blocks (2, 3), strikes or grabs on its own, is knocked
out (0x18), or another fighter takes it over. Hits on a victim on the ground stay in the combo. Each rule is
listed at most once per combo.

## Code

| File | What |
|---|---|
| `src/hooks/illegal_tech_rules.c/.h` | the rules, pure C (no guest memory): `it_reset`, `it_hit`, `it_step`, `it_hash`, `it_json` |
| `src/hooks/illegal_tech.c/.h` | reads the fighter records for them, the rollback save/load, the checksum word, the report |
| `src/hooks/combo_log.c/.h` | the three hooks (`sub_001C6CD0_enter` hit, `sub_00087700_enter` step, `sub_001A4D90_enter` match set-up) call the detector first, then the combo log if it is on; `combo_log_on()` is now always 1 so `src/recomp_manual.c` (an input of the lift) did not change |
| `src/hooks/netplay.c` | the state in every rollback save (`N.snap[].it`), the checksum (`illegal_tech_hash`, every online fight), `illegal_tech_set_reported` at a START (ranked and tournament set games), `"it"` in the result and left reports |
| `tests/unit/test_illegal_tech_native.py` | each rule's legal and illegal sequence, the exceptions, a load in the middle of a combo, the JSON |
| server `relay/accounts/illegaltech.go` | the `"it"` list: kept, merged between the two games, `<store>.illegaltech.jsonl`, a flag of kind `illegal_tech` |
| server `relay/illegaltech.go`, `relay/accounts/illegaltech_enforce.go` | stage 2: the START trailer and void RESULTs in the relay, offences, voids and forfeits in the account service |

## Determinism

The detector runs in every fight (offline too), in every run of a step, also the steps rollback runs again. It
reads only the records of fighters in the match (`+0x28` names the slot) and, for those slots only, the set-up's
fighter byte (game data `+0x1AAA + 5 * slot`; an unused slot's byte is whatever that PC's last set-up left, 157 in
the tests), at the step's start and at each hit. Its whole state (`ItState`, 32-bit words only) goes
into every rollback save and comes back with every load, and its FNV hash is folded into the lockstep checksum
of every online fight, so a verdict one PC reached and the other did not would show as a desync at the next
checksum. Whether a match's detections are reported does not change what the detector does.

## Switches (tests)

- `RECOMP_ILLEGAL_TECH=test`: report the detections in every online match, casual too.
- `RECOMP_ILLEGAL_TECH=sensitive` (every PC of the match: it changes the detector's state): as `test`, and the
  first block cancel, any wall stick and any stun already count, so bot fights produce detections to compare.
- `RECOMP_ILLEGAL_TECH=off`: report nothing.
- `RECOMP_ILLEGAL_TECH_ENFORCE=test` (every PC of the match): stage 2 in every fight, offline too: the first detection
  voids it. `RECOMP_TEST_NO_IT_ENFORCE=1`: the game does not announce stage 2 to the relay (an older game).
- `RECOMP_ILLEGAL_TECH_TRACE=1`: `[ITRACE]` lines, every hit and every change of a fighter's state, phase or stun
  flag, with the fields the rules read. `[ILLEGAL-TECH]` lines name each detection (first runs of a step).

## Live data (2026-11-25)

Three offline bot fights with `RECOMP_ILLEGAL_TECH_TRACE=1` and the combo log (`dj.py scenario offline --human --bot
--fast-ko 0`, the pad pressing A every 3 s so the Blazin' tutorial card does not stop the fight):
`logs/dj/20261125-175117-offline` (Club Murder cage, Doc grapple vs Magic aggressive, 10481 steps),
`20261125-175518-offline` (The Foundation, Blaze grapple vs Doc aggressive, 5994 steps),
`20261125-175808-offline` (The Pit, Ice-T aggressive vs Bless grapple, 10814 steps). No detection in any of them.

Fighter `+0x2C` is the database character index (Doc 9, Magic 10), not the fighter ID; the detector takes the
set-up's fighter byte (game data `+0x1AAA + 5 * slot`: 55, 22).

| What | States seen (fighter `+0x30`) |
|---|---|
| grab | grabber 0x1E > 0x1F (caught) > 0x21 (throw) or 0x34 (hold); victim 0x20 (caught) > 0x22 (thrown) > 0x15, or 0x35 (held) > 0x36 (released) > 0x01 / 0x37 |
| throw into the wall | victim 0x35 > 0x36 > 0x37 (the wall throw) |
| grab on the wall | grabber 0x1E > 0x67, pinned victim 0x37 > 0x68 > 0x15; at a 0x60 wall 0x1E > 0x61, 0x60 > 0x62 |
| pick-up | grabber 0x1E > 0x32, downed victim 0x15 > 0x33 (then 0x33 > 0x16 > 0x01 at once, stun bit clear) |
| reversal | striker 0x45 > 0x30, grabber 0x1E > 0x31 > 0x17 / 0x5F |
| wall | 0x11 / 0x12 > 0x37 (cage, The Pit), 0x11 / 0x12 > 0x60 (The Foundation); 0x37 runs phases 1..4 and ends 0x37 > 0x01 about 200 steps later when nobody touches it, or > 0x15 |
| strikes on a pinned victim | 0x37 > 0x37, `+0x384` 1, 2; the third filled Bless's stun meter (117, 137, 139 against `+0x378`) and popped her off the wall into a big stagger with the stun bit set: 0x37 > 0x10 (bit 2 of `+0x927`), 0x10 > 0x15, the bit cleared on the ground (0x15 phase 11) |
| the long dizzy | the stun bit; state 0x16 is its standing form (its handler sub_001B50D0 clears the bit and the meter) |
| bearing `+0x918` | 0x13 / 0x15 (side), 0x83 (from behind, a victim on the ground) |

Not seen in bot fights (the bots do not play these on purpose): a block cancel, a second wall stick in one combo,
a grab of a victim coming off the wall, a stun by a grapple, state 0x16 with the stun bit set.

Scripted session (`logs/dj/20261125-191609-offline`: Doc against an idle Magic in the cage, pad bits injected
per step through the control port, `RECOMP_CONTROL_PORT`, `inject 0 <rel> <steps> <bits>`):

- Doc's string: punch (0x80) hits land 7 steps after the press, moves 0x36, 0x39, 0x3B; the third hit sends the
  victim into the big stagger (0x10). One hit's flinch (0x0E) lasts 24 steps.
- Block cancel: block (0x2000) pressed 7 steps after the string's second hit takes the attacker 0x45 > 0x02 (the
  attack's recovery is cut), 0x02 > 0x01 seven steps later, then the next punch (0x45). In one try the next hit
  landed in the step the victim recovered (its `vst` at the hit was 0x01, while every step start still saw 0x0E):
  the detector counted it as a block cancel (`bc=1`), as the combo log's `bcancel` did. A second cancel in one
  combo needs tighter timing than the scripted 60-steps-a-second presses reached; it stays covered by the unit
  test, not by a live run.
- The combo log's `bcancel` also fired for a block while the victim lay on the ground (then a hit on it): the
  detector does not count that one (the victim must still reel standing when the attacker blocks).
- A knocked-down human slot without input stays down (0x15) until a face button is pressed.

## Stage 2 (enforcement, build 113, switched off)

Built 2026-12-01 (game branch `feat/illegal-tech-enforce`, server branch `feat/illegal-tech-enforce`). Ranked and
tournament sets only (sets exist only there; casual stays without enforcement, whatever the rules say). Two switch
files, both off by default (no file = off):

| Where | Switch |
|---|---|
| each relay | `<updates-dir>/illegal-tech-enforce` (relay `-updates-dir`; on ffny-online `/srv/ffny-updates/illegal-tech-enforce`) |
| account service | `-illegal-tech-enforce-switch <file>` (a new flag; e.g. the same `/srv/ffny-updates/illegal-tech-enforce`) |

Deploy order: bot, account service, relays, then the game (build 113); the switches stay off until the mods are
happy with stage 1's false-positive rate.

**The gate.** Every CAPS bit is taken, so the game announces stage 2 in the CAPS extension word (build 110's word,
`EXT_RESUME` is bit 0): `EXT_IT_ENFORCE`, bit 2 (relay `ExtITEnforce`; bit 1 is the Team rooms CPU fill). The relay echoes it whether the switch is on
or off. `RECOMP_TEST_NO_IT_ENFORCE=1` (tests) plays a game without it.

**The START.** While the relay's switch is on, a ranked or tournament set game's START carries a trailer after the
numbers trailer (where a tower floor's would be; every trailer before it is then there, counts maybe 0): `u8 0x49,
u8 flags` (bit 0 enforce), only when both fighters' games announced the bit, and as one body for every recipient
(players and spectators alike, as a tower room's START), so both PCs of a match enforce or neither does. A START
without it (switch off, an older game in the room, any other room) is not enforced. A resent START is the same body;
nothing after the START changes it. Build 112 games skip the unknown trailer byte (they test only for the tower tag).

**The game.** `netplay.c` keeps the trailer's flag (`N.it_enforce`, not in hill, FFA rotation or tower matches) and
`illegal_tech_match_start` copies it into the detector's state (`ItState.enforce`), so it is in every rollback save and
in the checksum's hash. In the step hook, after `it_step`, `it_void_mark` voids the fight when the step added a
detection: `void_at` is that step, with the first detection's rule, attacker, victim and the mask of every attacker of
the step. The same run of the step ends the fight the game's own way: the result recorder `sub_001A6A80` with no
winner, every fighter of the match a loser and code `0x1105` ("everybody out", a decisive draw, as a venue taking
both fighters out records it), then the match-over flag `0x3B9054 |= 8`. Once voided, or once the fight was decided
some other way (`ItState.closed`: the decided phases or the match-over flag as a step begins), an enforced detector
lists nothing more, so a set game never carries a detection after its decision.

Rollback: the void and the recorder's writes are part of the step. Each rollback save holds the detector's state and
the game memory as the step began, so a load before the void undoes both, a run of the step after a correct input
voids again at the same step, and a prediction that a rollback corrects leaves nothing behind (unit test
`test_a_rollback_that_removes_the_detection_undoes_the_void`). Everything that leaves the game reads the void only
from final steps, as every decision is read: `decision_check` / `netplay_on_result` (the report) and
`koth_check_result` (the RESULT) run only on steps that are final (or once the decision's step is), so the players'
notice and the reports never come from a prediction.

- Notice (the fight's toast, 10 s): `Illegal tech: <rule> by <name>. The game is played again.` (rules: infinite,
  wall redaze, grab off the wall, chain stun reuse, two wall resticks).
- Report: `"event":"result"`, no winners, `"draw":true`, the `"it"` list and `"it_void":{"s":step,"r":rule,"a":slot,
  "v":slot,"am":attacker mask}`. No room streak changes.
- RESULT: winner `0xFE` (`WINNER_VOID`), then `0x49` and the offenders' room slots (bit per slot).

`RECOMP_ILLEGAL_TECH_ENFORCE=test` (tests, every PC of the match) enforces every fight, offline too.

**The relay** (`relay/illegaltech.go`). Two void RESULTs that agree (winner and offender slots) neither count nor
move the set on: a ranked set replays the game on the same venue (a Draft set replays the same picks, as it does
after any game that did not count), a tournament set under the same conditions (as after a draw, not counted). Each
agreed void is an offence of the slots it names; a slot's second offence in the set ends it (ranked: RANKINFO shows
the other slot as the winner and no further game starts; tournament: the set's report carries the forfeit "illegal
tech: a second offence in the set"). In a tournament set a player who leaves after an offence forfeits the set at once
(the relay owns tournament sets; the account service does not see their offences). A void RESULT whose START did not
enforce is refused (ERROR 8); RESULTs that disagree count for nothing, as before.

**The account service** (`relay/accounts/illegaltech_enforce.go`), ranked sets. A settled game with a detection both
games listed, or that the attacker's own game listed, is an offence of the attacker's account in the set
(`RankedSet.Offences`): the first voids the game (no stats, no set game; set event `it_void` with a note); a second
offence in the set, or a leave in the same game after one, forfeits the set (`forfeitSet`, "illegal tech: a second
offence in the set" / "left after an offence"); a leave the relay did not see, after an earlier offence, forfeits
instead of pausing (`rankedLeft`). Both players' second offence in one game, a detection only the victim's game listed
(a patched game could hide its own), and a void reported without a detection pause the set for the team
(`/ranked-resolve`). A game whose reports carry `it_void` is handled this way even while the service's switch is off
(the relay enforced it and the room did not count it).

**The bot.** `#cheat-flags`: the flag's `tech_outcome` (void, forfeit, paused) gives its title ("Illegal tech: game
voided (replayed)", "set forfeited", "set paused for the team") and story, facts only; without one it stays stage
1's "facts only, no penalty". `#match-log`: the match line says "illegal tech: game void (...)" / "set forfeited by
... (...)" / "set paused (...)" instead of "dropped: ...", marked ⛔, and the set event `it_void` prints as "game void
(illegal tech)".

### Stage 2 checks (2026-12-01)

| Check | Result |
|---|---|
| `tests/unit/test_illegal_tech_native.py` | 19 passed (the 14 of stage 1, and: an enforced fight voided at the detection's step with nothing listed after it; not enforced, nothing changes; nothing listed once decided another way; a rollback that removes the detection undoes the void, the right input voids again at the same step with the same hash; the wiring) |
| offline, cage, bot, `RECOMP_ILLEGAL_TECH=sensitive` + `RECOMP_ILLEGAL_TECH_ENFORCE=test` (`logs/dj/20261201-171728-offline`) | void at step 1792 (restick); the game recorded the draw with no winner (code 0x1105) and ran its summary and rewards |
| online ranked set, rollback on, 40 ms lag, sensitive, local relay and account service from the server branch with both switches on (`20261201-171949-online`) | game 1 void at step 2561 (infinite) on both copies, RESULT 0xFE from both, the relay replayed it on the same venue, the account service kept the offence (set event `it_void`). Game 2 showed a bug: the void left the match phase at 1, and copy 0 read the stale draw record as the next match's result between its START and set-up; fixed (the void sets the decided phase, as a time-up draw does) |
| the same after the fix (`20261201-172449-online`) | void (slot 0, restick), replay, void (slot 1), replay, void (slot 0 again): the relay ended the set ("slot 0's second illegal-tech offence") and the account service forfeited it ("forfeit: illegal tech: a second offence in the set", rated 0-2); the notices, reports and #match-log lines as described; no desync |
| server | `go test ./...` in `relay/` (relay and accounts) and the bot's pytest pass |

Not done: casual matches (no sets there); a tournament offence is not kept by the account service (the relay's set
report says the forfeit; the host confirms it as any result).

## Stage 1 checks (2026-11-25)

| Check | Result |
|---|---|
| `tests/unit/test_illegal_tech_native.py` | 14 passed: each rule's legal and illegal sequence (block cancels in one combo and apart, a blocked hit, one and two resticks, strikes on a pinned victim, grabs on and off the wall, coming off dizzy, redaze and its legal cases, chain stuns same and different, back to neutral between them), Ice-T's back loop, Blaze and Comp, one detection per rule and combo, a load back into a combo and a wrong prediction, the JSON, the wiring |
| fast unit suite | 2224 passed, 44 skipped |
| offline bot fights (3, about 27,000 steps) | no detection |
| online lockstep, 3 matches, `RECOMP_ILLEGAL_TECH=test` (`logs/dj/20261125-202717-online`) | no detection, no desync; every report carries `"it":{"v":1,"n":0,"d":[]}` |
| online rollback, 2 matches (`20261125-202434-online`) | no detection, 12 and 34 rollbacks, no desync |
| online rollback, sensitive, cage, 40 ms lag (`20261125-203650-online`) | 3 detections (two wall sticks by Doc's hold throw 0x274B, one by Magic's strike 0x58), the same steps, slots and moves in both copies' reports; 110 and 165 rollbacks on copy 0; no desync |
| ranked set against a local account service from the server branch (`20261125-203150-online`, `20261125-204844-online`) | 2 sets rated, every game's reports with `"it"` taken and counted; no detection came up in those venues. A third run (`20261125-203952-online`) desynced in game 2 at step 2220: the weapons' state already differed at the first step (`weapons at the first step` 8C932793 / D55B6B9D), the known weapon rollback issue, not the detector |
| server: `relay/accounts/illegaltech_test.go` | both games, none, one game only, a left report in a dropped match, bounds, over HTTP, and the game's real report from the sensitive rollback run end to end; all relay and accounts tests pass; the bot's flag rendering test |
