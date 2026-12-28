# FFNY Online on Linux, step 1: the build, the online stack and the determinism check

2026-11-24, branch `feat/linux-online` (from `ffny/main` 78d6c15e, build 110), toolkit branch
`feat/linux-online` on our fork. Goal of step 1: a Linux build of the current game with FFNY Online's
online code, and a measured answer to "does a Linux build compute the same fight as the Windows build"
(the go/no-go for cross-play). Steam Deck packaging and the Windows/Linux cross-play switch are later steps.

## 1. Environment

- WSL2 on the development PC: the existing `FedoraLinux-45` distribution (its disk, `D:\wsl\FedoraLinux-45\ext4.vhdx`,
  is on D:). Toolchain from Fedora's own repositories (`dnf` transaction 4): clang/lld 22, CMake, Ninja, SDL3,
  the Vulkan loader and headers, shaderc/glslc, OpenSSL and libcurl headers, Mesa's Vulkan drivers, Go; a venv
  `~/djvenv` with pyxbe, capstone, pytest, NumPy, Pillow, cryptography. About 1 GB inside the distribution.
- Vulkan in WSL: Mesa's Dozen (Vulkan on Direct3D 12, the PC's GPU) and llvmpipe. Runs are headless: with
  `DISPLAY`/`WAYLAND_DISPLAY` unset SDL has no video and the game draws off screen (`host_posix.c`).
- Data: `~/djdata` with `extracted` linked to the dump on D: (read only), its own `analysis/` (the analysis
  records the interpreter, so Linux analyses for itself) and a `save/` copied from a fresh install.
- The relay: the private server source copied to `~/ffny-server` and built there (`go build ./cmd/relay`, 13 MB);
  nothing of it is in this repository.

Build: `scripts/pipeline.py analyze` (2 min 16 s), `recomp` (1 min 10 s, 21 chunks, 65 MB), then
`cmake --preset posix-release` + `ninja` (a few minutes on 32 threads). The lift made on Linux is the one both
builds use: the Windows build of the same worktree compiles the same `src/recomp/gen` with MSVC.

## 2. What was ported

Every POSIX part is in an `#if !defined(_WIN32)` branch, behind the CMake switch `DEFJAM_ONLINE_POSIX` (ON;
OFF builds the old stubs), or in a header that is `<winsock2.h>`/`<windows.h>` on Windows. The Windows code
paths are unchanged.

| Component | Linux state |
|---|---|
| Sockets (`net_compat.h`) | Winsock names on BSD sockets; `select(0, ...)` passes `FD_SETSIZE`; `SIO_UDP_CONNRESET` is not needed |
| netplay.c, netplay_servers.c, test_control.c | the Windows implementation, built on POSIX |
| Threads, timers, locks | the toolkit's `win32_compat` (plus `TryAcquireSRWLock*`, `SetFilePointerEx`: toolkit commits) |
| HTTPS (`http_posix.c`) | libcurl for WinHTTP: account service, updater check, bug reports, downloads |
| Crypto | OpenSSL: the update manifest's P-256 signature, SHA-256; `getentropy` for random |
| Session file | DPAPI is not there: `account.dat` is the plain token behind a marker, mode 0600 |
| Sign-in | Discord in the browser via `xdg-open` (Gaming Mode on a Deck needs another way, step 3) |
| Updater | the signed check runs; installing is the Linux setup's job (`updater_can_install` 0) |
| Voice (`winmm_sdl.c`) | waveOut/waveIn on SDL3 audio streams with winmm's buffer semantics |
| Bug reports | F9 and crash reports; the log from `/proc/self/fd/2`, `$HOME` blanked |
| Social (friends, chat, crews) | built; avatars decoded with stb |
| Online screens | built; textures are Dear ImGui's own (`ImTextureData`), drawn by the Vulkan overlay |
| Rollback | off (`rollback_enabled` 0): its guest-memory save/load uses Windows page protection; rooms run lockstep |
| Discord Rich Presence, tray launcher | not ported |

Linux copies meet only Linux copies: the build fingerprint is salted off Windows (`"POSX"`), so a Linux build N
and a Windows build N never share a match until cross-play is switched on. `RECOMP_TEST_CROSSPLAY=1` lifts it for
tests.

## 3. Deterministic math

Already in place since build 79 (`docs/research/deterministic-math.md`): `src/detmath` (fdlibm's algorithms,
written out, MIT) replaces the lifted code's `sin`, `cos`, `tan`, `atan2`, `log2`, `expm1` and `log1p` on every
platform, forced in ahead of every lifted chunk; `LOCKSTEP_VERSION` went 4 -> 5 with it. On the Linux build
`nm` finds no host `sin`/`cos`/`tan`/`atan2`/`log2`/`expm1` reference in the lifted objects (only `fmod`, which is
exact) and 57 `recomp_libm_*` references, as on Windows. No new bump is needed for Linux.

## 4. The cross-platform replay check

