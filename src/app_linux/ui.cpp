// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <fstream>
#include <iterator>

namespace ui
{

Colour rgba(int r, int g, int b, float a) { return {r / 255.f, g / 255.f, b / 255.f, a}; }
const Colour WHITE = rgba(255, 245, 230), RED = rgba(200, 16, 46), GOLD = rgba(255, 205, 60),
             GREEN = rgba(123, 224, 123), ORANGE = rgba(255, 168, 26);
Colour cream(float a) { return rgba(242, 230, 200, a); }
Box grow(Box r, float d, float dy) { return {r.x - d, r.y - d + dy, r.w + 2 * d, r.h + 2 * d}; }

const Style H1{ANTON, 40}, P16{BODY, 17, 0, 1.4f}, LABEL{BOLD, 13, 0.14f};

namespace
{

// A font with its metrics: Dear ImGui sizes a font by its ascent plus descent, the design by its em.
struct Face
{
    ImFont *font = nullptr;
    float box = 1.2f, ascent = 0.95f;       // in ems
    std::string bytes;
} g_faces[3];

ImDrawList *g_list;
float g_scale = 1, g_left, g_top, g_width, g_height, g_time;

struct Hit { std::string id; Box r; float radius; };
std::vector<Hit> g_hits, g_last;
struct Scroll { Box r; float content; float *offset; };
std::vector<Scroll> g_scrolls;
float g_mouse_x = -1, g_mouse_y = -1, g_wheel;
bool g_mouse_used = true;
std::string g_focus, g_default, g_chosen, g_hover;

ImVec2 at(float x, float y) { return {g_left + x * g_scale, g_top + y * g_scale}; }
ImU32 ink(Colour c) { return ImGui::ColorConvertFloat4ToU32({c.r, c.g, c.b, std::clamp(c.a, 0.f, 1.f)}); }

unsigned be16(const std::string &s, size_t p) { return p + 2 <= s.size() ? (unsigned char)s[p] << 8 | (unsigned char)s[p + 1] : 0; }
unsigned be32(const std::string &s, size_t p) { return be16(s, p) << 16 | be16(s, p + 2); }

bool face(Family f, const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    Face &out = g_faces[f];
    out.bytes.assign(std::istreambuf_iterator<char>(in), {});
    if (out.bytes.size() < 100) return false;
    size_t head = 0, hhea = 0;
    for (unsigned i = 0; i < be16(out.bytes, 4); i++) {
        size_t row = 12 + 16 * i;
        if (!out.bytes.compare(row, 4, "head")) head = be32(out.bytes, row + 8);
        if (!out.bytes.compare(row, 4, "hhea")) hhea = be32(out.bytes, row + 8);
    }
    float em = head ? (float)be16(out.bytes, head + 18) : 0;
    if (em > 0 && hhea) {
        float up = (float)(short)be16(out.bytes, hhea + 4), down = (float)(short)be16(out.bytes, hhea + 6);
        out.ascent = up / em;
        out.box = (up - down) / em;
    }
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = 2;
    out.font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(out.bytes.data(), (int)out.bytes.size(), 16, &config);
    return out.font != nullptr;
}

const char *after(const char *p, const char *end)
{
    p++;
    while (p < end && ((unsigned char)*p & 0xC0) == 0x80) p++;
    return p;
}

float run_width(const char *a, const char *b, const Style &s)
{
    if (a == b) return 0;
    const Face &f = g_faces[s.family];
    float size = s.size * f.box * g_scale, w = f.font->CalcTextSizeA(size, FLT_MAX, 0, a, b).x / g_scale;
    if (s.spacing) for (const char *p = a; p < b; p = after(p, b)) w += s.spacing * s.size;
    return w;
}

std::vector<std::string> lines(const std::string &text, const Style &s, float width, bool one)
{
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t stop = text.find('\n', start);
        std::string rest = text.substr(start, stop == std::string::npos ? std::string::npos : stop - start);
        if (one) {
            if (run_width(rest.data(), rest.data() + rest.size(), s) > width) {
                while (!rest.empty()) {
                    do rest.pop_back(); while (!rest.empty() && ((unsigned char)rest.back() & 0xC0) == 0x80);
                    if (!rest.empty() && ((unsigned char)rest.back() & 0xC0) == 0xC0) rest.pop_back();
                    std::string cut = rest + "...";
                    if (run_width(cut.data(), cut.data() + cut.size(), s) <= width) { rest = cut; break; }
                }
            }
            out.push_back(rest);
        } else {
            while (!rest.empty()) {
                size_t fits = 0, probe = 0;
                while (probe != std::string::npos) {
                    probe = rest.find(' ', probe + 1);
                    size_t n = probe == std::string::npos ? rest.size() : probe;
                    if (fits && run_width(rest.data(), rest.data() + n, s) > width) break;
                    fits = n;
                }
                if (run_width(rest.data(), rest.data() + fits, s) > width) {      // one long word, such as a path
                    const char *p = rest.data(), *end = p + fits, *good = after(p, end);
                    while (good < end && run_width(p, after(good, end), s) <= width) good = after(good, end);
                    fits = (size_t)(good - p);
                }
                out.push_back(rest.substr(0, fits));
                rest.erase(0, fits);
                while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
            }
            if (out.empty() || stop == start) out.push_back("");
        }
        if (stop == std::string::npos) break;
        start = stop + 1;
    }
    return out;
}

float line_height(const Style &s) { return s.line ? s.size * s.line : s.size * g_faces[s.family].box; }
bool inside(const Box &r, float x, float y) { return x >= r.x && x < r.right() && y >= r.y && y < r.bottom(); }
bool focused(const std::string &id) { return !g_mouse_used && g_focus == id; }

void add(const std::string &id, Box r, float radius) { g_hits.push_back({id, r, radius}); }

} // namespace

