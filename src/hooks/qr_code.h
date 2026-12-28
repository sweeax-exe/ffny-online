// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
//
// A QR code of a short text (ISO/IEC 18004), for signing in with a phone: bytes, error correction M,
// versions 1 to 10 (213 bytes), the mask with the lowest penalty. Depends on nothing;
// tests/unit/test_qr_code.py reads its codes back.
#pragma once

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

struct QrCode
{
    int size = 0;                           // modules along a side; 0: the text does not fit
    std::vector<unsigned char> dark;        // size * size, row by row
    bool at(int x, int y) const { return dark[(size_t)(y * size + x)] != 0; }

    explicit QrCode(const std::string &text)
    {
        struct Layout { int ec, blocks, data, more; };      // `more` blocks of data + 1 follow
        static const Layout layouts[10] = {{10, 1, 16, 0}, {16, 1, 28, 0}, {26, 1, 44, 0}, {18, 2, 32, 0}, {24, 2, 43, 0},
                                           {16, 4, 27, 0}, {18, 4, 31, 0}, {22, 2, 38, 2}, {22, 3, 36, 2}, {26, 4, 43, 1}};
        int version = 0, room = 0;
        Layout l{};
        for (int v = 1; v <= 10 && !version; v++) {
            l = layouts[v - 1];
            room = l.blocks * l.data + l.more * (l.data + 1);
            if ((int)text.size() + (v < 10 ? 2 : 3) <= room) version = v;
        }
        if (!version) return;

        // The data: byte mode, the length, the bytes, a terminator and the padding.
        std::vector<unsigned char> data;
        int bits = 0;
        auto put = [&](unsigned value, int n) {
            for (int i = n - 1; i >= 0; i--, bits++) {
                if (bits % 8 == 0) data.push_back(0);
                if (value >> i & 1) data.back() |= (unsigned char)(0x80 >> bits % 8);
            }
        };
        put(4, 4);
        put((unsigned)text.size(), version < 10 ? 8 : 16);
        for (unsigned char c : text) put(c, 8);
        put(0, 4);
        while ((int)data.size() < room) {
            data.push_back(0xEC);
            if ((int)data.size() < room) data.push_back(0x11);
        }

        // Error correction per block, then everything interleaved.
        std::vector<unsigned char> generator(1, 1);
        for (int i = 0, root = 1; i < l.ec; i++, root = times(root, 2)) {
            generator.push_back(0);
            for (size_t k = generator.size() - 1; k > 0; k--) generator[k] ^= (unsigned char)times(generator[k - 1], root);
        }
        std::vector<std::vector<unsigned char>> blocks, checks;
        for (int b = 0, from = 0; b < l.blocks + l.more; b++) {
            int n = l.data + (b >= l.blocks);
            blocks.emplace_back(data.begin() + from, data.begin() + from + n);
            from += n;
            std::vector<unsigned char> rest = blocks.back();
            rest.resize((size_t)(n + l.ec));
            for (int i = 0; i < n; i++)
                if (int lead = rest[(size_t)i])
                    for (int k = 0; k <= l.ec; k++) rest[(size_t)(i + k)] ^= (unsigned char)times(generator[(size_t)k], lead);
            checks.emplace_back(rest.begin() + n, rest.end());
        }
        std::vector<unsigned char> stream;
        for (int i = 0; i <= l.data; i++) for (auto &b : blocks) if (i < (int)b.size()) stream.push_back(b[(size_t)i]);
        for (int i = 0; i < l.ec; i++) for (auto &c : checks) stream.push_back(c[(size_t)i]);

        // The fixed patterns.
        size = 17 + 4 * version;
        dark.assign((size_t)(size * size), 0);
        fixed.assign((size_t)(size * size), 0);
        for (int i = 0; i < size; i++) { set(i, 6, i % 2 == 0); set(6, i, i % 2 == 0); }
        for (int corner = 0; corner < 3; corner++) {
            int cx = corner == 1 ? size - 4 : 3, cy = corner == 2 ? size - 4 : 3;
            for (int y = -4; y <= 4; y++)
                for (int x = -4; x <= 4; x++) {
                    int ring = abs(x) > abs(y) ? abs(x) : abs(y);
                    if (cx + x >= 0 && cy + y >= 0 && cx + x < size && cy + y < size) set(cx + x, cy + y, ring != 2 && ring != 4);
                }
        }
        static const int middle[10] = {0, 0, 0, 0, 0, 0, 22, 24, 26, 28};
        int spots[3] = {6, version >= 7 ? middle[version - 1] : size - 7, size - 7}, count = version == 1 ? 0 : version >= 7 ? 3 : 2;
        for (int i = 0; i < count; i++)
            for (int k = 0; k < count; k++) {
                if ((i == 0 && k == 0) || (i == 0 && k == count - 1) || (i == count - 1 && k == 0)) continue;
                for (int y = -2; y <= 2; y++)
                    for (int x = -2; x <= 2; x++) set(spots[i] + x, spots[k] + y, (abs(x) > abs(y) ? abs(x) : abs(y)) != 1);
            }
        if (version >= 7) {
            int rest = version;
            for (int i = 0; i < 12; i++) rest = rest << 1 ^ (rest >> 11) * 0x1F25;
            int word = version << 12 | rest;
            for (int i = 0; i < 18; i++) {
                set(size - 11 + i % 3, i / 3, word >> i & 1);
                set(i / 3, size - 11 + i % 3, word >> i & 1);
            }
        }
        format(0);                                  // its place is taken before the data goes in

        // The data, in columns of two from the right, upwards and downwards in turn.
        size_t bit = 0;
        for (int right = size - 1; right > 0; right -= 2) {
            if (right == 6) right = 5;
            for (int i = 0; i < size; i++)
                for (int k = 0; k < 2; k++) {
                    int x = right - k, y = (right + 1 & 2) == 0 ? size - 1 - i : i;
                    if (fixed[(size_t)(y * size + x)] || bit >= stream.size() * 8) continue;
                    dark[(size_t)(y * size + x)] = stream[bit / 8] >> (7 - bit % 8) & 1;
                    bit++;
                }
        }
        int best = 0;
        long lowest = -1;
        for (int m = 0; m < 8; m++) {
            mask(m);
            format(m);
            long p = penalty();
            if (lowest < 0 || p < lowest) { lowest = p; best = m; }
            mask(m);                                // a mask undoes itself
        }
        mask(best);
        format(best);
    }

private:
    std::vector<unsigned char> fixed;

