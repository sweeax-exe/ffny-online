# Created fighters online, step 1: the record and an offline injection

Goal of the feature: a player fights online with the fighter they created in Story mode. Step 1
(this report) confirms which profile bytes Battle mode reads to build a created fighter, and proves
offline that a record copied into a spare profile slot is enough. The relay protocol, the UI and the
cleanup between matches are later steps (section 5).

Tags: **[V]** verified (code read and measured in a run), **[I]** inferred, **[U]** unknown.
`GS` = `MEM32(0x2FB148 + 4*0x18)` (game-flow singleton, see `online-match-setup.md`).
`P(i)` = `MEM32(GS+4) + 0x177C + i*0x5950`, profile `i` (0..15); the current profile index is the
dword right after the sixteenth, `MEM32(GS+4) + 0x5AC7C` (-1 at boot).

Sources: the lifted C, a Story run that made a fighter (`AW5J3555`, preset face, voice 3,
Kickboxing) on a throw-away data root, and the injection run in section 4. Run logs and captures
stay local.

## 1. How Battle builds a created fighter (all [V])

1. `Controller.ControllerSetup(slot,pad,99,slot)`: fighter byte 99 (0x63) at `GS+0x1AAA+5*slot`
   means "the created fighter of this slot's pad". Story mode itself sets its fighter up the same way
   (`ControllerSetup(0,0,99,0)` right after `MemCard.CreateNewUser`).
2. `MemCard.SetBMCurrentUserIndex(pad,idx)` (handler 0x528E0) writes `GS+0x1ABD[pad] = idx`
   (`sub_0001E6E0`) **and**, for 0 <= idx <= 16, the current profile index. idx = -1 (what
   `automatch.c` sends) only writes the pad byte. Note the bound 16 is one past the last profile.
3. `Game.StartGame` -> `sub_00020270`, branch at 0x2096D (battle mode, `GS+0x344 != 0`), for a slot
   whose fighter byte is 0x63: port = `GS+0x1AAB+5*slot`; profile index = `GS+0x1ABD[port]`
   (port < 0 or index < 0 gives profile 0 = a NULL pointer and the reads below crash);
   `GS+0x1E8[slot] = slot+1`; name pointer `P+0xC` into the setup; fighter id replaced by
   `P+0x143` (archetype, fighter.xml 86..141); `sub_0001EE80(slot)` computes the stats; the four
   move keys `P+0x12C..0x13B` are looked up (`sub_000BE760`, a keyed lookup [I]) into the setup's
   move table.
4. Stats, `sub_0001EE80`: for i = 0..5,
   `stat[i] = (int)(floor(P[0xFC+4i] / 5) * 1.275f + P[0x114+4i] * 0.45f + 0.5f)`
   (constants 0x289998 = 1.275, 0x289994 = 0.45, 0x286D2C = 0.5; the base is unsigned and divided
   with the 0xCCCCCCCD multiply, the bonus is signed). They land in the 7-dword block
   `GS+0x2B0+slot*0x1C`: dwords 0..4 = stat 0..4, dword 5 = 0, dword 6 = stat 5; the fight copies
   the block to `0x3B9128+slot*0x1C`.
5. Match load, `sub_0008B730` (0x8B800..0x8B951): for each slot with `GS+0x1E8[slot] != 0` the
   holder is `MEM32(GS+0x1A9C) + port*0x1C` (`sub_0001E410`: **per pad port**, not per slot). If the
   holder has no fighter object, `sub_00062A00` allocates "CP-RecipeData", "CP-OptionData" and
   "CP-Fighter" (0xAD20). If `holder+1` (built) is 0, `sub_00064170(P)` builds the look:
   `sub_00063780` copies 0x98 bytes from `MEM32(P+0x5910)` and 0x26 bytes from `MEM32(P+0x5914)`,
   turns them into parts (`sub_0009B220`, CWPCreatePlayer::SetPart) and `sub_0009AB90` builds;
   then `holder+1 = 1`. A holder already built is not rebuilt in that load. Measured: `holder+1`
   stays 1 through the summary and back on `battle/cmtype`, and is 0 again by the time the
   automatch sequence reaches ControllerSetup (one of ResetMatchData / ControllerBind /
   SetBMCurrentUserIndex / ControllerSetup(-1..) clears it; which one [U]), so the next match
   rebuilds by itself.
6. `P+0x5910/0x5914/0x5918/0x591C/0x5920` are pointers into the profile itself (set once at start-up
   by `sub_000145A0`: `+0x5564`, `+0x55FC`, `+0x5624`, `+0x5698`, `+0x56B8`). Every profile slot has
   its own, so copying a record into slot 15 must not touch them. Measured: slot 0's point at
   `P(0)+0x5564` / `+0x55FC`, slot 15's at its own.
7. The blocks at `+0x5624`, `+0x5698`, `+0x56B8` are only reached through `sub_00013880`,
   `sub_000138D0`, `sub_0004A070/0x4A0B0/0x4A870` (CreatePlayer screens), `sub_000606E0` and
   `sub_000C0BF0`, none of them on the StartGame / match-load path [I: static callers; nothing in
   the injection run needed them].

