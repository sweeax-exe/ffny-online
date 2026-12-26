// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
// See beta_files.h.
#define _CRT_SECURE_NO_WARNINGS
#include "beta_files.h"
#include "cloud_saves.h"
#include "pc_ui_model.h"         // pcui::path_utf8
extern "C" {
#include "account.h"
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace betafiles
{
namespace fs = std::filesystem;
namespace
{
constexpr uint64_t kMaxTotal = 1ull << 40;             // no limit but the disk; this only keeps the sums below right
constexpr size_t kMaxHead = 24u << 20, kMaxFiles = 70000, kMaxPath = 180;      // a line of the list is at most 257 bytes

std::atomic<bool> g_stop{false}, g_moving{false};       // beta_files_stop

// Around the moves in the data folder: beta_files_stop waits for them, and none begin after it.
struct Moving
{
    Moving() { g_moving = true; }
    ~Moving() { g_moving = false; }
};

const char *const kFolders[] = { "music", "override", "mods", "extras" };
const char *const kPrograms[] = {
    "exe", "dll", "bat", "cmd", "com", "msi", "ps1", "vbs", "vbe", "js", "jse", "wsf", "hta", "scr", "lnk", "url", "reg", "sys", "jar", "py",
    "pyd", "cpl", "so", "dylib", "sh", "xbe", "asi", "pif", "psm1", "psd1", "wsh", "ocx", "drv", "msp", "mst", "appx", "msix", "application",
    "chm", "pyw", "pyc", "addon64", "addon32", "addon",
};

std::string lower(std::string s)
{
    for (char &c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

void say(const std::string &text)
{
    fprintf(stderr, "[BETA] %s\n", text.c_str());
    fflush(stderr);
}

bool valid_utf8(const std::string &s)
{
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        int n = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
        if (n < 0 || i + (size_t)n >= s.size() + (n == 0)) return false;
        for (int k = 1; k <= n; k++) if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
        i += (size_t)n + 1;
    }
    return true;
}

bool part_ok(const std::string &p)
{
    if (p.empty() || p.front() == ' ' || p.back() == ' ' || p.back() == '.') return false;
    for (unsigned char c : p) if (c < 0x20 || c == 0x7F || strchr("<>:\"|?*\\/", c)) return false;
    std::string base = lower(p.substr(0, p.find('.')));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    if (base == "con" || base == "prn" || base == "aux" || base == "nul" || base == "conin$" || base == "conout$") return false;
    return !(base.size() >= 4 && base.size() <= 5 && (!base.compare(0, 3, "com") || !base.compare(0, 3, "lpt")) &&
             (base.size() == 5 ? (unsigned char)base[3] == 0xC2 : base[3] >= '0' && base[3] <= '9'));
}

fs::path below(const fs::path &root, const std::string &rel) { return root / fs::u8path(rel); }

bool read_text(const fs::path &p, std::string *out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream s;
    s << f.rdbuf();
    *out = s.str();
    return true;
}

std::string list_text(const std::vector<Entry> &list)
{
    std::string s = "FFNYFILES1 " + std::to_string(list.size()) + "\n";
    for (auto &e : list) s += std::to_string(e.size) + " " + e.sha256 + " " + e.path + "\n";
    return s;
}

// What <data>/beta-files/<id> says was put in; empty when it cannot be read.
std::vector<Entry> read_list(const fs::path &file)
{
    std::string text, why;
    uint64_t start = 0;
    if (!read_text(file, &text)) return {};
    uint64_t total = text.size();
    std::istringstream in(text);
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) total += strtoull(line.c_str(), nullptr, 10);
    return parse(text, total, &start, &why);
}

bool is_file(const fs::path &p, const Entry &e)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) != e.size) return false;
    std::ifstream f(p, std::ios::binary);
    return f && cloud::sha256_stream(f, e.size, nullptr) == e.sha256;
}

bool move_file(const fs::path &from, const fs::path &to)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    if (!ec) return true;
    if (fs::exists(to, ec)) return false;
    fs::copy_file(from, to, ec);                        // a music folder the player put on another drive
    if (!ec) fs::remove(from, ec);
    return !ec;
}

// The empty folders a file leaves behind.
void drop_empty(const fs::path &data, const std::string &rel)
{
    std::error_code ec;
    for (fs::path r = fs::u8path(rel).parent_path(); !r.empty(); r = r.parent_path())
        if (!fs::is_empty(data / r, ec) || ec || !fs::remove(data / r, ec)) return;
}