    static int times(int a, int b)                  // in GF(2^8) over 0x11D
    {
        int out = 0;
        for (; b; b >>= 1, a = a << 1 ^ (a >> 7) * 0x11D) if (b & 1) out ^= a;
        return out;
    }
    void set(int x, int y, bool on)
    {
        dark[(size_t)(y * size + x)] = on;
        fixed[(size_t)(y * size + x)] = 1;
    }
    void format(int m)
    {
        int rest = m;                               // level M is 00
        for (int i = 0; i < 10; i++) rest = rest << 1 ^ (rest >> 9) * 0x537;
        int word = (m << 10 | rest) ^ 0x5412;
        auto bit = [&](int i) { return (word >> i & 1) != 0; };
        for (int i = 0; i <= 5; i++) set(8, i, bit(i));
        set(8, 7, bit(6));
        set(8, 8, bit(7));
        set(7, 8, bit(8));
        for (int i = 9; i < 15; i++) set(14 - i, 8, bit(i));
        for (int i = 0; i < 8; i++) set(size - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; i++) set(8, size - 15 + i, bit(i));
        set(8, size - 8, true);
    }
    void mask(int m)
    {
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                bool flip = false;
                switch (m) {
                case 0: flip = (x + y) % 2 == 0; break;
                case 1: flip = y % 2 == 0; break;
                case 2: flip = x % 3 == 0; break;
                case 3: flip = (x + y) % 3 == 0; break;
                case 4: flip = (x / 3 + y / 2) % 2 == 0; break;
                case 5: flip = x * y % 2 + x * y % 3 == 0; break;
                case 6: flip = (x * y % 2 + x * y % 3) % 2 == 0; break;
                case 7: flip = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
                }
                if (flip && !fixed[(size_t)(y * size + x)]) dark[(size_t)(y * size + x)] ^= 1;
            }
    }
    long penalty() const
    {
        long p = 0, count = 0;
        for (int way = 0; way < 2; way++)
            for (int a = 0; a < size; a++) {
                int run = 0, last = -1, seen = 0;
                for (int b = 0; b < size; b++) {
                    int c = way ? at(a, b) : at(b, a);
                    run = c == last ? run + 1 : 1;
                    last = c;
                    if (run == 5) p += 3;
                    else if (run > 5) p++;
                    seen = (seen << 1 | c) & 0x7FF;
                    if (b >= 10 && (seen == 0x5D0 || seen == 0x05D)) p += 40;       // like a corner's pattern
                    if (!way) count += c;
                }
            }
        for (int y = 0; y + 1 < size; y++)
            for (int x = 0; x + 1 < size; x++)
                if (at(x, y) == at(x + 1, y) && at(x, y) == at(x, y + 1) && at(x, y) == at(x + 1, y + 1)) p += 3;
        long all = (long)size * size, off = labs(count * 20 - all * 10);
        return p + off / all * 10;
    }
};
