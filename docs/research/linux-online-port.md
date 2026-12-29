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
| Rollback | at first off; since 2026-12-29 as on Windows (section 11) |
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

---

# Step 2: build 130 on Linux (2026-12-28, branch `feat/linux-online-130`)

Sections 1 to 8 describe build 110. Since then everything new was written for Windows only. This part says what build
130 does on Linux. First build and first offline fight on 2026-12-28 (section 15). Section 14 says what was
checked before that.

## 9. Features of builds 111 to 130

| Feature | Linux state |
|---|---|
| One on One, Quick Match, rooms, ranked, KOTH | ported in step 1, merged with build 130 |
| Tournaments menu, bracket, banner, tournament sets | ported (12/24 h clock from the locale, banner decoded with stb) |
| 8-Way rooms | nothing of their own to port; `tools/eightway-reloc.py` is a pipeline step on every system |
| Fight resume after a lost connection, late watching, viewers | in the shared netplay code |
| Leaving a fight (ESC+ENTER, SELECT+START) | ported; keys through `host_posix_key_held` (the toolkit's `GetAsyncKeyState` answers 0) |
| Spectator overlay | ported; typing into its chat is off (key routing) |
| Chat in a fight, F9 note box, after-match note | off (F9 still sends the report without a note) |
| Integrity checks (`integrity.c`) | off: they read Windows' module and page lists |
| Hardware fingerprint, VM check | off; the PC ID is there (hash of `/etc/machine-id`), so account-per-PC limits and PC bans hold |
| Tool list (`anticheat.c`) | off; standstills and the PC ID are sent |
| Wine report | only means something in the Windows build under Wine; the Linux game names itself in the User-Agent |
| Beta updates | offered only when the beta names a Linux setup; installed by hand |
| Low-latency frame hold (`frame_start.c`) | off |
| Rollback | built for x86-64, off by default: section 11 |
| Tray launcher, Discord Rich Presence | off |

## 10. What the server sees

- User-Agent `FFNY-Online-Launcher/1 (Linux; build N)`. It keeps the official prefix, so the sign-in gate passes; the
  server's match log names the platform once `feat/linux-client` (server repository) is deployed.
- **Changed the same evening (branch `feat/crossplay`, [crossplay.md](../crossplay.md)):** the game names its system in HELLO,
  the relay's switch files decide whom it meets, and each system has its own published build. The `POSX` salt and
  `RECOMP_TEST_CROSSPLAY` are gone. The rest of this section is what was before.
- The relay's HELLO is a PC's: no platform byte. Platforms from 2 on are reserved and refused.
- A build older than the published one is refused, as on Windows. A Linux player is locked out until the Linux setup of
  that number is out, so both must be published together (section 12).
- The fingerprint salt `POSX` keeps Linux copies among themselves. Taking it out is the cross-play switch, and the owner's
  decision: after the comparison of section 4 was repeated on the current build, and knowing that the Linux game has no
  integrity check and no tool list.

## 11. Rollback

The save states have to know which guest pages change, and which of them another thread writes (those are never saved or put back).
Every page is made read-only at the reference; the first write faults and the handler notes who it was. On Windows that is a
vectored exception, on Linux and macOS a signal (`SIGSEGV`, on macOS `SIGBUS` as well). A fault that is not ours goes to the handler
that was there before. The code is `src/hooks/page_track.c`, apart from the game, used by `rollback.c`.

**Larger pages.** Apple Silicon protects memory 16 KB at a time, the save states are made of 4 KB pages. So four pages share one
protection. The rules, and why each of them holds, are at the top of `page_track.h`. In short: a write by the game makes the whole
group count as changing; a write by another thread leaves alone only the page it hit, and the others count as changing from then on.
A group with a page that is always left alone, or one that is cut off by the heap's end, cannot be watched and is saved from the start.
With 4 KB pages every page is its own group and nothing is different from before.

What groups lose: once a group is open, another thread's first write to one of its other pages goes unseen, and a load takes it back.

| Switch (tests) | What it does |
|---|---|
| `RECOMP_ROLLBACK_HOST_PAGE=16384` | plays the group rules on a computer with 4 KB pages |
| `RECOMP_ROLLBACK_GROUPCHECK=16384` | keeps 4 KB pages and plays the group rules beside them; at the end of each fight `[ROLLBACK-GROUPS]` says how many writes of another thread groups would have missed, and in how many fights |
| `RECOMP_ROLLBACK_SOAK=8` | offline: goes back up to 8 steps every few updates and compares each step's result |

`tests/page_track` checks the rules without the game, with real faults and two threads: also the moment in which both write to one
group for the first time (6000 rounds). It runs in CI on Linux and on `macos-latest`, there with that machine's own pages.

**Who has it.** Linux as Windows: the relay's rule and the player's "Rollback" setting decide. A Mac only with `[online] rollback_mac`
on (Settings, Online; read at start), until a real Mac has played matches with it; without it the Mac says it cannot roll back and its
fights use input delay for everybody.

### What the long runs with larger pages found (2026-12-29)

Three faults that only show, or show far more often, with 16 KB groups. All are fixed on every system.

| What | Why it showed | Now |
|---|---|---|
| The file layer's handle table was put back by a step back | Its block shares pages with memory that the fight changes. With 4 KB pages the file worker is often the first to write such a page, and the page is then left alone as a whole. In a group it is not | The whole block is outside the saves, found by its address |
| Loads of the background got lost: the free list of the 128 load objects went 128, 103, 27, 1 from fight to fight | The list's head and tail lie outside the saves, its links lie inside. An older link broke the list. Without a free object a Blazin' never starts | The objects are never put back, and no save is taken while a load of the fight runs (2 s at most). `[ROLLBACK] background loads in this fight` says how many objects are free |
| The game called wild addresses after a fight | Not a rollback fault. The results' save ended while the menu's screen player was shut down, and the game told that player about it. Fast loading made it common; players had it in towers and with a new user ID | `sub_00144F20` drops the call while the player is down: `[MENU] a call to ... is dropped` |

**Rollback has to be off before the results are left.** A hill whose rollback stayed on through the results
(`RECOMP_TEST_ROLLBACK_STAYS_ON=2`) stood still on two copies: the freed blocks are held back, the sound arena cannot grow, and the
next load finds no block of 1263 KB.

**The shared number generator** (0x39C0E0) can differ between two copies after a fight. That is a leftover: it is seeded again at
the start of every step. The step hash comparison shows it in its own column and does not count it.

## 12. Updates on the same day as Windows

The manifest format is in `docs/updates.md` ("The Linux setup"); the game reads it already. What is left:

1. **CI builds it already**: every run on `main` has the artifact `linux-setup-assets` beside `windows-setup-assets`, from the
   same commit. It holds source and tools, never a built game.
2. **`publish-update.ps1`** downloads both from the same run and checks the Linux one like the Windows one (commit, toolkit pin,
   `platform` `linux-x64`, not a development payload, SHA-256). It adds the `linux_*` keys, signs, uploads both setups to
   every server, and only then the manifest. Only with `-Linux`; without it Linux players stay on the build they have
   (docs/updates.md).
3. **The release test** gets one Linux run: install over the previous build, one online match.
4. **Installing by itself** (`updater_install` on Linux): download to `~/.cache`, check the SHA-256, unpack into a new folder,
   then the payload's `engine.py --silent` with the paths of `installed.json` and `--status-file`. The progress window is the
   Windows one: it reads the same status files. When it is done, the wrapper starts again.

The build runs on the player's machine: a Steam Deck needs minutes, not seconds. The window has to show the step and the time.

## 13. An installation without a terminal

The goal: one download, one double click, pick the game copy, done.

**What a player does today** (`setup/linux`):

| # | Today | Afterwards |
|---|---|---|
| 1 | Switch the Deck to Desktop Mode | stays (Gaming Mode cannot open downloads), once |
| 2 | Download a `.tar.gz` | one `.AppImage` from the website |
| 3 | Extract it | gone |
| 4 | Find `DefJamSetup.sh`, double-click, choose "Execute" | double-click; where the desktop asks, "Execute" once |
| 5 | Pick the game copy | stays: the one real decision. Offer images found in Downloads and on the SD card first |
| 6 | Choose an install location | gone: a default, behind "Change" |
| 7 | Choose a data location | gone: the same |
| 8 | Have Vulkan, SDL3, shaderc, a compiler or podman | gone: compiler and libraries come in the download |
| 9 | Wait for the 1 GB build container (internet) | gone |
| 10 | Tick "Add to Steam" and have Steam running | gone: always done, with artwork |
| 11 | Sign in through a browser (does not open in Gaming Mode) | a QR code on the screen; the phone signs in |
| 12 | For every update: download, extract, run again | gone: the game updates itself at its start |

**What exists.** `src/app` is upstream's app for setup, launcher and updates as one AppImage: it copies itself to
`~/Applications`, runs `engine.py`, shows the steps and adds itself to Steam with artwork. It is off here
(`DEFJAM_BUILD_APP`), and three parts are missing from our tree: `setup/steam_shortcuts.py`, the `app_build`,
`appimage_runtime` and `toolchain` pins in `setup/dependencies-linux.json`. `scripts/build-toolchain-linux.sh` makes the bundled
compiler (Zig, with SDL3 and shaderc linked in).

**Order of work.**

1. Take over the missing app parts and pins from upstream (in our history: 989d0f03), with our name, icon and artwork.
2. Bundled compiler. It has neither libcurl nor OpenSSL, which online play needs: link both in, or load the system's at start.
3. First start: only the game copy is asked. Then build, add to Steam, "Play" and "Back to Gaming Mode".
4. Steam changes its list only while it is closed: say so, close it, add, start it again.
5. Sign-in by QR code: the code holds the URL the game opens in a browser today, `/auth/discord/start?login=<hash>`, and the
   game asks `/auth/poll` as now. No server change. `account.c` must not give up when no browser opens. Name and password
   keep working with Steam's keyboard.
6. Updates by themselves (section 12), from our signed manifest instead of upstream's GitHub check.
7. The Windows setup's Linux page only shows the download and a QR code to it.

The AppImage is served as `DefJamSetup-*.AppImage`; the server branch allows the name.

## 14. What was checked

- clang with Linux macros and stub headers over the 170 files of the POSIX build: three report errors, all from the stubs, all
  in the build 110 tree too. The undefined symbols were compared with the build 110 tree.
- MSVC: the changed files compile, and their preprocessed text was compared with `release/b130`.
- Not checked: a Linux build with the real headers, linking, starting, a match, rollback, a Steam Deck.

## 15. First build and first fights of build 130 (2026-12-28)

Own WSL2 distribution (Fedora 45, clang), headless, Vulkan by llvmpipe (software), so frame rates say nothing.
Everything below ran on one PC; no Steam Deck and no real Linux graphics driver has run it yet.

Found by the first real build and run, all fixed on the branch:

| Symptom | Cause | Fix |
|---|---|---|
| `REG_ERR` undeclared in `rollback.c` | `_GNU_SOURCE` came after the first system header | defined before it |
| link error `xbox_guest_write_notify` | the POSIX file backend never told rollback about a `read()` into guest memory; it would also fail with EFAULT on a tracked page | defined and called for both backends (toolkit) |
| SIGSEGV in the Vulkan driver when the first match loads | six newer screens passed the texture pointer as Windows does, and `ImTextureRef(td)` in Dear ImGui 1.92.9 takes a pointer as an ID | `OS_TEX` everywhere, as `td->GetTexRef()`; `test_online_textures_portable.py` |
| validation errors on the back buffer | images cleared without TRANSFER_DST usage | usage flag (toolkit) |

A crash on Linux now prints the host call chain (module and offset).

Results:

- Offline fight: 6,016 steps, no runtime fault, pictures correct; only the frame-rate checks fail (software rendering).
- Linux against Linux, lockstep: two matches in one session, both to the KO, 20 state checks, no difference.
- Unit tests: 2,053 passed; the 25 others came from two test drivers (a missing header, argument order), fixed since.

Still open: the step hashes against Windows for build 130, a Windows against Linux match, rollback in full, a real
Steam Deck, the AppImage (section 13).

### Windows against Linux online, and rollback (2026-12-28)

All with the build 130 source, the Windows game as player 2 against the Linux game (software rendering in WSL2),
through a local relay on the Linux side.

| Run | Matches | Checksums compared | Result |
|---|---|---|---|
| Linux - Linux, rollback, 35 ms added lag each | 3 | 110 | in step, KO in each, no crash |
| Windows - Linux, lockstep | 2 | 20 a match | in step, KO in each, no problem reported |
| Windows - Linux, rollback, 35 ms added lag each | 2 | 30 and 40 | in step, KO in each, no problem reported |
| the same offline fight on both | 1 | 80 of 80 state records equal | to step 1771 |

The Windows log of the rollback run shows states being loaded back during the fight, so rollback did work there and
was not only switched on. The per-step comparison (`compare_step_hashes.py`) was not possible: the release build of
the Windows game has no `RECOMP_TEST_STEP_HASH`. The game's own checksums are the evidence.

Not covered: a real Linux PC or Steam Deck with a real graphics driver, more than two players, content packs,
a real internet connection, long sessions. Until those are done Linux players meet only Linux players.

## 16. The one-file setup (2026-12-28)

Built as designed in section 13, on `feat/linux-installer`. How it works: [setup-installer.md](../setup-installer.md#linux-setup).

**Different from the design:** the launcher is the game's own (`pc_launcher_sdl.cpp`), the same as on Windows, so there is one
launcher to maintain. `src/app` stays off. The new `src/app_linux` does the setup, repair, removal and the update without a window.

**Measured** in WSL2 (Fedora, Ryzen 9 9950X3D), as a fresh user whose view of the system has no compiler, Python, headers or
container tool, and without any network:

| What | Result |
|---|---|
| The download | 162 MB, one file |
| Installation, 10 threads | 3 min 47 s; about 8 min of processor time |
| Installation, 4 cores with 8 threads | 3 min 40 s to 4 min 42 s in six runs |
| Space | 4.3 GB with 2.9 GB of game files; the most at any time is the same, nothing large is thrown away |
| The game it builds | 58 MB; needs glibc 2.30 and the Vulkan loader, nothing else from the computer |
| Update with one changed source file | 17 to 32 s after the download |
| Older version, wrong signature, damaged download | refused each time, the installed version stays |
| Version that crashes at its start | the one before starts instead |
| Sign-in code, in the launcher and in the game | read from pictures of both; its address answers with Discord's sign-in page |
| A fight from the installed launcher | over three minutes without a fault (software rendering) |
| Repair of a damaged program file | 14 s; the file is byte for byte the one built before |
| Removal with saves | nothing of ours left but the log folder and a copy of Steam's old shortcut list; a foreign file in the folder stays |

**Not shown by these tests; a real Steam Deck has to:** the question Dolphin asks at the first start, the switch to Gaming
Mode and the start from Steam there, the controls through Steam Input, sleep during the build, a real graphics driver, the
real build time (15 minutes is an estimate from the processor time), and a real phone.
