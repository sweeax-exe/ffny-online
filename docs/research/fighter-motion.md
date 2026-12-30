# New fighters with their own entrance and victory pose (stage 2)

Date 2026-12-20. Branch `feat/fighter-moveset`. A community fighter may bring its own body animation for its entrance
and its victory pose, made in Blender (or any rigged FBX / glTF / .blend). Offline only for now. Tags: **[V]** measured
in a run or checked over the data, **[I]** inferred, **[U]** open. Builds on `fighter-moveset.md` (stage 1).

## 1. Where the game keeps them

* Entrance and victory pose are camera banks in `assets/v2ta.viv`: `CI_<code>.viv` (intro) and `CE_<code>.viv`
  (extro). `IntroExtro.xml` in `assets/nis.viv` names them per model. A new fighter already gets renamed copies of its
  template's (`newfighter.model_banks`, `CI_109A` -> `CI_7A1A`) [V].
* Each holds `<ID>.o` (the body: records `<ID>_s`, the skeleton track, and `<ID>_t`, the position), `<ID>_f.o` and
  `<ID>_h.o` (face, hands: record `<ID>_p`, type 25) and the camera (`<ID>[1|2]_EYE/_TARGET.o`, types 18, 20, 21) [V].
* `<ID>_s` is a group record (type 15): +0 u16 15, +4 attribute map, +8 u16 child count, +0x0A u16 duration in ticks,
  +0x0C child pointers (evaluated last to first). The attribute map holds 30 ticks a second [V]. Doc's entrance is 111
  ticks (3.7 s), his victory pose 131 (4.4 s) [V].
* The game's curves are type 13 (keys at chosen ticks; Doc's entrance moves 36 bones with 78 keys). They write each
  bone's **local rotation, absolute, as a quaternion x, y, z, w** to float `12 * bone + 4` of the pose: frame 0 is the
  skeleton's rest rotation for root, tophip and L_hipbone [V].

## 2. How an own animation is written (`setup/ffnycontent/motion.py`)

* One type 11 curve for all 94 bones, one pose a tick: record `+0 11, +4 descriptor, +8 u16 poses, +0x0A destinations`;
  the descriptor holds per scalar (A, M, V) as float and then 16-bit steps per pose. Lane 0 adds as
  `x = f(f(f(q*M) + x) + A)`, lanes 1..3 as `x = f(f(f(q*M) + A) + x)` (float32 at every step) [V].
* The encoder chooses each step against the value the game will have added up so far (float32 emulated), so nothing
  drifts over a long animation; signs are made continuous first.
* `replace_body` appends the curve and a new group (the old header, one child, the duration of the own animation, the
  same attribute map) and points `<ID>_s` at it. The other records (position, face, hands, camera) stay [V].
* Round trip: Doc's entrance and victory pose decoded and written again read back within 7.8e-4; the banks grow from
  14 to 103 KB and from 16 to 120 KB [V].

## 3. The pack and the op

* The op: `"motions": {"version": 1, "own": ["intro", "victory"]}`. The poses: `motion/intro.ffnymot`,
  `motion/victory.ffnymot` (`FFNYMOT1`, u16 bones = 94, u16 poses, then poses x bones x 4 float32; at most 3601
  poses). The composer reads only these two names besides voice and pictures.
* Studio cuts or holds the animation to the template's length before it writes the pack (`motion.fit`), so the
  cinematic's camera and its end are the template's [I: the camera and the group's length both end it; a length of
  its own is stage 3 material].
* **Before online**: the two files must enter the fight-files fingerprint (as `motion/ownmoves.dat` did), else two
  players may see different poses. Not needed while community fighters are offline only.

## 4. From Blender to the fighter (FFNY Studio, `motionimport.py`)

* Blender (`blender_anim.py`, run headless) reads the file and samples each bone's world rotation at 30 a second.
* Each source bone is found by name (`rigmap.py`: Mixamo, Rigify, Unreal, CC, Daz ...). Per mapped bone:
  `world = D(t) * fix * W_rest`, `D = W_src(t) * W_src_rest^-1` turned from Blender's frame (+Z up, facing -Y) to the
  game's (+Y up, facing +Z), `fix` the shortest arc from the fighter's rest bone direction to the source's (A-pose rigs).
  Local = parent world^-1 * world. Unmapped bones keep their rest rotation.
* Not taken from the source: the hip's path (`_t`), the face and the hands; they stay the template's.

## 5. Runs