`RECOMP_TEST_STEP_HASH=<file>` (test telemetry) writes one line per fight step: an FNV-1a hash of what the
lockstep compares (netplay.c `fighter_hash`: action, position, facing and health of every fighter, the CPU,
shared and match generators, the step scale) and a wider one over the four fighter records.
`tests/crossplatform/compare_step_hashes.py A B` names the first step that differs.

The fight: the regression's `fight` route (One on One, defaults), its step-timed input (`--step-input default`),
`--rng-seed 20261006` and `--isolate-crowd` (the host-timing inputs pinned, `deck-determinism-98.md`), one fixture
(`logs/fixtures/xplat-fresh`, a fresh install's save area) for both. Results: section 5.

## 5. Results (2026-11-24, commit 819f0f41, both builds from the same lift and source)

| Run | Steps | per-step `net` | per-step `wide` | state stream (80 records, as `regress.py` hashes it) |
|---|---|---|---|---|
| Windows (MSVC 14.51, UCRT) `win2` | 6,144 | reference | reference | `dcd98adf6ae6...` |
| Windows again `win3` | 6,144 | identical to `win2` | identical | `dcd98adf6ae6...` |
| Linux (clang 22, glibc, WSL2, headless) `lin3` | 5,952 | identical to `win2` and `win3` on all 5,952 | identical | `dcd98adf6ae6...` |

The Linux run recorded 192 steps fewer only because the route's wall-clock end came earlier there; every step both
recorded is the same. SHA-256 of the `net` column over steps 1..5,952: `c824ca55...` on all three; over 1..1,800:
`3b0c7a65...`. Both logs say `[DETMATH] mode 1: deterministic`. The fight has 29 attack events (the scripted
player against the CPU, whose brain draws its generators and calls the trig functions).

The golden `tests/golden/fight-stream-isolated.json` (`6f8b8f32...`, 79 records, recorded on a Deck on
2026-10-27, before the deterministic math and the build 77 start countdown changes) is out of date; the three
runs agree with each other on `dcd98adf...`. Updating it is a separate, reviewed step (`--update-golden`).

What this does and does not show: the same lifted code, compiled by MSVC on Windows and by clang on Linux, gives
the same fight bits on x86-64. It is one fight; the per-step hash covers what the lockstep compares, so a match
between the two would have passed every hash check. It does not show that host libm differences would have
broken it (the deterministic layer is there, so they cannot), and it says nothing about arm64 (contatg's port;
`deterministic-math.md` covers the math there).

Also found on the way: rollback.c's stand-ins for the sound engine's allocator and the mixer locks were empty
off Windows, so the first Linux boot died in the audio library (SIGFPE in `sub_0026236B`); fixed (819f0f41).

## 5b. Linux against Linux online

`dj.py scenario online --matches 2` run inside WSL (the relay built from the server source on Linux, two
headless Linux copies, lockstep, `logs/dj/20261125-001044-online`): both matches started (lockstep, delay 3),
ended by KO with the same winner on both copies, 10 and 20 step-hash checks equal, nothing in `problems`,
208.6 s. Two fixes were needed first: the overlay's descriptor pool (e3412b04) and djlib's window pictures, which
are Windows only. A Windows-against-Linux match (`RECOMP_TEST_CROSSPLAY=1`) is the next test: the copies must
reach one relay (the relay in WSL on the VM's address), which dj.py's local-address rule does not allow yet.

## 6. Unit tests

Windows: 1,569 passed, 676 skipped. Linux (WSL): 1,849 passed, 330 skipped, 1 failed
(`test_cheats_native.py::test_story_one_shots_styles_and_hero`: styles `0 0 0` against `1 255 255`), 24 errors in
`test_cloud_saves.py` (the fixture's temporary paths); neither touches code this branch changed.

## 7. Reproduce

```bash
# WSL: analyse, lift, build (DEFJAM_DATA=~/djdata), then certify a hand build for the harness
djpy scripts/pipeline.py analyze && djpy scripts/pipeline.py recomp
cmake --preset posix-release && ninja -C build/posix-release defjam_recomp
# the fight (both platforms, the same fixture), headless on Linux (no DISPLAY/WAYLAND_DISPLAY):
python scripts/scenario_suite.py run fight --fixture logs/fixtures/xplat-fresh --no-audio --observe-combat   --step-input default --rng-seed 20261006 --no-unlock --isolate-crowd --preset <posix-release|win-x64-release>   --stream-out OUT.stream --output OUT --test-env RECOMP_TEST_STEP_HASH=<abs path>/OUT.hash
python tests/crossplatform/compare_step_hashes.py WIN.hash LINUX.hash
```

## 8. Disk use and removal

Inside WSL about 1 GB of packages (`dnf history undo 4` removes them), `~/djvenv`, `~/djdata`, `~/ffny-server`
(a few hundred MB). The `ext4.vhdx` stayed at 38,071,697,408 bytes (it already had free space inside). The
worktree's build outputs: `build/posix-release` and `build/win-x64-release` (about 650 MB).
