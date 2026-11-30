// The PS4's controllers for Windows programs (port/include/ps4_pad.h): winebus.sys's PS4 bus connects to
// the desktop's socket, which sends each controller's state while a program has the controllers ("game
// mode"), and nothing pressed otherwise; programs' rumble comes back.
#pragma once

#include <cstdint>

namespace shell {

// One controller as XInput has it
struct PadState {
    bool connected = false;
    uint16_t buttons = 0;           // PS4_PAD_* (XInput's bits)
    uint8_t left_trigger = 0, right_trigger = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    bool operator==(const PadState &o) const {
        return connected == o.connected && buttons == o.buttons && left_trigger == o.left_trigger &&
               right_trigger == o.right_trigger && lx == o.lx && ly == o.ly && rx == o.rx && ry == o.ry;
    }
};

// Listens for winebus (call once, from the desktop's thread)
void gamepad_start();
// The controller's state for programs: sent when it changed (and to a bus that connects later)
void gamepad_set(int index, const PadState &state);
// Whether a program's controller bus is connected (winebus started)
bool gamepad_bus_connected();
// What programs asked of the controller's motors now (0-65535 each; 0, 0 when none or when the
// duration they gave is over)
void gamepad_rumble(int index, double now, uint16_t *large, uint16_t *small);

} // namespace shell