## 2. The record (what a client has to send)

Offsets from the profile start. Values from `AW5J3555` as measured.

| Offset | Size | Field | Example | Tag |
|---|---|---|---|---|
| `+0x00C` | name, NUL-terminated | user ID; the entry screen takes at most **8** characters (it stopped at 8 when more were typed); bytes up to `+0x40` were zero | `AW5J3555` | V |
| `+0x0FC` | 6 x u32 | base stats | 0,5,5,0,0,6 | V |
| `+0x114` | 6 x s32 | bonus stats | 0,2,1,0,0,0 | V |
| `+0x12C` | 4 x u32 | move keys (what they key [I]: entries of the move table) | 0x06000033 x4 (fresh fighter) | V |
| `+0x13C` | u32 | voice (1..6, `CreatePlayer.SetVoice`) | 3 | V |
| `+0x140` | 3 bytes | style bytes (first = chosen style 1, others 0xFF until learned) | 01 FF FF | V |
| `+0x143` | u8 | archetype = fighter.xml id the fight uses (Kickboxing gave 98) | 98 | V |
| `+0x4D8A` | u8 | created-fighter flag (set when the style is chosen; 0 before) | 1 | V |
| `+0x5564` | 38 x u32 | recipe: 12 body/face values, then parts `(table<<24)|(colour<<16)|row`, -1 = default | see below | V |
| `+0x55FC` | 38 bytes | options | `00 x12, 01, 00 x16, FF x9` | V |

Recipe of `AW5J3555`: `2 6 3 0x4A 3 4 4 8 1 4 2 3`, `0x10020099 0x1000000B 0x10000023`, five -1,
`0x0E00001A`, seventeen -1.

The subset is sufficient [V]: the injection below wrote only these fields into an empty profile
slot and the fighter appeared with the right name, look, archetype and stats. That the rest of the
0x5950 bytes (Story progress, money, the bit field at `+0x4DC0`, shop state) is never read by a
Battle match is [I] (static reading plus the run); sending it would also leak Story state for
nothing. Wire size of the subset: 0x20 (name, padded) + 0x48 (`+0xFC..+0x143`) + 1 + 0x98 + 0x26 =
**0x127 bytes** (295), before framing.

The profiles are not loaded at boot: all 16 slots are empty until a user ID is chosen or created
(measured on a save area that had `AW5J3555` on disk). The save file is `UDATA/45410049/<id>/<name>`,
0x5990 bytes = a 0x80-byte header and `P+0 .. P+0x5910` (the name sits at file offset 0x8C).

## 3. The test hook

`src/hooks/created_fighter.c`, off unless `RECOMP_TEST_CP` is set; called from the automatch
sequence (`automatch.c`) for each slot after the pads are bound, and before every front-end call.

```
RECOMP_TEST_CP="slot=1,from=0[,file=<profile dump or user ID save>][,mod=<n>:<i>:<hex>]"
```

For `slot`: make a record from profile `from` (or from `file`, as a received record would arrive),
check it as every PC does, and inject it as in section 5 (spare profile slot, `GS+0x1ABD[pad]`
written directly, **not** with SetBMCurrentUserIndex, which would also move the current profile
index; `holder+1` cleared; fighter 99). `mod` changes one recipe dword from the n-th match on. The
slot needs a pad: the profile and the holder are found through the port, so a created fighter
cannot sit in a CPU slot (port -1 would index `GS+0x1ABC` and `holder - 0x1C`). The step-1 version
of this hook also took `to=`, `keep=` and `nounlink=`; section 4 used those.

## 4. The offline experiment (one PC, automatch, no relay)

Setup: build of `remaster` e9828a3 + the hook; own data root; Story run to make `AW5J3555`
(new user ID, preset face 2, voice 3 "clean cut", Kickboxing), quit the tutorial fight, dump the
profile from memory (`profile0-full.bin`, local only). Injection runs: fresh boot, `RECOMP_AUTOMATCH=
type=0,venue=1,f0=55,p0=0,f1=22,p1=1`, `RECOMP_TEST_CP=slot=1,from=0,to=15,file=...,mod=2:12:10000099`,
`RECOMP_TEST_KO_STEP=1500,0`; P1 = fighter 55 (Doc) on pad 0, P2 = the injected fighter on pad 1.

### 4.1 Look, name, stats [V]

- Match 1 (both runs): P2 is `AW5J3555` in the HUD and on the summary, the preset face with the
  black hoodie of the recipe; fight record character 97, health 176 (Doc 304).
- Effective stats, `GS+0x2B0+0x1C` and the fight copy `0x3B9128+0x1C`: `0,2,2,0,0,(0),1`;
  formula on base `0,5,5,0,0,6` / bonus `0,2,1,0,0,0`: `0,2,2,0,0,1` -> equal.
- The match plays to the end (knockout at step 1500, summary, reward step, back to
  `battle/cmtype`), no crash in either run.

### 4.2 Rebuild with a different recipe [V], and a determinism warning [V/I]

