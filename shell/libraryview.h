// (v01.65) How the Library looks and moves: the chosen game's picture over the whole screen, its title, the covers
// under it. Everything here follows the desktop's state (which tile is chosen, which row is at the top) and moves
// towards it in steps of the time that has passed; once it is there nothing is drawn any more, so the Library takes
// no CPU from a program that starts. No desktop in here: tests/libraryview.cpp draws it on a PC.
#pragma once

#include <string>
#include <vector>

#include "library.h"
#include "ps4_canvas.h"

namespace shell::libview {

constexpr int COLS = 6, TILE_W = 220, TILE_H = 330, GAP = 44, ROW_H = TILE_H + 74, TOP = 344, HINTS_H = 64;
constexpr int LEFT = (1920 - (COLS * TILE_W + (COLS - 1) * GAP)) / 2;

struct Box {
    int x = 0, y = 0, w = 0, h = 0;
};
struct Button {
    std::string label;
    int icon = 0;
    int width = 0;
};

// What the desktop wants shown
struct State {
    const std::vector<LibraryItem> *items = nullptr;
    int sel = 0, header = -1, top_row = 0;  // the chosen tile, or a button of the top row; the first row
    std::vector<Button> buttons;
    std::string count, clock;               // under "Library"; the time
    std::string starting;                   // the title of the program being started, "": none
    long long now = 0;                      // Unix time (when a game was last played)
    bool motion = true;                     // false: everything at its place at once
    IconOf icon_of = nullptr;
    void (*draw_icon)(ps4ui::Canvas &, int icon, float cx, float cy, float size) = nullptr;
};

// The Library comes up: its tiles come in one after the other
void open(double t);
// A program is started from the chosen tile
void launched(double t);
// Once a turn while it's shown: the next step of its movements. True: it has to be drawn (again).
bool step(const State &s, double t);
void draw(ps4ui::Canvas &c, const State &s);
// While a program starts and nothing else moves: the moving line alone, drawn into what draw() left. True when it
// was, with the place that changed (at most 20 times a second).
bool draw_starting(ps4ui::Canvas &c, double t, Box &changed);

// c = was and c mixed, f (0 to 1) of c: one screen going over into another
void over(ps4ui::Canvas &c, const ps4ui::Image &was, float f);

Box tile_box(int i);  // where a tile is now
Box button_box(const std::vector<Button> &buttons, int j);

// "Played today", "Played 12 November 2026"; "" when it never was
std::string played_text(long long played, long long now);

} // namespace shell::libview
