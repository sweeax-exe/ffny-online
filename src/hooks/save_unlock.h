// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// "Unlock everything" for a profile on the launcher's Saves page: a real edit of the save files the game
// reads, signed again, after a backup (save_manager.h), so the game loads the profile normally and
// nothing depends on a switch afterwards. docs/research/unlock-everything.md ("The save edit") has the layout and how
// it was read from the game's own code; tests/unit/test_save_unlock.py covers it. Standard C++17 only.
//
// What the game keeps where (guest addresses in the USA dump):
//   - The "Options" file holds the global record (game data +4, +0x50..+0x14E0): the reward points,
//     the unlocked fighters and venues (sorted id sets, the Unlock Rewards screen and Battle mode's
//     fighter and venue lists; the match types follow the venues) and the songs. These are shared by
//     every profile on the PC: the game has one set of them.
//   - A user ID's file holds its profile (0x5990 bytes: header, then the profile from +0xC): story
//     cash, development points, the created fighter, and from profile +0x4DC4 one 2-bit state per item
//     (0 locked, 1 unlocked, 2/3 owned) for hair styles, tattoos, jewellery, clothing, Blazin moves and
//     fighting styles, in that order, each (items / 4 + 1) bytes. The item counts come from the
//     database (assets/djv2.sod), as the game builds them (sub_00013CB0 and the five after it).
//     Beside them the profile keeps counts of unlocked rows, which the shops show as "N / M UNLOCKED"
//     and the story's deliveries (sub_00015B80) raise one by one: words at profile +0xA8 (hair),
//     +0xAA (tattoos), +0xAC (clothing), +0xAE (jewellery), +0xB0 (Blazin moves), and one dword per
//     clothing type from +0xB8. Unlocking sets them to the totals, as a finished profile has them.
#pragma once
#include "save_manager.h"

