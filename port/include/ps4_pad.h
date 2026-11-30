/* WinePS4: the PS4's controllers for Windows programs.
 *
 * The desktop reads the controllers (scePad, one per signed-in user). While a program has one ("game
 * mode": it opened a controller and its window is in front, or the player gave it the controller by
 * holding L1+L2+R1+R2), the desktop sends each one's state over this socket to winebus.sys's PS4 bus
 * (dlls/winebus.sys/bus_ps4.c in the Wine tree), which shows them to Windows as Xbox 360 controllers:
 * XInput, DirectInput, Windows.Gaming.Input and raw HID all see them. Rumble comes back the other
 * way. Outside game mode the controllers stay connected with nothing pressed.
 *
 * A copy of this file is in the Wine tree (dlls/winebus.sys/ps4_pad.h): keep them the same.
 */
#ifndef WINEPS4_PAD_H
#define WINEPS4_PAD_H

#include <stdint.h>

#define PS4_PAD_SOCKET "/data/WinePS4/.pad"
#define PS4_PAD_COUNT  4

enum ps4_pad_msg
{
    PS4_PAD_HELLO = 1,  /* bus -> desktop: connected (value = its process id) */
    PS4_PAD_STATE,      /* desktop -> bus: a controller's state (value = 1 connected, 0 gone) */
    PS4_PAD_RUMBLE,     /* bus -> desktop: a controller's motors */
};

/* XInput's button bits (XINPUT_GAMEPAD_*) */
#define PS4_PAD_DPAD_UP        0x0001
#define PS4_PAD_DPAD_DOWN      0x0002
#define PS4_PAD_DPAD_LEFT      0x0004
#define PS4_PAD_DPAD_RIGHT     0x0008
#define PS4_PAD_START          0x0010
#define PS4_PAD_BACK           0x0020
#define PS4_PAD_LEFT_THUMB     0x0040
#define PS4_PAD_RIGHT_THUMB    0x0080
#define PS4_PAD_LEFT_SHOULDER  0x0100
#define PS4_PAD_RIGHT_SHOULDER 0x0200
#define PS4_PAD_GUIDE          0x0400
#define PS4_PAD_A              0x1000
#define PS4_PAD_B              0x2000
#define PS4_PAD_X              0x4000
#define PS4_PAD_Y              0x8000

/* one message, both ways: 32 bytes */
struct ps4_pad_message
{
    uint32_t type;
    uint32_t index;          /* the controller, 0 .. PS4_PAD_COUNT - 1 */
    int32_t  value;          /* HELLO: the process id; STATE: connected */
    uint16_t buttons;        /* STATE: PS4_PAD_* */
    uint8_t  left_trigger;   /* STATE: 0-255 */
    uint8_t  right_trigger;
    int16_t  lx, ly, rx, ry; /* STATE: XInput's (-32768..32767, up is positive) */
    uint16_t large, small;   /* RUMBLE: the motors, 0-65535 (the large one is the left, slow one) */
    uint32_t duration_ms;    /* RUMBLE: 0 = until the next */
};

#endif