- Match 2 with recipe dword 12 changed from `0x10020099` to `0x10000099` (same part, colour 2 -> 0):
  the look was rebuilt without help. `holder+1` was 1 on `battle/cmtype` and already 0 when the
  hook ran inside the next sequence, so the game itself clears it during the setup calls; clearing
  it in the hook is belt and braces.
- **The same changed recipe gave two different looks in two runs**: a white hoodie in run 2, a
  white tank top in run 3. The original recipe gave the same black hoodie in both runs. So a part
  value the item database does not hold for that colour is resolved to something run-dependent [I:
  colour 0 of that row probably does not exist]. Online this would put two different looks on the
  two PCs (cosmetic, but visible), so step 2 must validate every recipe dword against the item
  database (`djv2.sod`) and replace unknown values with -1 (default) before injecting.
- Recipe dword 12 is the top (hoodie) [V by the change].

### 4.3 The save area: a real problem, found and fixed [V]

- Run 2 (no unlink): after each match the summary's reward step (`Game.UpdateMatchRewardsPoints`,
  then `MemCard.Save(battle/rewardun.swf)`) **wrote profile 15 to disk** as the user ID
  `AW5J3555` (`UDATA/45410049/0C6F8520AAF5/AW5J3555` rewritten twice, now holding the created
  fighter; the reward step had also changed the dword at `+0x110`, the sixth base stat, from 6 to
  50 [V]; why [U], but a linked copy would drift from the sender's record match by match). The save directory is derived from the name, so online a
  remote player's record would create a user ID named after them on the receiving PC, or overwrite a
  local user of the same name.
- Run 3 (hook unlinks the pad before the reward step): the same file is byte-identical before and
  after; only `Options` changes (it changes in stock matches too [I]) and the partition images'
  times. Measured once to the end (match 1); match 2 of run 3 stopped on the summary with the known
  "summary takes no pad" race (fixed on the build-32 hotfix branch, not in this base), so it never
  reached the reward step.
- The summary still shows the name (it reads the setup's name pointer); the reward step finds no
  profile for the pad, as in every automatch today.

### 4.4 What was not measured [U]

- Determinism of the build beyond appearance: the build path reads the global generator 0x33DB5C
  only for jewellery sparkle (study, [I]); not exercised (the fighter had no jewellery). The 87
  indirect calls on the build path were not followed.
- Two copies (lockstep) with a created fighter on one side: step 2.
- Created fighters on both pads at once (two holders, two spare slots): expected to work the same
  per port [I].
- Rematch: `Game.Rematch` keeps the setup; whether `holder+1` is cleared there [U] (same fighters, so
  harmless).

## 5. Steps 2-4 as built (build 37 candidate)

**Protocol** (`docs/netplay-protocol.md`, "Created fighters"; `server/relay/protocol_created.go`,
`created.go`): the 300-byte record (version, the 0x127-byte payload of section 2, CRC-32) goes up
with `FIGHTER` (0x26), comes back as `RECORD` slot 0xFE (the relay's copy), and reaches the other
room members as `RECORD` (0x27) on upload, on joining and right before `START`; `RECGET` (0x28)
asks again. `START` gets a trailer naming, per created fighter, the slot and the CRC of the
record, so every PC injects the same bytes. `READY` 99 plays the record only with the switch on
and a kept record (otherwise Doc, as for any fighter without a database record); King of the Hill
and ranked stay roster-only. (Build 76: King of the Hill and FFA rotation rooms play records too for
clients with `CAPS` bit 19; the hill's START and WATCH carry the trailer, the records go to the
watchers as well, and every PC that runs the fight, the live watchers included, injects them as
here. Crew battles and ranked stay roster-only. FFA rotation fights have no CPU fill, so a record
always sits on a pad port. Tests: `dj.py scenario online --mode koth --players 3 --matches 3 --created
--fighters 99,22,9 --cp-records <dump>,,` and the same with `--mode ffarot --matches 2`: the created
fighter in every fight, the live watchers running it, checksums equal.)

**Server switch**: `CAPS` bit 2. The relay answers it while the file `created-fighters-allowed`
exists in its updates folder (read at every request; `-created` forces it on for tests), like
`rollback-allowed`. Off: no upload is kept, 99 plays Doc, the clients offer no created fighter.

**Validation and clamp** (`cp_record_sanitize`, `src/hooks/created_fighter.c`, identical on every
PC, the sender included): sealed (version, CRC); name 1..16 characters (8 before build 39), the
rest of the field zero, non-printable ones become `?`; archetype 86..141, created flag 1, first style 0..4 (else the record is refused: Doc); other
styles 0..4 or 0xFF; voice 1..6 (else 1); **base stats at most 50** [V: the gym's cost table at
0x2DBB70 has ten tiers of five, `sub_0004EB60`], **bonus stats 0..38** [I: with base 50 that is
the Battle attribute screen's 100 %, which shows `stat * 3.333`, `sub_0004A3D0`]; the four move
keys are Blazins and must be rows of the Blazin table (table 6, colour 0, rows 0..81, whatever this
PC's djv2.sod holds; build 72, before which a key of any table passed), else the fresh-fighter move
0x06000033; recipe parts must be keys the game's database has (`(table<<24)|(colour<<16)|row`: a
table of djv2.sod, a row below its record count, colour below 16 [I]), else the default part (-1);
the twelve body/face values inside what the create menu writes (`LOOK_RANGE`: skin tone 0..5, height
67..79, values 2 and 4 always 3, the others 1..8; anything else stopped the fight at load,
`sub_00098EE0`), else a default. The relay checks the shape (size, version, CRC, name,
archetype, first style, flag), the stat limits (build 46) and, since build 74, the parts' ranges: move keys
in the Blazin table, body values inside the same ranges, parts -1 or a table below 64 and a colour below 16
(`server/relay/record_stats.go`, `RecordPartsRefused`; it has no djv2.sod, so not the rows).

**The database the check reads (build 74).** djv2.sod (table sizes) and fighter.xml (archetype names, for
display only) are opened the way the game-file print opens them (`netplay_open_fight_file`: a language
mod's rebuilt copy, then the override folder's, then the dump's); both files are in the print
(`k_fight_files`). Before build 74 the check skipped the language redirect, so two PCs with one print could
read different copies. A print mismatch is only a warning (a toast; the content print of build 73 covers
community packs and blocks), so PCs with different databases can still meet; they then differ in the fight
itself as well, not only in this clamp.

**No cap on the base stats' sum (build 74 check).** A Story run can buy 50 in all five trained stats:
- the gym (`sub_0004EB60`) charges, per point, `cost[base / 5]` development points (profile `+0x28`)
  from the table at 0x2DBB70: 5, 25, 50, 100, 225, 500, 1000, 1500, 2500, 5000 [V]. 0 -> 50 costs
  54,525; all five stats 272,625;
- the match rewards (`sub_00015B80`) add a bounty row's development points (djv2.sod table 8, 175 rows,
  field `0x3CB71621`) times 0.75 / 1.0 / 1.25 by the Story difficulty (`+0x5E` = 0 / 1 / 2) [V]; cash is
  field `0xC392EC0D` (profile `+0x20`). The rows hold 313,700 points in all (392,125 on hard; e.g.
  `Crow_Bounty` 25,000, `357HighStakes_Doc_Bounty` 10,000) [V];
- so five stats at 50 need 87 % of all bounties on normal, 70 % on hard. Whether every bounty falls in
  one run (story branches) is [U], but the margin makes 5 x 50 reachable; the sixth base stat is not
  bought (`sub_00014C20` recomputes it, up to 50). The client and relay keep only the 50-a-stat limit.

**The player's own records** (`cp_local_list`, `cp_local_record`): every user ID save in
`<data>/save/UserData/45410049/*/` (0x5990 bytes: a 0x80-byte header, then the profile) whose
created flag is set and whose record passes the check, newest first, at most 8 (`CP_LOCAL_MAX`),
each with its name, its save (`<user ID folder>/<file>`) and the save's time; read at every hub
session, so a fighter made meanwhile shows up. The record uploaded is the player's pick: the save
the string setting `online.created` names, the newest when it is empty or that save is gone. A
pick in the fighter select (`netplay_created_pick`) writes the setting and uploads the new record
with `FIGHTER` in place of the one the relay keeps (still one record per player; the relay is
unchanged). Until the relay acknowledges it, the cards stay available and the record it kept
before is held, so a `START` that still names the old CRC plays the old record on every PC.
Tests: `RECOMP_CP_RECORD=<dump or save>[;<dump or save>...]` replaces the list (in that order),
`RECOMP_CP_PICK=<index>` the pick, `RECOMP_TEST_CP_REPICK=<index>` picks another once the relay
keeps the first (the test autostart, as the fighter select does); `dj.py scenario online
--cp-records "a;b;c,d" --cp-pick 2,`. `RECOMP_TEST_CP_DROP=1` drops the other members' records until
the first `START` (the `START` then waits and fetches them with `RECGET`), `=2` drops every one (the
wait gives up after 10 s and the PC leaves the match), `=3` also sends none of this PC's data from the
first `START` on (the other PC hears nothing from it), e.g. `--copy-env 0:RECOMP_TEST_CP_DROP=2`.

**A PC that leaves at its START** (F9 reports f899b3/0ee740, build 61, a Window Match of two created
fighters): one PC waited for the other's record, the room said that player had left, and it never set
the match up, while the other PC loaded and stood at the fight's first steps waiting for entries that
never came (`START_LIMIT_MS`, 90 s, with no picture). Since then the waiting PC ends the hub match as
soon as the room says a player left (not after the 10 s of asking), and a PC at the first steps gives up
after `STALL_LIMIT_MS` on a player it has heard nothing from since the `START` (no `P_RTT`, which a PC
in the match sends every 100 ms from the `START` on, and no entries).

**Injection** (`created_fighter_inject`, from the automatch sequence for each slot whose START
fighter is 99): the record into the highest profile slot without a loaded user ID, the pad linked
to it, the pad's holder marked unbuilt, ControllerSetup with 99. The pads are unlinked before
`Game.UpdateMatchRewardsPoints`, `MemCard.Save/QuerySave`, `Game.Quit`, `Game.StartBattleMode`
(the reward save of section 4.3) and linked again on `Game.Rematch()`. A CPU fill never plays 99
(it draws from the roster, which has no 99).

**Borrowed slots** (build 62 hotfix). The Select User ID screens (Story's `options/userID`,
Battle's `options/battleID`, both via `MemCard.ChooseMCDevice`) load up to 16 user IDs into the 16
slots; a player with 16 or more saves who visited one of them had no empty slot, and every online
created fighter played Doc (`[CREATED] no spare profile slot`, F9 ce0bd3 and 06d379: 19 and 20 saves, Story's
current profile 10 and 2). Then the inject borrows a slot: the highest that is not the current profile
(`MEM32(GS+4)+0x5AC7C`, -1 none), not one a pad leads to (`GS+0x1ABD[pad]`) and not taken in the
sequence. Its 0x5950 bytes are kept on the host, the slot gets the game's own defaults for that index
(taken once at boot, before any user ID loads) plus the record, so its bytes equal those of an empty
slot on another PC (rest hash B82A5D2C / C47C0495 for slots 15 / 14 in both cases), and the original
bytes go back at `Game.UpdateMatchRewardsPoints` (after `Game.GetMatchSummary`, which still names the
fighter), any `MemCard.*` call, `Game.Quit`, `Game.StartBattleMode`, `Game.StartMainMenu`, the main
menu, `battle/cmtype`, a Story screen or the next sequence; `Game.Rematch()` borrows it again.
`MemCard.Save` (`sub_00052B60`) writes the current profile outside battle mode and each pad's linked
profile in battle mode (`sub_0001E810` reads `GS+0x1ABD[pad]`); a borrowed slot is neither, its pad
link is removed at phase 3, and its bytes are back before the reward step's save. Test:
`RECOMP_TEST_CP_LOAD_USERS=1` loads the save's user IDs at the first main menu (the room's match
waits for it); `RECOMP_TEST_CP_NO_BORROW=1` gives the old behaviour. With 20 user ID saves per copy:
before, Doc on both pads; after, the created fighters in 2/2 matches and a 2-match rematch, checksums
equal, and all 60 user ID files byte-identical after the run (only `Options` written).

**UI** (`online_screen.cpp`): the fighter grid shows the player's created fighters first, one
silhouette card each, newest first (the fighter's name on an orange band, a small YOURS tag; the
large card names the fighter, its styles from the archetype's fighter.xml letters: B
streetfighting, K kickboxing, S submissions, W wrestling, M martial arts [I], and the save's
time), while the relay keeps a record of the player; the cursor opens on the picked one. Room
cards show a created fighter's name and styles; gallery pages `grid-created` (three sample
fighters when the PC has none), `grid-created-pick` (the second picked) and `room-created`. `netplay_slot_created(slot, ...)` gives the versus
screen the same name and styles.

**Online names** (build 39, owner's request, 2026-11-01): the user ID is at most 8 characters (the
game's own entry), so a player may give each created fighter an online name of up to 16 printable
ASCII characters (as long as the longest stock name, "Ghostface Killah"). Only the record carries
it, in its 0x20-byte name field; the Story save keeps its user ID (nothing writes the record back:
the injected copy lives in a spare profile slot whose pad is unlinked before the reward step, 4.3).
Set on the fighter grid: Y on a created fighter's card opens ONLINE NAME, sixteen boxes typed on
the keyboard or stepped with up and down (letters, digits, space and `. - _ ' ! ? &`; typing takes
any printable ASCII), X clears (the user ID again), A saves. Kept per save in the string setting
`online.created_names` (`<save key>=<name>` entries separated by `;`, `% ; =` as `%25 %3B %3D`;
`RECOMP_CP_NAMES` overrides it for tests); `cp_local_list` puts the name into each entry's record
(`CpLocal.name` the online name, `.user_id` the save's), so the upload, the cards and the injection
all use it; renaming the picked fighter uploads the new record at once. Every PC cuts a longer
name to 16 (`CP_NAME_MAX`), and the relay refuses one longer than 16 (`MaxRecordName`), so no PC
ever reads a different name. A relay older than build 39 refuses names of 9..16 characters (the
upload is acknowledged empty and the player plays without a created fighter), so the relays are
updated before the build goes out. Gallery pages `name-created`, `grid-created-long`,
`room-created-long`, `versus-created-long` show the entry and 16-character names
(`WWWWWWWWWWWWWWWW`, the widest, and "Brooklyn Bruiser").

**Two more things the tests found** (both fixed):

- *A crash after the knockout with two created fighters* (`sub_000BE3D0` from `sub_00014C20`, via
  `sub_00064ED0` / `sub_00065FD0` / `sub_0001E1B0` / `sub_00079190`, the screen loader's worker):
  the game's post-fight reward pass walks every slot's profile (Story rewards; it is also what
  raised the sixth base stat from 6 to 50 in section 4.3) and does database lookups with the
  profile's other fields. So the pads are unlinked once the match is finished (phase word
  `0x3B8F30` = 3, checked each step by `created_fighter_on_step`; simulated state, so every PC
  unlinks at the same step), and before the reward step's front-end calls. `Game.Rematch()` links
  them again; the rematch's fight and summary ran clean (offline check, below). A first version
  unlinked as soon as the looks were built; that did not change the desync below.
- *Rollback*: a rollback at step 4 of a created-fighter match crashed in `sub_0008BE60` (the
  runtime-built looks are outside what a rollback restores). A match whose START names a record now
  plays in lockstep on every PC (`match_has_created`, decided from the START, so the input delay and
  the decision agree); the log says "rollback off for this match: a created fighter plays".
  Since build 45 they roll back too (rollback-plan-2026-11.md, fifth round): the pose pass runs in re-runs, EAGL's dynamic vertex buffers stay live, and P_RTT byte 14 keeps a room with an older build in lockstep.

**Tests** (first on build 35 base c470302, then rebased onto e1866fe; `tools/defjam-mcp/dj.py scenario online` with
`--created --cp-records`; two copies, local relay, knockout at step 600; the save area of each
copy's root hashed before and after, cache partitions left out):

| Run | Matches | Result |
|---|---|---|
| created (AW5J3555) vs stock (Doc), lockstep | 2 | all played to the summary, checksums equal (10/20 compared), the remote PC shows the same look |
| created vs created (AW5J3555 vs CPTWO: other name, base stat, jacket colour) | 5 | 5/5, checksums equal, both PCs render the same two looks; (before the early unlink: a crash after the first knockout) |
| created vs created, both copies with rollback on | 3 | 3/3 in lockstep (created-fighter rule), checksums equal; see the open desync below |
| stock vs stock, rollback on (baseline) | 2 | match 1 fine; match 2 never started (room flow; not investigated here) |
| stock vs stock, lockstep (regression) | 3 | 3/3, checksums equal |
| offline Rematch (RECOMP_TEST_CP, one PC) | 2 | Rematch relinks, the created fighter fights the rematch, both summaries reached, no crash |

Save area in every run: only `UserData/45410049/1A3F1B2E4ADD/Options` changed on each copy, as in
the stock baseline (the reward step saves the options); no user ID save was written or created.
The scripted online rematch of `dj.py --rematch` did not reach the Rematch choice (the fight's
button mashing chose Quit), so the online rematch is covered by the offline check only.

**Open: a lockstep desync that only created fighters cause (build 36 base e1866fe).** Over about
35 two-copy matches with a created fighter on at least one side, 8 desynced (several runs of 3
matches each; a desync ends the run): created vs created and created vs stock, at drawn venues and
at Crow's Office (26), first seen at checks from step 60 to step 600. Stock vs stock under the same
harness: 0 desyncs in 26 matches (21 of them at venue 26). Every report: the two PCs' fighter
positions (`+0x44`, `+0x4C`, `+0x54` of the fight record) differ by 1 to 150 float ulps, both
fighters, with the generators, the crowd and the time scale equal. Ruled out: the pads' link to
the profiles during the fight (unlinked early or kept to the end: same rate), audio timing (both
copies muted: 3 of 4 runs desynced), rollback (these matches play in lockstep), the HD pack (with
and without). Not yet looked at: something in the created fighter's runtime-built model or its
per-frame update that the simulation reads (collision or hit volumes from the composed skeleton),
an x87 control-word change on the game thread by the created-player code (the lifter's
`g_fp_control_word` is per thread, but a render-frame path that sets it between steps would make
the step's rounding depend on frame timing). Until this is fixed the server switch stays off.
**After build 38: both causes found and fixed (each PC picked its own intro clip for a created fighter; the step read a pose the render had made at each PC's frame timing), section 7.**

**KOTH note** (not about created fighters): `dj.py scenario online --mode koth --players 3
--matches 4` stops on this base and on e1866fe alone (checked by building e1866fe without this
branch): the king's next fight never starts on its PC ("Match found ... starts by itself" on
`battle/cmtype`), the third copy gives up at step 3. Also, a stock match with rollback on at venue
26 crashed (`RIP 0x1408203D2`) once; rollback is off by default.

Screenshots (local only): `logs/dj/20261028-143000-online/fight-m1-copy1.png` (AW5J3555 on the
other PC), `logs/dj/20261028-143601-online/fight-m1-copy0/1.png` (created vs created, same on both),
the gallery pages `grid-created`, `room-created`, `versus-created`.

## 6. Plan for steps 2-4 (as written after step 1)

**Step 2, protocol and validation (about 1.5 days).** Room/quick join carries an optional
"created fighter" record (0x127 bytes + version + CRC) from the player's chosen user ID; the relay
stores it with the player and sends it to the room with the match start (same message that carries
fighter ids), size-capped, no interpretation. Each client: validate (name 1..8 printable chars;
archetype in fighter.xml's created range 86..141; style bytes known or 0xFF; voice 1..6; flag 1;
recipe dwords present in `djv2.sod` for that table/row/colour, else -1; options bytes in range),
**clamp stats** (base stats to the Story maximum, bonus to its range [U: maximum values to read
from the Story stat screens / gym code]), then inject into slot 15 (14, 13, 12 for further remote
players) before ControllerSetup with fighter 99, and unlink before the reward step as the hook
does. The record and the slot assignment must be identical on all PCs (lockstep): the stats feed
the simulation, so every PC uses the clamped record, the sender's own PC included. The local
player's own created fighter goes through the same injection path (not their live profile), so
the reward step never writes their Story save either.

**Step 3, UI (about 1 day).** In the room screens of our glass look: "Fighter: Created
(AW5J3555)" as a choice beside the roster when the signed-in player has a user ID with a created
fighter (read from the save, not from the game's profile slots, which are empty until chosen);
show the remote created fighter's name and style on the versus screen (no portrait: the summary
also shows none). Picking the user ID needs a small list of the save's user IDs.

**Step 4, cleanup between matches (half a day).** Unlink before rewards (done in the hook);
clear the spare slots' flag/name after the room ends; clear `holder+1` before each injection;
make sure a CPU fill never gets fighter 99; test two copies with 5 matches in a row, a rematch,
and a mix of created and stock fighters, with the save area compared before and after.


## 7. The build-38 desync: each PC picked its own intro clip (found 2026-11-01)

Live on build 38 a created fighter desynced practically every match between two players' PCs
(F9 reports de5a11, 6e7462: created vs stock and created vs created, first at steps 60..1920,
positions apart by 1..20 ulps). Two copies on one PC with the same record on both sides stayed in
sync; with two **different** records (AW5J3555 vs CPTWO) 2 of 7 matches desynced (online-names
agent, 2026-11-01), and 1 of 2 in the run below.

**Measurement** (two copies, `dj.py scenario online --created --fighters 99,99 --cp-records aw,cptwo
--fast-ko 2400 --bot 60 --env RECOMP_NETPLAY_STEPLOG=1`, `logs/dj/20261101-223218-online`, the
per-step dumps `logs/desync-8CADCDF7-p1/p2.bin`): match 1 in sync (40 checks), match 2 desynced at
step 120. In the dumps the fighter records are equal at step 1; the weapon manager (slot 2, a
loose object's matrix and velocity) already differs at step 1, fighter 0's joints (`+0xDC..`) by
up to 0.2 units at step 2, the checksummed positions by ulps later. The copies had loaded
different intro speech for the created fighters: `speech/streams/intro/537i2.asf` and `537i3` on
one, `537i4` and `537i1` on the other (match 2: `537i3`/`537i2` against `537i5`/`537i4`); stock
fighters load their single `%03d.asf` (`025.asf`, `002.asf`) on both. The profile slots' bytes
outside the record (hashed at the injection, `[CREATED] profile slot N before the record`) were
identical on both copies (725 bytes not zero, the game's defaults), so hypothesis 1 (stale profile
data) is not what parted this run.

**Cause** [V]: `sub_00035ED0` (from `sub_0003E170`, the match load) picks, per slot, which of five
intro clips a created fighter plays (`0x33E9E8 + 4*slot`, `rand % 5`, never the last one again),
and the victory clip (`0x340370`), with draws from the global generator `0x33DB5C` (seeded from
the wall clock at boot, drawn at host timing; online the crowd draws from its own copy,
`crowd-lockstep-reset.md`). `sub_00087AF0` uses the value when a fighter with a fighter.xml id of
87 or more starts its intro (`sub_00035F40(slot)` into the clip index `+0xD4`) and at the victory
(`sub_00035F50`); the speech loader `sub_00038440` names `%03di%d.asf` with the same value. Stock
fighters have one clip. So every PC played its own intro, and the intro skip of 1aa620b (every PC
skips at the first update the title allows) still left the fighters in different poses.

**Fix** (`intro_variants`, `src/hooks/netplay.c`): in a lockstep match every PC writes the five
values, made from the match's number, at the start of every game update (`netplay_on_update`), so
the reads at the intro and at the victory see the same values. No protocol or relay change.
With it, both copies load the same intro speech (`537i3`/`537i4` on both, `logs/dj/20261102-030603-online`)
and the log shows `created fighters' clips: this PC picked .. every PC plays ..` once per match.

**Not enough: a second, frame-timing cause (fixed below).** The same two-copy test with the fix still
desynced 2 of 6 matches (steps 720 and 180, `20261102-030603-online`). Measured since:

| Run (`logs/dj/`) | Setup | Result |
|---|---|---|
| `20261102-033528-online` | created vs created, copy 1 unpaced (`--copy-env 1:RECOMP_FLIP_HZ=0 --copy-env 1:RECOMP_PRESENT_VSYNC=0`), KO 1200 | **4 of 4 desynced** (steps 300, 300, 120, 660) |
| `20261102-034555-online` | stock vs stock, the same unpaced copy 1, KO 1200 | 4 of 4 in sync, 90 checks |
| `20261102-044435-online` | as the first row, intros played to the end (`RECOMP_NETPLAY_INTROS=play`) | 4 of 4 desynced |
| `20261102-044036-online` | as the first row, KO 900, per-step dumps | 3 of 4 desynced |

So a created fighter's simulation depends on the PC's frame pacing (two players' PCs always differ:
refresh rate, vsync, load times), and the intro skip is not what carries it. In the per-step dumps
(`RECOMP_NETPLAY_STEPLOG=1`) the fighter records are equal at step 1 and then:
- often at step 2, one created fighter's 20 joint positions (`+0xDC..`, written by `sub_001A7610`
  from the model, `sub_000445A0` -> `sub_0009EC10`) differ by up to 1.8 units, while its position,
  rotation and animation clock (`+0x44`, `+0x50`, `+0x9C..`) are equal; they are equal again two
  steps later. The joints of step 1 come from a pose the model last evaluated before the fight,
  at the PC's own frame timing;
- at step 6 (the first stance clip restarts at step 5, clock 1.2 -> 2.4) the same fighter's joints
  differ by 1..4 ulps with every input in the record equal; from there it spreads into the
  positions. That is history inside the created fighter's model (a blend source pose or similar)
  carried over from the pre-fight frames.
- A created fighter's model (the 0xAD20 `CP-Fighter` object of the pad's holder, vtable
  0x298B18) has `+0xABB4` bit 0 set, so every model call (`sub_0009E4A0`, `sub_0009EC10`, ...) uses
  the skeleton at `*(+0x9D0)` (= object + 0x9F0) instead of the one at +0x30. The object itself
  was byte-equal on both copies at steps 1-2 apart from heap pointers and two frame counters
  (`+0x9D4`, `+0x9E8`); the buffers behind its pointers sit at different heap addresses on the two
  copies (asynchronous part loading), so a plain pointer-following diff is mostly noise. Which
  buffer holds the carried pose [U].
- Ruled out: the x87 control word (0x023F at every step start on both copies, now logged once a
  match), the profile slot's bytes outside the record (identical), the intro clip choice (fixed above),
  the venue weapons (they differ at step 1 in synced stock matches too; a separate, harmless-so-far
  gap in the weapon hold).

**Second cause** [V]: the created model's animation controller (object + 0x8B0) poses that
skeleton in its virtual method `sub_00097F90` (the animation sample `sub_000230A0`, the world matrices
`sub_00024070`, the attachments `sub_000252A0`), and only the render traversal calls it, once per
drawn frame. Found with a hardware write watch on a field of the skeleton (`RECOMP_WATCH_WRITE` on
object + 0xC60, `logs/dj/20261102-061052-online`): of 21403 writes, the 170 made in the fight step
came from the model update (`sub_0009E4A0` -> `sub_000A9470`, one a step), the rest from
`sub_00097F90`'s chain under the frame loop. The step's joint read (`sub_001A7610` ->
`sub_0009EC10`) then took whatever pose the last drawn frame had left: one PC that drew a frame
between two steps and another that did not read different joints.

**Fix** (`cp_pose_in_step`, `src/hooks/netplay.c`; `created_fighter_model` in
`created_fighter.c`): in a lockstep fight every PC calls `sub_00097F90` for each created fighter's
controller at the start of every step (`netplay_on_step`), so the step reads a pose made from the
simulation alone. The render's own calls still run: skipping them during the fight (tried first)
kept the copies in sync but hid the fighters on screen. `RECOMP_NETPLAY_CP_EVAL=game` (tests) turns
it off. No protocol or relay change.

| Run (`logs/dj/`) | Setup | Result |
|---|---|---|
| `20261102-061457-online` | first row of the table above, render calls skipped | 4 of 4 in sync, 90 checks; fighters not drawn |
| `20261102-062044-online` | first row of the table above, the fix as shipped | **4 of 4 in sync**, 90 checks; fighters drawn |
| `20261102-063909-online` | the same, no fast knockout (`--fast-ko 0 --bot 60`), long fights | **1510 checks, all equal** over 5 matches (stopped by the run's time limit) |
| `20261102-071925-online` | created (AW5J3555) vs stock (22), copy 1 unpaced, KO 1200 | 3 of 3 in sync, 70 checks |
| `20261102-071649-online` | stock vs stock, copy 1 unpaced, KO 1200 | 3 of 3 in sync, 60 checks |

## 8. Created fighters in the offline towers (ticket #330)

A tower climb stored a created climber only as fighter 99, and every offline slot of 99 took the player's one pick
(`cp_local_record`). In the community Team Tower player 2's pick replaced player 1's, so both pads played the same
fighter (reproduced: `[CREATED] slot 0 pad 0 plays` and `slot 1 pad 1 plays` with one name), and a climb resumed
after another pick, the solo one too, went on with the new pick.

Now a climb names each climber's save: `TowerRun.cp[2]` (`towers_rules.h`), the key `<folder>/<file>` and the
record's CRC, in the run file as `cp1`/`cp1_crc` and `cp2`/`cp2_crc`. At each floor `arm_created` (`towers.c`) looks the
fighter up (`cp_local_kept`: the save by its key, so a fighter changed in Story plays as it is now; else the same
record in a save that moved) and hands the record to automatch with the request (`AutoMatch.cp`, `cp_rec`; never read
online). A fighter whose save is gone is played by 55, and the climb's card says so. A run file without the fields
plays the pick, as before. Player 2's pick stays in the climb: it is neither remembered nor sent to the relay.
The service gets the same fields as before. Test: `dj.py scenario towerscreated --fixture DIR`.
