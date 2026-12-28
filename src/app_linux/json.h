// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
//
// The engine's answers (setup/engine.py write_json), read into plain values. Numbers are doubles,
// \u escapes become UTF-8, anything malformed gives an empty value.
#pragma once

#include <stdlib.h>

#include <map>
#include <string>
#include <vector>

struct Json
{
    enum Kind { None, Bool, Number, Text, List, Object } kind = None;
    bool yes = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::map<std::string, Json> fields;

    const Json &operator[](const char *key) const
    {
        static const Json none;
        auto it = fields.find(key);
        return it == fields.end() ? none : it->second;
    }
    bool ok() const { return kind != None; }

    static Json parse(const std::string &s)
    {
        size_t at = 0;
        Json out;
        return value(s, at, out, 0) ? out : Json();
    }

private:
    static void skip(const std::string &s, size_t &at)
    {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\n' || s[at] == '\r' || s[at] == '\t')) at++;
    }

    static void utf8(std::string &out, unsigned c)
    {
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 63)); out += (char)(0x80 | (c & 63)); }
        else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 63)); out += (char)(0x80 | (c >> 6 & 63)); out += (char)(0x80 | (c & 63)); }
    }

    static bool hex(const std::string &s, size_t at, unsigned &out)
    {
        if (at + 4 > s.size()) return false;
        out = (unsigned)strtoul(s.substr(at, 4).c_str(), nullptr, 16);
        return true;
    }

    static bool string(const std::string &s, size_t &at, std::string &out)
    {
        if (at >= s.size() || s[at] != '"') return false;
        for (at++; at < s.size() && s[at] != '"'; at++) {
            if (s[at] != '\\') { out += s[at]; continue; }
            if (++at >= s.size()) return false;
            switch (s[at]) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': case 'f': break;
            case 'u': {
                unsigned c = 0, low = 0;
                if (!hex(s, at + 1, c)) return false;
                at += 4;
                if (c >= 0xD800 && c < 0xDC00 && at + 2 < s.size() && s[at + 1] == '\\' && s[at + 2] == 'u' && hex(s, at + 3, low)) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                    at += 6;
                }
                utf8(out, c);
                break;
            }
            default: out += s[at];
            }
        }
        if (at >= s.size()) return false;
        at++;
        return true;
    }

    static bool value(const std::string &s, size_t &at, Json &out, int depth)
    {
        skip(s, at);
        if (at >= s.size() || depth > 32) return false;
        char c = s[at];
        if (c == '"') { out.kind = Text; return string(s, at, out.text); }
        if (c == '{' || c == '[') {
            bool object = c == '{';
            char close = object ? '}' : ']';
            out.kind = object ? Object : List;
            at++;
            skip(s, at);
            if (at < s.size() && s[at] == close) { at++; return true; }
            while (at < s.size()) {
                std::string key;
                Json v;
                skip(s, at);
                if (object) {
                    if (!string(s, at, key)) return false;
                    skip(s, at);
                    if (at >= s.size() || s[at++] != ':') return false;
                }
                if (!value(s, at, v, depth + 1)) return false;
                if (object) out.fields[key] = std::move(v);
                else out.items.push_back(std::move(v));
                skip(s, at);
                if (at >= s.size()) return false;
                if (s[at] == close) { at++; return true; }
                if (s[at++] != ',') return false;
            }
            return false;
        }
        if (!s.compare(at, 4, "true")) { out.kind = Bool; out.yes = true; at += 4; return true; }
        if (!s.compare(at, 5, "false")) { out.kind = Bool; at += 5; return true; }
        if (!s.compare(at, 4, "null")) { at += 4; return true; }
        char *end = nullptr;
        out.number = strtod(s.c_str() + at, &end);
        if (end == s.c_str() + at) return false;
        out.kind = Number;
        at = (size_t)(end - s.c_str());
        return true;
    }
};