bool load_fonts(const std::string &anton, const std::string &body, const std::string &bold)
{
    return face(ANTON, anton) && face(BODY, body) && face(BOLD, bold);
}

void begin(ImDrawList *list, float width, float height, float seconds)
{
    g_list = list;
    g_width = width;
    g_height = height;
    g_time = seconds;
    g_scale = std::min(width / W, height / H);
    g_left = (width - W * g_scale) / 2;
    g_top = (height - H * g_scale) / 2;
    g_hits.clear();
    g_scrolls.clear();
}

void end()
{
    if (g_wheel != 0) {
        for (Scroll &s : g_scrolls)
            if (inside(s.r, g_mouse_x, g_mouse_y))
                *s.offset = std::clamp(*s.offset - g_wheel * 60, 0.f, std::max(0.f, s.content - s.r.h));
        g_wheel = 0;
    }
    g_last = g_hits;
    g_hover.clear();
    for (const Hit &h : g_last) if (inside(h.r, g_mouse_x, g_mouse_y)) g_hover = h.id;
    if (!exists(g_focus)) g_focus = exists(g_default) ? g_default : g_last.empty() ? "" : g_last[0].id;
}

Size measure(const std::string &text, const Style &s, float width)
{
    Size out{0, 0};
    for (const std::string &l : lines(text, s, width, false)) {
        out.w = std::max(out.w, run_width(l.data(), l.data() + l.size(), s));
        out.h += line_height(s);
    }
    return out;
}

float text(const std::string &text, const Style &s, float x, float y, float w, Colour c, Align a, bool one_line)
{
    const Face &f = g_faces[s.family];
    float size = s.size * f.box, step = line_height(s), top = (step - size) / 2, down = 0;
    for (const std::string &l : lines(text, s, w, one_line)) {
        const char *p = l.data(), *end = p + l.size();
        float lw = run_width(p, end, s) - (s.spacing * s.size), lx = a == CENTER ? x + (w - lw) / 2 : a == RIGHT ? x + w - lw : x;
        ImVec2 pos = at(lx, y + down + top);
        pos.y = roundf(pos.y);
        if (!s.spacing) g_list->AddText(f.font, size * g_scale, pos, ink(c), p, end);
        else for (const char *n; p < end; p = n) {
            n = after(p, end);
            g_list->AddText(f.font, size * g_scale, pos, ink(c), p, n);
            pos.x += f.font->CalcTextSizeA(size * g_scale, FLT_MAX, 0, p, n).x + s.spacing * s.size * g_scale;
        }
        down += step;
    }
    return down;
}