fs::path numbered(const fs::path &dir, const char *what, size_t n) { return dir / what / std::to_string(n); }

// A round that was cut off while it put files in: back to how it was before.
void undo(const fs::path &data, const fs::path &dir, const std::vector<Entry> &list)
{
    std::error_code ec;
    for (size_t i = 0; i < list.size(); i++) {
        fs::path to = below(data, list[i].path);
        bool moved_in = !fs::exists(numbered(dir, "new", i), ec);
        if (!moved_in && fs::exists(numbered(dir, "old", i), ec) && fs::exists(to, ec)) fs::remove(to, ec);     // half a copy
        if (moved_in && is_file(to, list[i])) { fs::remove(to, ec); drop_empty(data, list[i].path); }
        if (fs::exists(numbered(dir, "old", i), ec) && !fs::exists(to, ec)) move_file(numbered(dir, "old", i), to);
    }
    fs::remove(dir / "applying.txt", ec);
}

using Installed = std::map<long long, std::vector<Entry>>;

// Takes a package out. A file the player changed since stays. False when something is in use: then it is tried again later.
bool take_out(const fs::path &data, const fs::path &home, Installed &have, long long id)
{
    Moving moving;
    if (g_stop) return false;
    fs::path dir = home / std::to_string(id);
    std::error_code ec;
    bool all = true, kept = false;
    const std::vector<Entry> list = have[id];
    std::map<std::string, fs::path> replaced;           // by a newer package: where that one keeps what was there before
    for (auto it = have.upper_bound(id); it != have.end(); ++it)
        for (size_t k = 0; k < it->second.size(); k++)
            replaced.emplace(lower(it->second[k].path), numbered(home / std::to_string(it->first), "old", k));
    for (size_t i = 0; i < list.size(); i++) {
        const Entry &e = list[i];
        fs::path to = below(data, e.path), old = numbered(dir, "old", i);
        // a newer package replaced this file: what was there before now belongs to that one
        auto by = replaced.find(lower(e.path));
        const bool newer = by != replaced.end();
        const fs::path at = newer ? by->second : to;
        if (fs::exists(at, ec)) {
            if (!is_file(at, e)) {                      // the player's own by now
                if (fs::exists(old, ec)) kept = true;
                continue;
            }
            fs::remove(at, ec);
            if (ec) { all = false; continue; }
        }
        if (fs::exists(old, ec)) {
            if (!move_file(old, at)) all = false;
        } else if (!newer) {
            drop_empty(data, e.path);
        }
    }
    if (!all) return false;
    if (kept) fs::rename(dir, home / (std::to_string(id) + "-kept"), ec);      // the player's file it replaced is still in there
    else fs::remove_all(dir, ec);
    have.erase(id);
    return true;
}

struct Sink { std::ofstream file; uint64_t got = 0, total = 0; };

int to_file(void *ctx, const char *data, unsigned n)
{
    Sink *s = (Sink *)ctx;
    if (g_stop || s->got + n > s->total || !s->file.write(data, n)) return 0;
    s->got += n;
    return 1;
}

bool fetch(long long id, const fs::path &part, uint64_t total)
{
    std::error_code ec;
    std::string path = "/api/updates/files/" + std::to_string(id);
    if (fs::exists(part, ec) && fs::file_size(part, ec) > total) fs::remove(part, ec);
    Sink s;
    s.total = total;
    s.got = fs::exists(part, ec) ? fs::file_size(part, ec) : 0;
    s.file.open(part, std::ios::binary | std::ios::app);
    if (!s.file) return false;
    for (int tries = 0; tries < 5 && s.got < total && !g_stop; tries++) {
        if (tries) std::this_thread::sleep_for(std::chrono::seconds(2));
        uint64_t before = s.got;
        int partial = 0, status = account_download(path.c_str(), before, to_file, &s, &partial);
        if (status == 200 && before) {                  // from the start again: not what the file needs
            s.file.close();
            fs::remove(part, ec);
            return false;
        }
        if (status < 0 || (status > 0 && status != 200 && status != 206)) break;      // taken back, or signed out
        if (s.got > before) tries = 0;
    }
    s.file.close();
    return s.got == total && s.file.good();
}

