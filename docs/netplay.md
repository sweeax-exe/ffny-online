# Online play

Two to four players, each with their own copy of the game and the same version of this port, fight
each other over the internet. A small relay server runs the lobby and forwards the inputs; it never
sees game data.

## What you need

- A relay server everyone can reach. One small Linux VPS is plenty (for example a Hetzner CX22):
  the relay uses a few MB of memory and a few kB/s per match. Setup steps:
  the relay's README in the private server repository (sweeax-exe/ffny-server). The default port is **27777/udp**.
- Both players: this port installed from their own dump, the same version.

## Playing: ONLINE in the main menu

The game's main menu has an **ONLINE** entry in its bottom-left slot (made by the setup from your own
copy of the game, `scripts/apt-patch.py`; the art and fonts of the online screens come from it too,
`scripts/online-art.py`). Choose it with A:

1. The online screens open over the menu and connect to the **server**: Europe (`play.defjam.online`),
   US East (`na.defjam.online`, Ashburn; "North America" until build 37) or US West
   (`west.defjam.online`, Hillsboro; build 38). **Automatic** (the default) asks every server for its
   ping when the screens open and takes the lowest, once per session; the chip at the bottom right shows
   the server, its ping and who is online, and **X** opens the picker (Automatic, Europe, US East, US
   West, each with its ping and players; a server that does not answer shows OFFLINE). The launcher's
   settings (Basics, Online) have the same choice; `[online] server` is `auto`, `eu`, `na` (US East),
   `west`, `all` or a relay's address (the `both` of builds 31..37 reads as `all`). Accounts, statistics,
   the leaderboard and updates are the same everywhere (they stay on the Europe server).
   **All servers** (build 31 "Both servers"; `[online] server = all`) lets the player decide whom to play:
   the hub connects like Automatic (the chip says ALL SERVERS and the server it is on), FIND A ROOM lists
   the rooms (King of the Hill too) of all three servers, the lowest ping first, each with its server and
   this PC's ping there, and joining a room on another server moves the hub there by itself (leave,
   connect, join by code).
   **QUICK MATCH searches in stages** (build 38, for every choice but a relay's own address; not King of
   the Hill): it starts on the home server (the chosen one; with Automatic and All the lowest ping) and
   waits there alone for 10 seconds; then, with Automatic and All, the other US server is searched too
   (US East and US West are about 65 ms apart; Europe has no such neighbour); from 30 seconds on every
   server is searched, a fixed choice too, so nobody waits forever. The room says where it searches
   ("Waiting for another player on US East and US West...") and a notice says when the search widens
   ("Looking on US West too...", "Looking on every server..."). A player waiting in a quick room of the
   same mode on a searched server is met there: of two such players the one whose room is younger moves
   to the older room's server (within 2 s of each other, the one on US West moves to US East or Europe,
   the one on US East to Europe), with a notice and the ping there; the older one moves only once the
   younger room has waited 40 s, so two players never move at once and swap. At most three moves per
   QUICK MATCH; the search time is kept across a move, and the next QUICK MATCH starts on the home
   server again.
2. **QUICK MATCH** (left/right picks the mode) puts you straight into an open room of that mode, or
   opens one that the next players are put into. **FIND A ROOM** lists the open rooms; **CREATE A
   ROOM** sets the mode, the players, the venues to vote on and whether the room is listed.
