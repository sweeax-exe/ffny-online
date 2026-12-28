# New fighters with their own moves (stage 1: swapped throws)

Date 2026-12-20. Branch `feat/fighter-moveset`. A community fighter may swap any of its twenty grab moves for a throw
of any stock fighter. Offline only for now. Tags: **[V]** measured in a run or checked over the data, **[I]** inferred,
**[U]** open. Builds on `new-fighter-gameplay.md`.

## 1. The data

* `motion/main_all.dat` (the game's move data, loaded once; pointer at `0x349760`): `WAZA` (826 records of 32 bytes),
  `FZUI` (2088 hit rows of 39 bytes), `NAME`, the same three for the Blazins, then per character index (coreID - 1,
  141 of them) `WPAR` (64 bytes: styles and the like) and `WWAZ` (the move list: 130 entries of three u16 by move id).
* A list entry: word 0 = the record (bits 0..11) and the finishing flag `0x8000` (`0xFFFF`: no move), word 1 = the place
  of its animation in the fighter's own bank, word 2 = its first hit row.
* `motion/wres_all.viv` holds a bank per coreID (`wresNNN.mnl/.ord/.orl`): a name list and an EAGL object with five
  tracks per name (`_d _f _h _s _t`). Throws are pairs (`_A` attacker, `_B` victim), both in the attacker's bank.
* `sub_001B4930` starts a move: motion = slot * 1000 + place, so a bank holds fewer than 1000 animations.
  `sub_001A7F30` finds a playing animation's hit rows by walking the list in move id order and comparing places, so
  **places must rise with the move ids** [V, all 141 lists]. An animation cannot simply be added at a bank's end; list
  and bank are laid out again together.
* **An animation's name means the same animation in every bank**: 520 throw animations compared over all 141 banks,
  none differs [V]. `audio/animtags.dat` finds an animation's sounds by this name, so a moved animation keeps its name.

## 2. Which moves may be swapped

Move ids 1..20 are the throws: quick grab + punch (1..5), quick grab + kick (6..10), strong grab + punch (11..15),
strong grab + kick (16..20), each with no direction, right, left, up, down. The stock lists use the same records
across all four groups (46 records are on both punch and kick of the quick grab, 50 on both of the strong one, 8 to 21
between quick and strong), so the twenty are one kind. 156 different throws exist, 43 of them without a name.

* The finishing flag belongs to the button, not the throw: no stock quick grab has it, so a swapped throw takes the
  flag of the entry it replaces.
* Which groups a fighter has depends on its styles (`sub_001D1D00` picks the group from a style table); many stock
  fighters have no strong grab + punch. A button without a move stays without one.
* Not offered yet: strikes (54..99), running, wall, crowd and ground moves. Their lists share records the same way, so
  the same recipe should carry them [I]; which input each id is, and that each group starts cleanly, is to be tested.

## 3. How it works

* **Pack**: the new-fighter op has an optional `"moves": {"version": 1, "swap": {"16": [60, 11]}}` (move id 16 becomes
  move 11 of coreID 60). Numbers only; the player's own files give the moves. Older launchers refuse the op.
* **Composer** (`setup/ffnycontent/moveset.py`, shared with FFNY Studio): reads the player's list and banks, builds the
  fighter's own list and a bank that holds exactly its animations, and writes `motion/ownmoves.dat` (the lists) and
  `motion/wres_own.viv` (banks `wres1000` and up, about 0.7 MB a fighter). Base: the template's coreID, or the style
  combination's.
* **Game** (`src/hooks/fighter_moves.c`): a slot plays the list of its character index, which a new fighter shares with
  its template. The 141 descriptors at `0x3B8648` cannot grow, so the slot borrows one of the game's unused test
  characters (index 76 + slot): at the match set-up (`sub_001A4D90_enter`) the own list, parameters and body height go
  there and the set-up's index is changed; the next set-up puts the originals back. `sub_000A02E0` (loads a slot's bank)
  then gets the own bank's number and archive.
* Online the template's moves are played (`netplay_active`), the same on every PC. Both files are in the game-files
  print (`fight_files` in `netplay.c`), so players with different ones cannot meet once that limit is lifted.
* 8-Way: a slot that copies one of the first four (no fighter of its own) shares its animation bank and follows its
  character index; a fighter of slots 4..7 of its own plays its template's moves.
* Needs game build 131. Builds up to 130 leave such a pack out of the game and say so (their `op_problems` does not
  know "moves" and "motions"), and FFNY Studio asks for the update before it puts one in.

## 4. Runs

Test fighter "Own Moves" (Doc's body, place 101) against Magic, The Foundation, offline, both with scripted pads
(`RECOMP_TEST_INPUT`, `RECOMP_TEST_MOVES_CLOSE`, `RECOMP_MOVES_TRACE=1`). Doc's own records: 1 = 421, 4 = 365,
11 = 437.

| Run (`logs/dj/`) | Swaps | Result [V] |
|---|---|---|
| `20261220-202256-offline` | move 1 = Doc's own move 8 (same bank) | move 1 played record 404 HITTIN' SWITCHES instead of 421 |
| `20261220-202516-offline` | moves 1 and 16 from Bonecrusher's bank | 347 STANKIN' PUNCH and 467 LAST RITES, both throws on screen |
| `20261220-202748-offline` | move 2 from Crazy Legs (core 18) | 386 SWINGSET SLAM, Magic 304.0 to 274.1 |
| `20261220-203102-offline` | moves 6 and 11 from cores 60/11 | 376 RUFF E NUFF, 461 CRUZ CONTROL (Magic 295.0 to 251.7), K.O., summary |
| `20261220-202925-offline` (stock control) | none (Doc himself) | records 365 and 437, as the stock list |
| `20261220-204414-offline` | 11 swaps, pack composed by FFNY Studio's own code | strong grab + right = 498 GHOST RIDAH from core 11, a hold of five hits |
| `20261220-204216-offline` | the same fighter on both sides (two own lists, indices 76 and 77, one bank) | 3000 steps of bot fight, throws 1, 6, 8, 10 as composed, no fault |

Pad right is screen right: Magic (slot 1, facing left) pressing right + punch after the grab played move 2
(`20261220-204414`, slot 1). The game's first-time help cards ("WEAPON") hold a fight until A; test runs set
`RECOMP_TEST_HELP_CARDS_SEEN=1`.

Checks over the data: all 141 stock lists rebuilt without a swap keep every record, animation name and hit row, and the
track data of 16 sampled banks is the same; rebuilt banks are at most 1.12 times the stock size. Unused test characters
(cores 77..80, 82) name places beyond their banks and are the only ones with missing moves.

## 5. Open

* Online: the account service does not know the op's `moves`; FFNY Studio does not submit such a fighter.
* CPU fighters, Tag and Free for All with several own lists at once, and long soaks are not tested.
* Skins ignore an op's moves.