| Run | What | Result |
|---|---|---|
| `logs/dj/20261220-210526-offline` | every bone at rest | T-pose in entrance and victory: the own track is played [V] |
| `logs/dj/20261220-212128-offline` | Studio-made pack from two own test FBX files (Mixamo names, 19 bones mapped): entrance with the right arm pointing at the camera, victory with both arms up and pumping | both play as made, fight and K.O. normal, no crash [V] |

A first FBX run showed only a T-pose: the test file itself was wrong (it was exported while posed, so its rest pose was
bent). A file whose bones and rest pose agree carries over as made.

## 6. Open (stage 2)

* [U] Longer or shorter animations than the template's (the camera, the group length, what ends the scene).
* [U] Root motion and hip height from the source.

## 7. Stage 3: own throws

A throw (grab moves 1..20) plays one animation per fighter from the thrower's bank: `<name>_A` (thrower), `<name>_B`
(thrown). Each animation has five groups: `_s` body, `_t` the root's place, `_d` a turn, `_f` face, `_h` hands.

* `_t`: one type 20 curve, destination 8 (bone 0's last triple: the root's place). Values in the skeleton's units
  (root at rest 10.56 high; Doc's head 19.2), each fighter in its own frame: x = z = 0 at the start, +z its front.
  N04F4_A rises to 10.7 and goes 4.5 forward; N04F4_B (thrown) ends 19 behind its start, 2 high (lying) [V decode].
  Every type 20 curve of the game: one channel, block shift 3 (8 keys a block, 16-bit seeds then 8-bit steps) [V,
  113 of wres010]; 447 of them decoded and written again within 0.011 [V].
* `_d`: one type 13 curve, destination 4 (a quaternion): a turn about Y (N04F4_B up to 29 degrees) [V decode]. An own
  animation writes the identity: its turn is in `_s` (the root bone turns).
* The hit data (`FZUI`, 39 bytes, bit fields high bit first; `sub_001A38B0`) has one row per animation
  (`list[move].row + place - first`) [V code]. Its ticks count the animation's own clock (+1 a tick). Thrown rows: +0x40
  a tick shared with the thrower's row (Doc move 1: 60/60), +0x50/+0x54 a window (35..50), +0x64 the landing (38),
  +0x5C the state forced on the thrown one (51..) [V data, I meaning]. The move's length is the animation's (`_s`
  duration); the rows have no length [V code].
* **How far apart the two are belongs to the move** [V]: as a throw begins the game moves the one it is done to within
  about 18 ticks to 8.5 units in front of the thrower, face to face, when bit 0x1000 of the record's first flag word is
  set (`WAZA` bits 125..156; 135 of the 162 records on throw buttons), else to 7.0; a record that goes on from another
  throw (bits 116..118) always to 7.0 (`sub_001C44B0`, states 0x20 and 0x22) [V code]. Doc's moves 1, 3, 5 went to 7.0
  and 7 to 8.5, from 6, 9 and 12 units away (`[MOVES-AT]`, runs 20261228-221659, -223751, -234148) [V]. The records begin
  at the section + 12 + 4 x the u32 at + 8, not at + 8. `moveset.MoveLists.apart`.
* So an own throw keeps the hit data of the throw on its button and is **timed to it** (`motion.warp`): the own
  landing (the creator's mark, else the end of the thrown one's fastest fall, `motion.find_impact`) goes onto the
  row's +0x64, the end onto each animation's own length; in between evenly. Both fighters share the time map up to the
  landing.
* Pack: op `moves.own {"1": "motion/move-1.ffnymov"}`; file `FFNYMOV1` (u16 bones, u16 poses, u8 animations, u8 0,
  u16 landing tick or 0xFFFF, then per animation poses x 94 x 4 float32 and poses x 3 float32 root places, at most
  601 poses). The composer rewrites `_s`, `_t` and `_d` of the move's animations in the fighter's own bank
  (`moveset.compose`, `motion.move_tracks`); a move of the same fighter sharing those animations plays them too.
* FFNY Studio: the Animations dialog, "Own throws": one file with two animated skeletons (the one that travels further
  is the thrown one); each is read in its object's own space, its start place and heading taken away
  (`motionimport.retarget_move`); the root's place is scaled by the hips' height at rest; the source hips turn the
  whole body (root and hip).
* Game run `logs/dj/20261220-215634-offline`: own throw (made in Blender, own work) on Doc's quick grab + punch: the
  thrown one lifted over the head and slammed, damage 304 to 297.6 to 282.4, fight and K.O. normal [V].
* Before online: `motion/wres_own.viv` and `motion/ownmoves.dat` are already in the fight-files print.

## 8. Own strikes

* Pressed in a fight (Dec 20 run with `RECOMP_MOVES_TRACE`, Doc, slot 0 on the left): punch 54, punch + right 55,
  punch + left 56, kick 71, kick + right 72, kick + left 73; punch + up played 56 and punch + down 55 (kick 73/72), and
  a held button the same move [V]. With the modifier (pad bit 0x1000) held: punch 88, + right 89, + left 90, kick 91,
  + right 92, + left 93 (all 141 fighters have them; Doc's 88 is BOXCUTTER) [V]. So the five ids a group has are not
  the pad's five directions; Studio offers own animations on 54..56, 71..73, 88..90 and 91..93. What 59..62 and
  76..79 (119 and 114 fighters) are is open.
* A strike plays one animation. Its row's +0x30/+0x34 (bits 0 and 11) is the window it can hit in (Doc 54: 9..11,
  55: 16..20, 72: 20..22) [V data]; WAZA +0x08..+0x0A name the body-part spheres the hit is measured with.
* The game's strike bodies use curve types 19 and 18 (rotations only, lane 4; `sub_000F2580`, `sub_000F5BD0`):
  `motion.sample` reads them [V, unit quaternions, no jumps].
* Which limb a strike hits with: the hand or foot moving fastest to the front (+z) against the hips in the ticks up
  to the window (`motion.strike`, forward kinematics on the template skeleton). On Doc's 23 strikes the limb found
  that way and the one found with no window agree [V], and the tick found with no window is within 2 of the window
  for 21 of them.
* An own strike: one skeleton in the file; FFNY Studio finds its limb and hit tick the same way and stores the tick
  in the move file. A strike with the hand or foot of the other side than its button's is mirrored
  (`motionimport.mirror`: every bone gets its partner's turn away from the rest pose, seen in a mirror). The composer puts the own hit on the middle of the window and the end on the animation's length
  (`motion.warp`). Studio warns when a punch is put on a button that
  kicks, or the other way round (the hit is measured on the button's spheres).
* Game run `logs/dj/20261220-223737-offline`: own straight right (made in Blender, own work) on Doc's punch + right;
  three presses, three hits (304 to 295.8, 8.2 each, the first at the strike's tick 16), fight and K.O. normal [V]. `logs/dj/20261220-224154-offline`: fifteen presses a second and a half apart, fifteen hits [V]. `logs/dj/20261220-235503-offline`: the same
  straight right on the strong punch + right (modifier, move 89, Doc's window 33..36): five presses 1.5 s apart, the
  three that came after the last one had ended hit (304 to 290.6, 13.4 to 14.4 each; Doc's light punch did 8.2),
  fight and K.O. normal [V].

## 9. An own Blazin

* The Blazins are one global bank, `motion/blazin.viv`: `blazin.mnl` (164 names) and one `.ord/.orl` pair each;
  Blazin k is names 2k (the one doing it, `_A`) and 2k + 1 (the one it is done to, `_B`). `sub_00087090` loads them
  after the fighters' banks through `sub_000A0C40(set, "blazin")` (the string at 0x2A0CCC; `motion/%s.viv` at
  0x2A61FC, `%s%s.mnl` at 0x2A6220), only those whose flag `sub_001A8180` set for the four fighters' Blazin keys, into
  the global motions 709 + n. `sub_001D3800` plays 0x29D5 + 2k on the attacker and + 1 on the partner [V code].
* Their hit rows are in the second FZUI (base00's motions 0..708, then each Blazin's two): row 709 + 2k + 1 has the
  window and landing (Blazin 4, Doc's: 338..410, landing 342; both rows the same sync) [V data]. So a Blazin is timed
  as a throw is. The cameras are `motion/camera.xml` timetables keyed by the `_A` name (`sub_000AA590`), not in the bank.
* An own Blazin: two skeletons in one file (`motion/blazin.ffnymov`, the move file's format), and the recipe's
  `"blazin": {"id": k, "file": "motion/blazin.ffnymov"}`. The composer writes `motion/ownblazins.dat` ("FBZ1", the
  count, the fighters' numbers in order) and for its n-th fighter `motion/bzNNNN.viv` (NNNN = n from 0; a player's own
  fighter has a number of five digits, more than the set name has room for): the player's Blazin archive with Blazin
  k's two animations rewritten, the own landing put on the B row's and each end on that animation's own length
  (`moveset.blazin_files`, `blazin_output`). The game uses only the archives that list names, and the game-files
  print (`netplay.c`) holds each of them. The names stay the game's, so the camera and the
  damage are the Blazin's. `src/hooks/fighter_moves.c` (`fighter_moves_blazins`, as the slots' banks load in `sub_000A02E0`, before the Blazins) gives the
  loader that set name ("bz0000", as long as "blazin") when a slot's community fighter is in the list, offline
  only, and "blazin" otherwise.
* Limits: one own Blazin archive a match (the first slot's); an opponent doing the same Blazin id plays the own one too.
* FFNY Studio: "Own Blazin" in Animations, a choice of the fighter's own Blazins (its gameplay's four, else its
  template's), the import as a throw's.
* Test input (`RECOMP_TEST_INPUT`): a line may add the right stick, `<slot> <first> <last> <buttons> <x> <y>`.
  A Blazin in a test: the meter held full (`RECOMP_CHEAT_MAX_BLAZIN=everyone`; "player 1" did not take in one of
  three runs), the right stick (appeal, moves 121..124, Blazin' state 1 -> 2), grab, and the right stick again some
  40 steps after the grab: move 33 (no record, state 0x1F) is the Blazin [V].
* Game run `logs/dj/20261220-235013-offline`: Doc's template with an own Blazin on Blazin 4 (made in Blender, own
  work: lift overhead, two turns, slam, both arms up). `motion\bz0101.viv` is loaded instead of `blazin.viv`, the
  Blazin plays the own animation with the game's camera, the landing and the +50000 come on the slam, the fight goes
  on to its K.O. [V pictures]. (That build still named the archive after the fighter's number.)

## 10. Open

* Own hit timing beyond one sync point (a row of its own), the other strike ids (57/58, 59..62, 74..79).
* Where the thrown one starts relative to the thrower is the game's (not the creator's spacing).
* The face stays the base move's; the base throw's sounds (`audio/animtags.dat`, by name) play at its ticks.

## 11. Hands and face

* `_h` is two type 25 curves, destination 0 the left hand (bones 21..35), 1 the right one (42..56): a list of (tick,
  shape number 0..31). The 32 shapes of each hand, 15 finger joints each, are one file for every fighter:
  `assets/misc.viv`, `share_hp.o` ("PosePaletteBank"; per hand 32 x 15 quaternions, then the 15 bone numbers). [V decode]
  Some shapes: 3 fist, 21 loose, 2 flat, 1 spread, 20 grab, 18 wide grip, 16 tight grip, 6 point.
* No body track (`_s`) of the game moves a finger; the wrist is the hand bone and is in `_s` [V decode].
* Between two keys the game goes evenly from one shape to the other [I, not measured]. So the composer writes each shape
  a second time 4 ticks before the next one (`motion.held_hands`): a hand holds and then changes.
* The game's 16968 lists have 2 to 29 keys, never one; 16890 end on the move's last tick (length - 1), 78 end 3 to 12
  ticks before it [V data]. Own lists are written the same way: a last key on the move's last tick.
* A type 25 curve needs 20 bytes of room before it. `sub_000E60B0` plays types 25, 22 and 23 with an object that lies in
  the file itself, right before the curve (`curve - 0x14`, for 22 and 23 `- 0x18`), and the loader (`sub_000E6110`, for
  25 `sub_000EE890`) writes its vtable there [V code]. All 33936 lists of the game have the same 20 bytes there, u32 0,
  0, 25, 0, 0 [V data]. Without them the game wrote over the keys and the curve before, and the fight crashed as the
  move began (access violation in `sub_000F9680`, runs 20261228-190516 and -201155; with the room the same fight runs
  through, 20261228-210039). It took own hands and an own body together: with the hands alone other bytes lay there.
* An own move file may carry hands (header byte 13 = 1; per animation and hand a u16 count and count x (u16 tick, u16
  shape)). They are timed with the poses. A file without them keeps the replaced move's hands.
* Not possible through this track: a finger pose that is not one of the 32 shapes. A rotation curve for the finger bones
  in `_h` or `_s` has not been tried in the game [U].
* `_f` is two type 25 curves over a palette of the fighter (`V2IP_xxxA_F.o`): 15 expressions made of the jaw, the
  brows and a corner of the mouth (bones 70, 74, 76, 79). The eyes, the lids and the jaw have rotations in `_s` too
  [V decode].
* The game's own strikes do not start in the stance of the fighter using them: the same animation serves several
  fighters, and first poses are on average up to 21 degrees a joint (one joint up to 140) away from a fighter's plain
  punch (cores 3, 10, 20, 54, moves 54..93) [V data]. So the game must blend into and out of a move itself [I].