3. In the room press X to **choose your fighter** from the roster (the game's portraits) and A to
   get **READY**; the host can change the room settings with Y while nobody is ready.
4. When everyone (at least two) is ready, three venues go to the **vote**: left/right and A, within
   15 seconds. The most votes win; a tie is decided at random.
5. The match then starts by itself on every PC. Modes with more fighters than players fill the free
   places with CPU fighters. After the summary press A: the room readies for the next one.

In a room every player's card shows their ping to the server (players of build 30 and later report it),
and a red line warns when a match would have a high ping (above 150 ms between the two slowest players:
inputs will feel delayed). Ranked play searches every server: one matchmaker on the account service pairs
players from Europe, US East and US West, and the set is played on the relay with the better ping for both
(the game moves there by itself). Should the current server not offer ranked at the moment, the RANKED MATCH
entry says so and switches over with A.

Modes offered online: One on One, 3-Way, Free for All and, on a relay that takes them, **8-Way** (five to
eight fighters, everyone for themselves) and **8-Way Teams** (3 vs 3, 4 vs 4). An 8-way room shows its seats
in two rows: move the cursor to an open seat and press A to sit there (in a team room the row is the side),
the host removes the player under the cursor with LB. Open seats go to CPU fighters when everyone in the
room is ready (two players are enough), or the room waits for players, as its host chose; the host can also
give seats to CPU fighters for good. The game's own fighters only (the banned tier is the host's choice),
never ranked. CREATE A ROOM's X plays the same fight offline against CPU fighters. Quick Match opens or
joins a room for eight and shows how many players wait in one; with two ready it counts down 25 s for more to come in. Wire format: `docs/netplay-protocol.md`. The
fight's first-time help cards (BLAZIN', weapon, KO) are skipped in online matches: they depend on
each player's save and would pause only one of the games.

## Turf War

Crews fight over New York's venues. While Turf War runs, the hub shows **TURF WAR** under MY STATS
(the entry is hidden while it is off). It has two tabs (LB/RB, or click them):

- **MAP**: the 18 venues by borough. Each row shows the crew that holds it (its tag) or **OPEN**, a blue
  ring while it is protected, an orange **VS** while it is challenged, and BOSS on the boss venue.
  The panel on the right shows the selected venue: who holds it and for how long, how often it was
  defended, how long its protection lasts, and an open challenge with its crew and how long is left to
  play the battle.
- **SEASON**: the month's season with its days left, the crews' standings (points and venues held) and the
  top crews of past seasons. The header also shows your crew, its place, venues and points.

A crew's **Boss or a Lieutenant** can act from the map (members see it read-only):
**CHALLENGE** a venue another crew holds, **CLAIM** an open venue (pick the crew to fight for it from the
list), and on your crew's challenges **SET UP BATTLE** (3 v 3) or **CANCEL CHALLENGE**. A challenge or a
cancel asks for a second press. When something is not possible the panel says why, in the server's words.
The battle itself is an ordinary crew battle: the other crew accepts it, then both join it from the crew
page; its screen says which venue it is for and, at the end, what it did to the map. Sign in with Discord
to see your crew and act; the map is visible to everyone.

## Tournaments

Signed in with Discord, the hub shows **TOURNAMENTS**: every tournament on FFNY Online that is coming up, open for
sign-up, running or lately finished, with its start in your PC's time, its players and what you are in it. A opens one:

- **BRACKET**: every round with the names, the score and LIVE marks, the winners' side above, the losers' side below
  and the grand final at the right; your own matches are marked. It opens on your match, or else on the first live one,
  and stays up to date by itself. The left stick, the d-pad or a click selects a match, the right stick or dragging
  moves the view, LT and RT or the wheel zoom. A round robin shows its matches by round and a table of the standings.
- **PLAYERS**: the seeds and who has checked in, later the places; **RULES**: the format, the set lengths and the
  host's own words.
- **SIGN UP**, **WITHDRAW** and **CHECK IN** are at the bottom while they are possible. When the sign-up is on
  start.gg, the page shows the web address instead.
- **YOUR MATCH IS READY** comes up on every online page, in a room and on the main menu, never during a fight (then it
  comes after it): the opponent, the tournament and, when the server says it, the time left before you lose by no-show.
  A line at the bottom stays until you enter the match or it is decided, and one reminder comes when time gets short.
  START (OPTIONS; P on the keyboard) goes into the match; in a room it asks for a second press, since you leave the room.
- **PLAY MY MATCH** on the tournament's page does the same. You are
  taken to the server the match is on and into its room. If you lose the connection, choose it again: you get your
  place back and the set goes on. After the set you are back on the tournament's page.
- **WATCH LIVE** on a live match takes you into its room as a spectator. While a fight is under way the room shows the
  score and says that you are in from the next one; it then plays on your screen, and so does the rest of the set.
- **GAMES** on a finished match lists its games: the stage, both fighters and who won.

The server runs the set by the tournament's rules; the game only shows them and sends your choices:

- The room shows the round, **best of N**, the score, and every game played: the stage, who won, both
  fighters (a draw is replayed on the same stage). Room settings and the venue vote are not there.
- **Coin toss**: before game 1 the server tosses a coin. The page says who picks first; that player
  readies with their fighter first, and the other sees it before choosing.
- Game 1 is on the tournament's start stage. After each game, with **loser picks** on, the loser picks
  the next stage from the list the server offers (stick or mouse, A), before the countdown runs out (then
  the server picks one at random). With **Dave's rule** the list leaves out the stages where the loser
  already won in this set. The other player sees "waiting for ... to pick a stage".
- With **winner keeps the fighter**, the winner of a game plays the same fighter in the next one: the card
  says LOCKED, and CHOOSE FIGHTER is not offered. Stock-only tournaments do not take created fighters.
- Before each game its stage shows for a few seconds; A starts it sooner.
- Leaving the room (B twice) or a lost connection during a game loses that game. A player who is out of
  the room for the tournament's DQ time forfeits the set; the page counts it down. When the set is over
  the page shows the winner. In a bracket the result counts at once and the next match opens; a match the host made by
  hand waits for the host to confirm it.
- When the host decides your match on the tournament's page (the other player never came), or opens it again to be
  played once more, the room says so within about half a minute while no fight runs. Leave the room; if the match is to
  be played again, choose PLAY MY MATCH once more.

Older builds cannot enter a tournament room: the server asks them to update.

## Watching a match (spectator mode)