void fill(Box r, float radius, Colour c) { g_list->AddRectFilled(at(r.x, r.y), at(r.right(), r.bottom()), ink(c), radius * g_scale); }
void outline(Box r, float radius, Colour c, float width)
{
    Box in = grow(r, -width / 2);
    g_list->AddRect(at(in.x, in.y), at(in.right(), in.bottom()), ink(c), radius * g_scale, 0, width * g_scale);
}
void disc(float x, float y, float r, Colour c) { g_list->AddCircleFilled(at(x, y), r * g_scale, ink(c)); }
void ring(float x, float y, float r, Colour c, float width) { g_list->AddCircle(at(x, y), r * g_scale, ink(c), 0, width * g_scale); }
void line(float x0, float y0, float x1, float y1, Colour c, float width)
{
    g_list->AddLine(at(x0, y0), at(x1, y1), ink(c), width * g_scale);
    disc(x0, y0, width / 2, c);
    disc(x1, y1, width / 2, c);
}

// A soft shadow or glow outside a rounded box only: rings side by side, as strong as the Windows
// setup's stacked ones.
void glow(Box r, float radius, float blur, Colour c)
{
    const int steps = 14;
    float step = blur / steps;
    for (int i = 0; i < steps; i++) {
        float k = 1 - (i + 0.5f) / steps, d = step * (i + 0.5f);
        Box o = grow(r, d);
        g_list->AddRect(at(o.x, o.y), at(o.right(), o.bottom()), ink(c.alpha(c.a * k * k * k)), (radius + d) * g_scale, 0,
                        (step + 0.6f / g_scale) * g_scale);
    }
}

void glass(Box r, float radius)
{
    glow(r, radius, 46, rgba(0, 0, 0, 0.6f));
    fill(r, radius, rgba(18, 12, 14, 0.66f));
    outline(r, radius, rgba(255, 255, 255, 0.05f), 1);
}

namespace
{

// An ellipse fading from `c` at its centre to nothing at its edge.
void radial(float cx, float cy, float rx, float ry, Colour c)
{
    const int n = 72;
    ImVec2 uv = ImGui::GetFontTexUvWhitePixel(), centre = at(cx, cy);
    ImU32 inner = ink(c), outer = ink(c.alpha(0));
    g_list->PrimReserve(n * 3, n + 1);
    unsigned base = g_list->_VtxCurrentIdx;
    g_list->PrimWriteVtx(centre, uv, inner);
    for (int i = 0; i < n; i++) {
        float t = i * 6.2831853f / n;
        g_list->PrimWriteVtx({centre.x + cosf(t) * rx * g_scale, centre.y + sinf(t) * ry * g_scale}, uv, outer);
    }
    for (int i = 0; i < n; i++) {
        g_list->PrimWriteIdx((ImDrawIdx)base);
        g_list->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
        g_list->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % n));
    }
}

struct Ember { float x, y, size, alpha; };
const Ember EMBERS[] = {{1010, 90, 5, 0.9f}, {880, 120, 4, 1}, {1075, 180, 3, 0.8f}, {760, 210, 3, 0.35f},
                        {960, 260, 3, 0.4f}, {1050, 360, 4, 0.45f}, {820, 420, 3, 0.3f}};
const Ember DONE_EMBERS[] = {{300, 460, 5, 0.9f}, {420, 140, 4, 0.9f}, {760, 180, 5, 0.9f}, {860, 420, 4, 0.8f},
                             {200, 240, 3, 0.7f}, {940, 260, 3, 0.7f}, {560, 520, 4, 0.6f}};

} // namespace

