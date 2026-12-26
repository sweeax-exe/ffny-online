// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// Beta files: songs and other files the team unlocked for this player's account in the admin menu (server docs/admin.md,
// "File packages"; docs/updates.md here). The launcher puts them into the data folder without asking, as with a beta update,
// and takes them out again when the team takes them back; a file that was there before comes back then.
//
// <data>/beta-files/<id>/ holds what is needed for that: receipt.txt (the package's list) and old/<n>, the player's own
// file that line n replaced. The packages are not signed, so programs and any folder but the few in beta_files.cpp are refused
// here again, whatever the server says.
#pragma once

#ifdef __cplusplus
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace betafiles
{
struct Entry { uint64_t size = 0; std::string sha256, path; };      // path: UTF-8, '/' separated, below the data folder

// The list at the start of a package, or empty with *why. *start is where the first file's bytes are.
std::vector<Entry> parse(const std::string &head, uint64_t total, uint64_t *start, std::string *why);
bool path_ok(const std::string &path);
// One round: ask, take out what is gone, fetch and put in what is new. Blocks. Returns the number of changes.
int sync(const std::filesystem::path &data);
}
extern "C" {
#endif
/* Starts a round in the background unless one is running (the launcher, at its start and every five minutes). data: the data
 * folder, UTF-8. */
void beta_files_check(const char *data);
/* The game starts, and this process stays behind it: no download beside an online fight. What was fetched is kept, the next
 * launcher goes on there. Returns when no file is being moved into place any more (15 s at most). */
void beta_files_stop(void);
#ifdef __cplusplus
}
#endif