bool put_in(const fs::path &data, const fs::path &home, Installed &have, long long id, uint64_t total)
{
    static std::set<long long> refused;                 // not fetched again until the next start
    if (refused.count(id)) return false;
    fs::path dir = home / std::to_string(id), part = dir / "files.pack";
    std::error_code ec;
    fs::create_directories(dir, ec);
    auto space = fs::space(dir, ec);
    std::error_code none;
    uint64_t there = fs::exists(part, none) ? std::min<uint64_t>(fs::file_size(part, none), total) : 0;     // fetched before a cut
    if (!ec && space.available < total * 2 - there + (300ull << 20)) {
        say("package " + std::to_string(id) + ": not enough free space");
        return false;
    }
    if (!fetch(id, part, total)) return false;
    std::ifstream in(part, std::ios::binary);
    std::string head((size_t)std::min<uint64_t>(total, kMaxHead), 0), why;
    in.read(&head[0], (std::streamsize)head.size());
    uint64_t start = 0;
    std::vector<Entry> list = parse(head, total, &start, &why);
    fs::remove_all(dir / "new", ec);
    fs::create_directories(dir / "new", ec);
    in.clear();
    in.seekg((std::streamoff)start);
    for (size_t i = 0; i < list.size() && why.empty(); i++) {
        if (g_stop) return false;
        std::ofstream out(numbered(dir, "new", i), std::ios::binary | std::ios::trunc);
        std::string sum = cloud::sha256_stream(in, list[i].size, &out);
        out.close();
        if (!out) { say("package " + std::to_string(id) + ": could not be written"); return false; }
        if (sum != list[i].sha256) why = "damaged: " + list[i].path;
    }
    in.close();
    if (!why.empty()) {
        say("package " + std::to_string(id) + " not taken: " + why);
        refused.insert(id);
        fs::remove_all(dir, ec);
        return false;
    }
    Moving moving;
    if (g_stop) return false;
    {
        std::ofstream f(dir / "applying.txt", std::ios::binary | std::ios::trunc);
        f << list_text(list);
        f.close();
        if (!f) return false;
    }
    bool ok = true;
    for (size_t i = 0; i < list.size() && ok; i++) {
        fs::path to = below(data, list[i].path);
        ok = (!fs::exists(to, ec) || (fs::is_regular_file(to, ec) && move_file(to, numbered(dir, "old", i)))) && move_file(numbered(dir, "new", i), to);
    }
    if (ok) {
        fs::rename(dir / "applying.txt", dir / "receipt.txt", ec);
        ok = !ec;
    }
    if (!ok) {                                          // a file in use, by the game most likely: again in five minutes
        say("package " + std::to_string(id) + ": a file is in use; later");
        undo(data, dir, list);
        return false;
    }
    fs::remove(part, ec);
    fs::remove_all(dir / "new", ec);
    have[id] = list;
    say("package " + std::to_string(id) + ": " + std::to_string(list.size()) + " files put in");
    return true;
}

// The value of "files" in the service's answer, as Go's encoder writes it: digits, spaces and \n.
bool answer_lines(const std::string &json, std::string *out)
{
    size_t p = json.find("\"files\"");
    if (p == std::string::npos || (p = json.find('"', p + 7)) == std::string::npos) return false;
    out->clear();
    for (p++; p < json.size(); p++) {
        if (json[p] == '"') return true;
        if (json[p] == '\\' && p + 1 < json.size() && json[p + 1] == 'n') { *out += '\n'; p++; }
        else if (json[p] == ' ' || (json[p] >= '0' && json[p] <= '9')) *out += json[p];
        else return false;
    }
    return false;                                       // cut off
}
}

bool path_ok(const std::string &path)
{
    if (path.empty() || path.size() > kMaxPath || !valid_utf8(path)) return false;
    std::vector<std::string> parts;
    std::string p;
    std::istringstream in(path);
    while (std::getline(in, p, '/')) parts.push_back(p);
    if (path.back() == '/' || parts.size() < 2 || parts.size() > 12) return false;
    for (auto &x : parts) if (!part_ok(x)) return false;
    if (std::none_of(std::begin(kFolders), std::end(kFolders), [&](const char *f) { return parts[0] == f; })) return false;
    std::string last = lower(parts.back());
    size_t dot = last.rfind('.');
    if (dot != std::string::npos)
        for (const char *x : kPrograms) if (last.substr(dot + 1) == x) return false;
    return true;
}