void background(bool centred)
{
    g_list->AddRectFilled({0, 0}, {g_width, g_height}, ink(rgba(11, 7, 8)));
    radial(centred ? W * 0.5f : W * 0.85f, centred ? H * 0.45f : H * 0.3f, W * (centred ? 0.40f : 0.43f),
           H * (centred ? 0.47f : 0.51f), RED.alpha(centred ? 0.40f : 0.36f));
    const Ember *list = centred ? DONE_EMBERS : EMBERS;
    for (int i = 0; i < 7; i++) {
        const Ember &e = list[i];
        float y = e.y - fmodf(g_time * (6 + i * 1.7f), 520.f);
        if (y < 20) y += 520;
        float x = e.x + sinf(g_time * 0.6f + i * 1.9f) * 10, a = e.alpha * (0.75f + 0.25f * sinf(g_time * 3.1f + i * 2.3f));
        radial(x, y, e.size / 2 + 9, e.size / 2 + 9, rgba(255, 120, 40, 0.7f * a));
        disc(x, y, e.size / 2, rgba(255, 138, 60, a));
    }
}

void header(const std::vector<std::string> &steps, int active)
{
    const Style logo{ANTON, 34, 0.02f}, fine{BOLD, 15, 0.18f}, pill{BOLD, 13, 0.08f};
    float base = 54, w = measure("FFNY ONLINE", logo).w;
    text("FFNY ONLINE", logo, 40, base - g_faces[ANTON].ascent * logo.size, 400, WHITE);
    text("LINUX SETUP", fine, 40 + w + 14, base - g_faces[BOLD].ascent * fine.size, 300, RED);
    float x = W - 40;
    for (int i = (int)steps.size() - 1; i >= 0; i--) {
        bool done = i < active;
        std::string label = (done ? "" : std::to_string(i + 1) + " ") + steps[i];
        float mark = done ? 18.f : 0.f;
        Size m = measure(label, pill);
        float pw = m.w + 28 + mark;
        x -= pw;
        fill({x, 26, pw, 32}, 16, i == active ? RED : done ? rgba(110, 210, 110, 0.16f) : rgba(255, 255, 255, 0.06f));
        Colour c = i == active ? WHITE : done ? GREEN : cream(0.55f);
        if (done) check(x + 11, 34, 16, GREEN, 3);
        text(label, pill, x + 14 + mark, 42 - m.h / 2, m.w + 4, c);
        x -= 10;
    }
}

float button_width(const std::string &label, float size, float pad, float spacing)
{
    return measure(label, {BOLD, size, spacing}).w + pad * 2;
}

void button(const std::string &id, Box r, const std::string &label, Kind kind, float size, float spacing)
{
    bool over = kind != OFF && hovered(id);
    const float radius = 12;
    if (kind == RED_BUTTON) {
        glow({r.x + 2, r.y + 6, r.w - 4, r.h}, radius, 24, RED.alpha(over ? 0.62f : 0.46f));
        fill({r.x + 2, r.y + 6, r.w - 4, r.h}, radius, RED.alpha(over ? 0.62f : 0.46f));
        fill(r, radius, over ? rgba(222, 28, 60) : RED);
        g_list->PushClipRect(at(r.x, r.y), at(r.right(), r.y + 6), true);
        outline(r, radius, rgba(255, 255, 255, 0.25f), 1);
        g_list->PopClipRect();
    } else {
        fill(r, radius, rgba(255, 255, 255, kind == OFF ? 0.05f : over ? 0.13f : 0.07f));
    }
    const Style s{BOLD, size, spacing};
    text(label, s, r.x, r.y + r.h / 2 - measure(label, s).h / 2, r.w, kind == RED_BUTTON ? WHITE : cream(kind == GHOST ? 1 : 0.35f), CENTER);
    if (kind == OFF) return;
    if (focused(id)) outline(grow(r, 4), radius + 4, GOLD, 2);
    add(id, r, radius);
}

