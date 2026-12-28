# Crossplay: which systems meet online

The game says which system it runs on; the relay decides who may meet. The older notes on the Android port ([crossplay-optin.md](research/crossplay-optin.md)) stay
valid: Android keeps its own rules and never meets Linux, Mac or Xbox.

## Platform names and numbers

| Name (logs, manifest keys) | Number in HELLO | Shown to players |
|---|---|---|
| `windows` | none (the byte is left out; 0) | Windows |
| `android` | 1 (the community port, its own rules) | Android |
| `linux` | 2 (Steam Deck too) | Linux |
| `mac` | 3 | Mac |
| `xbox` | 4 | Xbox |

The Windows game under Wine or Proton is `windows`: it is the same program.

In the code: `src/hooks/online_platform.h` (`ONLINE_PLATFORM`, `ONLINE_PLATFORM_KEY`, `ONLINE_PLATFORM_NAME`). A new system is one
block there and its row on the servers.

## HELLO

```
mode u8 | room 6 | build print 8 | name length u8 | name | build number u32 | content print u32 | platform u8
```

- Windows sends what it always sent: no platform byte, and the content print only with community packs.
- Every other system **always** sends the content print (0 without packs) and then its platform byte. The relay tells the
  forms apart by their length.
- An unknown platform number is refused (ERROR 14). It never counts as Windows. No byte is Windows, with every check a Windows game
  has today.
- The build print is the same on every system for the same build number. The old `POSX` salt is gone: with it no switch
  could ever let two systems meet. `RECOMP_TEST_CROSSPLAY` is gone with it.
- A relay from before this change refuses platforms 2 to 4 with ERROR 14. So **the relays are updated first**.

The account service reads the User-Agent: `FFNY-Online-Launcher/1 (Linux; build N)`, `(Mac; build N)`, `(Xbox; build N)`.

### Questions without a session

STATUS, ROOMLIST, PLAYERLIST and RINGS carry the same number, so that a player's lists show only rooms and players they can meet.
It stands in what was padding: STATUS in the first reserved byte (offset 18 of the packet), ROOMLIST in the byte after the caps
(23), RINGS too (22), PLAYERLIST in bits 8 to 15 of its flags word (19), which then has to have a flag set. Windows leaves it 0:
its packets are what they were. A relay from before this change ignores or drops such a question from another system.

## What has to be the same on every system

Everything that changes a fight step: the arithmetic (`src/detmath`), the rules, and what a fighter's input becomes. Code
for one system only (`#if defined(_WIN32)`) may draw, play sound or read files another way, but never change a step. The
start countdown was such a case until 2026-12-28: it held the fighters on Windows only, and a press in the first three
seconds parted the match. A test between two systems therefore has to press buttons from the first step on
(`HARNESS_FIGHT_EXTRA="right:1:1200:0.7:0.4"` with `dj.py scenario online`).

The room check compares the build number and 13 files that decide a fight (`k_fight_files` in `src/hooks/netplay.c`). The
patched main menu (`<data>/override/screens/screens.viv`) is not one of them: a player with it and one without it meet and
stay in step.
