# Arithmetic on arm64 against x86-64

Two computers can only play the same fight if every calculation gives the same bits. Windows and Linux on x86-64 do
(`linux-online-port.md`). A Mac has another processor, so each way arm64 may calculate differently was looked at, and is
checked by two tests: a **fingerprint** that needs no game, and the **test fight** that does.

## Where arm64 differs, and what holds it

| Difference | Where it would show | What holds it |
|---|---|---|
| A multiplication and an addition joined into one rounding | any `a * b + c` | `-ffp-contract=off` for the game and the toolkit; class `multiply-add` |
| Float to integer out of range, or NaN (x86: 0x80000000; arm64: the nearest value, 0) | `fist`, `cvttss2si`, `cvttps2pi` | the lift's helpers check the range first; there is no plain cast in the lifted code; class `to-integer` |
| `min`/`max` with NaN or two zeros | `minss`, `maxss`, `minps` | helpers that compare, in the order of x86; class `sse` |
| Comparing with NaN (unordered) | `fcom` and its flags, `ucomiss` | `RECOMP_FCMP`; class `compare` |
| Denormal numbers, rounding, flush to zero | everything | both start with IEEE rounding and denormals on; `recomp_detmath_fenv_guard()` puts MXCSR or FPCR back at each step |
| sin, cos, atan2, log, ... from the system's library | the AI, camera, animation | `src/detmath`, our own; class `trig` |
| The same functions in our own hooks | a fighter coming back in the arena modes, picking a target | `openworld_rules.c` took the system's `atan2f` until 2026-12-28 (a difference between Windows and Linux too), now `dm_atan2` |
| `rcpss`, `rsqrtss` (each maker's own table) | - | the game has none |
| Shifts by 32 or more | - | the count is masked as x86 does; class `integer` |
| `char` without a sign | - | signed on Apple's arm64, as on x86; class `char` |
| **The bits of a NaN** (x86 makes 0xFFC00000, arm64 0x7FC00000) | 0/0, 0 times infinity | **nothing: see below** |

## The bits of a NaN

They differ between MSVC and Clang on the same x86-64 computer already (which operand comes first), so the classes
`nan-made` and `nan-kept` are named by the check and do not fail it. What matters is whether such bits get into the fight.
Measured on 2026-12-28 in the test fight, with the processor's invalid-operation trap on:

- In 3,169 of 3,600 steps there is such an operation, and all of them are in one function, `sub_000447A0` (a rotation into an
  axis and an angle; no rotation gives 0 times infinity). Its caller `sub_00044E90` compares the result, which is on the stack,
  with constants and drops it. A comparison with NaN has the same answer on both processors.
- No word of a fighter's record is a NaN. One word in the game's data is (0x2E9268, 0xFFC00000 on Windows and Linux); nothing the
  lockstep compares holds it.

That is one fight. The file of the test fight counts these steps, so another one shows it too. If a Mac's file ever parts from the
others at a NaN, the place to change is that operation, not every operation.

## The fingerprint

    python tests/crossplatform/arith_print.py

builds `src/detmath/arith_print.c` with the game's compiler options, runs the lift's own helpers over fixed inputs and compares one
hash per class with `tests/crossplatform/arith_print.txt`. MSVC, Clang and GCC on x86-64 print the same for every class but the two
NaN ones. CI runs it on an Apple Silicon Mac.

## The test fight

Launcher, **Settings**, **Diagnostics**, **Record the test fight**. The game plays one fixed fight by itself (about two minutes with
the start), closes and opens the folder with one file, `FFNY test fight - Mac - build N.txt` (on a Mac in
`~/Library/Logs/FFNY Online`). Saves and settings are neither read nor changed. The same without the launcher:
`--no-launcher --fight-check`. Then:

    python tests/crossplatform/compare_step_hashes.py "FFNY test fight - Windows - build N.txt" "FFNY test fight - Mac - build N.txt"

`net` is what the lockstep compares online, `wide` every byte of the four fighter records without addresses in the heap. The first
step that differs is named. Both files must come from the same build.

The fight is only repeatable with the shared generator (0x39C0E0) seeded at each step, as online: effects draw it once per
picture, so its state follows the frame rate. Before that, two runs on one computer parted at step 1,547 in that generator alone.
With it, two runs on Windows and two on Linux were identical in all 3,600 steps, `net` and `wide` (build 130, 2026-12-28).

## Not covered

- The order in which other processors see two writes of one core: arm64 allows more than x86-64. The fight runs on one thread and
  the hooks use atomic operations or locks between threads; a fault here would be a crash or a hang, not a different hash.
- Rollback: off on the Mac (16 KB pages). Fights with a Mac use input delay.