float link(const std::string &id, const std::string &label, float x, float y, float size, Align a, float w)
{
    const Style s{BODY, size};
    Size m = measure(label, s, w);
    float lx = a == RIGHT ? x + w - m.w : a == CENTER ? x + (w - m.w) / 2 : x;
    text(label, s, lx, y, m.w + 4, GOLD);
    Box r{lx - 6, y - 6, m.w + 12, m.h + 12};
    if (hovered(id)) line(lx, y + m.h, lx + m.w, y + m.h, GOLD.alpha(0.7f), 1);
    if (focused(id)) outline(r, 6, GOLD, 2);
    add(id, r, 6);
    return m.h;
}

void toggle(const std::string &id, float x, float y, bool on)
{
    Box r{x, y, 46, 26};
    fill(r, 13, on ? RED : rgba(255, 255, 255, hovered(id) ? 0.22f : 0.15f));
    disc(on ? r.right() - 13 : x + 13, y + 13, 10, WHITE);
    if (focused(id)) outline(grow(r, 4), 17, GOLD, 2);
    add(id, r, 13);
}

void area(const std::string &id, Box r, float radius)
{
    if (hovered(id)) fill(r, radius, rgba(255, 255, 255, 0.05f));
    if (focused(id)) outline(grow(r, 3), radius + 3, GOLD, 2);
    add(id, r, radius);
}

bool hovered(const std::string &id) { return g_mouse_used && g_hover == id; }

void scroll(Box r, float content, float *offset)
{
    *offset = std::clamp(*offset, 0.f, std::max(0.f, content - r.h));
    g_scrolls.push_back({r, content, offset});
    if (content > r.h) {
        float h = std::max(30.f, r.h * r.h / content), y = r.y + (r.h - h) * *offset / (content - r.h);
        fill({r.right() - 5, y, 4, h}, 2, cream(0.3f));
    }
}

void check(float x, float y, float s, Colour c, float width)
{
    ImVec2 p[3] = {at(x + s * 5 / 24, y + s * 13 / 24), at(x + s * 10 / 24, y + s * 18 / 24), at(x + s * 19 / 24, y + s * 7 / 24)};
    g_list->AddPolyline(p, 3, ink(c), 0, width * s / 24 * g_scale);
    for (ImVec2 q : p) g_list->AddCircleFilled(q, width * s / 48 * g_scale, ink(c));
}

void warning(float x, float y, float s, Colour c)
{
    float k = s / 24;
    ImVec2 p[3] = {at(x + 12 * k, y + 3 * k), at(x + 22 * k, y + 20 * k), at(x + 2 * k, y + 20 * k)};
    g_list->AddPolyline(p, 3, ink(c), ImDrawFlags_Closed, 2.2f * k * g_scale);
    line(x + 12 * k, y + 9.5f * k, x + 12 * k, y + 14 * k, c, 2.2f * k);
    disc(x + 12 * k, y + 17 * k, 1.3f * k, c);
}

void disc_icon(float x, float y, float s, Colour c)
{
    ring(x + s / 2, y + s / 2, s * 0.44f, c, s * 0.075f);
    ring(x + s / 2, y + s / 2, s * 0.12f, c, s * 0.075f);
}

void folder_icon(float x, float y, float s, Colour c)
{
    float k = s / 24;
    ImVec2 p[] = {at(x + 3 * k, y + 19 * k), at(x + 3 * k, y + 5 * k), at(x + 9 * k, y + 5 * k), at(x + 11.5f * k, y + 8 * k),
                  at(x + 21 * k, y + 8 * k), at(x + 21 * k, y + 19 * k)};
    g_list->AddPolyline(p, 6, ink(c), ImDrawFlags_Closed, 2 * k * g_scale);
}

