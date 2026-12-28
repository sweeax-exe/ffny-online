// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 sweeax-exe (FFNY Online)
//
// The setup's look, as the Windows setup draws it (setup/wizard.cpp, wizard_platforms.inc): a
// 1100 x 680 page on near black with a red glow and embers, Anton headings, glass cards, red and
// ghost buttons. Drawn with Dear ImGui's draw lists; every page is laid out in those 1100 x 680
// units and scaled to the window. Controls are collected per frame, for the mouse, the keyboard, a
// pad and the tests alike.
#pragma once

#include <string>
#include <vector>

#include "imgui.h"

namespace ui
{

const float W = 1100, H = 680;

struct Colour { float r, g, b, a; Colour alpha(float k) const { return {r, g, b, k}; } };
Colour rgba(int r, int g, int b, float a = 1.f);
extern const Colour WHITE, RED, GOLD, GREEN, ORANGE;
Colour cream(float a);

struct Box { float x, y, w, h; float right() const { return x + w; } float bottom() const { return y + h; } };
Box grow(Box r, float d, float dy = 0);

enum Family { ANTON, BODY, BOLD };
struct Style { Family family; float size; float spacing = 0; float line = 0; };
extern const Style H1, P16, LABEL;
enum Align { LEFT, CENTER, RIGHT };
struct Size { float w, h; };

bool load_fonts(const std::string &anton, const std::string &body, const std::string &bold);

// One frame: the draw list, the window's size in points and the time for the embers.
void begin(ImDrawList *list, float width, float height, float seconds);
void end();

Size measure(const std::string &text, const Style &s, float width = 4000);
float text(const std::string &text, const Style &s, float x, float y, float w, Colour c, Align a = LEFT, bool one_line = false);

void fill(Box r, float radius, Colour c);
void outline(Box r, float radius, Colour c, float width = 1);
void disc(float x, float y, float r, Colour c);
void ring(float x, float y, float r, Colour c, float width = 1);
void line(float x0, float y0, float x1, float y1, Colour c, float width);
void glow(Box r, float radius, float blur, Colour c);
void glass(Box r, float radius = 18);

void background(bool centred);
void header(const std::vector<std::string> &steps, int active);

enum Kind { RED_BUTTON, GHOST, OFF };
float button_width(const std::string &label, float size = 16, float pad = 26, float spacing = 0.06f);
void button(const std::string &id, Box r, const std::string &label, Kind kind, float size = 16, float spacing = 0.06f);
float link(const std::string &id, const std::string &label, float x, float y, float size = 15, Align a = LEFT, float w = 600);
void toggle(const std::string &id, float x, float y, bool on);
void area(const std::string &id, Box r, float radius = 14);     // a row or card that can be chosen
bool hovered(const std::string &id);
void scroll(Box r, float content, float *offset);               // the wheel over r moves offset

void check(float x, float y, float s, Colour c, float width = 3);
void warning(float x, float y, float s, Colour c);
void disc_icon(float x, float y, float s, Colour c);
void folder_icon(float x, float y, float s, Colour c);
void handheld(float cx, float cy, float w, Colour ink, Colour accent, float width = 3);
void spinner(float cx, float cy, float r, Colour c, float width = 3);

// Input, in window points; the control chosen in this frame, or "".
void mouse(float x, float y);
void press();                       // the left button went down where the mouse is
void wheel(float dy);
void focus_next(int step);          // Tab, the arrows and a pad's directions
void focus_move(int dx, int dy);
void activate();                    // Enter, Space, A
std::string chosen();
bool exists(const std::string &id);
void choose(const std::string &id); // a test's click
void default_focus(const std::string &id);
bool pointer();                     // over something that can be chosen

} // namespace ui
