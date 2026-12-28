# Updates

The launcher offers new builds itself. Because every PC builds the game from its own dump, an
update is a new **setup** (source and tools, no game data): the launcher downloads it and starts
it in update mode, which rebuilds the game from the game files the installation already
extracted, with a progress bar. Saves, settings and HD textures stay.

While it runs, the GAME card and the update window show the step ("Step 6 of 8 · Translating the
game code"; the narrow card heads with the name and puts "Step 6 of 8" under the bar), the setup's
current line, the percentage and the time so far. The setup runs hidden
with `--status-file <status>` and writes three small files the launcher reads every half second:
`<status>` (the current line), `<status>.progress` (0-1000) and `<status>.stage`
(`<index> <total> <key> <name>`, e.g. `5 7 lift Translating the game code`; the launcher counts its
download as step 1, so that is step 6 of 8). A launcher that does not read the stage file, or a setup
that does not write it, still shows the line and the bar.

## How it is trusted

- `latest.json` on the update server names the newest build, its version, release notes, the setup
  file, its size and its SHA-256.
- `latest.json.sig` is an ECDSA P-256 signature over the manifest's exact bytes. The launcher has
  the public key built in (`src/hooks/updater.c`) and ignores a manifest that does not verify.
- The setup is only started when its SHA-256 matches the signed manifest. Since build 108 the
  setup and the launcher are also Authenticode-signed (docs/releasing.md, "FFNY Online builds");
  `latest.json` names the signed setup's SHA-256 and size, so the launcher needs no change.
- So neither the server nor the connection has to be trusted, and plain HTTP is enough.
- The private key is `%USERPROFILE%\.defjam\update-signing-key.pem` on the publisher's PC, never
  in the repository or on the server. **Back it up.** Losing it means shipping a setup with a new
  public key by hand; leaking it lets someone else sign updates.

## Publishing a build

1. Raise the number in `config/remaster-version.txt` and commit everything.
2. `.\scripts\publish-update.ps1 -Notes "What changed, in a sentence or two."`
   It builds the setup, writes and signs `latest.json`, checks the signature and uploads the setup,
   the signature and then the manifest to `/opt/defjam-relay/updates` on the server
   (`-NoUpload` to stop before uploading).
3. Launchers offer the build at their next start (Install now / Later), and on the General page.

### Linux, Mac and Xbox

The same signed manifest names each other system's newest build under keys of its own: `linux_build`, `linux_version`, `linux_setup` (a
plain file name), `linux_sha256`, `linux_size`, and the same with `mac_` or `xbox_`; `linux_notes` is optional. The game there reads only
these; the Windows launcher, old ones too, looks for `"setup"` with its quotes and never sees them
(`tests/unit/test_updater_linux_manifest.py`, `test_updater_beta_native.py`).

- **Each system has its own newest build.** A build that is only out for Windows is no update for Linux: no window, no button, and
  the relays do not call the Linux build too old. The GAME card then says "Ready to play" and "Build 131 is not on Linux yet".
- The signature check is the same one, over the whole file.
- A plain release is the Windows one. `publish-update.ps1 -Linux` takes both setups from the same CI run (`windows-setup-assets`,
  `linux-setup-assets`), checks the Linux one like the Windows one, writes the keys and uploads both before the manifest. Betas
  and `-LocalBuild` carry no Linux setup.
- A release without `-Linux` keeps the live manifest's keys of the other systems, so leave their setups on the servers.
  `-DropSystems` takes them out. `-NoUpload` does not read the live manifest and so has none of them.
- Players on different build numbers do not meet, whatever the switches say ([crossplay.md](crossplay.md)). For crossplay
  publish both systems together.
- Like the Windows setup these hold source and tools. Never publish a built game.