namespace saves
{
// The parts of the database the edit needs: item counts in profile order and the two global sets.
struct UnlockLayout
{
    // hair styles, tattoos, jewellery, clothing, Blazin moves, fighting styles (the order in the profile)
    uint32_t items[6] = {};
    // The rows behind them (a clothing row has one item per colour), and the clothing rows per type: the
    // shops' "N / M UNLOCKED" lines read per-profile counters of rows, not the states (below).
    uint32_t rows[6] = {};
    uint32_t clothing_type_rows[16] = {};
    uint32_t hair_table = 0;                        // table index of the hair styles (their IDs, as below)
    uint32_t character_table = 0, characters = 0;   // table index (an id is table << 24 | row) and rows
    uint32_t venue_table = 0, venues = 0;
    // What each Blazin move costs to learn in the gym, in development points (the row's "Cost"), by item.
    std::vector<uint32_t> blazin_cost;
};
extern const char *const kUnlockItemNames[6];       // "hair styles", "tattoos", ...
bool unlock_layout(const Bytes &sod, UnlockLayout &out, std::string *error);

struct UnlockCounts
{
    int items[6] = {};          // items that were locked and are now unlocked, per kind
    int fighters = 0, venues = 0, songs = 0;
    bool cash = false;          // the cash was raised to $999,999
    int hair_back = 0;          // hair styles an earlier Own everything had made Owned, Unlocked again
    uint32_t dev_points = 0;    // the development points it now has, when they were raised (else 0)
};
constexpr uint32_t kUnlockCash = 999999;
constexpr uint32_t kWornItems = 0x5564;     // the record of worn item IDs (38 dwords) in a profile
// Development points (profile +0x28) pay for the gym's training: a point of one of the five trained stats
// (profile +0xFC.., Upper, Lower, Speed, Toughness, Health) costs kGymCost[stat / 5] (the game's table at
// 0x002DBB70, read by the gym purchase sub_0004EB60), and the gym stops at kGymStatCap. So 0 -> 50 is
// 54,525 points a stat and 272,625 for all five; a Story run's bounties hold 313,700.
constexpr uint32_t kGymCost[10] = {5, 25, 50, 100, 225, 500, 1000, 1500, 2500, 5000};
constexpr uint32_t kGymStatCap = 50;
// What it costs to train the five stats from where they are to the cap. A fighter trained that far has
// no stat above what Story mode gives, and the online stat check (50 a stat) passes.
uint32_t training_cost(const uint32_t stats[5]);
// The gym sells two more things for development points (sub_0004EB60): a Blazin move for its row's
// "Cost", and a fighting style for kStylePrice, into one of the two style slots after the first
// (profile +0x141, +0x142; 0xFF is empty). Unlock all (with the cash box) tops the profile's points
// up to training_cost + the moves it does not own + kStylePrice per empty style slot; never lowered.
constexpr uint32_t kStylePrice = 2500;
// The edits on the file bytes, unsigned (resign() after). False with *error when the file is not one
// they know (nothing is changed then). `cash` also tops up the development points (training_cost).
// `own` = Own everything: tattoos, jewellery and clothing become Owned (state 3, the closet) instead of
// buyable, and the Blazin moves and fighting styles are left exactly as they are (no gym points for them).
// Hair styles become Unlocked in both: the Story barber lists only Unlocked ones, and the game owns only the
// hair the fighter wears. Both choices also put a profile right that Own everything made before build 116
// (every hair style Owned, so an empty barber): repair_profile_slot.
bool unlock_profile_bytes(Bytes &profile, const UnlockLayout &layout, bool cash, UnlockCounts &counts,
                          std::string *error, bool own = false);
// The same item edit (no cash, no development points) on a profile slot as the game holds it in memory, for
// [debug] unlock_all (src/patches/dev_unlock.c): `slot` is the slot's first `size` bytes (offsets as above),
// `items` and `states` the item count and the slot offset of the state array of each kind as the game's six
// containers hold them. Refused, with nothing changed, unless they are exactly what the layout gives.
bool unlock_profile_slot(uint8_t *slot, size_t size, const uint32_t items[6], const uint32_t states[6],
                         const UnlockLayout &layout, UnlockCounts &counts, std::string *error);
// The repair alone, on the slot in memory: when the profile owns more hair styles than a fighter can wear (two:
// head and facial hair), every owned one that is not worn becomes Unlocked; nothing else changes. `worn` is the
// slot offset of the worn items' record. The hair styles put back, 0 for a healthy profile, -1 when refused.
int repair_profile_slot(uint8_t *slot, size_t size, const uint32_t items[6], const uint32_t states[6], uint32_t worn,
                        const UnlockLayout &layout, std::string *error);
bool unlock_options_bytes(Bytes &options, const UnlockLayout &layout, UnlockCounts &counts, std::string *error);

struct UnlockResult
{
    bool ok = false;
    std::string backup;         // the backup made first: Restore it to undo
    std::string message;        // for the player
    UnlockCounts counts;
};
// The profile in UserData/45410049/<folder> and the Options file: backup (reason "unlock"), edit, sign,
// write. Refused, with nothing changed, when either file is missing or not as expected.
UnlockResult unlock_everything(const fs::path &save_dir, const fs::path &backups, const std::string &folder,
                               const Bytes &sod, bool cash, int64_t now, bool own = false);
} // namespace saves

// For the game (src/patches/dev_unlock.c): unlock_profile_slot with the layout of the game's database
// (pcsaves::game_database, read once). The items it unlocked, or -1 when refused (logged once).
extern "C" int saves_unlock_profile_slot(uint8_t *slot, uint32_t size, const uint32_t items[6], const uint32_t states[6]);
// The same for repair_profile_slot: the hair styles put back, 0 when there was nothing to repair, -1 when refused.
extern "C" int saves_repair_profile_hair(uint8_t *slot, uint32_t size, const uint32_t items[6], const uint32_t states[6],
                                         uint32_t worn);
