# settings.ini and keybinds

The game writes `settings.ini` the first time it starts, in the data folder (beside `extracted` and
`save`; with no data folder, beside the executable). Every setting is in it with a comment, so the file
is a complete, editable copy of this page. Edit it with the game closed. A line you delete comes back
with its default; a line the game does not know is kept.

- A name is case-insensitive. Values are `true` / `false` (also `yes`/`no`, `on`/`off`, `1`/`0`),
  whole numbers (out-of-range numbers are clamped to the limits below), or one of the listed words.
  A value the game cannot read is replaced by the default, and `logs/run-*.log.err` says which.
- `RECOMP_SETTINGS=<path>` makes the game use another file; `RECOMP_SETTINGS=none` uses the defaults
  and writes nothing (this is how the test harness runs).
- An environment variable named in the tables below overrides the file for one run and is never saved.
- "Restart" means the setting is read at start-up only.

You do not have to edit the file by hand: the launcher (shown before the game starts) and the in-game overlay (F1)
change the same settings and save as you go. See [Launcher and overlay](launcher-and-overlay.md). For how input works
and what to do when something misbehaves, see [Controllers, keyboard and mouse](10-input.md).

## [launcher]

| Key | Default | Meaning |
|---|---|---|
| `skip` | `false` | Skip the launcher and start the game at once. The launcher shows on every launch unless this is on. Hold **Shift** while the game starts, or start it with `--launcher`, to see it anyway; turn this off in the overlay's Interface page or the launcher's own checkbox. Env `RECOMP_NO_LAUNCHER=1` skips it for one run. |
| `gpu_notice_seen` | `false` | The launcher has shown its one-time notice for an integrated or small graphics card (Intel, or less than 1 GB of its own memory) with HD textures on: it recommends HD textures off and render scale 1. Either answer sets this; `false` shows the notice again. |

## [debug]

| Key | Default | Meaning |
|---|---|---|
| `unlock_all` | `false` | Every fighter and venue is available on any profile, through the developers' own unlock routine in the game, and every profile's items (clothing, hair styles, tattoos, jewellery, Blazin moves, fighting styles) are unlocked once it is the profile in use, a profile created later included: the same edit as the Saves page's Unlock all, without cash or development points (those stay a choice on the Saves page). Offline only: while online (hub, rooms, matches, watching) it does nothing, and ranked and checksums are unaffected. For testing: it changes the profile in memory and asks the game to save it, so keep it off for a save you care about. Restart. Shown in the launcher and the overlay's Diagnostics page as "Unlock everything (offline)". Env `RECOMP_UNLOCK_ALL` (`1` on, `0` off). The test harness turns it on for its runs. [How it works](research/unlock-everything.md). |
| `skip_intro` | `false` | Skip the startup legal screen and EA/THX/intro movies and start at **Press Start**. A brief resource-loading screen and the title's own animation still run. Story cutscenes and idle attract playback keep working. Choose **Interface → Skip startup movies and legal screen** before Play, or restart after changing it in the overlay. Env `RECOMP_SKIP_INTRO` (`1` on, `0` off) overrides the file. [How it works](research/startup-skip-flow.md). |

## [ui]

| Key | Default | Meaning |
|---|---|---|
| `overlay_key` | `F1` | The key that opens and closes the in-game overlay: one key name from the list below. |
| `overlay_pad` | `left_stick_click+right_stick_click` | Pad buttons that open and close the overlay, any pad (the Guide button no longer by default since build 37). Alternatives are separated by commas; buttons joined with `+` must all be held for half a second. Button names are the physical names used in `[gamepad]`. Empty for none. |
| `scale` | `100` | Size of the launcher's and overlay's text and controls in percent, 60-250, on top of your display's scaling (full screen on a large monitor is scaled up automatically). |
| `button_icons` | `auto` | The button symbols in the game's own menus, shops, gym and tips and on the online screens: `auto` (PlayStation symbols when the controller that plays as player 1 is a PlayStation pad, DualShock 3/4 or DualSense; Xbox letters for any other pad and for the keyboard), `xbox` or `playstation` (cross for A, circle for B, square for X, triangle for Y, L1/R1 for LB/RB, L2/R2 for the game's L and R triggers). Applies at once, with and without HD textures, and only on your screen. The online screens' symbols are `online-art/ui/ps_*.png`, which setup draws; the game's own pictures are replaced while they are drawn (`src/hooks/button_glyphs.c`). Launcher **Basics** and **Controls**; overlay **Controls**. Env `RECOMP_BUTTON_ICONS` (a choice name). |

