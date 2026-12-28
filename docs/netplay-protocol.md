# Netplay relay protocol (version 1)

Online play pairs two copies of the port through a small relay server (for example on a
Hetzner VPS). The server only matches players into rooms and forwards their packets; it
never runs the game and never sees game data. Everything game-specific (inputs per
simulation step, checksums, seeds) is an opaque payload to it.

```
 player A (host, slot 0) --UDP--> relay --UDP--> player B (guest, slot 1)
                         <--UDP--       <--UDP--
```

Why a relay and not direct connections: no port forwarding, no NAT traversal, and both
players see the same path. The cost is one extra hop (a few milliseconds to a nearby
data centre).

## Transport

- UDP, default port **27777**. One datagram is one message; at most **1200 bytes**.
- All integers little-endian. Strings are UTF-8, length-prefixed (u8), never NUL-terminated.
- Every message starts with the same 6-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `DJNP` (0x44 0x4A 0x4E 0x50) |
| 4 | 1 | protocol version, `1` |
| 5 | 1 | message type |

Messages with a wrong magic, an unknown version or type, or a bad length are dropped
silently (no reply), so the server cannot be used to reflect traffic.

## Messages

### Client to server

| Type | Name | Body after the header |
|---|---|---|
| 0x01 | `HELLO` | `mode` u8 (0 = create room, 1 = join room), `room` 6 bytes (ASCII `A-Z2-9`; zeros when creating), `build` 8 bytes (build fingerprint, must match the other player's), `name` string (1..24 bytes) |
| 0x04 | `DATA` | `token` 8 bytes, `payload` (the rest, 1..1150 bytes) |
| 0x05 | `PING` | `token` 8 bytes, `nonce` u32 |
| 0x07 | `BYE` | `token` 8 bytes |

### Server to client

| Type | Name | Body after the header |
|---|---|---|
| 0x02 | `WELCOME` | `token` 8 bytes (random; required in every later message), `slot` u8 (0 = host, 1 = guest), `room` 6 bytes |
| 0x03 | `PEER` | `slot` u8 of the peer, `name` string. Sent to both players when the room is full, and again to the remaining player (with name length 0) when the peer left or timed out |
| 0x04 | `DATA` | `from` u8 (sender's slot), `payload` (verbatim) |
| 0x06 | `PONG` | `nonce` u32 (echoed) |
| 0x08 | `ERROR` | `code` u8, `text` string |

Error codes: 1 room not found, 2 room full, 3 build mismatch, 4 bad name, 5 server full,
6 rate limited, 7 unknown token (the client should start over with `HELLO`); 11 this PC is already
online on this relay (build 46, "One session per PC" below).

## Rooms

- `HELLO` with mode 0 creates a room with a fresh random 6-character code from the
  alphabet `ABCDEFGHJKLMNPQRSTUVWXYZ23456789` (no 0/O, 1/I) and makes the sender slot 0.
- `HELLO` with mode 1 joins the room as slot 1 if the build fingerprints match.
- A room holds two players. When both are present each receives `PEER` about the other.
- A repeated `HELLO` from the same address and port that already has a token is answered
  with the same `WELCOME` (lost replies are retried by the client every 500 ms).
- A client is known by token and source address. A known token from an address no other client
  holds moves that client there (a router that changed its port, a laptop that changed
  networks): the session, its room and a running match go on. Any other token mismatch is
  answered with `ERROR 7` at most once per second, then ignored.
- Idle timeout: a client that sends nothing for **15 s** is removed (clients send `PING`
  every second). A room with no players is deleted at once; a room that never got a second
  player is deleted after **10 minutes**.

## Limits (server side)

- At most 512 rooms and 1024 clients; beyond that `ERROR 5`.
- Per source IP: at most 10 `HELLO` a minute (`ERROR 6`), and at most 400 messages a second
  in total (excess dropped silently). 60 Hz lockstep with redundancy needs about 60-120.
- `DATA` is forwarded only between the two members of one room, never anywhere else.

## Lobby extension (rooms, quick match, voting)

Same header (version byte 1); new message types from 0x10. A server without the extension drops
them silently, so a client that gets no answer to `LIST` within 2 s treats the server as
rooms-by-code only. Everything above stays as it is: a two-player room made by `HELLO` mode 0 and
joined by code still works, and `PEER` is still sent in rooms of two.

### Being in the lobby

`HELLO` with **mode 2** ("lobby") puts the client in no room: `WELCOME` has slot **0xFF** and a
room of six zero bytes. The token, `PING`, `BYE`, the idle timeout and the limits are as before.
From the lobby the client lists, creates, joins or quick-matches; inside a room `LEAVE` returns it
to the lobby with the same token.

### Room settings (the `Settings` block)

| Field | Size | Meaning |
|---|---|---|
| `name` | string | 1..24 bytes, shown in the list |
| `public` | u8 | 1: listed; 0: join by code only. Quick match joins only rooms QUICK made ("Quick: <player>"), never a player's own room |
| `mode` | u8 | front-end match type: 0 One on One, 1 Team (2 vs 2), 2 3-Way, 3 Free for All, 6..11 the special matches; 0x40/0x41 King of the Hill; 0x42 FFA rotation |
| `max` | u8 | players 2..4 (a Team room: 4; a special match: 2) |
| `rounds` | u8 | 0 = the game's default; otherwise the rules index the game takes |
| `pool` | u8 count (1..32) + count x u8 | the venues to vote on (`venue.xml` feID) |

Since FFNY Online build 39 the relay holds every room to its mode, in `CREATE` and `SETTINGS` alike:

- **Team** (mode 1): `max` is 4, and the room starts (the vote) only with four players present and ready, room
  slots 0 and 1 against 2 and 3 (`docs/research/team-and-special-match-types.md`).
- **Special matches** (modes 6..11: Demolition, Inferno, Subway, Window, Cage, Ringout): `max` is 2 and `pool` is
  the mode's own venue (feID 17, 24, 11, 26, 10, 8). With both ready there is no vote: `START` follows at once,
  on that venue. `QUICK` of such a mode opens or joins a room of it.
- **More than two fighters** (Team, 3-Way, Free for All): the pool loses Gun Hill Garage, Red Hook Tire Co. and
  Crow's Office (feIDs 17, 24, 26), which have one-on-one start tables only; a pool of nothing else becomes the
  mode's quick pool. One on One and King of the Hill keep them.

A room can therefore come back in `ROOM` with other `max` and `pool` than were asked for.

### Client to server

| Type | Name | Body after the header |
|---|---|---|
| 0x10 | `LIST` | `token` 8, `mode` u8 (0xFF = any) |
| 0x12 | `CREATE` | `token` 8, `Settings` |
| 0x13 | `JOIN` | `token` 8, `room` 6 |
| 0x14 | `QUICK` | `token` 8, `mode` u8, `max` u8 |
| 0x15 | `SETTINGS` | `token` 8, `Settings` (the host only; refused while voting or playing) |
| 0x16 | `READY` | `token` 8, `ready` u8, `fighter` u8 (`fighter.xml` ID the player wants) |
| 0x17 | `VOTE` | `token` 8, `choice` u8 (0..2: index into the candidates; 0xFE: RANDOM, only from a client the relay answered `CAPS` bit 14: when RANDOM has the most votes, ties at random as for any candidate, the relay draws the venue from the room's pool) |
| 0x18 | `LEAVE` | `token` 8 |
| 0x1B | `OVER` | `token` 8 (this client's match has ended) |
| 0x1C | `WHO` | `token` 8 (who is online; not a pending request, the hub asks every few seconds) |
| 0x1E | `RANKED` | `token` 8, `ticket` 16 (one-time, from the account service), `fighter` u8; optionally `modes` u8, `flags` u8, `pings` 3 × u16, `code` 6 (join the ranked queue; see "Ranked queue") |

### Server to client

| Type | Name | Body after the header |
|---|---|---|
| 0x11 | `ROOMS` | `count` u8, then per room: `room` 6, `name` string, `mode` u8, `players` u8, `max` u8, `phase` u8 |
| 0x19 | `ROOM` | the whole room: `room` 6, `you` u8 (your slot), `host` u8 (host's slot), `phase` u8, `Settings`, `candidates` u8 count + count x u8, `votes` count x u8 (votes per candidate), `ms_left` u16 (voting countdown), `players` u8 count, then per player: `slot` u8, `name` string, `ready` u8, `fighter` u8, `voted` u8 (0xFF = not yet; 0xFE = RANDOM, sent only to clients with `CAPS` bit 14, others see 0xFF) |
| 0x1A | `START` | `seed` u32, `mode` u8, `rounds` u8, `venue` u8, `players` u8 count, per player: `slot` u8, `fighter` u8 |
| 0x1D | `PLAYERS` | `online` u16 (clients connected), `rooms` u16, `count` u8 (at most 40), per player: `name` string, `state` u8 (0 in the hub, 1 in a room, 2 playing). Lobby players of the asker's build, the hub first, then by name; as many as fit one datagram. Relays before FFNY Online build 13 ignore `WHO`. |
| 0x1F | `QUEUE` | `state` u8 (0 checking the ticket, 1 searching, 2 refused, 3 out of the queue, 4 found: the ranked room's `ROOM` follows, 5 accept, 6 move), `waited` u16 (seconds searching), `searching` u16 (players in the queue); the long form (see "Ranked queue") follows for long-form games |

`ROOMS` lists public rooms only, newest first, at most 30 (as many as fit in 1200 bytes).
`ROOM` is sent to every member whenever anything in the room changes, and once a second while
voting (for the countdown).

### Room life

- **phase 0, lobby.** Players join (the lowest free slot), set `READY` with their fighter, the host
  can change the settings (which clears everyone's ready). When at least two players are present
  and all are ready, the server draws up to **3** different venues from the pool at random and
  enters phase 1.
- **phase 1, voting.** Each player `VOTE`s once (a second vote replaces the first). After **15 s**,
  or as soon as everyone has voted, the candidate with the most votes wins (ties: random among the
  tied). The server sends `START` to every member with a fresh random `seed` and enters phase 2.
  A player leaving during the vote returns the room to phase 0 with ready cleared.
- **phase 2, playing.** `DATA` is forwarded from the sender to **every other member** of the room
  (in a room of two: to the other player, as before). When every remaining member has sent `OVER`,
  or after 30 minutes, the room returns to phase 0 with ready cleared. Since build 46 also **60 s**
  after the first `OVER` (a player who stays on the results, or whose game hangs there, held the room
  playing and the others' `READY` was refused); a late `OVER` then changes nothing. Not in King of the
  Hill rooms (their fights end with `RESULT`) or ranked rooms (leaving one while it plays is no
  forfeit). Meanwhile the game shows who it waits for and offers no `READY`.
- The host is the lowest slot present; when the host leaves, the next lowest becomes host. An empty
  room is deleted at once.
- `QUICK` joins the public room in phase 0 with that mode (any `max`), a free slot and the most
  players (then the oldest); if there is none it creates a public room of that `max` named
  "Quick: <player>" (cut to 24 bytes) with `pool` = 1, 6, 19 and makes the client its host.
  When that player leaves or times out, the room is renamed "Quick: <new host>" (since build 36).
  (Before FFNY Online build 15 the `max` had to match too and the room was named after the player.)
- Errors as before: 1 room not found, 2 room full; new: **8** not allowed (not host, wrong phase),
  **9** not in a room / already in one.
- Requests are idempotent, since clients retry over UDP: `CREATE`, `QUICK` or `JOIN` of its own room from a client already in a room changes nothing and is answered with a fresh `ROOM` (only `JOIN` of a different room gets `ERROR 9`); `READY`, `VOTE`, `SETTINGS` or `OVER` that change nothing still get a `ROOM` to the sender; `LEAVE` has no reply and is ignored in the lobby; `LIST` always gets `ROOMS`, even with count 0; a repeated `HELLO` mode 2 gets the same `WELCOME`; a `VOTE` after the vote has ended gets the `START` again.

### Ranked queue

Ranked play is best-of-three sets between signed-in players in three modes, each with its own
rating and ladder: **Open** (every fighter, created and Story ones too), **Classic** (stock fighters
only) and **Draft** (pick and ban). It is off in production until the account service's switch is on
(`server/docs/ranked-design.md`). One central matchmaker on the account service pairs the queues of every
relay (EU, NA, West).

- The game asks the account service for a **ticket** (`POST /api/ranked/ticket` with the launcher's
  session; 32 hex digits = 16 bytes, valid for one minute, usable once) and sends `RANKED` with it.
  The launcher's session itself never goes over UDP.
- `RANKED` has two forms. The **25-byte** one (token, ticket, fighter) is the original: Classic only,
  no `ACCEPT`, never moved to another relay. The **long** one adds 14 bytes: `modes` u8 (bit 0 Open,
  bit 1 Classic, bit 2 Draft), `flags` u8 (bit 0 rollback on; bits 4-5 the primary mode 0 Open,
  1 Classic, 2 Draft), `pings` 3 × u16 (ms to the EU, NA and West relays; 0 unknown) and `code` 6 (a
  reservation code from `QUEUE` 6, else zeros).
- The relay answers `QUEUE` 0 and redeems the ticket on the account service's internal listener
  (`POST /internal/ranked/redeem`). The service refuses (`QUEUE` 2) an unknown, used or expired
  ticket, a banned account, the queue gate (a Discord account younger than 30 days, fewer than 10
  casual matches, another ranked account on the same PC within 30 days, a dodge lock) and everything
  while its switch is off; so does the relay for an account already searching from another game or
  without an account service. A client in a room gets `ERROR 9`.
- Build 54: a game that sets `flags` bit 1 in the long `RANKED` reads the refusal's reason. Its `QUEUE` 2 is
  the long form with, after `addr`, `why` (a length byte and at most 96 bytes of text): the service's own
  (its 403 `{"error": why}` from the redeem: "the Discord account must be at least 30 days old", the dodge
  lock with its minutes left, one ranked account per PC, a ban, ranked off), or the relay's (ranked off on
  this server, already searching from another game, the set declined, a reservation that never came, the
  sign-in not checked). The game shows "Ranked play refused: <why>." instead of the sign-in line. Without
  the flag nothing changes on the wire.
- Every second the relay posts its queue to the matchmaker (`POST /internal/ranked/queue`) and
  applies the answer for each player:
  - searching: `QUEUE` 1 (the long form adds the searching count per mode);
  - found (long form only): `QUEUE` 5 with the mode, the seconds left to accept (15) and the
    opponent's rating; the game answers `ACCEPT` 1 or 0. Declining or letting it run out is a dodge
    (queue locked 2, 10, then 30 minutes; the third within a day counts as a set loss); the other
    player keeps searching. A 25-byte game is accepted for at once;
  - host: the set's private room "Ranked" (One on One, `max` 2, pool 1, 6, 11) opens here; the player
    gets `QUEUE` 4 and the room, ready with their fighter (a created fighter only in Open);
  - move (long form only): `QUEUE` 6 with the reservation `code` and the host relay's `addr`; the game
    registers there and sends the long `RANKED` with a fresh ticket and the code, and is seated in the
    set's room once its account checks out. A reservation waits 30 s, then the room closes;
  - refused: `QUEUE` 2.
- The long `QUEUE` (to long-form games only) adds after `searching`: `counts` 3 × u16 (Open, Classic,
  Draft), `mode` u8 (0xFF none), `accept` u8 (seconds), `opp` u16 (rating), `code` 6, `addr` (u8
  length, then text).
- Pairing (the matchmaker): the longest waiter first, the closest rating both windows accept
  (±(75 + RD/2), +25 every 5 s, at least ±400 after 60 s and ±600 after 120 s; ±300 from the start for
  a provisional player), the host relay with the lower worse ping (≤ 120 ms, 180 after 60 s, 250 after
  120 s), the primary mode only for 45 s and then any mode both accept; never the same PC or network,
  never the last opponent again unless both waited over a minute; a mode may require rollback.
- **The set in the room** (relay `ranked_set.go`, since ranked phase 2a): game 1's venue is drawn
  from the starters (1, 5, 6, 11, 19) and shown as the room's one candidate for 8 s (the versus
  screen; two `VOTE`s for it start it sooner). After each game both fighters send `RESULT` (0x22,
  as in King of the Hill: `seed` of the game's `START`, `winner` slot or 0xFF a draw), repeated until
  `RANKINFO` shows the game counted. Two that agree count for the set's score; two that disagree
  count for nothing here (the account service, which rates the set from the games' reports, pauses
  such a set). After a won game the loser picks the next venue from three drawn from the ranked
  pool (1, 2, 5, 6, 9, 11, 13, 19; never 17, 24, 26): only the loser's `VOTE` counts (the winner's
  is answered with `ROOM` and ignored), the vote ends when the loser votes or after 15 s (then at
  random); after a draw both vote. Both `READY` again between games (a fighter change is allowed;
  Classic and Draft stay stock only). At two wins, or after five games, the set is over: no game
  starts any more, and leaving the room is no longer a forfeit (no `setover`). `RANKINFO` follows
  every `ROOM` of the room.
- Build 54: one game per `START`. The game's results screen offers no rematch in a set: Rematch goes back
  to the room as No does (as on the hill), the Rematch menu leaves by itself after 4 s, and a `P_REMATCH`
  from the other game prompts nothing; the account service counts only the first match of a `START` in the
  set. A player who leaves from the results of a game both `RESULT`s already counted (the room is still
  playing until both send `OVER`) leaves between games: a forfeit (`setover`), and `RANKINFO`'s `winner`
  names the one who stayed, whose game then shows the results. The results page takes VICTORY / DEFEAT
  from the account's own record once the set is rated, and shows the score from this player's seat.
- **A Draft set** (relay `draft.go`, since ranked phase 2b) replaces the venue vote with a pick and
  ban the relay runs. Seat "A" is the lower-rated player in Draft (a tie: slot 0); `DRAFT` names it.
  Bans: three each, A B B A A B, 20 s a turn, visible and kept for the whole set (a ban that runs out
  is skipped and listed as 0xFF). Game 1: A strikes 1 of the five starters, B 2, A 1 (15 s a turn; a
  strike that runs out is random), then both pick blind within 25 s: the relay never sends the
  other's blind pick or cursor, only that it is locked. Games 2 and on: the last game's winner bans a
  venue of the ranked pool, the loser picks one (15 s each, random when they run out), the winner
  picks a fighter (visible), the loser counterpicks (25 s each); nobody may pick the fighter they won
  a game of this set with. A pick that runs out takes the player's cursor (`DRAFTACT` 5) when it is
  legal, else a random legal fighter. Two turns in a row run out without any `DRAFTACT` from that
  player make them AFK: before game 1 a dodge (`setover` with `dodge`: the set is void and the
  dodger's queue locks as after a missed `ACCEPT`), after it a forfeit; `RANKINFO` then shows the
  other as the set's winner. Leaving the room during game 1's draft is a dodge too. Only stock
  fighters (never 99). The room stays in phase 0 during the draft (`READY` changes nothing); when
  the picks are complete the room shows the drafted venue as its one candidate for 6 s (`VOTE`s are
  ignored) and then sends `START` with the drafted fighters and venue. The next game's draft starts
  once both are back and `READY`; a game whose `RESULT`s disagree is played again with the same
  picks. `DRAFT` goes to both players on every change and every second; a `DRAFTACT` out of turn, in
  another step or not legal is answered with `ERROR 8` (a repeat of one already taken with `DRAFT`,
  a refused cursor move with nothing).
- The host cannot change a ranked room's settings (`ERROR 8`). Every `START` in a ranked room that
  still holds the two paired accounts is posted to the account service (`POST
  /internal/ranked/pairing`: key `<room>-<SEED in hex>`, the set, the mode, the relay and the START's
  lineup). Leaving the room between games ends the set (`POST /internal/ranked/setover`; a forfeit).
- `LEAVE` while searching leaves the queue (`QUEUE` 3); `CREATE`, `JOIN` or `QUICK` leave it
  silently; so does disconnecting. A repeated `RANKED` while queued only changes the fighter.

| Type | Name | Direction | Body |
|---|---|---|---|
| 0x2C | `ACCEPT` | client -> server | `token` 8, `answer` u8 (1 accept, 0 decline) |
| 0x2D | `DRAFT` | server -> client | `step` (1 bans, 2 strikes, 3 blind picks, 4 venue ban, 5 venue pick, 6 winner's pick, 7 loser's pick, 8 playing or revealing, 9 over), `turn` (a slot), `secs` (left), `game`, `venue` (0 none), `first` (A's slot) u8; `bans` (u8 count + ids by turn, 0xFF a skipped one), `struck`, `venue_bans` (each u8 count + ids); `picks` 2 × u8 (0xFF none or hidden); `locked` u8 bits; `cursors` 2 × u8 (0xFF none or hidden); `options` (count + the venues of this game: the starters in game 1, then the pool); `locks` 2 × (count + the fighters that slot may not pick: won with); `afk` u8 (the AFK slot, 0xFF none). Relay `draft.go` |
| 0x2E | `DRAFTACT` | client -> server | `token` 8, `step` u8 (as `DRAFT`'s, 1..7), `action` u8 (1 ban, 2 strike, 3 pick, 4 venue, 5 cursor), `id` u8 (a fighter or venue). No answer but the next `DRAFT`; `ERROR 8` when refused |
| 0x2F | `RANKINFO` | server -> client | `mode` u8, count u8, then per player `slot` u8, `division` u8 (0..21 as the account service's divisions; 0xFF placement), `placements` left u8, `rating` u16, `set_wins` u8, `flags` u8 (bit 0 provisional); in a set's room then `game` u8 (the running or next game from 1, the last once over), `picker` u8 (the slot that picks the next venue, 0xFF both), `winner` u8 (0xFF running, the set winner's slot, 0xFE level after five games). After every `ROOM` of a ranked room (since phase 2a) |

## King of the Hill extension

A room of up to 10 where two fight One on One and the others wait in a line and watch; the
winner stays, the loser goes to the back. Full design, rules and layouts:
`docs/research/king-of-the-hill.md`. Same header and version; types from 0x20, dropped silently
by older relays.

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x20 | `CAPS` | client -> server | `token` 8, `caps` u32 (bit 0: King of the Hill; bit 13: FFA rotation; bit 14: RANDOM in the venue vote, build 67; bit 15: CPU level, build 67; bit 16: room rules, build 68; bit 17: live watching, build 70; bit 18: the room screen between hill fights, build 76; bit 19: created fighters in hill rooms, build 76) |
| 0x20 | `CAPS` | server -> client | `caps` u32 (what the relay supports: bit 0 King of the Hill, bit 1 rollback allowed, bit 2 `YIELD`, since build 36) |
| 0x21 | `HILL` | server -> client | `room` 6, `phase` u8 (0 waiting, 1 calling, 2 voting, 3 fighting), `king` u8 (slot, 0xFF none), `streak` u16, `ms_left` u16, `seed` u32, `fights` u16, `last_winner` u8, `last_loser` u8, `last_how` u8 (0 none, 1 won, 2 draw, 3 loser left, 4 void), `count` u8, per player in line order: `slot` u8, `state` u8 (0 waiting, 1 called, 2 ready, 3 fighting, 4 away), `wins` u16 |
| 0x22 | `RESULT` | client -> server | `token` 8, `seed` u32, `winner` u8 (slot, 0xFF draw); from the two fighters, repeated until `HILL.fights` changes; in a ranked set's room until `RANKINFO` counts the game (see "Ranked queue") |
| 0x23 | `WATCH` | server -> client | the body of `START`; to every member who is not fighting when the fight starts |
| 0x26 | `YIELD` | client -> server | `token` 8; "give up my spot": the sender goes to the back of the line (a king gives up the crown, a called player is replaced by the next). `ERROR 8` while the sender votes or fights, or outside a King of the Hill room. Answered with ROOM and HILL. Relays since build 36 (`CAPS` bit 2) |

- `Settings.mode` **0x40** (venue voted by the two fighters) and **0x41** (venue at random) are
  King of the Hill rooms; their `max` is 2..10. Every fight is One on One (`START.mode` 0).
- Only a client that sent `CAPS` with bit 0 can create, quick-match, join or list such a room
  (otherwise `ERROR 8`, and LIST leaves them out); every other room behaves as before.
- Such a room takes joiners in every phase. Each ROOM is followed by a HILL. The two called
  players must `READY` within 20 s or are moved to the back (two skips in a row: away until
  their next `READY 1`). Only they get `START`; everyone else present gets `WATCH`.
- The room screen between fights (build 76, `CAPS` bit 18, `262144`, answered only to a client that
  sent it): such a client never readies itself on a fight's results (build 73 readied it 8 s after
  the call). Its results go to the room screen by themselves 15-20 s after its fight was decided
  (sooner when it is called and the call would leave it less than 25 s there), and the next fight
  starts only when every called player pressed `READY` there; each can pick another fighter first
  (`READY` with that fighter; it counts for that fight). So a call made after a fight (King of the
  Hill and FFA rotation, not crew battles) that names such a client lasts at least 50 s from the
  fight's end (`HILL.ms_left` says so; relay `KothAfterFight`); a king that is not ready by then is
  skipped and loses the crown as before. Calls before the first fight, and calls naming only older
  clients (which ready themselves on their results), keep 20 s. A relay without the bit: build 73's
  way (ready by itself on the results 8 s after the call).
- During the fight a fighter's `DATA` goes to the other fighter and the `WATCH` receivers; a
  spectator's `DATA` goes to the other spectators only. Between fights it goes to everyone.
- Two agreeing `RESULT`s decide the fight, two disagreeing ones void it (both to the back), a
  single one decides after 10 s. A fighter who leaves during the fight loses it. `OVER` changes
  nothing; `VOTE` during the fight re-sends the sender's `START` or `WATCH`.
- Any member who is not voting or fighting may change its fighter with `READY` (its ready flag as
  it is); the change counts from its next fight. Leaving is `LEAVE` at any time.

### FFA rotation (build 66)

- `Settings.mode` **0x42** is an FFA rotation room: a room with a line as above, `max` 2..8, where up
  to four fight a Free for All (`START.mode` 3 with four, 2 with three, 0 with two); the venue is
  drawn at random. Only a client that sent `CAPS` bit 13 (`8192`) sees, creates, quick-matches or
  joins one (otherwise `ERROR 8`); the relay answers the bit only to such a client. `QUICK` with
  mode 0x42 joins the fullest public one of the build, or opens one.
- `HILL` as above: the first four in the line who are not away are called (state 1/2), then fight
  (state 3); `king` is the last fight's winner, who stays at the front; `last_loser` is 0xFF.
- `RESULT` from each fighter may carry the finishing order after `winner`: `count` u8 (1..4), then
  `count` room slots, best first. The fighters' orders place the losers at the back of the line;
  without one they keep their line order.
- A fighter who leaves during the fight is out of it and the others play on (the leaver's port at
  rest, as in other rooms of three or four); the last one left wins.

### CPU level (build 67)

- A 3-Way's or Free for All's free places are played by CPU fighters (random fighters drawn from the
  `START` seed, the same on every PC). Their level is a room setting: **0 Hard** (the default, what
  online CPU fighters always played: every PC sets the game's difficulty to Hard), **1 Normal**,
  **2 Easy**, the game's own CPU difficulty as its Battle mode has it.
- Only between a relay and a client that both sent `CAPS` bit 15 (`32768`; the relay answers it only
  to such a client): `CREATE` and `SETTINGS` carry the level as one byte after the Settings block;
  `ROOM` carries it after the spectators trailer (sent, possibly with 0 spectators, to such a client);
  `START`, `WATCH` and `WATCHLATE` carry it after the created-fighter trailer (whose count may then be
  0) when it is not Hard. A Hard `START` is unchanged. A mode without CPU fighters keeps Hard.
- A room at another level than Hard is left out of `LIST` for, and refuses `JOIN`, `QUICK`, a v1 join
  and `SPECTATE` (`ERROR 8`) from, a client without the bit; its host cannot set such a level while a
  client without the bit is in the room (`ERROR 8`).
- Each PC gives the CPU fighters' slots that level when the fight loads them (the game's per-slot
  difficulty words, which its AI reads to pick its "easy", "normal" or "hard" tendencies); the human
  fighters keep Hard, so nothing of theirs changes.
- When every human fighter of such a fight is out (knocked out, or gone mid-fight with its port at
  rest), the fight ends: the CPU fighter with the most health (the lowest slot of equals) wins and
  the others still up are knocked out, each once it stands free. Every PC decides this from the
  fight's state at the start of a step, so it agrees in lockstep and with rollback.

### Room rules (build 68)

- The host's **FIGHTER RULES**: `0` every fighter (the default), `1` no fighter of the server's banned
  tier, `2` no created fighter, `3` both (stock fighters, no banned tier). The banned tier is the
  server's own list (fighter IDs), empty unless the server sets one.
- The host's **MAX PING**: `0` off, else a limit in ms (the game offers 100, 150 and 200; the relay takes
  50..1000).
- Only between a relay and a client that both sent `CAPS` bit 16 (`65536`): `CREATE` and `SETTINGS`
  carry, after the CPU level byte (then always sent), `rules` u8 and `max_ping` u16; `JOIN` and `QUICK`
  carry the client's ping to this relay, u16 ms (`0xFFFF` not known); `ROOM` carries, after the CPU
  level byte (then always sent), `rules` u8, `max_ping` u16, `count` u8 and that many fighter IDs the
  rules block in this room (`99` for created fighters), so the fighter grid greys them out.
- The relay enforces the rules: a `READY` with a fighter they leave out plays another (Doc, or the
  lowest allowed fighter); new rules replace picks they leave out; `START` applies the list again.
- A `JOIN` whose ping is over the room's MAX PING gets **`ERROR 13`** ("ping too high"); `QUICK` places
  such a player in another room (or opens one). Players already in the room stay.
- A room with rules other than the defaults is left out of `LIST` for, and refuses `JOIN`, `QUICK` and a
  v1 join (`ERROR 8`) from, a client without the bit; its host cannot set them while a client without
  the bit is in the room (`ERROR 8`).
- The room page colours each player's ping (green under 80 ms, yellow under 150, red from 150) and,
  while someone is red, says before READY that the fight may stutter and rollback helps.

### STANDARD ONLY (build 82)

- `rules` bit 2 (`4`), on top of the FIGHTER RULES above: the host switched the room's **community
  content** off (CREATE A ROOM's FIGHTERS row on STANDARD, offered only on a PC with community packs). New
  fighters (their places: front-end IDs 100..127 and, from build 85, 20 low IDs; `type new-fighter` packs) and new venues (feIDs 28..63, Studio's
  new-venue packs) cannot be picked; clothing packs stay (a clothing row has no number the fight reads:
  name, group, colours, price, display text, variants, order and shop type).
- The relay enforces it: a `READY` with a new fighter plays Doc (`55`), `ROOM` names all 48 places as
  blocked, and the pool loses its new venues on `CREATE` and `SETTINGS` (a pool of only new venues
  becomes the mode's quick pool), so the candidates and a RANDOM win never draw one. A room without a
  content print (no community packs) drops new venues from its pool the same way.
- `ROOMS` (to a client with caps bit 16) and `ROOMLIST` (to a request whose `caps` has bit 16) carry,
  after the list, one byte per listed room: its `rules` bits. The room list tags a room with bit 2
  **STANDARD**. Older games stop reading after the list. A build-81 relay drops a `CREATE` or `SETTINGS` with `rules` 4..7 as malformed
  (no answer), so the relay goes out before the game build.
- `STANDARD ONLY` does not change who may join: the content print stays in the build fingerprint, so a
  room still takes only PCs with the same community packs (`ERROR 15` otherwise).

### STANDARD and COMMUNITY (build 115)

Two modes of online play. A room's kind is its `rules` byte; the pure helpers are `src/hooks/fighter_modes.c`
(`fmode_*`), the relay's side is `relay/fighter_modes.go`.

| Kind | `rules` | QUICK's choice byte | Fighters | Venues |
|---|---|---|---|---|
| ALL FIGHTERS | neither bit | 0 | everything; only rooms players make themselves | all |
| STANDARD | bit 2 (`4`) | 1 | the game's own fighters and created ones, no skins | the game's own |
| COMMUNITY | bit 3 (`8`) | 2 | community fighters (places, numbers) and the game's own fighters in a skin | all |

- **Extension bit 3 (`8`, `EXT_MODES`)** in the CAPS extension word, both ways. Without the relay's bit the game offers
  STANDARD only; a game without it is never let into a COMMUNITY room. `4` and `8` together are invalid, and a
  COMMUNITY room has no FIGHTER RULES (bits 0 and 1 are cleared).
- **Quick Match** (every type, King of the Hill and FFA rotation too) searches one kind, the player's choice on the
  hub (`[online] fighter_mode`: 0 STANDARD, the default, 1 COMMUNITY). Run the Streets sends 0 as before. Rooms of
  another kind are never joined, and the search across relays pairs and moves within the kind alone
  (`netservers_quick_move`), a pure function of the rules byte ROOMLIST carries. Ranked, tournament sets, Faction War,
  towers, crew battles and Fight Complex rings do not use it.
- **The offer.** Alone in a quick room (not a hill) for 20 s while one player waits in a quick room of the other kind,
  within the ping limits (`netservers_other_mode`): LB changes the mode, leaves and sends the same `QUICK` to that
  player's relay. Nothing changes without the press.
- **READY** in a COMMUNITY room with a pick that is none counts as still choosing (`ROOM` shows fighter `0xFF`, ready
  0) and gets a system chat line. The game keeps one remembered pick per kind (`online.standard_fighter`,
  `online.community_fighter`, `online.community_skin`) and opens CHOOSE FIGHTER instead of sending one that does not fit.
- **Venues.** The relay opens quick rooms with the game's own venues. The host of a fresh COMMUNITY quick room, still
  alone there, sends one `SETTINGS` that adds its community venues (32 at most; not in modes with more than two
  fighters). Later `SETTINGS` of a quick room may not change its kind.
- **CPU fighters** (3-Way, Free for All, Team with CPU partners) come from the community fighters at places, sorted by
  ID, with the same draw from the `START` seed as the game's own. `P_RTT` bytes 19-22 (`u32`, sent only in such a
  match) are a print of seed, content print and that list. The community draw plays only when every player sent the
  same print; else all play the game's own fighters. A spectator follows the players. Decided once per `START`,
  before the fight is set up (`netplay_lineup_agree`).
- Tests: `RECOMP_TEST_QUICK_MODE=standard|community`, `RECOMP_TEST_FIGHTER_RULES=community`,
  `RECOMP_TEST_NO_MODES=1` (the game without the extension bit).

## Spectator extension (watching a room's matches)

A client may watch an ordinary room's matches without playing in them; its game runs each match
from the `START` body and the players' entries (design and limits: `docs/research/spectator-mode.md`).
Same header and version; a relay without it drops `SPECTATE` silently.

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x20 | `CAPS` | both | bit 4 (`16`): from a client, "I can watch"; in the relay's answer (only to a client that sent it), "rooms here can be watched" |
| 0x2B | `SPECTATE` | client -> server | `token` 8, `room` 6 |
| 0x19 | `ROOM` | server -> client | `you` = **0xFD** for a spectator; to clients that sent bit 4, after the players: `count` u8, per spectator `name` string |
| 0x23 | `WATCH` | server -> client | the `START` body (with its created-fighter trailer), to every spectator present when the match starts |

- `SPECTATE` puts a lobby client into the room as a spectator, answered with `ROOM` (to everyone in the
  room) and the players' `RECORD`s. Errors: 1 no such room, 2 the room's spectator places are taken
  (`relay -spectators N`, default 4; 0 turns spectating off), 3 another build, 8 not allowed (no bit 4,
  a King of the Hill, ranked or legacy room, a room without players), 9 already in a room. A repeated
  `SPECTATE` of the same room answers `ROOM` again.
- A spectator is never a player: not in `ROOM.players`, `START`, the ready check, the vote, `OVER` or
  the player count of `ROOMS`. Its `READY`, `SETTINGS` and lobby-phase `VOTE` get `ERROR 8`; its `OVER`
  changes nothing; its `DATA` is dropped. `LEAVE` takes it out; when the room's last player leaves, the
  room closes and its spectators get `ERROR 1`.
- At the vote's end the spectators get `WATCH` and are the match's watchers: during the match every
  player `DATA` whose payload type is `P_STEPS` (4), `P_HASH` (5) or `P_RTT` (6) goes to them too, with
  the player's slot. A watcher's `VOTE` while the room plays re-sends its `WATCH`. A spectator who
  enters during a match watches from the next one, or that one with extension bit 5:
- **Extension bit 5 (`32`, `EXT_FEED`)** in the CAPS extension word, both ways: the relay's log of the running fight.
  `FEEDGET` (0x4B, client -> relay): `token` 8, `u32` match id (0: the newest), `u32` first step wanted, `u8` packets
  (1..8). `FEED` (0x4C, relay -> client): `u32` the START's seed, `u32` match id, `u8` flags (1 the fight is over and the
  log complete, 2 no log of it), `u32` the log's last step, `u8` n, n x `u8` room slot; `u8` h, h x {`u32` step, `u8` index
  into the slots, `u32` that player's checksum}; then to the end blocks {`u32` first step, `u8` steps, `u16` bytes, the
  entries: slot by slot, each entry against the one before, the first against zeros: `0x80|n` n equal ones, else a mask of
  changed groups of 8 bytes and per group a mask of changed bytes and those bytes}. Only to a room's spectators.
- **Extension bit 6 (`64`, `EXT_VIEW`)**, both ways, with bit 5: a `SPECTATE` of a room whose spectator places are taken
  makes a viewer instead of `ERROR 2`. `VIEWERS` (0x4D, relay -> client): `u16` how many watch the room (0: those `ROOM`
  names), `u8` 1 for a viewer, `u16` how far behind the players a viewer plays, ms. A viewer gets everything a spectator
  gets but the players' `P_STEPS`, `P_HASH` and voice; it asks for the steps with `FEEDGET`.
- **Extension bit 7 (`128`, `EXT_HILL_FEED`)**, both ways, with bit 5: a player who joins a hill room during a fight gets
  its `WATCH` and may ask with `FEEDGET`.
- A Rematch the players choose on their results runs on in the same relay match (no new `START`),
  so the watchers get its entries too. Since build 47 a client that sends `CAPS` bit 6 (`64`, client
  only, not answered) also gets, as a watcher, the players' `P_REMATCH` (8: `u32` START seed, `u32`
  match number, `0xFFFFFFFF` back to the room): its game waits on the results and watches the rematch,
  or goes back to the room with the players. Watchers without the bit never get `P_REMATCH`.
- `P_RTT` (game payload 6) gains byte 13 since build 40: the input delay the sender's game agreed at
  its sync point (0 before), which a spectator plays with. Byte 14 since build 45: bit 0, the sender's
  game rolls back a match with a created fighter too. A match with a created fighter rolls back only
  when every player has rollback on (byte 7) and this bit; otherwise it plays in lockstep.
- `P_PINGINFO` (game payload 9, in a room every 2 s, builds from 30: `u16` the sender's ping to the
  relay) gains byte 3 since build 46: bit 0, the sender's game rolls back in the next match (its
  setting is on for this session and the relay allows rollback, as `P_RTT` byte 7 will say); bit 1, its
  setting is on but its session runs without rollback (a restart would use it). The room page shows
  each player's flag and why a match will play in lockstep. Older builds read the first two bytes.

### Rollback everywhere (build 52)

- `CAPS` bit 9 (`512`): from a client, "I read the rollback mode mask"; in the relay's answer (only to such
  a client), a `u32` mode mask follows the caps word: the modes in which every match rolls back, whatever
  the players' own rollback setting says. Bits: 0 1v1 (One on One and the special 1v1 match types), 1 Team,
  2 3- and 4-way (free for all), 3 King of the Hill fights, 4 crew battles, 5 ranked sets. 0: none, the
  players' setting decides as before. A mode left out of a non-zero mask plays in lockstep (the server's
  per-mode kill switch). The mask is 0 while rollback is not allowed at all (`CAPS` bit 1), which stays the
  master switch.
- The relay sends that answer again right before every `START` to such a client, so a change of its
  switch counts from the next match. Older builds never send bit 9 and see nothing new.
- The relay's switch: the file `rollback-everywhere` in its updates folder, read at every answer. No file:
  off. An empty file: every mode. Otherwise the names it lists (`1v1 team ffa koth crew ranked`, or `all`),
  separated by spaces, commas or lines; `#` starts a comment. Tests: `-rollback-modes all`.
- The game keeps the last mask (`[online] rollback_modes`); while it is not 0 and the server allowed
  rollback, the next start sets up rollback's audio memory whatever the setting says. A session that
  started before the server made it mandatory plays in lockstep and asks for one restart.
- `P_RTT` byte 14 bit 1: the server makes rollback mandatory for this match's mode on the sender. A King of
  the Hill fight (and a crew battle's) rolls back only when every player of the fight sends it; otherwise the
  hill stays in lockstep as before. Each player's own flag (byte 7) still decides as always: a match rolls back
  only when every player's is set.
- The per-match fallback to lockstep, now logged with one reason line and shown to the players as "This
  match runs without rollback: ...": a player whose game cannot roll back (a session started without it,
  an older build, the setting off where the server leaves it to the players); a created fighter with a
  player on a build before 45; a path ping between two players over 300 ms (from the `P_RTT` pings, the same
  on every PC); and, during a fight, a PC that spends half its time or more on rollback for two 5-second
  windows in a row stops predicting and plays the rest of the room's match on the real entries (only that
  PC; the others still roll back, the agreed delay stays). A rollback match that goes out of sync still
  leaves for the room at once.

### Rollback ping limit (build 54)

- `CAPS` bit 10 (`1024`), with bit 9: from a client, "I read the rollback ping limit"; in the relay's answer
  (only to such a client), a `u32` follows the mode mask: the path ping in ms between two players over which
  a match plays in lockstep. 0: the relay sets none, the game's default (120 ms) holds; an older relay sends
  nothing, the same. At most 300 ms (past that the delay is the longest and rollback cannot cover it). Sent
  again before every `START` with the mask.
- The relay's switch: the file `rollback-max-ping` in its updates folder, one whole number of ms (`#` starts a
  comment), read at every answer. No file or 0: none set. Tests: `-rollback-max-ping 120`.
- `P_RTT` bytes 15-16 (`u16`, builds from 54; older builds send 15 bytes): the limit the sender uses for this
  match (its relay's, or the default), fixed at `START`. Every PC takes the lowest of the players' limits, so
  they decide alike; when a player sends no limit (an older build, which uses 300 ms by itself) the match uses
  300 ms. Over the limit the players see "This match runs without rollback: the ping is too high (N ms)".

### The player's Rollback: On / Off (build 110)

- A player setting, `[online] rollback_choice` (`on`, the default, or `off`; tests: `RECOMP_ROLLBACK_PREF=off`),
  in the settings' Online section: "Off: always use input delay: steadier, a bit slower to respond." Off, the
  game says at `START` that it does not roll back: `P_RTT` byte 7 is 0, whatever the relay allows or makes
  mandatory. Since a match rolls back only when every player's byte 7 is set, both games (and spectators,
  which take the players' agreed delay) play that fight in lockstep with input delay, in every mode: rooms,
  quick match, ranked, Faction War, tournament sets and the hill. Nothing changes at the relay, and an older
  build reads byte 7 the same way, so a mixed match decides alike; an older build never sends Off, so it counts
  as On (the behaviour before).
- `P_RTT` byte 14 bit 2 (`4`): the sender's byte 7 is 0 because its player chose Off. It only says why: the
  versus screen's line reads "PING N MS - DELAY (ROLLBACK OFF)", the log "rollback off for this match: <who>
  set Rollback: Off", and the other player gets "This match runs without rollback: <who> turned rollback off".
  Older builds ignore the bit. The ranked queue's rollback flag is unchanged (this session can roll back).

## Relay status (choosing a relay)

Since build 30 there is more than one relay (Europe `play.defjam.online`, US East
`na.defjam.online`, and since build 38 US West `west.defjam.online`, all port 27777). A client asks each one with `STATUS` before it registers
anywhere, and picks by round trip. Same header and version; a relay without it drops `STATUS`
silently (an unknown type), so no answer within about 2 s means "older relay or unreachable".

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x24 | `STATUS` | client -> server | `nonce` u32, `build` 8 (the asker's fingerprint, zeros: any), 8 zero bytes (reserved) |
| 0x24 | `STATUS` | server -> client | `nonce` u32 (the request's), `version` u8 (the protocol byte it speaks), `flags` u8 (bit 0 ranked queue, bit 1 King of the Hill, bit 2 rollback allowed, bit 3 `same` is set), `online` u16 (registered clients, any build), `rooms` u16, `waiting` u16 (players of that build in public lobby-phase rooms with a free place: who a quick match meets), `idle` u16 (players of that build in the lobby, not in a room), `published` u32 (newest published build, 0 unknown), `same` u16 (build 83 relays, flag bit 3: registered clients with exactly the asker's fingerprint, community content included; zero before) |

- No token, no registration, no effect on any client (not even its idle timer). The request is
  exactly 26 bytes (reserved bytes zero, anything else is dropped) and the answer is 26 bytes, never
  larger, so it cannot amplify traffic.
- Each source IP gets at most 4 answers a second; further requests are dropped silently. The
  per-IP message limit of the base protocol applies as well.
- The summary log line counts the answers (`status=N` at its end).
- Build 83: with `online - same` the game tells a player whose room list is empty that most players have
  other community content (`online_screen.cpp`, `content_split_shown`). Games before build 83 read only the
  first 18 body bytes. The relay also logs, once a minute, the sessions per build, platform and content print
  and the ERROR 15 refusals (counts only).

## Public room list without a session (all servers)

Since build 31 a player can choose **Both servers** (build 38: **All servers**, three relays): the
game stays in the lobby of one relay and also lists the rooms of the others, then moves over to join
one. It asks the other relay with
`ROOMLIST`, which, like `STATUS`, needs no token and registers nothing. Same header and version; a
relay before build 31 drops it silently (an unknown type), and the game then shows no rooms of
that relay.

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x25 | `ROOMLIST` | client -> server | `nonce` u32, `build` 8 (the asker's fingerprint, zeros: any), `mode` u8 (0xFF any), `caps` u32 (bit 0: list King of the Hill rooms; bit 16: each room's `rules` byte after the list, build 82), then zero bytes (padding, see below) |
| 0x25 | `ROOMLIST` | server -> client | `nonce` u32 (the request's), `total` u16 (rooms that match), `count` u8, then per room: `room` 6, `name` string, `mode` u8, `players` u8, `max` u8, `phase` u8 (as in `ROOMS`), `age` u16 (seconds since the room was opened, 65535 at most) |

- The rooms are those `LIST` gives a registered client of that build: public rooms, newest first,
  King of the Hill rooms only with caps bit 0, at most 30.
- **The answer is never larger than the request.** A client pads its request with zero bytes to
  the size of the answer it wants (the game sends a full 1200-byte datagram); the relay lists as
  many rooms as fit in that size and says in `total` how many there are. Padding that is not zero
  is malformed (dropped).
- Each source IP gets at most 4 answers a second (separate from `STATUS`); further requests are
  dropped silently. The per-IP message limit of the base protocol applies as well.
- The summary log line counts the answers (`roomlist=N` at its end).
- The game asks at most every 3 s per relay, while its room list shows or while it waits alone in a
  quick room once its quick match searches other relays (build 38: any choice but a custom address; the
  `age` lets two such players decide who moves; see `docs/netplay.md`).

### Pings to every relay (build 91, CAPS bit 28)

The relays form one table, in the same order in the game (`src/hooks/netplay_servers_rules.c`) and the relay
(`relay/relays.go` `RelayNames`): eu, na, sg, sa, mia. It only grows at its end. QUICK's pings (CAPS bit 26), the long
RANKED's pings and ROOMLIST's listed pings carry the first three in their fixed fields. To a relay that answered
CAPS bit 28 the game adds a trailer to QUICK (after the three pings) and to the long RANKED (after the code): a
count byte E, then E u16 LE pings to the relays from the fourth on. A ROOMLIST request with bits 16, 26 and 28
gets, after the listed pings, the count once and E u16 pings per listed room. A side reads at most 8 relays and
keeps those it knows. The relay tells the matchmaker which relays each queued game knows, so a ranked set never
moves a build before 91 to a relay it does not know (South America, Miami); those relays run with `-min-build 91`.

### The global quick-match pool (build 91)

Players never pick a relay. The hub connects to the one with the lowest ping; the room list and the players
list show every relay's. A quick match reads every relay's ROOMLIST (with the listed pings, so every relay needs
`relay-by-ping-sum` or `-ping-sum`) and pairs the one-player quick rooms of the same fighter choice
(`netservers_pool`, `src/hooks/netplay_servers_rules.c`): smallest ping sum first, on the relay with the smallest
sum whose worse ping is within the limit of the longer wait (120 ms; 180 from 10 s; 250 from 20 s; any from 40 s).
Both players go to that relay and QUICK there. Ranked play is one pool already (the account service's matchmaker).

Build 94: a game moves only on an answer the other game reaches too (`netservers_pool_steady`): the same pair and
relay with every wait 3 s shorter and longer. Each game reads the other's room age from another relay's list, a
second or two apart; near a limit step one could pick its own relay while the other, one limit further, picked the
first one's, and both moved and swapped. Inside the slack both wait for the next list. Two quick rooms on one
relay are always the relay's to join (QUICK), never the pool's; the relay keeps rooms of another build print apart,
and logs `quick: ... have another build print (kept apart)` when that hits games of one build number and content
print (build 93's two-copy test: the build print hashed a content list another thread was rewriting at start-up;
`pc_content_print` now lists into its own buffer, and the game logs `[NETPLAY] build print ...` per session).

## Who is online without a session (all servers)

Since build 47 the PLAYERS ONLINE page lists every relay's players when the player chose **All
servers**: the hub's own relay answers `WHO`, the others `PLAYERLIST`, which, like `ROOMLIST`, needs no
token and registers nothing. A relay before build 47 drops it silently (an unknown type), and the
game then lists none of that relay's players. With one server chosen, the page names the hub's relay's
players and adds a line with how many are on the others (their `STATUS` counts).

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x33 | `PLAYERLIST` | client -> server | `nonce` u32, `build` 8 (the asker's fingerprint, zeros: any), then zero bytes (padding, as for `ROOMLIST`) |
| 0x33 | `PLAYERLIST` | server -> client | `nonce` u32 (the request's), `online` u16 (everyone connected, as `PLAYERS`), `total` u16 (players that match), `count` u8, then per player: `name` string, `state` u8 (0 in the hub, 1 in a room, 2 playing; as in `PLAYERS`) |

- The players are those `WHO` gives a registered client of that build (lobby clients with a name;
  in the hub first, then in rooms, then playing; by name), at most 40. Names and states only: never an
  address.
- **The answer is never larger than the request**; padding that is not zero is malformed (dropped).
- Each source IP gets at most 2 answers a second (its own allowance, beside `STATUS` and
  `ROOMLIST`); the per-IP message limit applies as well. The summary log line counts the answers
  (`playerlist=N` at its end).
- The game asks every relay but its hub's at most every 5 s, only while the page shows.

## Created fighters (Story-mode fighters online)

Since build 37 a player may fight with the fighter they made in Story mode
(`docs/research/created-fighter-online.md`). The fighter is a fixed-size **record** the client
uploads; the relay keeps it with the player, hands it to the other members of the player's room,
and names it in `START`, so every PC writes the same bytes into the game. Same header and version;
types from 0x27, dropped silently by older relays.

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x27 | `FIGHTER` | client -> server | `token` 8, `len` u16 (0 or 300), `record` (len bytes; empty: clear) |
| 0x28 | `RECORD` | server -> client | `slot` u8 (a room member's slot, or 0xFE: the relay's copy of the sender's own), `len` u16 (0 or 300), `record` |
| 0x29 | `RECGET` | client -> server | `token` 8, `slot` u8 (send the record of that member again) |

- The **record** (300 bytes): `version` u8 (1), a 0x127-byte payload (name 0x20, the profile's
  bytes +0xFC..+0x143: base stats, bonus stats, move keys, voice, styles, archetype; the created
  flag 1; recipe 0x98; options 0x26), `crc` u32 (CRC-32/IEEE of version and payload).
- `CAPS` bit 3 (`8`): from a client, "I can play created fighters"; in the relay's answer, "the
  switch is on". The switch is the file `created-fighters-allowed` in the relay's updates folder
  (read at every request, so it turns on and off without a restart; `-created` forces it on for
  tests). `STATUS` does not report it.
- `FIGHTER` is answered with `RECORD` slot 0xFE: the record the relay keeps (empty when the switch is
  off, the client did not announce bit 3, or the record is malformed: wrong size or version, bad
  CRC, a name that is not 1..16 printable ASCII characters (8 before build 39: the user ID; since
  build 39 the player's online name for the fighter), an archetype outside 86..141, no first
  style, no created flag). A kept record goes to the other members of the client's room as
  `RECORD`; a client joining a room gets every member's record and the members get its own.
  Clearing a record while ready with it in a lobby-phase room makes the fighter Doc (55).
- `READY` with fighter **99** plays the record when the relay keeps one and the switch is on;
  otherwise 99 is replaced like any fighter without a database record (Doc). King of the Hill
  and FFA rotation rooms play records only for a client that announced `CAPS` bit 19 (`524288`,
  build 76; answered only to such a client): the hill's `START` and `WATCH` then carry the trailer
  below and the records go to every member first, the watchers included. For older clients, and in
  crew battles, 99 still becomes Doc there.
- `START` gains a trailer when a player plays a record: after the players, `count` u8, then per
  such player `slot` u8, `crc` u32 (the record the relay sent). Without created fighters `START`
  is unchanged. The relay sends the named records (`RECORD`) to every other member right before
  `START`; a client that lacks one asks with `RECGET` and sets the match up only once it has it
  (after 10 s it leaves the match).
- Since build 46 the relay also checks the stats against what Story mode can give (the game's code
  and data: base stats at most 50; bonus stats never negative, at most 8 each for the first five, 5 for
  the sixth, 24 together). A record beyond that is not kept (empty `RECORD` 0xFE) and a game that
  announced `CAPS` bit 5 (`32`, build 46) gets **`ERROR 12`** ("fighter stats"), which it shows as "Your created fighter has stats or parts
  the game does not allow; it can't be used online." without ending the session; the relay logs the name and the
  values. Values within the limits that the record's own styles do not explain are only logged. There is no
  limit on the base stats' sum: a Story run can buy 50 in all five trained ones (`docs/research/created-fighter-online.md`).
- Since build 74 the relay refuses the same way (empty `RECORD`, `ERROR 12`) a record whose parts no client
  sends: a move key outside the Blazin table (table 6, colour 0, rows 0..81), a body or face value (recipe
  0..11) above 0xFF, a recipe part (12..37) that is neither -1 nor a key with a table below 64 and a colour
  below 16. It has no `djv2.sod`, so it checks ranges, not rows; every client clamps its own record to these
  before uploading it.
- Otherwise the relay checks only the record's shape. Every client checks and clamps the record the same way
  before the game sees it (`cp_record_sanitize`, `src/hooks/created_fighter.c`): name cut to 16
  printable ASCII characters, voice 1..6, styles 0..4, base stats at most 50, bonus stats 0..38, move keys and
  recipe parts that the game's database has (others become the defaults). The sender plays the
  checked copy too.

## One session per PC (build 46)

The game refuses a second local copy (`one_instance_only`, `src/hooks/pc_settings.c`); the relay also
refuses a second live hub session from one PC, for builds that skip that.

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x30 | `PC` | client -> server | `token` 8, `len` u8 (1..32), the PC's fingerprint (16 bytes: the anti-cheat's machine hash, `ac_pc_id`) |
| 0x30 | `PC` | server -> client | `status` u8 (0 accepted) |

- The game sends `PC` right after its lobby `WELCOME`, every 400 ms until the answer, at most five
  times (relays before build 46 drop the unknown type silently). It sends none to a relay on 127.x
  (test copies run several sessions from one PC); `RECOMP_NETPLAY_PCID` = `off`, `force` or 32 hex
  digits overrides that for tests.
- A `PC` whose fingerprint another live session of the relay already has is answered **`ERROR 11`**
  ("online twice") and the session is removed; the first one stays. The game shows "FFNY Online is
  already online on this PC." and does not try another relay by itself. A session with that
  fingerprint that has sent nothing for 5 s (a crashed game, a lost `BYE`) is replaced instead. The
  relay logs who and where (names, anonymised ids, builds), no verdict.
- Sessions that never send `PC` (builds before 46, local test copies) are never refused.

## Direct connection (P2P, build 90)

Opt-in, CAPS bit 27 (`1 << 27`) both ways: the client can do it; the relay's switch (`p2p-allowed` in its
updates folder) is on. The relay keeps forwarding every DATA; it only exchanges endpoints.

| Message | Direction | Body |
|---|---|---|
| `P2P` 0x3A | client -> server | token 8, u32 START seed, 16 zero bytes (34 bytes in all, so the answer is never larger) |
| `P2P` 0x3A | server -> client | u32 seed, u8 status: 0 NO, 1 OK, 2 WAIT; with OK: u8 the other player's room slot, 4 bytes IPv4, u16 port, 8 bytes match key |
| `DIRECT` 0x3B | game <-> game | the match key 8, u8 kind (1 PROBE: u32 seq, u32 clock ms; 2 ACK: the probe's 8 bytes; 3 DATA: a `P_STEPS` or `P_LIVEPAD` payload) |

A game sends `P2P` only after a START of exactly two players, only while its player has `[online] p2p_direct`
on. OK comes only when both players of that START asked for the same seed; until then WAIT. NO: switch off,
not 1v1, a spectator, another seed, the other game lacks bit 27, an address that is not IPv4. `DIRECT` never
reaches the relay. Design and fallback: `docs/research/p2p-optin.md`.

## Build 97: host kick, quick ping limits, AFK

No new CAPS bit: the relay gates every new answer on the HELLO's build number (a PC game of build 97 or later,
`Lobby97MinBuild` in `relay/protocol_kick.go`), and the game sends only new message types, which older relays drop
silently. Game side: `src/hooks/netplay_lobby97_rules.h`.

| Type | Name | Direction | Body after the header |
|---|---|---|---|
| 0x3B | `KICK` | client -> server | `token` 8, `slot` u8 (the member's room slot) |
| 0x3C | `ACTIVE` | client -> server | `token` 8, `idle` u16 (s since this PC's last pad, key or mouse input; 0xFFFF that long or longer), `max_ping` u16 (the player's own Quick Match max ping in ms, 0 off), `search` u16 (s its quick match has searched, 0 not searching) |
| 0x3C | `ACTIVE` | server -> client | `left` u16: the AFK warning, removal in `left` s without activity (0: the warning is over) |

New ERROR codes: **16** removed from the room by its host (and, to a JOIN, QUICK placement or SPECTATE of that room,
"you were removed from it less than 5 minutes ago"); **17** removed for no activity. Both go only to build-97 games.

- **Host kick.** Only the host, only in a room a player made (not ranked, tournament, crew or turf battles, official
  rings, legacy rooms), never while the member's match runs (a plain room in its lobby or vote; a hill room while the
  member is not called to fight). The relay answers with the room's `ROOM`; a `KICK` of an empty slot (a retry) gets a
  `ROOM`. The removed player is kept out of that room for 5 minutes by its account (room chat's IDENT, or the ranked
  account), else its PC fingerprint (`PC`), else its address. An older removed game gets ERROR 8 with the text "You
  were removed from the room by its host." (games since build 86 show the relay's text); its refused rejoin gets
  ERROR 8 "Kicked by host" when the request leaves room for it. The relay logs each kick with client ids only.
- **Quick Match ping limits.** A pair's ping is the smallest sum, over the relays both measured, of the two players'
  pings (QUICK's pings). The limit widens with the longer wait of the two: 120 ms, from 20 s 180 ms, from 45 s any
  (`QuickPingStages` / `QUICK_STAGE*`, one place on each side, kept alike by `tests/unit/test_lobby97.py`). A
  player's own `max_ping` never widens; a pair whose ping cannot be estimated never meets a player who set one. The
  wait is the longest of the quick room's age and the game's reported `search`, so a move between relays keeps it.
  On one relay, `QUICK` skips a waiting room the rule refuses, and the relay later puts the younger room's build-97
  player into the older room once the widened limit allows it (the game takes the new room's `ROOM`). The games'
  pool (`netservers_pool`) uses the same rule across relays. `ROOMLIST` (request bits 16, 26 and 28, rooms of a
  build-97 game) carries, after the relays' pings trailer, 3 bytes per listed room: its one player's max ping in
  10 ms units (0 off) and its wait (u16 s). One pool, never split.
- **AFK.** A build-97 member whose last ACTIVE is under a minute old and who shows no activity (its reported input,
  or its READY, SETTINGS, VOTE, chat, KICK or YIELD) for the limit (default 10 minutes) while its room is in its
  lobby gets `ACTIVE` warnings for the last 60 s, then ERROR 17, and leaves the room; an empty room closes. Exempt:
  older games, spectators, rooms in a vote or match (the clock waits), ranked, tournament, crew and ring rooms. The
  relay's `-room-afk` (default 10m, 0 off) and `-room-afk-warn` (60s), and `<updates-dir>/room-afk` ("off" or a
  duration) without a restart. The game sends ACTIVE every 5 s from the hub on, before every QUICK, and at once on
  input during the warning, which it shows as "STILL THERE?" over the room page.

## Build 110: custom venue lists

No change on the wire. CREATE A ROOM's and ROOM SETTINGS' VENUES row opens a checklist (A) of every venue the room may
have, and the ticked ones go out as the `Settings` block's `pool` (1..32 feIDs), as a preset's always have: `CREATE` and
`SETTINGS` to the relay, `ROOM` to every member. The relay draws the vote's candidates, a RANDOM win, a King of the
Hill fight's random venue and an FFA rotation's venue from that pool, and holds it to the mode and to STANDARD ONLY as
before (`roomSettings`, `contentPool`). So any game and relay of the hub works with it: a game of build 109 or older in
such a room votes on the same candidates, and names the pool "Custom (n)" when it becomes the host and opens the
settings. Quick match, ranked, tournament sets, crew battles and Faction War have pools of their own.

The checklist is remembered in `online.room_venues`, as text ("1,6,11"); `online.room_venues_on` says the last room
opened used it, so the next CREATE A ROOM starts on it. Game side: `src/hooks/netplay_room_venues.h`.

## 8-way rooms: five to eight fighters

`Settings.mode` **0x45** (Free for All) and **0x46** (two teams, 3 against 3 or 4 against 4). Two to eight players,
the other places are computer fighters. Only between a game and a relay that both set extension bit 4 (`16`): any
other game is refused (`CREATE`, `QUICK`, `SETTINGS`, `JOIN`, `SPECTATE`), `ROOMS` leaves the rooms out, and
`ROOMLIST` and `PLAYERLIST` name them only to a request with the room's own build.

- **Seats.** The fight's places are seats 0..F-1; in a team room seats 0..F/2-1 are side A. A seat is a player's,
  always the computer's, or open. Slots stay what `DATA`, `ROOM` and `START` name a player by.
- **The 'E' trailer** (0x45), always the last one:

| Message | After every other trailer (all of them present, counts may be 0) |
|---|---|
| `CREATE`, `SETTINGS` | 0x45, `fighters` u8 (5..8, teams 6 or 8), `flags` u8 (bit 0: open seats become computer fighters at the start), `cpu seats` u8 (a bit per seat) |
| `ROOM` | the same four bytes, then per seat `slot` u8 (0xFF nobody) |
| `START`, `WATCH` | 0x45, `fighters` u8, then per seat `slot` u8 (0xFF a computer fighter) |

- `SEAT` (0x4A, client -> server: `token` 8, `seat` u8) takes an open seat before the vote; the answer is `ROOM`.
- `QUICK` with mode 0x45 or 0x46 and `max` 8 joins such a public room or opens one with eight seats that fills up with
  computer fighters. With two ready players and free seats such a room waits 25 s for more (10 s before a later fight):
  `ROOM.msLeft` counts down in phase 0. It starts at once when full; rooms made by `CREATE` do not wait. `Settings.max` is the relay's own: the seats that are not the computer's.
- Rules are always STANDARD without created fighters. `START.mode` is the game's own type, 3 or 1.
- Rollback class `8way` of the mode mask (bit 6). It has to be named in the relay's list: `all` and an
  empty list leave it out.
- **In the game** the players of a Free for All are fighter slots 0.. in `START`'s order. In a team fight the sides are slots 0, 1, 4, 5 against 2, 3, 6, 7
  (eight) or 0, 1, 4 against 2, 3, 5 (six), so a team seat goes to its side's next slot (`eight_layout`). Match keys and
  the input entries stay by position (the order of `START`'s players); up to eight entries a step.
- **Result** by `eightway_winners()` (a bit per fighter slot). The report names the kind in `eightway` (`ffa`, `team`)
  and each player's side in `sides`; the account service keeps it apart from every other record.

## Server operation

The relay is one static binary (`server/relay`, Go). `relay -listen :27777` serves; it logs
one line per room event and a summary every minute, and keeps no state on disk. A systemd
unit and Hetzner setup notes live beside it in `server/relay/README.md`.