std::vector<Entry> parse(const std::string &head, uint64_t total, uint64_t *start, std::string *why)
{
    std::vector<Entry> list;
    size_t at = head.find('\n');
    unsigned long count = 0;
    why->clear();
    if (at == std::string::npos || sscanf(head.substr(0, at).c_str(), "FFNYFILES1 %lu", &count) != 1 || !count || count > kMaxFiles || total > kMaxTotal) {
        *why = "not a package";
        return {};
    }
    uint64_t sum = 0;
    std::set<std::string> seen;
    for (at++; list.size() < count;) {
        size_t end = head.find('\n', at), a = head.find(' ', at);
        Entry e;
        if (end == std::string::npos || a == std::string::npos || a == at || a - at > 12 || a + 66 >= end || head[a + 65] != ' ' ||
            head.find_first_not_of("0123456789", at) != a) { *why = "its list is damaged"; return {}; }
        e.size = strtoull(head.c_str() + at, nullptr, 10);
        e.sha256 = head.substr(a + 1, 64);
        e.path = head.substr(a + 66, end - a - 66);
        if (!path_ok(e.path)) { *why = "a file that may not go there"; return {}; }
        if (!seen.insert(lower(e.path)).second) { *why = "a file twice"; return {}; }
        sum += e.size;
        list.push_back(e);
        at = end + 1;
    }
    if (at + sum != total) { *why = "its size is wrong"; return {}; }
    *start = at;
    return list;
}

int sync(const fs::path &data)
{
    if (data.empty()) return 0;
    fs::path home = data / "beta-files";
    std::error_code ec;
    Installed have;
    int changes = 0;
    for (fs::directory_iterator it(home, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = pcui::path_utf8(it->path().filename());
        if (name.empty() || name.size() > 9 || name.find_first_not_of("0123456789") != std::string::npos) continue;
        if (fs::exists(it->path() / "applying.txt", ec)) undo(data, it->path(), read_list(it->path() / "applying.txt"));
        std::vector<Entry> list = read_list(it->path() / "receipt.txt");
        if (!list.empty()) have[atoll(name.c_str())] = list;
    }
    static char answer[64 * 1024];                      // one round at a time
    auto ask = [&](std::string *lines) {
        std::string path = "/api/updates/files?have=";
        for (auto &h : have) path += (path.back() == '=' ? "" : ",") + std::to_string(h.first);
        answer[0] = 0;
        return account_call("GET", path.c_str(), nullptr, answer, (int)sizeof(answer), 0, nullptr) == 200 && answer_lines(answer, lines);
    };
    std::string lines;
    if (!ask(&lines)) return 0;                         // not signed in, no answer: everything stays as it is
    struct Offer { long long id; unsigned long long size; int paused; };
    std::vector<Offer> offers;
    std::istringstream in(lines);
    for (std::string line; std::getline(in, line);) {
        Offer o{};
        if (sscanf(line.c_str(), "%lld %llu %d", &o.id, &o.size, &o.paused) == 3 && o.id > 0 && o.size <= kMaxTotal) offers.push_back(o);
    }
    std::vector<long long> gone;
    for (auto &h : have)
        if (std::none_of(offers.begin(), offers.end(), [&](const Offer &o) { return o.id == h.first; })) gone.push_back(h.first);
    for (long long id : gone)
        if (take_out(data, home, have, id)) { changes++; say("package " + std::to_string(id) + " taken out"); }
    for (auto &o : offers) {
        if (have.count(o.id) || o.paused) continue;
        // a newer one that is in already would lose its place on top: take it out and put it in again after this one
        while (!have.empty() && have.rbegin()->first > o.id)
            if (!take_out(data, home, have, have.rbegin()->first)) break;
        if (!have.empty() && have.rbegin()->first > o.id) break;
        if (put_in(data, home, have, o.id, o.size)) changes++;
    }
    if (changes) ask(&lines);                           // the menu shows at once that they are there
    return changes;
}
}

extern "C" void beta_files_check(const char *data)
{
    static std::atomic<bool> running{false};
    if (!data || !*data || getenv("RECOMP_NO_UPDATE_CHECK") || betafiles::g_stop || running.exchange(true)) return;
    account_init();
    std::thread([folder = std::string(data)] {
#if defined(_WIN32)
        HANDLE m = CreateMutexW(nullptr, FALSE, L"Local\\FFNYOnlineBetaFiles");      // a second launcher
        DWORD r = m ? WaitForSingleObject(m, 0) : WAIT_FAILED;
        if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) {
            betafiles::sync(betafiles::fs::u8path(folder));
            ReleaseMutex(m);
        }
        if (m) CloseHandle(m);
#else
        betafiles::sync(betafiles::fs::u8path(folder));
#endif
        running = false;
    }).detach();
}

extern "C" void beta_files_stop(void)
{
    betafiles::g_stop = true;
    for (int i = 0; i < 300 && betafiles::g_moving; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
}