## [cloud]

| Key | Default | Meaning |
|---|---|---|
| `saves` | `true` | Cloud saves (build 91): while you are signed in, the launcher keeps your saves (`save/UserData/45410049` and `save/aside`) on the FFNY Online account service, the newest 5 copies, and offers them on a new PC; restoring always asks and backs up first. `false` sends nothing (what is stored stays until **Delete my cloud saves**). Launcher **Saves**, **CLOUD**: *Keep my saves in the cloud*. Env `RECOMP_CLOUD_SAVES`. See [launcher and overlay](launcher-and-overlay.md#cloud-saves-build-91). |

## [debug]

The play-test recorder: see [Play-test recorder](playtest-recorder.md). Off by default; `--record` on the command
line turns it on for one run. Every key here is read at start-up.

| Key | Default | Meaning |
|---|---|---|
| `record` | `false` | Keep a session under `logs/sessions/` for every run: frame times, events, the sound and the last seconds of pictures. Env `RECOMP_RECORD`. |
| `mark_key` | `F9` | While recording, the key that saves a bug bundle of the seconds before it. |
| `mark_pad` | `back+left_stick_click` | While recording, pad buttons that do the same (on a Steam Deck: hold **View** and press the **left stick** for half a second). Alternatives separated by commas, a combination joined with `+`, button names as in `[gamepad]`; empty for none. |
| `record_fps` | `10` | Pictures a second kept for bundles, 0-30. Each is a read-back from the graphics card. Env `RECOMP_RECORD_FPS`. |
| `record_seconds` | `30` | Seconds before a mark a bundle holds, 5-120. Env `RECOMP_RECORD_SECONDS`. |
| `record_audio` | `true` | Keep the mixed sound (about 11 MB a minute). |
| `record_game_state` | `true` | Log fighters, health and match events (read-only). |
| `auto_bundle_hitch_ms` | `0` | A frame at least this long saves a bundle by itself (five a run at most); 0 is off. Env `RECOMP_RECORD_AUTO_HITCH_MS`. |
| `hang_seconds` | `15` | No frame for this many seconds saves a hang bundle; 0 is off. Env `RECOMP_RECORD_HANG_SECS`. |
| `keep_sessions` | `20` | Sessions kept whole; older ones keep their bundles and events only. |
| `record_guest_ram` | `false` | Crash and hang bundles also hold the game's 64 MB of memory. |

## [display]

| Key | Default | Meaning |
|---|---|---|
| `fullscreen` | `false` | Borderless full screen. **Alt+Enter** or **F11** switches while playing, and the choice is saved. |
| `window_width`, `window_height` | `1920`, `1080` | Window size when not full screen (320-16384 by 240-16384). Resizing the window updates both. |
| `aspect` | `widescreen (auto)` | Picture shape. `4:3` keeps the console's picture shape with black bars; `stretch` fills the window; **widescreen (beta):** `widescreen (auto)` (the screen's shape: 16:9 or 16:10; wider screens get 16:9), `16:9`, `16:10`, `21:9 (experimental)`, `32:9 (experimental)` widen the 3D view (more of the arena at the sides, same vertical view) while menus, HUD and movies keep their shape. Widescreen starts with the game (4:3 and stretch apply at once). Env `RECOMP_ASPECT` (a choice name). See [widescreen](widescreen/README.md). |
| `widescreen_hud` | `auto` | Fight HUD in widescreen: `edges` (screen corners), `centered` (corners of a centred 16:9 box) or `auto` (edges up to 16:9, the box when wider). Restart. |
| `widescreen_cutscenes` | `authored` | Story cutscenes in widescreen: `authored` keeps the game's own 16:9 framing (full screen at 16:9, thin bars at 16:10); `fill` always fills the screen. Restart. |
| `widescreen_side_fill` | `blur` | What is beside 4:3 pictures (movies, menu backgrounds) in widescreen: `blur` (a soft blurred extension) or `black`. Restart. |
| `widescreen_fov_cap` | `150` | The widest horizontal field of view widescreen may use, 90-170 degrees. Restart. |
| `render_scale` | `2` | Internal render height: 1× = 480p, 2× = 960p, 3× = 1440p, 4× = 1920p; width follows Picture shape. For 1080p output, 2× balances sharpness and cost, or 3× renders above the output height for extra sharpness. For 1440p, 3× matches the height. Window size is separate; higher scales cost GPU time. Restart. Env `RECOMP_RENDER_SCALE`. |
| `filter` | `smooth` | How the picture is scaled to the window: `smooth` or `sharp`. |
| `anti_aliasing` | `on` | `on` averages every rendered pixel into the window (no skipped texels when the render scale is above the window size) and softens remaining jagged edges; `off` is the plain single-sample scale. Direct3D 11 (Windows). |
| `sharpen` | `30` | 0-100. Sharpens the scaled picture, less on strong edges and never past the neighbouring pixels' range, so no halos. 0 turns it off. Direct3D 11 (Windows). |
| `anisotropy` | `16x` | `off`, `2x`, `4x`, `8x`, `16x`: anisotropic filtering of the textures the game filters linearly, so floors and walls at a slant keep their detail. Unfiltered sprites keep their texels. Direct3D 11 (Windows). |
| `vsync` | `true` | Pace frames on the display. Used when the refresh rate is a multiple of 60 Hz; other displays use the game's own 60 fps timer, and on those (75, 100, 144, 165 Hz) motion can judder because each frame stays up for an uneven number of refreshes. The log's `[DISPLAY]` line names the refresh rate and which of the two paces the game. `false` shows every frame at once, in a window too where Windows allows it (Windows 10 1607 and later), which can show a tear line and lets a variable-refresh display follow the game. Env `RECOMP_PRESENT_VSYNC`. |
| `low_latency` | `true` | Windows: show a button press as early as possible in fights. The game reads the controller right before each frame instead of one to two frames ahead; a PC that needs that time to draw keeps it ([how](input-latency-tracing.md#from-the-controller-to-the-picture)). Nothing a fight computes changes, online or offline. `false` is the game's original order. Restart. Env `RECOMP_LOW_LATENCY`. |
| `gamma` | `true` | Apply the game's own brightness curve, as the console does. Restart. Env `RECOMP_GAMMA`. |
| `brightness` | `100` | Picture brightness, 50-200, on top of the game's curve: a power curve that moves the mid-tones and keeps black and white where they are. 100 is the console's picture; higher is brighter. Applies at once. Env `RECOMP_BRIGHTNESS`. |
| `vignette` | `true` | The darkened screen edges that venues and some scenes draw (part of the game's post effects). `false` removes them. Applies at once. Env `RECOMP_VIGNETTE` (`1` on, `0` off). |
| `vignette_strength` | `100` | How dark the vignette is, 0-100 percent of the game's own; 0 is the same as off. Applies at once. Env `RECOMP_VIGNETTE_STRENGTH`. [How both work](research/picture-options.md). |
| `crowd_near` | `fade` | Spectators close to the camera. `fade` is the game's own: they fade out but stay faintly see-through (alpha 0.2) in front of the fight; `hide` drops them until the camera moves away. Only the picture changes (online checksums are unaffected). Applies at once. Launcher: Basics and Advanced, Display ("Crowd near the camera"). Env `RECOMP_CROWD_NEAR` (`fade`, `hide`). |

## [audio]

| Key | Default | Meaning |
|---|---|---|
| `next_song_key` | `M` | Skips to the next song of the music playing now, in the menus and in fights (offline and online), with a short "Now playing: <title>" note. One of your own songs (`[music]`) goes on to the next in your list; the game's soundtrack goes on to the next song of its playlist, which holds only the songs that are on. Only your PC hears it: online matches are unaffected (the change is made between two game steps, never in a rollback re-run). Not while you type in a chat. Empty for none. Launcher: Basics, Music ("Next song key"). Test aid: `RECOMP_TEST_NEXT_SONG=40,55` asks for it that many seconds in. |
| `next_song_pad` | *(empty)* | Controller buttons for the same, pressed together (it acts when the last one goes down), e.g. `back+right_shoulder`; alternatives separated by commas, button names as in `[gamepad]`. The game sees the presses too. Off by default. |
| `prev_song_key` | `N` | The previous song, as on a music player: the first press plays the current song from its start; a second one within 3 seconds, or a press in a song's first 3 seconds, goes to the song that played before it (game songs and your own, the last 16; a game song not on the playlist the game has now is passed over). In the menus and in fights, offline and online; only your PC hears it. Not while you type in a chat. Empty for none. Launcher: Basics, Music ("Previous song key"). Test aid: `RECOMP_TEST_NEXT_SONG=b70` (a `b` before the number). See [custom songs](custom-songs.md). |
| `prev_song_pad` | *(empty)* | Controller buttons for the previous song, pressed together, as for `next_song_pad`. Off by default. |

## [gameplay]

| Key | Default | Meaning |
|---|---|---|
| `toughness_fix` | `true` | Fixes a bug of the original game: a profile fighter's first Toughness milestone (win 10 matches with more than two fighters, +1 bonus Toughness) could never be reached, because the game overwrote the win count with 0 or 1 after every match instead of adding to it. On, the wins count and the point is earned at the tenth; nothing is granted for earlier matches. Off is the original game (a count above 1 is then lost again at the next match). Only the profile's save changes; fights and online matches are unaffected. Applies at once. Env `RECOMP_TOUGHNESS_FIX` (`1` on, `0` off). |
| `offline_countdown` | `false` | The start countdown (3 - 2 - 1 - FIGHT!, the fighters held until FIGHT) in offline fights too. Online matches (lockstep or rollback, spectators) always have it, whatever this says, so every PC holds the same steps. Off (build 81 on): offline fights start at the first step with the game's own grey FIGHT! lettering, as in the original game. Read when each fight is set up. Launcher: Basics and Advanced, General ("Start countdown in offline fights"). `RECOMP_START_COUNTDOWN=0` turns the countdown off everywhere. Env `RECOMP_OFFLINE_COUNTDOWN` (`1` on, `0` off). |
| `slow_motion` | `true` | The game's slow motion in offline fights: big hits and Blazin moves (the camera director lowers the match's time scale) and the knockout's slow ramp. Off, offline fights stay at full speed (the pause still stops them). It is not only the picture: the per-step scale `0x3B8F2C` that it changes drives the fighters' animation, timers, regeneration and the round clock, so online matches (lockstep, rollback, spectating) always keep it, whatever this says; it is not a room rule. Overlay: General, Gameplay ("Slow motion in offline fights"); a change applies at once. Env `RECOMP_SLOW_MOTION` (`1` on, `0` off). |

## [recording]

Build 99: recording mode for clean captures. A press hides everything drawn over the fight on this PC: the game's own fight HUD (health and momentum bars, names, clock, combo and points texts, the KO/FIGHT lettering) and the overlay's fight drawings (name tags, win streak, banners, the hill's crown, chat, ping and delay line, voice, notices). Another press shows them again; a note "Recording mode on: F10" (or off) shows for 2 seconds. It works offline and online and changes only this PC's picture: the HUD's draw is skipped, its update and the fight run as before, so online checksums are unaffected. F9's notice and the overlay itself (F1) still show. Not saved: every start begins with it off (env `RECOMP_RECORDING_MODE=1` starts with it on).

| Key | Default | Meaning |
|---|---|---|
| `key` | `F10` | The key that turns recording mode on and off: one key name as in [keyboard] (not the overlay key or F9). Empty for none. The game does not see the press; while a text field takes typing it is typed instead. |
| `pad` | (empty) | Controller buttons that turn it on and off, any pad, while the overlay is shut, as in `[ui] overlay_pad` (buttons joined with `+` are held for half a second; alternatives separated by commas). Empty for none. |

## [language]

| Key | Default | Meaning |
|---|---|---|
| `pack` | *(empty)* | The language mod that is on: its folder in the mods folder (`<data>/mods`, or `RECOMP_TEXTURE_ROOT`); empty plays the game in its own English. The first start with a pack rebuilds its files from your dump into `<data>/cache/language`. Restart. Set by ticking the mod on the launcher's **Mods** page (one language at a time). Env `RECOMP_LANGUAGE_PACK`. [Language packs](language-packs.md). |
| `story_subtitles` | `auto` | Story cutscene subtitles: `auto` (what the language mod asks for; without one, as the game does), `all cutscenes` (every cutscene, English included: the game has English subtitles for all of them), `as the game does` (the opening cutscene only). Restart. Shown in the launcher as **Interface → Language and subtitles**. Env `RECOMP_STORY_SUBTITLES`. |
| `game` | `english` | The game's own language: `english`, or `french`, the translation built into the game (menus, memory-card messages and Story subtitles, which then show in every cutscene; the voices and the menu icon art stay English). Not used while a language mod is on. Restart. Shown in the launcher as **Interface → Language and subtitles**. Env `RECOMP_GAME_LANGUAGE`. [The game's own French](language-packs.md#the-games-own-french). |

## [textures]

| Key | Default | Meaning |
|---|---|---|
| `enabled` | `false` | Use local HD texture packs. Restart. |
| `packs` | `faithful-hd` | Folder names beneath `<data>/mods`, separated by semicolons. Later packs win. Restart. An explicit `RECOMP_TEXTURE_PACKS` enables those packs for one run. |
| `cache_mb` | `2048` | Replacement memory budget in MiB (32–4096), accounting for GPU resources and retained upload data. A budget smaller than a scene's textures makes the game evict and reload them during play. Restart. Env `RECOMP_TEXTURE_CACHE_MB`. |
| `dump` | `false` | Write lossless source PNGs and texture identities to `<data>/hd-work/runtime`. Restart. Env `RECOMP_TEXTURE_DUMP_DIR` can select a different destination. |
| `dump_limit` | `2000` | Maximum new images captured per run (0–65536). Restart. Env `RECOMP_TEXTURE_DUMP_LIMIT`. |

See [HD textures](hd-textures.md) for the pack format and local workflow.

## [online]

The online settings (server, name, voice chat, rollback and the rest) are listed with their comments in
`settings.ini` itself and in the overlay's Online page. The two fight overlays:

| Key | Default | Meaning |
|---|---|---|
| `run_end_reports` | `ask` | Help us find crashes (build 110): with `on`, the launcher's start tells the FFNY Online server, signed in, how the last run of the game ended (closed, crashed and where in the program, or ended from outside, and whether it stood still), with the build, the compiler version, the time and the account. No logs; kept 30 days. With `ask` the launcher asks once and nothing is kept or sent before a yes; "Not now" asks once more at a later start, then it is `off`. `off` deletes what is pending. |
| `rollback_mac` | `false` | Macs only, beta: rollback in online fights on this Mac. Off, fights with this Mac play with input delay for everybody in them. On, everything is as on the other systems (the server's rule and the Rollback setting). Read at start; other systems do not read it. |
| `run_end_asked` | `0` | How often that question was open without an answer. |
| `perfect_banner` | `true` | Show **PERFECT** on the screen for a few seconds when a round is won without losing any health, against the CPU and online (in a Team match: neither fighter of the winning side lost any). It is a picture over the game; the fight is not changed. Env `RECOMP_PERFECT_BANNER`. |
| `name_tags` | `true` | In an online fight, show each player's online name on the line over the fighter's name on the HUD (your own in orange), in every mode with 2 to 4 fighters. CPU fighters get no tag, and offline nothing is shown. Env `RECOMP_NAME_TAGS`. |

Tests only: `RECOMP_TEST_PERFECT=1` makes every round with a winner a perfect, and
`RECOMP_TEST_NAME_TAGS=A,B,C,D` puts those names on the fighters of any fight, offline too.

## [input]

| Key | Default | Meaning |
|---|---|---|
| `keyboard_player` | `auto` | How the keyboard and mouse play. `auto`: their own player after the pads (player 1 when no pad is connected, player 2 with one pad, and so on; merged into player 1 if four pads are connected). `off`: not used. `merge`: added to player 1's pad. `1` to `4`: their own player in that slot. Restart. Env `RECOMP_KEYBOARD_PLAYER`. |
| `ports` | `4` | How many controller ports the game sees, 0-4 (`players` before build 17). Four lets an online room of three or four players use every port. `0` means one per pad plus one for a separate keyboard player. Restart. |
| `backend` | `sdl` | Where pads are read: `sdl` (Xbox, DualSense, DualShock 4, Switch Pro and most others) or `xinput` (Xbox-style pads only, no extra library). Restart. Env `RECOMP_INPUT_BACKEND`. |
| `rumble` | `100` | Rumble strength in percent, 0-100. `0` turns it off. |
| `rumble_floor` | `60` | The game's rumble pulses are brief and often faint (40% strength is common). A pulse weaker than this percent of full strength is raised to it. `0` passes the game's strength through. |
| `rumble_min_ms` | `200` | The game's pulses last 50-200 ms, which many pads do not make felt. A pulse is held at least this many milliseconds, 0-1000, before the game's stop takes effect. `0` passes the game's timing through. |
| `rumble_on_connect` | `true` | Buzz a pad for a quarter of a second when it takes a player, at start-up or when plugged in, so you can tell it works and which pad it is. |
| `hide_cursor` | `true` | Hide the mouse pointer over the game after two seconds without movement (always in full screen). |
| `confine_cursor` | `true` | In full screen, keep the pointer inside the window so a click cannot land on another monitor. |

## [online] input delay line

| Key | Default | Meaning |
|---|---|---|
| `delay_display` | `true` | In an online fight, a small line at the bottom of the screen says how the match plays: `Rollback · 3 frames`, or `No rollback (path 140 ms) · 10 frames` when it plays in lockstep (a path over the rollback limit, a player without rollback, King of the Hill). A frame is 1/60 s: your presses count that many frames after you make them. In a room the same line shows before READY as an estimate (`about N frames`) from the players' pings; the START's own pings decide. A picture over the game only. Env `RECOMP_DELAY_DISPLAY`. |

## [online] cross-play with Android players

| Key | Default | Meaning |
|---|---|---|
| `crossplay_android` | `false` | Build 80: lets quick match, rooms and King of the Hill pair you with players of the community Android port (by contatg), only in builds that FFNY Online has cleared for cross-play (the relay's switch). Off: you only meet PC players. Ranked never mixes platforms. Sent to the relay as CAPS bit 21 when you go online; takes effect the next time you go online. Launcher: Online, "Play with Android players". |
| `p2p_direct` | `false` | Build 90: direct connection (P2P) in 1v1 online fights, used only when the other player has it on too and the relay allows it (CAPS bit 27, its `p2p-allowed` switch). The fight's inputs then also go straight between the two PCs; the relay still carries everything, so a failed direct path changes nothing but a short line. The other player's game gets your IP address (DDoS risk); turning it on asks first. Read at each match. Env `RECOMP_P2P_DIRECT`. Launcher: Online, "Direct connection (P2P) in 1v1 fights"; in the game: online menu, VOICE CHAT. `docs/research/p2p-optin.md`. |

## [gamepad]

Applies to every pad. Which physical control acts as which Xbox control, and the dead zones.

| Key | Default | Meaning |
|---|---|---|
| `left_deadzone`, `right_deadzone` | `15`, `15` | Dead zone of each stick in percent of its travel, 0-90. A stick inside it reads as centred; beyond it the range is stretched so full push is still full. Raise it if a stick drifts. |
| `trigger_threshold` | `5` | How far a trigger must be pulled before it counts, in percent, 0-90. |
| `button_threshold` | `50` | How far a trigger or stick direction must travel to count as a button, when one is mapped to a button control, 10-90. |
| `left_stick`, `right_stick` | `left`, `right` | Which physical stick feeds each Xbox stick: `left`, `right` or `none`. The game uses the right stick for Blazin' moves. |
| one line per Xbox control | the identity | The physical control that acts as that Xbox control; see below. |

The Xbox controls are `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`, `start`, `back`, `left_thumb`,
`right_thumb` (the stick clicks), `a`, `b`, `x`, `y`, `black`, `white`, `left_trigger`, `right_trigger`.
The value is one physical control, using SDL's positional names:

| Name | What it is |
|---|---|
| `south`, `east`, `west`, `north` | The bottom, right, left and top face buttons (Xbox A, B, X, Y; PlayStation cross, circle, square, triangle) |
| `left_shoulder`, `right_shoulder` | The shoulder buttons (L1/R1, LB/RB) |
| `left_trigger`, `right_trigger` | The triggers (L2/R2, LT/RT) |
| `back`, `start`, `guide` | Back/Create/Share, Start/Options, the logo or PS button |
| `left_stick_click`, `right_stick_click` | The stick clicks (L3/R3) |
| `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right` | The D-pad |
| `left_stick_up`, `left_stick_down`, `left_stick_left`, `left_stick_right` and the same for `right_stick_...` | A stick pushed one way, usable as a button |
| `misc1`, `touchpad`, `paddle1` to `paddle4` | Extra buttons some pads have |
| `none` | Unbound |

The defaults are the identity: `a = south`, `b = east`, `x = west`, `y = north`, `black = left_shoulder`,
`white = right_shoulder`, `start = start`, `back = back`, `left_thumb = left_stick_click`, and so on.
Examples: swap A and B with `a = east` and `b = south`; put Start on the PlayStation touchpad with
`start = touchpad`; swap the sticks with `left_stick = right` and `right_stick = left`.

## [keyboard]

The keyboard and mouse are one player's pad. Each line names the keys that press one Xbox control:
up to four, separated by commas (`a = K, Space, Mouse1`). `none` or an empty line unbinds it. A name
that is not a key is ignored and reported in the log.

The 24 lines are named for the Xbox control: `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`, `start`, `back`,
`left_thumb`, `right_thumb`, `a`, `b`, `x`, `y`, `black`, `white`, `left_trigger`, `right_trigger`, then the sticks as
keys: `left_stick_up`, `left_stick_down`, `left_stick_left`, `left_stick_right`, `right_stick_up`, `right_stick_down`,
`right_stick_left`, `right_stick_right`.

### Default keybinds

| Xbox control | Setting | Default keys |
|---|---|---|
| Left stick up, down, left, right | `left_stick_up` ... `left_stick_right` | `W`, `S`, `A`, `D` |
| Right stick up, down, left, right | `right_stick_up` ... `right_stick_right` | `Up`, `Down`, `Left`, `Right` (the arrow keys) |
| A | `a` | `K`, `Space`, `Mouse1` (left button) |
| B | `b` | `L`, `LShift`, `Mouse2` (right button) |
| X | `x` | `J` |
| Y | `y` | `I` |
| Black | `black` | `U` |
| White | `white` | `O` |
| Left trigger | `left_trigger` | `Q`, `Mouse4` |
| Right trigger | `right_trigger` | `E`, `Mouse5` |
| Start | `start` | `Enter` |
| Back | `back` | `Backspace` |
| Left stick click | `left_thumb` | `LCtrl` |
| Right stick click | `right_thumb` | `RCtrl` |
| D-pad up, down, left, right | `dpad_up` ... `dpad_right` | `Numpad8`, `Numpad2`, `Numpad4`, `Numpad6` |

The face buttons sit under the right hand in the shape of the pad's diamond (I top, J left, L right,
K bottom). The left hand has the left stick, the triggers and run. In the menus, W A S D move the
cursor, K or Space confirms and Enter is Start. Which action each Xbox control performs is the game's
own, as on the console.

### Key names

| Kind | Names |
|---|---|
| Letters and digits | `A` to `Z`, `0` to `9` |
| Function keys | `F1` to `F12` |
| Arrows and editing | `Up`, `Down`, `Left`, `Right`, `Home`, `End`, `PageUp`, `PageDown`, `Insert`, `Delete` |
| Common | `Space`, `Enter` (or `Return`), `Backspace`, `Tab`, `Escape` (or `Esc`), `CapsLock`, `Pause` |
| Modifiers | `Shift`, `LShift`, `RShift`, `Ctrl` (or `Control`), `LCtrl`, `RCtrl`, `Alt`, `LAlt`, `RAlt` |
| Numeric pad | `Numpad0` to `Numpad9`, `NumpadAdd`, `NumpadSubtract`, `NumpadMultiply`, `NumpadDivide`, `NumpadDecimal` |
| Punctuation | `Comma`, `Period`, `Slash`, `Semicolon`, `Quote`, `Minus`, `Equals`, `Grave`, `LeftBracket`, `RightBracket`, `Backslash` |
| Mouse | `Mouse1` (left), `Mouse2` (right), `Mouse3` (middle), `Mouse4`, `Mouse5` (the side buttons) |
| Mouse wheel | `WheelUp`, `WheelDown`: each notch is a short press |

`Shift`, `Ctrl` and `Alt` are held while either side is; `LShift` and the others name one side.
Do not bind **F11** or **Alt+Enter**: they switch full screen. Nothing is read while the game window is
in the background.

### Examples

```ini
[keyboard]
; Arrow keys as the d-pad as well as the right stick
dpad_up = Numpad8, Up
; Mouse wheel as the triggers
left_trigger = Q, WheelDown
right_trigger = E, WheelUp
; Space to run instead of grapple
b = L, LShift, Space
a = K, Mouse1
```

To play the keyboard as part of player 1's pad (menus with the keyboard while a pad is connected), set
`keyboard_player = merge` in `[input]`. To use pads only and give the game no keyboard controller,
set it to `off`.
