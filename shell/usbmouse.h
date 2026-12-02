// WinePS4's USB mouse read as the mouse sends it (v00.84): libSceUsbd, as KBM-PS4 reads it.
#pragma once

#include <cstdint>

namespace shell {

// What came since the last take: the mouse's own counts (16-bit and more, every report), its wheel in
// notches, the buttons held now (1 left, 2 right, 4 middle, 8 back, 16 forward) and any button that was
// down at some report since (a click shorter than a frame).
struct UsbMouseTake {
    int dx = 0, dy = 0, wheel = 0;
    uint32_t buttons = 0, pressed_between = 0;
    bool connected = false;  // a mouse is read this way
};

// Loads libSceUsbd and starts looking for USB mice (every 2 s, for one plugged in later). false: the
// system refused it (libSceMouse reads the mouse then). WINEPS4_USB_MOUSE=0: never.
bool usbmouse_start();
UsbMouseTake usbmouse_take();
// Gives the mice back to the system (its own driver: the PS4's menus have the mouse again)
void usbmouse_stop();
// libSceMouse made to give the mouse's counts whatever the PS4's pointer speed is (v00.85); false: left as it is
bool mouse_unscale_patch();

} // namespace shell