// Our own line drawing (no maker's mark), as in the Windows setup: a 120 x 90 box, w wide.
void handheld(float cx, float cy, float w, Colour c, Colour accent, float width)
{
    float k = w / 120, x = cx - w / 2, y = cy - 45 * k, lw = width * k;
    auto dot = [&](float u, float v, float r) { disc(x + u * k, y + v * k, r * k, c); };
    outline({x + 2 * k, y + 16 * k, 116 * k, 58 * k}, 17 * k, c, lw);
    outline({x + 31 * k, y + 24 * k, 58 * k, 42 * k}, 3 * k, c, lw);
    g_list->AddTriangleFilled(at(x + 53 * k, y + 36 * k), at(x + 69 * k, y + 45 * k), at(x + 53 * k, y + 54 * k), ink(accent));
    ring(x + 17 * k, y + 36 * k, 5.5f * k, c, lw);
    ring(x + 103 * k, y + 36 * k, 5.5f * k, c, lw);
    line(x + 12.5f * k, y + 56 * k, x + 21.5f * k, y + 56 * k, c, lw);
    line(x + 17 * k, y + 51.5f * k, x + 17 * k, y + 60.5f * k, c, lw);
    dot(103, 51.5f, 2); dot(107.5f, 56, 2); dot(98.5f, 56, 2); dot(103, 60.5f, 2);
}

void spinner(float cx, float cy, float r, Colour c, float width)
{
    float a = fmodf(g_time * 5.5f, 6.2831853f);
    ring(cx, cy, r, c.alpha(0.2f), width);
    g_list->PathArcTo(at(cx, cy), r * g_scale, a, a + 1.7f, 24);
    g_list->PathStroke(ink(c), 0, width * g_scale);
}

// ---- input ------------------------------------------------------------------------------------

void mouse(float x, float y)
{
    float nx = (x - g_left) / g_scale, ny = (y - g_top) / g_scale;
    if (nx != g_mouse_x || ny != g_mouse_y) g_mouse_used = true;
    g_mouse_x = nx;
    g_mouse_y = ny;
    g_hover.clear();
    for (const Hit &h : g_last) if (inside(h.r, nx, ny)) g_hover = h.id;
}

void press()
{
    g_mouse_used = true;
    if (!g_hover.empty()) g_chosen = g_focus = g_hover;
}

void wheel(float dy) { g_wheel += dy; }

void focus_next(int step)
{
    if (g_last.empty()) return;
    int n = (int)g_last.size(), i = 0;
    while (i < n && g_last[i].id != g_focus) i++;
    if (!g_mouse_used) g_focus = g_last[i == n ? 0 : (i + step + n) % n].id;
    g_mouse_used = false;
}

void focus_move(int dx, int dy)
{
    if (g_mouse_used || !exists(g_focus)) { focus_next(0); return; }
    const Hit *from = nullptr, *best = nullptr;
    for (const Hit &h : g_last) if (h.id == g_focus) from = &h;
    float fx = from->r.x + from->r.w / 2, fy = from->r.y + from->r.h / 2, score = 1e9f;
    for (const Hit &h : g_last) {
        if (&h == from) continue;
        float x = h.r.x + h.r.w / 2 - fx, y = h.r.y + h.r.h / 2 - fy, along = x * dx + y * dy, side = fabsf(dx ? y : x);
        if (along <= 4) continue;
        float s = along + side * 2;
        if (s < score) { score = s; best = &h; }
    }
    if (best) g_focus = best->id;
}

void activate()
{
    if (g_mouse_used) { focus_next(0); if (g_default.empty() || !exists(g_default)) return; g_focus = g_default; }
    if (exists(g_focus)) g_chosen = g_focus;
}

std::string chosen() { std::string c = g_chosen; g_chosen.clear(); return c; }
bool exists(const std::string &id)
{
    return !id.empty() && std::any_of(g_last.begin(), g_last.end(), [&](const Hit &h) { return h.id == id; });
}
void choose(const std::string &id) { g_chosen = id; }
void default_focus(const std::string &id) { if (g_default != id) { g_default = id; g_focus = id; } }
bool pointer() { return !g_hover.empty(); }

} // namespace ui
