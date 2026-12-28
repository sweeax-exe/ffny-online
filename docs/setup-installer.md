# Setup installers

Most players want the app: see the [install guide](install-guide.md). This page covers the older
`DefJamSetup` tools. Windows and macOS setup assets are available on releases before v1.1.0;
Linux setup assets were published through v0.13.0. From v1.1.0, all platforms publish only the app
packages. The legacy setup tools are still built and tested in CI, but are not attached to releases.
Use the app's **Use an existing installation** option to keep an older installation's data.

Setup contains tools and source and compiles your own USA Xbox dump locally. It
exists for Windows x64, macOS on Apple Silicon (see
[macOS setup](#macos-setup-apple-silicon)) and x86-64 Linux including the Steam Deck
(see [Linux setup](#linux-setup)). The Windows sections come first; all three share
one engine.

## Wizard and destinations (Windows)

The Windows wizard has three steps and an end screen, in FFNY Online's own look (no game artwork):

1. **Your game.** Drag the ISO/XISO onto the window, use **Browse...**, or pick a copy under
   **Found on this PC** (setup looks in Downloads, Desktop, Documents and the usual game folders
   on every fixed drive, for at most about ten seconds, while the window stays usable). A folder
   with the extracted game works too ("folder with the extracted game" in **What works**).
2. **Recognized / wrong version.** The engine (`engine.py --identify`) checks the file the way the
   install does: `default.xbe` byte for byte as `config/dump-manifest.json` records it, every
   required path, the file count and, for an image, that no file lies past its end. Anything else
   gets a plain explanation: the European (PAL) or Japanese release, another Xbox game (named from
   its certificate), a PlayStation, GameCube or Wii image, a Dolphin-compressed image, a ZIP/7z/RAR
   archive, an incomplete copy, or, when it cannot tell, "This isn't the USA Xbox version".
3. **Where to install.** One folder holds everything (`<folder>\app` and `<folder>\data`). Setup
   suggests `<fixed NTFS drive with the most free space>:\Games\FFNY Online`, or an earlier
   installation it finds, and checks it (`engine.py --plan-folder`): enough free space (16 GB build
   headroom, the game copy, 1 GB, and 15 GB more with HD textures), writable without admin rights,
   not in OneDrive, Program Files or a Windows folder, the game file outside it, an NTFS/ReFS drive,
   a path of at most about 130 plain characters. A failing check says why and what to do. **Change**
   opens a folder picker; a folder that already has other files gets its own `FFNY Online` folder
   inside. An earlier installation is updated in place with its own data folder. The switches map
   to the silent options: **HD textures** (`--hd-textures`, off by default), **Desktop shortcut**
   (off = `--no-desktop-shortcut`), **Missing Windows parts** (`--install-prerequisites`, which lets
   Microsoft's publisher-verified Build Tools installer ask for consent).
4. **Installing.** Percent, bar and steps from the engine's status, stage and progress files; an
   estimate only once the build has run a minute (Ninja's file count, so "about"). **Show details**
   shows the session log; **Cancel** asks first, then stops after the current step (rerun resumes
   verified work). When setup finishes in the background, Windows shows a notification.
5. **Ready to fight.** **Play** starts `<install>\DefJamLauncher.exe --launch` and closes setup.

Setup copies the dump into the data folder and never changes the original. Saves and settings
stay in the data folder through updates and uninstall. Folders must be writable and at most 140
characters because the game/toolchain still have path-length limits.

Under Wine the wizard says FFNY Online supports Windows only for now and unpacks nothing (silent
mode exits 3). Review images of every screen: `DefJamSetup.exe --ui-snapshot all <folder>` (or one
state, e.g. `--ui-snapshot folder-problem out.png`); `--ui-demo <dump> <folder>` runs the real
search, identification and folder check offscreen and pictures each step, installing nothing.

### Choice of platform (off)

With `-DFFNY_PLATFORMS=ON` (setup/CMakeLists.txt) the wizard starts with **Where do you want to play?**: Windows PC
(preselected: Enter, **NEXT** or a click on it goes on), Xbox (Dev Mode), Linux / Steam Deck and Mac. `PLATFORM_READY` in
`setup/wizard_platforms.inc` says which of them run; the others show **In development** and stop there. The pages after
the choice for Xbox and Linux are drawn with sample values and do nothing yet (`--ui-snapshot xbox-connect`,
`xbox-address`, `xbox-connected`, `xbox-building`, `xbox-sending`, `xbox-done`, `linux-copy`, `linux-copied`). The same option in the main
CMakeLists.txt gives the launcher a badge under its buttons with the platform and the build. Both are off until those versions work.

**Mac** is a page of help, because a Mac version can only be built on a Mac: take your game file along, get the Mac
setup, open it there (`--ui-snapshot mac`, `mac-no-copy`, `mac-published`). Whether the Mac setup is out is one value,
`macos-arm64` in `setup/platforms.json`. `"status": "in-testing"` shows **Not out yet** and a button to Discord. To publish:

1. attach the `.dmg`, its `.sha256` and provenance from CI to the newest GitHub release (defjam.online finds it there);
2. set `"status": "published"`. The page then shows the address, a QR code and a button for the download page.

## Optional HD textures (v0.6.0)

On Windows the wizard's **HD textures** switch is off by default (see above; a faster first install); they can also be made later in the launcher, on its
**Textures** page, after the first install (the silent `--hd-textures` below still works).
On macOS, **Apply HD texture upscale during install (increases install time)** is unchecked
by default. It generates Lanczos4x from your verified dump locally after the game
build, verifies the PNGs, then enables the generated texture packs for first launch.
No GPU/AI model is needed. Expect about6.2GB of HD PNGs plus~0.65GB reusable cache;
Setup reserves15GiB extra working headroom, including a copy fallback. This adds
about four minutes on the developer's fast PC; other machines vary.

Status shows texture counts. Cancel/failure does not enable unfinished packs;
rerun resumes matching verified work. With the option unchecked, existing HD
settings survive updates. To return to originals, disable packs on the launcher's
Mods page and restart. Old recipe caches/pack versions remain in the data
folder; uninstallation preserves them with the rest of the player's data.

The packaged v0.6.0 installer was run end to end with this option from a real dump,
and the installed game loaded the generated packs; see
[release validation](research/hd-v060-release-validation.md) for what was and was
not exercised. See also [HD setup integration](research/hd-v060-release-validation.md#prototype-controls-and-artwork-acceptance-2026-10-08).

## Silent mode

```powershell
DefJamSetup.exe --silent --dump "D:\Dumps\DefJam.iso" --install-dir "D:\Games\DefJamApp" --data-dir "D:\Games\DefJamData" --log "D:\SetupLogs\DefJam.log"
```

Add `--install-prerequisites` to allow compiler installation explicitly. Silent
mode suppresses the wizard, not Windows elevation or Microsoft's consent UI.
For unattended operation, pre-provision the compiler, SDK, CMake and Ninja.
Add `--hd-textures` to generate and enable HD textures locally.
Add `--no-shortcuts` to suppress desktop and Start-menu shortcuts.
Add `--no-desktop-shortcut` to create only the Start-menu shortcut.

Exit codes: 0 success; 2 invalid input; 3 prerequisites missing; 4 failed stage;
5 concurrent setup/game; 6 cancelled; 3010 restart required. Logs default to
`%LOCALAPPDATA%\DefJamSetup\logs\<session>.log` for the wizard/packaged setup,
including failures before destination validation. **Open logs** opens the current
file directly, and error dialogs show its full path. `--log` overrides the path;
review personal paths before sharing.
No dump, game data or generated code is uploaded.

## Update, repair and uninstall

Since v0.8.0, **Fetch GitHub releases**, a release picker and an operation picker
are available in all three setup wizards. The bundled
release remains available offline; fetching chooses the newest stable release
with a complete setup for this platform. Releases without host assets are shown
as unavailable. The CLI's `--release latest` follows GitHub's latest stable endpoint
and reports an error if that release lacks a host setup.

Select **Automatic**, **Install**, **Repair**, **Clean Update**, **Downgrade** or
**Clean Rebuild**. Automatic installs into an empty location, repairs an equal
version, or updates to a newer one; downgrade always requires an explicit choice.
Clean Update, Downgrade and Clean Rebuild use fresh analysis, lifted code and
compiler objects in a separate attempt directory. Repair may reuse verified
analysis/lift work. Every successful attempt gets a distinct build directory.
The stable launcher and receipts switch through a recoverable activation journal.

On Windows, starting setup from an older installed shortcut briefly restarts the app
directly, then resumes the same operation after the old shortcut wrapper exits. This
lets setup replace `DefJamLauncher.exe`. Standalone setup reports a running wrapper
before recovery or compilation; close the app and its background `DefJamLauncher.exe`,
then start `DefJamRecompiled.exe` directly or run standalone setup again. A wrapper
opened during a build also stops activation with this message. macOS and Linux
forwarders already replace themselves with the app (`exec`), so they need no restart.
On all platforms, recovery leaves files that already match their backup unchanged.
If activation and recovery both fail, the error includes both failures and setup
keeps the recovery journal and backups for the next retry.
Close the game first; setup, data and launcher lifetime locks prevent overlapping
operations. If interrupted activation blocks the launcher, rerun setup to recover.
Previous successful builds are retained, so repeated updates consume disk space (about 0.9 GB each on Linux);
a failed or cancelled attempt deletes its own build directory.

For an existing installation, leave **Your game copy** empty to verify and reuse
its installed extraction. Corrupt or missing extracted files require the original
dump. Setup preserves saves, profiles, settings, game caches, mods, HD packs and
user artwork. Its new analysis cache stays in the candidate rather than replacing
`data/analysis`. Optional shortcut failures are logged after core activation;
they do not undo a working installation. Modified foreign shortcuts/art are kept.

Selected GitHub assets must have the expected exe/dmg/tar.gz, checksum and
provenance. Setup verifies SHA-256, embedded inventory and source/toolkit identity,
then runs that release's own bundled Python and engine. Downloads are cached,
verified again before reuse, and promoted only after completion. Discovery may
show explicitly marked cached metadata offline; a pinned remote choice may reuse fully verified cached assets when offline.
`--release latest` requires GitHub to resolve the latest tag. HTTP errors/rate limits leave the bundled option.
Checksums and provenance detect corruption; the unsigned release trust policy
still depends on the GitHub repository and release publisher.

Historical setups can be selected for a **fresh install** with the original dump.
Repair an existing historical installation using its original setup directly.
The new updater refuses remote historical repair/update on an existing destination.
Historical versions cannot be downgrade targets. Future downgrade requires both
receipts/payloads to declare the same supported updater protocol and data schema;
Do not infer downgrade compatibility from version order alone. Synthetic future
packages exercise this path without publishing fake releases. Linux acceptance for these new operations
is limited to Steam Deck/SteamOS. See the [test contract](setup-update-test-plan.md)
and [initial v0.8 updater acceptance evidence](setup-update-test-results.md).

The following updater CLI options are forwarded by all packaged entry points:
`--operation auto|install|repair|update|downgrade|rebuild`, `--release vX.Y.Z|latest`,
`--bundled-only`, `--list-releases`, `--releases-file PATH` and `--download-cache PATH`.
Omit `--dump` for recognized installed data; install/data locations remain required
unless the data location can be read from the existing receipt. `--release` and
`--bundled-only` are mutually exclusive. Example for updating to the latest compatible release:

```powershell
DefJamSetup.exe --silent --operation update --release latest --install-dir "D:\Games\DefJamApp" --data-dir "D:\Games\DefJamData"
```

```powershell
DefJamSetup.exe --silent --uninstall --install-dir "D:\Games\DefJamApp"
```

Removal deletes recognized version directories, launcher/receipts and matching
shortcuts. Dump, extracted data, settings, saves, logs and Microsoft Build Tools
remain. No arbitrary destination folder is recursively removed.

## Build and publication

Use `scripts/build-setup.ps1` from a clean recursive Windows checkout, or add
`-Development` for local feature prototypes. Production validation rejects
development payloads. Setup is a standalone Win32 wizard drawn with Direct2D and DirectWrite
(setup/wizard.cpp), statically linked to its C++ runtime and independent of generated code/game
renderer; its heading font, Anton (OFL, ffny-branding/fonts), is embedded as a resource.

The executable contains a SHA-256-checked ZIP resource. It is unpacked in this process into a unique
local folder (setup/unzip.cpp; every entry's CRC-32 checked, no PowerShell), and the engine checks its
complete file inventory before running stages.
It uses the pinned toolkit XDVDFS reader with additional path/bounds/cycle checks.
Python, pyxbe, capstone, Pillow, NumPy, SDL3 and ImGui inputs have pinned checksums and notices.

CI checks synthetic failures/recovery, embedded Python imports, the setup build
and a packaged silent invalid-input run. Tagged releases attach exactly the setup,
checksum and provenance to a draft. Source hygiene still bans tracked binaries.

The initial setup release is unsigned; Windows may display a SmartScreen prompt.
Clean Windows 11 VM setup with no
tools, VS 2022, independent ISO/XISO input, Unicode paths and physical-machine
gameplay acceptance remain to be validated; CI is not a substitute.

## Icons and artwork

Every executable, bundle and launcher carries the shield from the game's menus (v0.7.1):
`DefJamSetup.exe`, `DefJamLauncher.exe` and the game on Windows (with file properties), both
`.app` bundles on macOS, and the application-menu and desktop entries on
Linux. The Start-menu and desktop shortcuts, the wizard windows and the game window use it
too, and on macOS and Linux the SDL game window sets it as the Dock and taskbar icon.

On Linux, **Add to Steam** also gives the shortcut library artwork: a portrait and a wide
capsule, a hero and a logo, from [`branding/fan/steam`](../branding/README.md) -- the title
with **FAN RECOMP** under it, so the port reads as a fan project (the hero is the plain set's, as
it carries no title) -- and the plain set in `branding/steam` for anything the fan set lacks. Steam writes the
shortcut's id into `userdata/<id>/config/shortcuts.vdf`; setup reads it back from there and
copies the four images into `config/grid` under that id (`<id>p.png`, `<id>.png`,
`<id>_hero.png`, `<id>_logo.png`). It never replaces artwork you chose yourself, and
uninstalling removes only the files it placed. Steam reads `grid` at start-up, so restart
Steam or switch to Gaming Mode to see it. If Steam was slow to write the shortcut, or you
added it by hand later, run `--steam-art` (`DefJamSetup.sh --silent --steam-art --install-dir
<install>`) once the game shows in your library.

The artwork is the game's own, rendered from its textures; it stays the property of its
rights holders and the MIT licence does not cover it. The owner approved committing exactly
the files in [`branding/`](../branding/README.md), which CI pins by checksum.

## macOS setup (Apple Silicon)

`DefJamSetup-<version>-macos-arm64.dmg` holds `FFNY Online Setup.app`, a short
"READ ME FIRST" and the third-party licenses. It needs an Apple Silicon Mac (M1 or newer) on
macOS 11 or newer, your own USA Xbox copy and free space (the wizard counts it). It needs no
Terminal, Homebrew, CMake or Python of your own. The game plays **offline**; online play on Mac
is not built yet, and the setup, its READ ME and the launcher say so.

**First open.** The setup is not signed with an Apple Developer ID, so macOS blocks it
the first time. Choose **Done** (not Move to Trash), then open System Settings →
Privacy & Security, scroll to Security, and choose **Open Anyway** beside the message
about FFNY Online Setup, then confirm with your password or Touch ID. You do this once; the
wizard's **Did macOS block something?** shows the same steps with a button to that page.
Setup unpacks its SHA-256-checked payload without the download's quarantine (`ditto
--noqtn`, then `xattr -dr com.apple.quarantine`), so the bundled Python, CMake, Ninja and
libraries, which are signed ad hoc, not notarized, need no prompt of their own (#59).

The window has the look and the words of the Windows setup (`setup/macos/Setup`: `Session.swift`
payload and engine, `Wizard.swift` state, `Pages.swift` pages, `Canvas.swift` drawing parts):

1. **Your game.** Drag the file onto the window, **Choose...**, or **Look for it** (Downloads, USB
   drives, game folders in the home folder; only then does macOS ask for permission). The folder
   (`~/Games/FFNY Online` or an earlier installation), HD textures and the desktop shortcut are on
   the same page. An existing installation can be updated without choosing the game again.
2. **Build tools**, only when they are missing: see below.
3. **Install**, with percent, steps and the time left, then **Ready to fight** with **Play**.

**Apple's build tools.** Setup uses Apple's compiler (the Command Line Tools), which cannot be
redistributed. The engine checks that it really compiles, not only that a path exists
(`engine.py --tools check`), and answers with the step to show:

| Step | When | The player sees |
|---|---|---|
| `ready` | the compiler works | a green tick; the step is skipped |
| `missing` | no tools | **Install Apple tools**, which opens Apple's own installer (`/usr/bin/xcode-select --install`) |
| `waiting` | Apple's window is open | "Press Install and then Agree", **Show Apple's window** when it is hidden; setup looks every 3 seconds and goes on by itself |
| `closed` | the window was cancelled, or Apple could not be reached | check the internet connection, **Try again** |
| `broken` | installed, but the compiler fails | **Open Software Update** |
| `license` | Xcode's licence is not accepted | **Open Xcode** |
| `failed` | Apple's installer did not start | **Try again** |

**Do it by hand** folds out the Terminal command with a copy button, as the last resort. To see
the step on a Mac that has the tools, hold **Option** while the setup opens, or start it with
`--show-tools`. If the tools go missing during an install (exit 3), the wizard returns to this step.
Intel Macs are refused.

Setup writes **FFNY Online.app** into the install folder, a copy in
`~/Applications` and, unless you clear the choice, an alias on the Desktop. An update of an
installation from before these names takes the old **Def Jam Recompiled** app and alias away. The
app is made on your Mac, never downloaded, takes the play
lock (an update refuses to run while the game does), supplies the data folder and
working directory and keeps the ten newest play logs in `~/Library/Logs/FFNY Online`
(`.log` and `.log.err`; attach the `.err` to a problem report after reviewing it for
personal paths). The game shows its launcher window before it starts (hold Shift
while opening the app to see it when it is skipped; `open "FFNY Online.app" --args
--launcher` does too) and has the F1 overlay; settings are also in `settings.ini`
([reference](settings-reference.md), [guide](launcher-and-overlay.md)). On a build without online
play (`DEFJAM_ONLINE_POSIX` off) the launcher shows no account, cloud, voice or community content.

Setup logs are in `~/Library/Logs/DefJamSetup`; **Show log file** opens the current one.

### Silent mode

```bash
"/Applications/FFNY Online Setup.app/Contents/MacOS/DefJamSetup" --silent --dump "$HOME/Dumps/DefJam.iso" \
  --install-dir "$HOME/Games/DefJamApp" --data-dir "$HOME/Games/DefJamData" --log "$HOME/DefJamSetup.log"
```

`--hd-textures` generates and enables the HD packs. `--no-shortcuts` creates neither the `~/Applications` copy nor the Desktop alias;
`--no-desktop-shortcut` skips only the alias. `--silent --uninstall --install-dir PATH`
removes the app, the versions and the shortcuts it made, and keeps the dump copy, saves,
settings and logs. Exit codes: 0 success; 2 invalid input; 3 prerequisites missing (Command
Line Tools, or an Intel Mac); 4 failed stage; 5 another setup or the game is running;
6 cancelled.

### What the payload carries

Reviewed source, the pinned toolkit, Python 3.13 with `pyxbe`, `capstone`, Pillow and
NumPy, CMake and Ninja, and three libraries the game links: SDL3 and shaderc, built
from pinned source, and MoltenVK, linked directly with no Vulkan loader. Everything is
pinned by SHA-256 or git commit in `setup/dependencies-macos.json` (SDL3 by the
toolkit's pin), arm64 only, and ad-hoc signed. The build looks nowhere else:
`/opt/homebrew`, `/usr/local` and package-manager variables are ignored, so a Mac
without Homebrew builds exactly what a Mac with it does.

Build the setup with `scripts/build-setup.sh` (`--development` for a local prototype
from a dirty checkout). CI type-checks the Swift sources, builds the setup on a macOS arm64 runner, draws
every page (`--ui-smoke`; `--ui-snapshot all <folder>`, kept as the artifact
`macos-setup-pictures`), checks that a silent run with a missing dump exits 2, and a tagged
release attaches exactly the dmg, its SHA-256 and provenance.

### Validation

The FFNY Online window (2026-12-28) was written on a PC without a Swift compiler: its texts, its
contract with the engine and the decisions of the build tools step are tested
(`tests/unit/test_mac_setup.py`, `test_mac_setup_app.py`), the app itself is not until CI has built it
and someone has run it on a Mac. The following was checked for the engine and the earlier window.

Checked on arm64 macOS 26 with `/opt/homebrew` and `/usr/local` made unreadable: a full
silent install from an XISO, the launcher starting the game with the receipt's data
folder, a repair while the game runs (exit 5), shortcut creation and removal, and the
installed build against the title, menu and fight checks. Not yet checked: a Mac with
nothing installed, older macOS versions and Gatekeeper's first-open prompt on a
downloaded copy. Checked since #59: a quarantined payload unpacks to files with no
quarantine, and the bundled engine starts (`tests/unit/test_macos_payload.py` runs the
same `ditto` and `xattr` calls on a quarantined archive).

## Linux setup

Since 1.0.0 Linux releases attach only the app, `DefJamRecompiled-<version>-linux-x86_64.AppImage`,
which carries this same payload. The setup archive below was attached to releases up to v0.13.0;
`scripts/build-setup-linux.sh` still builds it (CI runs its wizard smoke test), but it is not published.
A v0.13.0 Linux setup lists 1.0.0 and later as having no setup for the platform, so those players
download the AppImage and open it once; it finds their installation and offers to update the game.

`DefJamSetup-<version>-linux-x64.tar.gz` unpacks to a folder holding `DefJamSetup.sh`,
"READ ME FIRST" and the third-party licenses. It needs x86-64 Linux with a Vulkan
GPU, glibc 2.31 or newer and the Vulkan loader -- SteamOS and every current desktop
distribution have them -- plus about 13 GiB free and room for the dump copy. It brings its
own Python (with Tk, for the wizard) and its own build toolchain, and needs no compiler,
packages, Python, CMake or Git of your own, and no internet connection.

**Start it.** Open `DefJamSetup.sh`; on the Steam Deck, in Desktop Mode, double-click it
in Dolphin and choose Execute. The wizard has the same controls as the others -- your
ISO/XISO or extracted dump, separate **Install location** and **Data location**
(defaults `~/Games/DefJamRecompiled/App` and `.../Data`), menu and desktop shortcuts --
and one more: **Add to Steam**, which asks the running Steam client to add the game as a
non-Steam shortcut so it starts from Gaming Mode, with its library artwork (see
[Icons and artwork](#icons-and-artwork)). **Apply HD texture upscale during install**
is the Windows option (since v0.7.2): unchecked by default, about 6.2 GB of generated
textures plus 15 GiB of working headroom, no GPU needed, made with the setup's own
Python after the game is built ([HD textures](hd-textures.md)). **On the Steam Deck, an
install with upscaled textures takes about 15 minutes** (about 10 of them for the upscale;
see [Validation](#validation-1)); keep the Deck plugged in and awake.

**The compiler.** Setup builds with the toolchain it carries (since v0.14.0, design §6):
Zig's clang targeting x86-64 Linux with glibc 2.31 symbols, CMake, Ninja, and SDL3 and
shaderc built with that compiler and linked into the game statically. Nothing from the
computer is used for the build, so it is the same on every distribution (the CachyOS
failure of #83/#90 came from a computer's own toolchain), and the game it builds needs
only glibc 2.31 or newer and the computer's own Vulkan loader: SDL loads X11 or Wayland,
PipeWire, PulseAudio or ALSA, D-Bus and udev from the computer when the game starts. Zig
compiles its C and C++ runtimes once per version, into the version's `zig-cache`. Zig's
runtime also defines `memcpy`, `memset`, `strlen`, `floor`, `fmod`, `sin` and other functions
glibc has, and a program's own definition wins over the C library's: the game's scene loads
on the Steam Deck were 17-20% longer than the container build's until the compilers bound
those calls to glibc (`setup/linux/glibc-symbols.h`, included by `zig-cc` and `zig-c++`). Two
developer options remain: `--toolchain host` (the computer's clang, cmake, ninja and the
SDL3, Vulkan and shaderc development packages; one probe build checks them; the game then
uses the computer's SDL3 and shaderc) and `--toolchain container` (the pinned Arch Linux
container of v0.6-v0.13, fetched once with podman, about 1 GB). After the build, setup
checks with `ldd` that the game's libraries are all present on this computer and says
which are not.

**Afterwards.** Setup writes the launcher, `Def Jam Recompiled`, into the install folder,
an application-menu entry, a desktop shortcut unless you clear the choice, and asks
Steam for its shortcut if you chose it. The launcher takes the play lock (an update
refuses to run while the game does), supplies the data folder and working directory
and keeps the ten newest play logs in `~/.local/state/DefJamRecompiled/logs`. The game
opens its launcher window first and has the F1 overlay, as on the other platforms
([guide](launcher-and-overlay.md)); settings are also in `settings.ini`
([reference](settings-reference.md)). Setup logs are in `~/.local/state/DefJamSetup/logs`.

**Silent mode and removal.**

```bash
./DefJamSetup.sh --silent --dump ~/Dumps/DefJam.iso \
    --install-dir ~/Games/DefJamRecompiled/App --data-dir ~/Games/DefJamRecompiled/Data \
    [--steam-shortcut | --steam-art] [--no-desktop-shortcut | --no-shortcuts] [--hd-textures] \
    [--toolchain bundled|host|container]
./DefJamSetup.sh --uninstall --install-dir ~/Games/DefJamRecompiled/App
```

Exit codes as on the other platforms: 0 success; 2 invalid input; 3 prerequisites
missing (the bundled toolchain does not run here; with `--toolchain host` or
`container`, no toolchain or no podman, or the container could not be fetched; or the
game's libraries are missing); 4 failed stage; 5 another setup or the game is
running; 6 cancelled. `--hd-textures` generates and enables the HD packs. Uninstalling
removes the application, the launcher and the menu and desktop entries it made, and keeps
the dump copy, saves, settings, generated HD packs and logs. A
Steam shortcut stays in Steam until you remove it there (in the Library, the game's
**Manage** menu, *Remove non-Steam game from your library*), and a build container
(`--toolchain container` only) stays in podman's store
(`podman rmi $(podman images -q localhost/defjam-recompiled-build)`).

### What the Linux payload carries

The source, python-build-standalone's CPython with the `pyxbe` and `capstone` wheels
and, for the HD upscale, the manylinux `Pillow` and `NumPy` wheels (since v0.7.2),
the wizard, the engine and the launcher template, each pinned by SHA-256 in
`setup/dependencies-linux.json` with the build container's image digest, archive
date and package list. Since v0.14.0 it also carries the game's build toolchain
(`toolchain` in the same file): `tools/zig` (Zig's release, pruned to what an
x86_64-linux-gnu build reads) with the `tools/bin/zig-cc`, `zig-c++`, `zig-ar` and
`zig-ranlib` wrappers and `tools/include/glibc-symbols.h` (made for the pinned Zig by
`scripts/zig-glibc-symbols.py`: run it again when the pin changes), CMake and Ninja in
`tools/`, and in `deps/` the static SDL3 (the
toolkit's pin) and shaderc (the macOS payload's pin), the Vulkan headers and a link-only
stub of the Vulkan loader's entry points. `scripts/build-toolchain-linux.sh` builds `deps/`
with the payload's own Zig in the pinned Ubuntu 22.04 image, which supplies only headers.
Build it with `scripts/build-setup-linux.sh` (`--development` for a local prototype from a
dirty checkout); `check-setup-assets.py` verifies that the tarball's payload is the
inspected one, byte for byte, and nothing else, and that its compiler builds and runs a C++
program linked against glibc 2.31 at most, whose `memcpy`, `strlen`, `floor` and `fmod` calls
go to glibc even with Zig's runtime linked in.

### Validation

Checked on a Steam Deck OLED (SteamOS 3.8, no compiler, podman 5.5) from the development
archive of this branch: a silent install from an XISO took five minutes, including fetching
the build container (the toolchain probe chose it), extraction, analysis, lift, build and the
host library check; the launcher started the game with the install's data folder, PipeWire
sound, the Deck's controls as player 1 and Vulkan at 60 frames a second, and kept its play log;
the application-menu entry, the desktop shortcut and (with `--steam-shortcut`, Steam running)
the Steam shortcut were made. A repair with the same folders reused every verified stage and
took 13 seconds. An update from v0.6.1 to v0.6.2 built Dear ImGui offline in the container, and the
installed game opened its launcher. `--uninstall` removed the application, the launcher and
both entries and kept the data folder (exit 0). Also checked: the wizard opens and closes
(`--ui-smoke`), and a silent run with a missing dump exits 2. Vlad played the installed game
on the Deck. Not yet checked: the wizard driven by hand from start to finish, the Steam shortcut
started from Gaming Mode, and a desktop
Linux distribution with its own toolchain (`--toolchain host`).

The HD option (v0.7.2) was checked on the same Deck from the v0.7.2 development archive: the
previous install, its Steam shortcut and folders removed, then a silent install from the XISO with
`--hd-textures --steam-shortcut` took 14 min 48 s, about 9 min 40 s of it the upscale (18,971
images, 6.57 GB, both packs enabled in `settings.ini`, the Steam shortcut and its artwork placed).
With the packs on, the fight and Free For All regression checks pass (median 60 and 56.5 frames a
second) after the v0.7.2 toolkit change; the main menu takes about 3 s to respond the first time
it is shown while its HD art loads. Running setup again with **Add to Steam** keeps the one shortcut (v0.7.2; before, a repair
added a second).

## Release selector and clean updates

Rerunning setup can fetch the published stable releases (**Fetch GitHub releases**, on Linux too),
and install, repair, clean-update, clean-rebuild or downgrade as described under
[Update, repair and uninstall](#update-repair-and-uninstall). The [acceptance plan](setup-update-test-plan.md)
covers Windows x64, Apple Silicon macOS and Steam Deck/SteamOS, and the
[results](setup-update-test-results.md) record what has been run. Releases from before the updater
can be installed fresh but cannot update or repair an existing installation; the picker marks them
**(update unavailable)** when an installation is selected. Clean updates preserve player data, and
downgrade is only to future compatible updater-capable releases.


## HD activation and payload contract

The HD builder runs after the verified game pipeline and before activation. Generated pack names are recorded in the receipt, so a later selected generation replaces their active names without accumulating old Setup entries; old files remain local. Unrelated/custom packs, comments and effective last values in duplicate or padded INI sections are preserved. Cancellation stops the builder through Setup's normal process-tree mechanism; failed generation never enables unfinished packs.

The original Windows HD payload pinned Pillow 12.3.0 and NumPy 2.5.2 for embedded Python 3.13 / win_amd64/cp313 and verified imports, resizing and NumPy execution inside that interpreter. Its wheel notices remained in the inventoried metadata. These are dated v0.6.0 payload facts, not replacement pins for current dependency manifests. No Torch, neural model, GPU dependency or artwork was bundled. [Historical validation](research/hd-v060-release-validation.md) distinguishes generation/UI fixtures from the actual packaged install and lists the untested real-install scenarios.