**On the player's computer** (`src/hooks/updater.c`, `src/app_linux/setup.cpp`, `setup/linux/launcher.sh`): "Install now" in the
launcher downloads the AppImage to `<install>/update/`, checks its size and SHA-256, and runs it without a window
(`--background-update`). It builds the new version beside the old one, from the installed game files, and refuses a build that is
not newer. The launcher shows the progress; "Restart" starts the new version. If a new version ends within seconds of its first
start with an error, `launcher.sh` goes back to the version before, which is kept until the new one has run.

On a Mac "Install now" downloads the dmg, checks its size and SHA-256, copies the setup app out of it into `<install>/update/` and
opens it with this installation chosen (`-FFNYUpdateFolder <install>`). The player goes on in its window. `publish-update.ps1` has no
switch for the Mac yet.

## Beta updates

From build 127 the team can give a build to single players first.

1. Raise the number in `config/remaster-version.txt`, commit and push it to a branch CI builds. A number is used once: the
   public build after a beta needs a higher one, or the beta players would not be offered it (the script checks both ways).
2. `.\scripts\publish-update.ps1 -Beta -Branch <branch> -Notes "What to test."` makes `build/update/FFNY-Beta-<build>.zip`:
   `beta.json` (the manifest with `"beta": 1`), its signature and the code-signed setup. Nothing is uploaded.
3. Upload the zip in the team's admin menu (server repository, `docs/admin.md`) and unlock it for players there.

A launcher with a signed-in player asks `GET /api/updates/beta?build=<its build>` beside the public manifest, checks the same
signature with the same key, and takes the beta when it is newer than both this build and the public one. Beta players applied for
it, so it installs **without asking** and the launcher restarts itself (`updater_beta_auto`): at its start, or within five minutes
while it is open. After two tries for the same build it only offers a button. The setup comes over
HTTPS with the player's sign-in and goes on where a dropped line stopped it. Everyone else is told nothing. A manifest without
`"beta": 1` is refused there, and one with it is refused as `latest.json`.

- Beta players play online **with everyone**: the second line of `config/remaster-version.txt` names the public build, and the beta
  uses that build's fingerprint (`updater_online_build`), e.g. `128` and below it `127`. This is only right while the fights
  calculate exactly alike. A beta that changes fighters, moves, damage, venues' rules, the lifted code's overrides or the online
  protocol would put **both** games out of step, the other player's too: leave the second line out and publish with `-OwnPool`;
  then its players only meet each other. Before handing out a beta that plays with everyone, play the release test with one
  copy on the public build and one on the beta. A public build never has a second line (the script refuses).
- A beta that waits to be installed does not close online play (`updater_public_build`).
- Taking a beta back stops new installs; it does not remove an installed one. That player gets the next higher public build, or
  runs the normal setup from GitHub.

### Files instead of a build

From build 128 the same menu takes **any zip**, for songs or changed game files, without a signature or a build. The server sorts it into
`music/`, `override/`, `mods/` and `extras/` of the data folder; the launcher (`src/hooks/beta_files.cpp`) asks
`GET /api/updates/files?have=<ids>` at its start and every five minutes and puts the files there without asking. A file that was there
before is kept in `<data>/beta-files/<id>/old` and comes back when the team takes the package back or another account signs in; a file
the player changed since stays. Because nobody signs these packages, programs (`.exe`, `.dll`, scripts, ...) and every other folder are
refused on the server and again in the launcher. Files that fights are calculated from (`k_fight_files` in `netplay.c`) work, but
their players then only meet others with the same files; the menu says so. A package holds up to 70,000 files, of any size; the player's
drive needs twice that while it goes in. PLAY stops a download (`beta_files_stop`), and the next launcher goes on where it was.

## The server side

The relay (`server/relay`) serves the update folder over HTTP on TCP **27778** when started with
`-updates-listen :27778 -updates-dir /opt/defjam-relay/updates` (the systemd unit does). It answers
only GET and HEAD for plain file names in that folder.

## A development checkout

A copy built from source has no `installed.json` above it; its launcher reports a newer build but
does not install it. Update the source and build as usual.