**The spectator overlay** (`src/hooks/spectate_ui.inc`, rules in `spectate_rules.c`): only a watcher's PC draws it, from
what it has received already; the fighters' games are not touched. Above the fight HUD (y 0..35 of 480): LIVE and the
tournament's name, the round, best of N, the game's number, both players with their Discord picture (the fighter's portrait
without one), the games won, how many watch. Outside tournaments it shows the room's name and wins in a row. Below: the chat's
last lines and the buttons. X (H on the keyboard) hides everything the port draws over the fight until it is pressed again or
the game closes. Three or four fighters get their names in one line; an 8-way fight has no bar (its panels stand at the
picture's top) and King of the Hill keeps its own strip. The score shown is the one the fight started with, so a watcher who
is a few seconds behind does not see the result early. In a tournament set the relay
keeps the watchers' chat from the two players, from the first START until the set is decided; in every other room it goes to
everyone, the fighters included. The chat's bar says which.
TSET carries neither the tournament's name nor account ids: both come from the tournament's page
(`/api/game/tournaments`). Tests: `RECOMP_TEST_SPECTATE_KEYS="8:hide,12:hide,20:leave"`, gallery pages `spectate*`.

In **FIND A ROOM**, RB (**WATCH**) on a room, or RB on the code screen, watches that room instead of
joining it (relays that take spectators; not King of the Hill or ranked rooms). The room shows
SPECTATING and the players' cards; the players see "WATCHING: <names>". Every match that starts while
the spectator is there is run on its PC from the players' inputs (no local fighter) and shown with the
spectator overlay; afterwards its game goes through the summary by itself and is back in the room
for the next match. START on the controller or ESC on the keyboard stops watching the fight (ENTER is the room chat), as does B
pressed twice; in the room, B leaves it. A match already running is watched from the next one. Design and limits:
`docs/research/spectator-mode.md`. Tests: `RECOMP_NETPLAY=spectate` (watch the first listed room, or
`RECOMP_NETPLAY_SPECTATE=<code>`), `RECOMP_TEST_READY_SPECTATORS=<n>` on the players (ready only while
n watch), `dj.py scenario online --spectators 1`.

## Playing a friend

Create a room that is not listed ("By code only") and tell your friend the code shown in the room;
the friend joins it from FIND A ROOM by code, or from the room list if you leave it listed.

**Input delay**: each press takes effect this many steps (1/60 s each) later on every screen. In a
hub match it is set by itself: after `START` every PC sends the others its ping to the server
(worst of the last five), and all derive the same delay from the two slowest players, half of
each round trip plus one step, between 2 and 10. A code match uses the host's setting.

## Signing in without Discord

Online fights need a signed-in FFNY Online account. Besides **Sign in with Discord**, the launcher's Account
card offers **Without Discord** (and the overlay's Online page, F1, **Sign in without Discord...**) once the
account service has it switched on (server `docs/password-accounts.md`; off by default, the game asks
`GET /auth/password/status` and shows nothing while it is off). It is for players where Discord is blocked and
for players without Discord.

- **Sign in**, **New account** (a username of 3 to 16 letters, digits, `.`, `_` or `-`, which is also the first
  FFNY name, and a password of 8 or more characters; no email), **Forgot password**: there is no email reset,
  so an admin gives a one-time reset code (`/password-reset` in the bot) and the player enters it with a new
  password.
- Signed in: **Add password...** gives a Discord account a username and password (one account, both ways in);
  **Password...** changes it (every other PC is signed out); **Link Discord...** links a Discord account to an
  account without it, in the browser once.
- A pad types on the dialog's own keyboard (d-pad, A types, X deletes, Y shift, START sends, B closes); a
  keyboard types into the fields as usual. The in-game online hub only points there.
- The request carries the PC fingerprint the match reports carry (`anticheat.c`, `ac_pc_id`), so the service
  records the PC and network exactly as for a Discord session and refuses new accounts from a banned PC or
  network. Nothing of it contacts discord.com: the sign-in goes to `play.defjam.online` only, and an account
  without Discord has no Discord picture.
- From build 126 the same requests, the Discord sign-in's last step, the check of a saved sign-in
  (`POST /api/me/device`) and the match reports also carry hashes of up to four hardware values and the name of a
  virtual machine (`ac_device_json`; which values, and why those: `hw_info.h`). The values themselves are neither sent
  nor logged; under Wine there are none. A refusal (HTTP 403) shows the service's sentence.
- `account.dat` keeps, after the token, the name and the username, a fourth line (`d`, `p` or `dp`: how the
  account signs in) and the username of the password sign-in; older builds read the first three lines as
  before. The password itself is never stored or logged by the game.
- Tests: `RECOMP_TEST_PASSWORD=create|signin:<username>:<password>` signs in that way at start, only with
  `RECOMP_ACCOUNT_SERVER` on this PC; `RECOMP_LAUNCHER_PAGE=password` (`password-new`, `password-forgot`,
  `password-change`) opens the dialog, `RECOMP_TEST_PW_FILL=user|password` fills it and
  `RECOMP_TEST_PW_SUBMIT=1` presses its button. `python tools/defjam-mcp/dj.py scenario online --password`
  runs two copies with such accounts in one room; `scripts/test-password-launcher.py` takes the launcher's
  pictures against a local account service.

## How it works

- **Menus:** each PC streams its player's controller to the other about 100 times a second; the
  other PC shows it as the second controller.
- **Hub matches:** the server's `START` names the mode, venue, players and fighters and a random
  seed; each PC replays the front end's own match-setup calls with them (`src/hooks/automatch.c`).
- **Fights:** every simulation step uses, for every human fighter, the controller entry their player's PC
  captured `delay` steps earlier. Every random generator is seeded from the session instead of the
  clock. Every 60 steps the PCs compare a checksum of both fighters (state, position, facing,
  health); a mismatch is logged as `[NETPLAY] desync` and shown on the Online page. Since build 35
  the checksum message also carries the raw fields per fighter, the two pre-fight CLogic generators'
  hashes, the crowd hash, and the shared generator, the time scale and the match generator apart
  (`src/hooks/netplay_check.h`); they do not decide anything, but `[NETPLAY] desync fields:` then
  names each word that differs, here and there. Since build 35 every PC also seeds the shared
  generator (0x39C0E0) at the start of every online step (`RECOMP_NETPLAY_GEN_PIN=off` disables it
  for comparisons), so draws made outside the step on host timing cannot part the PCs.
- **Languages (build 44, upstream v0.13.0):** the game's own French (`[language] game = french`) and
  language mods change text, subtitles, fonts and menu art, not the fight. Two PCs with different
  languages play together; a French and an English copy stayed in step in the two-copy test. The game
  files' print sent with each START (`make_data_print`) hashes the fight files as the game opens them
  (since build 72 also the animation archives `motion/wres_all.viv`, `blazin.viv`, `base00.viv` and
  `assets/v2ta.viv`, about 80 MB, hashed once on a background thread from the start of the game),
  a language mod's rebuilt copy included, so a mod that rebuilds one of those files shows the "game
  files differ" notice; one that only translates text archives does not. A mod's changes to
  `default.xbe`'s data sections (strings) are not part of the print.
- **Known limit:** the crowd is animated during loading on the host's own clock, and spectators
  can push fighters, so a long fight can still drift apart. The checksum reports it when it happens.

## Testing without a second PC

`RECOMP_NETPLAY=host|join`, `RECOMP_NETPLAY_SERVER=127.0.0.1` and `RECOMP_NETPLAY_CODE_FILE=<file>`
start a session without the launcher: the host writes its room code to the file and the guest
reads it. `RECOMP_NETPLAY=quick` (with `RECOMP_NETPLAY_FIGHTER=<id>`) enters the hub, quick-matches,
readies and votes by itself. Run a local relay (`go run ./cmd/relay` in `server/relay`) and two
copies of the game. Three or four copies also get `RECOMP_TEST_READY_PLAYERS=<n>`: a copy readies (or,
on the hill, answers a call) only while its room holds `n` players. The relay starts a room's vote as
soon as two are in and every one of them is ready, so without it the first two copies started their
match before the third joined, and that one opened a room of its own (`dj.py scenario online --players
3` and `scripts/netplay-hub-test.ps1 -Players 3` set it).

Turf War without a server: `RECOMP_TEST_TURF=<file>` answers the map and season requests from that text
file (`tests/fixtures/turf-sample.txt` is a sample), so TURF WAR shows in the hub; its actions are
logged, not sent. The gallery's `turf` pages (`dj.py scenario gallery --env
RECOMP_TEST_ONLINE_GALLERY_ONLY=turf,hub-turf`) show the same sample, or that file when it is set.
The map page is the Turf Map v2 design (`src/hooks/turf_map.inc`): the city in a 1600x960 design space fitted to
the window, LB / RB fly to a borough, the stick or d-pad moves between pins, A acts on the picked venue (opening
its details), X shows or hides the details, Y the season's standings, R3 (or V) watches a turf battle under way
when the map's `live=` line names its room. Pages `turf`, `turf-zoom`, `turf-detail`, `turf-open`, `turf-claim`,
`turf-member`, `turf-why`, `turf-season`.

The server choice: `RECOMP_NETPLAY_SERVER=auto|eu|na|west|all` with `RECOMP_NETPLAY_SERVER_EU`,
`RECOMP_NETPLAY_SERVER_NA` and `RECOMP_NETPLAY_SERVER_WEST` naming local relays (one started with
`-test-lag 150ms` answers like a far one; a test sets all three, `127.0.0.1:9` for one it does not run, so
no copy reaches a live relay); `RECOMP_TEST_SERVER_SWITCH=<ms>,<eu|na|west|auto>` switches the server in
the lobby the way the picker does before quick-matching. `scripts/netplay-hub-test.ps1 -NaRelayPort 27858
-EuLagMs 150 -Server auto` runs it end to end (`-WestRelayPort 27859` adds US West); `relayprobe -mode
status` asks one relay for its `STATUS`.

All servers: `RECOMP_NETPLAY_SERVER=all`; `RECOMP_TEST_JOIN_LISTED=<s>` makes a `quick` copy join the
first open room its room list shows instead (moving to another relay when the room is there).
`scripts/netplay-hub-test.ps1 -NaRelayPort 27858 -NaLagMs 150 -Servers na,all -JoinListed 1` has a copy
on US East open a room that a copy on All finds and joins; `-Servers na,eu -JoinListed 1` shows that a
copy on Europe never lists US East's room. The staged quick match: `-NaRelayPort 27858 -WestRelayPort
27859 -Servers na,west` starts the copies on US East and US West, and the younger one moves to the other
after 10 s (`[NETPLAY] tests: quick match searching on ...` and `moving the quick match to ...`);
`-Servers eu,west` meets after 30 s. `relayprobe -mode roomlist` asks one relay for its `ROOMLIST`.
