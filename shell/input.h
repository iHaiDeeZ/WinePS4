// WinePS4's input for the desktop: the controller (pad, touch pad) and a USB mouse, as one pointer
// and a few buttons. Keyboard text comes from the system keyboard for now.
//
// Game mode (v00.72): the controllers go to Windows programs as Xbox 360 controllers (gamepad.h)
// instead of driving the pointer; the desktop turns it on and off (input_set_game_mode) and reads
// each controller's state from pads[].
#pragma once

#include <cstdint>
#include <string>

#include "gamepad.h"

namespace shell {

enum Button : uint32_t {
    BTN_CLICK = 1 << 0,    // left button: Cross, R2, mouse left
    BTN_MENU = 1 << 1,     // right button: Square, mouse right
    BTN_BACK = 1 << 2,     // Circle: close a menu, go up a folder
    BTN_START = 1 << 3,    // OPTIONS: the Start menu
    BTN_SWITCH = 1 << 4,   // Triangle: the next window
    BTN_PREV = 1 << 5,     // L1
    BTN_NEXT = 1 << 6,     // R1
    BTN_UP = 1 << 7,       // D-pad
    BTN_DOWN = 1 << 8,
    BTN_LEFT = 1 << 9,
    BTN_RIGHT = 1 << 10,
    BTN_MIDDLE = 1 << 11,  // mouse middle (game mode's keys)
};

constexpr int PAD_COUNT = 4;

struct Input {
    float x = 960, y = 540;     // the pointer, in screen pixels
    bool moved = false;         // the pointer moved since the last poll
    uint32_t held = 0;          // Button bits held now
    uint32_t pressed = 0;       // pressed since the last poll
    uint32_t released = 0;      // released since the last poll
    uint32_t repeat = 0;        // D-pad and the pressed keys again while held (lists)
    float scroll = 0;           // lines (positive: down), from the right stick and the wheel
    bool mouse = false;         // a mouse is connected (the pointer follows it)
    bool pad = false;           // a controller is connected
    // the USB mouse's own movement this poll (its counts times the speed setting), for programs that
    // take the mouse (mouse_dx/dy also move x, y)
    float mouse_dx = 0, mouse_dy = 0;
    // (v00.83) the mouse's counts this poll as they came, for programs that take the mouse (a PC's raw input)
    float mouse_raw_dx = 0, mouse_raw_dy = 0;
    // all of this poll's pointer movement (mouse, stick, touch pad), before the screen's edge stops it
    float pointer_dx = 0, pointer_dy = 0;
    int wheel = 0;              // the mouse's wheel, in Windows' units (120 a notch; positive: up)
    // each controller as XInput has it (the first is the first signed-in user's), in game mode and out
    PadState pads[PAD_COUNT];
    // L1+L2+R1+R2 held together on a controller (once per hold; padowner.h: PadChord): game mode on or off
    bool pad_chord = false;
    // OPTIONS and the touch pad's button held together for a second (once per hold): close the program in front
    bool pad_close = false;
    // (v01.31) the quick menu's buttons (input_set_quick_combo) all held on a controller (once per press)
    bool pad_quick = false;
    // (v01.31) every controller's buttons held now, the PS4's bits (ORBIS_PAD_BUTTON_*) OR'ed: Settings
    // takes new quick menu buttons from them
    uint32_t pad_raw = 0;
    // (v01.56) game mode: the touch pad is the program's mouse now (input_set_touch_mouse)
    bool touch_mouse = false;
};

void input_open();
// Once per frame, dt in seconds
const Input &input_poll(float dt);
// The mouse's speed, 1-20 (Settings > Bluetooth & devices; 10 by default)
void input_set_pointer_speed(int speed);
// The left stick's pointer speed, 1-20 (10: about 1500 pixels a second pushed all the way)
void input_set_stick_speed(int speed);
// Game mode: the controllers don't move the pointer nor press the desktop's buttons (programs get them)
void input_set_game_mode(bool on);
// (v01.56) In game mode, whether the first controller's touch pad may be the program's mouse, and whether
// the program shows a pointer now: a finger drawn across the pad moves it, the pad's press and Cross click
void input_set_touch_mouse(bool allowed, bool pointer_shown);
// (v01.56) A line in wine.log about the controllers (Settings > Diagnostics > Controller log)
void input_pad_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
// Puts the pointer at (x, y): the D-pad steps it through a menu's items
void input_warp(float x, float y);
// (v01.19) The Library: the left stick steps like the D-pad (its repeat too) instead of moving the
// pointer (the touch pad and a mouse still move it)
void input_set_stick_dpad(bool on);
// (v01.31) The quick menu's buttons, the PS4's bits (0: no quick menu); pressed together, in game mode
// too, they set pad_quick. Two of them held keep the desktop's buttons and the pointer still (on the
// way to all of them).
void input_set_quick_combo(uint32_t buttons);
// Its default: the touch pad's button + L1 + R1
uint32_t input_quick_combo_default();
// The buttons' names, as "Touch pad + L1 + R1"
std::string input_buttons_name(uint32_t buttons);
// Whether the buttons are a combo the desktop keeps for itself (L1+L2+R1+R2, OPTIONS+touch pad) or
// part of one; why in reason
bool input_combo_taken(uint32_t buttons, std::string &reason);

} // namespace shell
