// WinePS4's input (input.h). The pointer moves with the left stick (faster the further it is
// pushed), the touch pad (like a laptop's) and a USB mouse. libSceMouse is linked, but its module
// is loaded by the desktop (system module 0xa9, as shadPS4 lists it): a call into a system library
// whose module isn't loaded ends the app (ps4-kit's ps4_modules.cpp), so the mouse is only used
// once it is.
//
// Controllers: one for each signed-in user (the first is the first user's: XInput's first), as the
// Gears of War 2 port opens them (local users). Outside game mode any of them drives the pointer.
#include "input.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>

#include "../port/include/ps4_pad.h"
#include "padowner.h"
#include "screen.h"
#include "usbmouse.h"

extern "C" {
void ps4_boot_trace(const char *line);
int32_t sceSysmoduleLoadModule(uint16_t id);
}

namespace shell {
namespace {

// libSceMouse (from shadPS4's description of it): one merged mouse for the user
struct MouseOpenParam {
    uint8_t behavior_flag;  // 1: every mouse as one
    uint8_t reserved[7];
};
struct MouseData {
    uint64_t timestamp;
    bool connected;
    uint32_t buttons;  // 1 left, 2 right, 4 middle
    int32_t x, y;      // movement since the last read
    int32_t wheel;
    int32_t tilt;
    uint8_t reserved[8];
};
static_assert(sizeof(MouseData) == 40, "libSceMouse's data");

constexpr uint16_t MOUSE_MODULE = 0xa9;
extern "C" {
int32_t sceMouseInit();
int32_t sceMouseOpen(int32_t user, int32_t type, int32_t index, const MouseOpenParam *param);
int32_t sceMouseRead(int32_t handle, MouseData *data, int32_t count);
}
bool mouse_loaded = false;

struct Pad {
    int32_t user = -1;  // the signed-in user it is for
    int handle = -1;
    uint8_t large = 0, small = 0;  // its motors as last set
    float chord_held = 0;          // L1+L2+R1+R2 held this long
    bool chord_fired = false;      // (once per hold)
    float close_held = 0;          // OPTIONS + the touch pad's button held this long (v00.83)
    bool close_fired = false;
    bool quick_fired = false;      // (v01.31) the quick menu's buttons: once per press
    HeldBack held_back;            // (v01.56) its buttons aren't the desktop's until all are let go
    LateButtons late;              // (v01.56) the shoulders, maybe on their way to L1+L2+R1+R2
    PadGap gap;                    // (v01.56) it stopped answering
};

// the desktop's own combos (input_poll)
constexpr uint32_t CHORD = ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_L2 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_R2;
constexpr uint32_t CLOSE = ORBIS_PAD_BUTTON_OPTIONS | ORBIS_PAD_BUTTON_TOUCH_PAD;
constexpr uint32_t INTERCEPTED = 0x80000000;  // (no button: the PS4's own screen is in front)
constexpr uint32_t STICK_STEP = 0x40000000;   // (no button: the left stick pushed while it steps like the D-pad)
constexpr uint32_t QUICK_DEFAULT = ORBIS_PAD_BUTTON_TOUCH_PAD | ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1;
uint32_t quick_combo = QUICK_DEFAULT;

Input state;
int32_t user = -1;  // the first signed-in user (the mouse's)
Pad pads[PAD_COUNT];
int mouse = -1;
uint32_t last_mouse_buttons = 0;
bool mouse_connected = false;
uint32_t mouse_buttons_held = 0;  // the buttons given last frame  // (v00.83) as the mouse's last report said: its buttons stay held between reports
float repeat_wait = 0;
bool finger = false;
float finger_x = 0, finger_y = 0;
float pointer_gain = 1.f;  // the mouse's counts to pixels (Settings: speed 10 of 20, Windows' table)
float stick_speed = 1500.f;  // the left stick's pixels a second, pushed all the way (Settings: 10 of 20)
bool game_mode = false;
TouchMouse touch_mouse;   // (v01.56) game mode: the touch pad as the program's mouse (padowner.h)
bool touch_allowed = false, touch_shown = false;
bool stick_dpad = false;  // (v01.19) the Library: the left stick steps like the D-pad, the pointer stays

void trace(const char *what, int value) {
    char line[128];
    std::snprintf(line, sizeof line, "input: %s (%08x)", what, static_cast<unsigned>(value));
    std::fprintf(stderr, "shell: %s\n", line);
    ps4_boot_trace(line);
}

void load_mouse() {
    const int loaded = sceSysmoduleLoadModule(MOUSE_MODULE);
    if (loaded != 0) {
        trace("the mouse module did not load", loaded);
        return;
    }
    const int init = sceMouseInit();
    trace("mouse module loaded, sceMouseInit", init);
    mouse_loaded = true;
    mouse_unscale_patch();
}

// the signed-in users' controllers: the first user's first, then the others in the system's order
void open_devices() {
    if (user < 0) {
        int32_t initial = -1;
        if (sceUserServiceGetInitialUser(&initial) == 0)
            user = initial;
    }
    if (user < 0)
        return;
    int32_t users[PAD_COUNT] = {user, -1, -1, -1};
    OrbisUserServiceLoginUserIdList list;
    std::memset(&list, 0xff, sizeof(list));
    if (sceUserServiceGetLoginUserIdList(&list) == 0) {
        int n = 1;
        for (const int32_t id : list.userId)
            if (id != -1 && id != user && n < PAD_COUNT)
                users[n++] = id;
    }
    for (int i = 0; i < PAD_COUNT; i++) {
        Pad &p = pads[i];
        if (p.handle >= 0 && p.user == users[i])
            continue;
        if (p.handle >= 0) {  // (that user signed out: the slot is another's now)
            scePadClose(p.handle);
            p = Pad{};
        }
        if (users[i] == -1)
            continue;
        const int handle = scePadOpen(users[i], 0, 0, nullptr);
        if (handle >= 0) {
            p.user = users[i];
            p.handle = handle;
            if (i > 0)
                trace("another user's controller opened", handle);
        }
    }
    if (mouse < 0 && mouse_loaded) {
        static int last_error = 0;
        const MouseOpenParam param = {1, {}};  // every mouse as one
        const int handle = sceMouseOpen(user, 0, 0, &param);
        if (handle >= 0) {
            mouse = handle;
            trace("mouse opened", handle);
        } else if (handle != last_error) {
            last_error = handle;  // (once per answer: this is tried every second)
            trace("sceMouseOpen failed", handle);
        }
    }
}

// a stick's position as -1..1, with a dead zone
float axis(uint8_t value) {
    const float v = (static_cast<float>(value) - 128.f) / 127.f;
    if (std::fabs(v) < 0.14f)
        return 0.f;
    return std::clamp((v - std::copysign(0.14f, v)) / 0.86f, -1.f, 1.f);
}

// a stick's position as XInput has it (no dead zone: games keep their own)
int16_t xinput_axis(uint8_t value, bool flip) {
    const int v = static_cast<int>(value) * 65535 / 255 - 32768;  // 0 -> -32768, 255 -> 32767
    return static_cast<int16_t>(flip ? -v - 1 : v);
}

PadState xinput_state(const OrbisPadData &d) {
    PadState s;
    s.connected = true;
    const uint32_t b = d.buttons;
    const std::pair<uint32_t, uint16_t> map[] = {
        {ORBIS_PAD_BUTTON_CROSS, PS4_PAD_A},          {ORBIS_PAD_BUTTON_CIRCLE, PS4_PAD_B},
        {ORBIS_PAD_BUTTON_SQUARE, PS4_PAD_X},         {ORBIS_PAD_BUTTON_TRIANGLE, PS4_PAD_Y},
        {ORBIS_PAD_BUTTON_L1, PS4_PAD_LEFT_SHOULDER}, {ORBIS_PAD_BUTTON_R1, PS4_PAD_RIGHT_SHOULDER},
        {ORBIS_PAD_BUTTON_OPTIONS, PS4_PAD_START},    {ORBIS_PAD_BUTTON_TOUCH_PAD, PS4_PAD_BACK},
        {ORBIS_PAD_BUTTON_L3, PS4_PAD_LEFT_THUMB},    {ORBIS_PAD_BUTTON_R3, PS4_PAD_RIGHT_THUMB},
        {ORBIS_PAD_BUTTON_UP, PS4_PAD_DPAD_UP},       {ORBIS_PAD_BUTTON_DOWN, PS4_PAD_DPAD_DOWN},
        {ORBIS_PAD_BUTTON_LEFT, PS4_PAD_DPAD_LEFT},   {ORBIS_PAD_BUTTON_RIGHT, PS4_PAD_DPAD_RIGHT},
    };
    for (const auto &[ps4, xinput] : map)
        if (b & ps4)
            s.buttons |= xinput;
    s.left_trigger = d.analogButtons.l2;
    s.right_trigger = d.analogButtons.r2;
    s.lx = xinput_axis(d.leftStick.x, false);
    s.ly = xinput_axis(d.leftStick.y, true);  // (XInput's up is positive)
    s.rx = xinput_axis(d.rightStick.x, false);
    s.ry = xinput_axis(d.rightStick.y, true);
    return s;
}

// programs' rumble on the controller (none outside game mode)
void set_motors(Pad &p, int index, double now) {
    uint16_t large = 0, small = 0;
    if (game_mode)
        gamepad_rumble(index, now, &large, &small);
    const OrbisPadVibeParam v = {static_cast<uint8_t>(large >> 8), static_cast<uint8_t>(small >> 8)};
    if (v.lgMotor == p.large && v.smMotor == p.small)
        return;
    p.large = v.lgMotor, p.small = v.smMotor;
    scePadSetVibration(p.handle, &v);
}

// Settings > Diagnostics > Controller log (WINEPS4_PAD_LOG=0: off): who has the controllers, in wine.log
bool pad_log_on() {
    const char *v = std::getenv("WINEPS4_PAD_LOG");
    return !v || std::strcmp(v, "0") != 0;
}

double now_seconds() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

} // namespace

void input_pad_log(const char *format, ...) {
    if (!pad_log_on())
        return;
    char line[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    std::fprintf(stderr, "shell: controllers: %s\n", line);
}

void input_warp(float x, float y) {
    state.x = std::clamp(x, 0.f, static_cast<float>(SCREEN_W - 1));
    state.y = std::clamp(y, 0.f, static_cast<float>(SCREEN_H - 1));
    state.moved = true;
}

// (v00.83) Windows' pointer speed slider: its multipliers for the 20 steps (10: the mouse's counts as pixels)
void input_set_pointer_speed(int speed) {
    static const float WINDOWS_SPEED[20] = {1 / 32.f, 1 / 16.f, 1 / 8.f, 2 / 8.f, 3 / 8.f, 4 / 8.f, 5 / 8.f, 6 / 8.f, 7 / 8.f, 1.f,
                                            1.25f, 1.5f, 1.75f, 2.f, 2.25f, 2.5f, 2.75f, 3.f, 3.25f, 3.5f};
    pointer_gain = WINDOWS_SPEED[std::clamp(speed, 1, 20) - 1];
}

void input_set_stick_speed(int speed) {
    stick_speed = std::clamp(speed, 1, 20) * 150.f;
}

void input_set_game_mode(bool on) {
    if (on == game_mode)
        return;
    game_mode = on;
    finger = false;
    touch_mouse = TouchMouse{};
    for (Pad &p : pads)
        p.held_back.all(), p.late = LateButtons{};  // (v01.56: what is held now was for the owner before)
}

void input_set_touch_mouse(bool allowed, bool pointer_shown) {
    touch_allowed = allowed;
    touch_shown = pointer_shown;
}

void input_set_stick_dpad(bool on) {
    stick_dpad = on;
}

void input_set_quick_combo(uint32_t buttons) {
    quick_combo = buttons;
}

uint32_t input_quick_combo_default() {
    return QUICK_DEFAULT;
}

std::string input_buttons_name(uint32_t buttons) {
    static const std::pair<uint32_t, const char *> NAMES[] = {
        {ORBIS_PAD_BUTTON_TOUCH_PAD, "Touch pad"}, {ORBIS_PAD_BUTTON_OPTIONS, "OPTIONS"}, {ORBIS_PAD_BUTTON_L1, "L1"},
        {ORBIS_PAD_BUTTON_R1, "R1"},               {ORBIS_PAD_BUTTON_L2, "L2"},           {ORBIS_PAD_BUTTON_R2, "R2"},
        {ORBIS_PAD_BUTTON_L3, "L3"},               {ORBIS_PAD_BUTTON_R3, "R3"},           {ORBIS_PAD_BUTTON_CROSS, "Cross"},
        {ORBIS_PAD_BUTTON_CIRCLE, "Circle"},       {ORBIS_PAD_BUTTON_SQUARE, "Square"},   {ORBIS_PAD_BUTTON_TRIANGLE, "Triangle"},
        {ORBIS_PAD_BUTTON_UP, "Up"},               {ORBIS_PAD_BUTTON_DOWN, "Down"},       {ORBIS_PAD_BUTTON_LEFT, "Left"},
        {ORBIS_PAD_BUTTON_RIGHT, "Right"},
    };
    std::string s;
    for (const auto &[bit, name] : NAMES)
        if (buttons & bit)
            s += (s.empty() ? "" : " + ") + std::string(name);
    return s.empty() ? std::string("none") : s;
}

bool input_combo_taken(uint32_t buttons, std::string &reason) {
    // (one of the desktop's own, part of one or more than one: pressing either would set off both)
    const auto clashes = [&](uint32_t own) { return (buttons & own) == buttons || (buttons & own) == own; };
    if (__builtin_popcount(buttons) < 2) {
        reason = "Hold two buttons or more";
        return true;
    }
    if (clashes(CHORD)) {
        reason = "L1+L2+R1+R2 gives the controller to a game and back";
        return true;
    }
    if (clashes(CLOSE)) {
        reason = "OPTIONS + touch pad closes the program in front";
        return true;
    }
    return false;
}

void input_open() {
    sceUserServiceInitialize(nullptr);
    scePadInit();
    load_mouse();
    usbmouse_start();  // (v00.84: before libSceMouse is read, the mice it can have are taken)
    open_devices();
}

const Input &input_poll(float dt) {
    static float reopen = 0;
    if ((reopen -= dt) <= 0) {
        open_devices();
        reopen = 1.f;  // a controller, a user or a mouse later
    }
    const double now = now_seconds();
    uint32_t held = 0;
    float dx = 0, dy = 0;
    state.scroll = 0;
    state.pad = false;
    state.pad_chord = false;
    state.pad_close = false;
    state.pad_quick = false;
    state.pad_raw = 0;
    state.mouse_dx = state.mouse_dy = 0;
    state.mouse_raw_dx = state.mouse_raw_dy = 0;
    state.wheel = 0;
    state.touch_mouse = false;

    int first = -1;  // (the first controller that answers: the touch pad's)
    for (int i = 0; i < PAD_COUNT; i++) {
        Pad &p = pads[i];
        OrbisPadData data{};
        const int read = p.handle < 0 ? -1 : scePadReadState(p.handle, &data);
        if (read != 0 || !data.connected) {
            // (v01.56) programs keep it a few seconds, with nothing pressed
            const bool had = state.pads[i].connected, first_miss = had && p.gap.lost_at < 0;
            state.pads[i] = PadState{};
            state.pads[i].connected = p.gap.keep(had, now);
            if (first_miss)
                input_pad_log("controller %d stopped answering (%s %08x)", i + 1, read ? "scePadReadState" : "not connected",
                              static_cast<unsigned>(read));
            else if (had && !state.pads[i].connected)
                input_pad_log("controller %d still gone after %.0f s: taken from programs", i + 1, PadGap::KEEP);
            p.chord_held = 0, p.chord_fired = false;
            p.close_held = 0, p.close_fired = false;
            p.quick_fired = false;
            p.held_back.all(), p.late = LateButtons{};  // (held all through: not a second click when it is back)
            continue;
        }
        state.pad = true;
        if (first < 0)
            first = i;
        if (const double gone = p.gap.back(now))
            input_pad_log("controller %d answers again after %.1f s", i + 1, gone);
        data.buttons &= ~INTERCEPTED;
        state.pads[i] = xinput_state(data);
        set_motors(p, i, now);
        const uint32_t b = data.buttons;
        state.pad_raw |= b;

        // (v01.31) the quick menu's buttons (the touch pad + L1 + R1 unless Settings chose others): at once,
        // once per press, in game mode too
        if (quick_combo && (b & quick_combo) == quick_combo) {
            if (!p.quick_fired) {
                p.quick_fired = true;
                state.pad_quick = true;
            }
        } else {
            p.quick_fired = false;
        }
        // L1+L2+R1+R2 held half a second: game mode on or off (the PS button is the system's)
        if ((b & CHORD) == CHORD) {
            p.chord_held += dt;
            if (p.chord_held >= 0.5f && !p.chord_fired) {
                p.chord_fired = true;
                state.pad_chord = true;
            }
        } else {
            p.chord_held = 0, p.chord_fired = false;
        }
        // OPTIONS + the touch pad's button held a second: the program in front is closed, as Alt+F4 (v00.83)
        if ((b & CLOSE) == CLOSE) {
            p.close_held += dt;
            if (p.close_held >= 1.f && !p.close_fired) {
                p.close_fired = true;
                state.pad_close = true;
            }
        } else {
            p.close_held = 0, p.close_fired = false;
        }
        const bool to_quick = quick_combo && __builtin_popcount(b & quick_combo) >= 2;
        if (game_mode) {  // (the programs' now)
            if (i == first) {
                // (v01.56) the touch pad moves the pointer a program shows (padowner.h: TouchMouse)
                constexpr uint32_t CLICKS = ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_TOUCH_PAD;
                const bool stick = std::max({std::fabs(axis(data.leftStick.x)), std::fabs(axis(data.leftStick.y)),
                                             std::fabs(axis(data.rightStick.x)), std::fabs(axis(data.rightStick.y))}) > 0.4f;
                const TouchMouse::Out m = touch_mouse.update(touch_allowed, data.touch.fingers > 0, data.touch.touch[0].x,
                                                             data.touch.touch[0].y, b, CLICKS, stick || (b & ~CLICKS) || to_quick,
                                                             touch_shown, now);
                const float gain = 1.1f * (stick_speed / 1500.f);
                dx += m.dx * gain + (m.nudge ? 1.f : 0.f);
                dy += m.dy * gain;
                if (m.click)
                    held |= BTN_CLICK;
                static bool told = false;
                if (m.active != told)
                    input_pad_log(m.active ? "the touch pad moves the program's pointer" : "the touch pad is the controller's again");
                told = state.touch_mouse = m.active;
                if (m.taken) {
                    data.buttons &= ~m.taken;
                    state.pads[i] = xinput_state(data);
                }
            }
            continue;
        }
        if (__builtin_popcount(b & CHORD) >= 2 || to_quick) {
            // (the shoulders on their way to the chord: R2 doesn't click; or the quick menu's buttons on their
            // way: the touch pad + L1 doesn't page the Library; v01.56: nor does the last one let go)
            p.held_back.all(), p.late = LateButtons{};
            continue;
        }
        // (the stick too where it steps: pushed when the quick menu opened, it went down to Restart WinePS4)
        const float sx = axis(data.leftStick.x), sy = axis(data.leftStick.y);
        const bool step = stick_dpad && (std::fabs(sx) > 0.5f || std::fabs(sy) > 0.5f);
        const uint32_t mine = p.late.pass(p.held_back.pass(b | (step ? STICK_STEP : 0)), CHORD, dt);

        if (mine & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_R2)) held |= BTN_CLICK;
        if (mine & ORBIS_PAD_BUTTON_SQUARE) held |= BTN_MENU;
        if (mine & ORBIS_PAD_BUTTON_CIRCLE) held |= BTN_BACK;
        if (mine & ORBIS_PAD_BUTTON_OPTIONS) held |= BTN_START;
        if (mine & ORBIS_PAD_BUTTON_TRIANGLE) held |= BTN_SWITCH;
        if (mine & ORBIS_PAD_BUTTON_L1) held |= BTN_PREV;
        if (mine & ORBIS_PAD_BUTTON_R1) held |= BTN_NEXT;
        if (mine & ORBIS_PAD_BUTTON_UP) held |= BTN_UP;
        if (mine & ORBIS_PAD_BUTTON_DOWN) held |= BTN_DOWN;
        if (mine & ORBIS_PAD_BUTTON_LEFT) held |= BTN_LEFT;
        if (mine & ORBIS_PAD_BUTTON_RIGHT) held |= BTN_RIGHT;

        // left stick: up to stick_speed px/s, gently near the middle for aiming at small things
        if (stick_dpad) {
            // (the Library's grid: pushed past half way, the D-pad's direction it points most along)
            if (mine & STICK_STEP)
                held |= std::fabs(sx) > std::fabs(sy) ? (sx > 0 ? BTN_RIGHT : BTN_LEFT) : (sy > 0 ? BTN_DOWN : BTN_UP);
        } else {
            const float speed = stick_speed * dt;
            dx += sx * std::fabs(sx) * speed;
            dy += sy * std::fabs(sy) * speed;
        }
        // right stick: scrolling, up to ~25 lines/s
        const float ry = axis(data.rightStick.y);
        state.scroll += ry * std::fabs(ry) * 25.f * dt;

        // the touch pad as a laptop's: the finger's movement moves the pointer (the first controller's)
        if (i == first) {
            if (data.touch.fingers > 0) {
                const float fx = data.touch.touch[0].x, fy = data.touch.touch[0].y;
                if (finger) {
                    dx += (fx - finger_x) * 1.1f * (stick_speed / 1500.f);
                    dy += (fy - finger_y) * 1.1f * (stick_speed / 1500.f);
                }
                finger = true;
                finger_x = fx;
                finger_y = fy;
            } else {
                finger = false;
            }
        }
    }

    // the USB mouse, as a PC's (v00.83): every report the PS4 has (64 at a time; 8 lost a fast mouse's
    // movement), its buttons held until a report lets them go (they were let go in a frame with no report:
    // a right button held to aim was released while the mouse stood still), a press and release within one
    // frame still a click. Programs that take the mouse get its counts as they are (raw input, DirectInput);
    // the pointer moves by Windows' speed (Settings, 10: a count a pixel) and its "Enhance pointer precision".
    // (v00.84) a USB mouse read as it sends (usbmouse.cpp); libSceMouse for one the system keeps
    const UsbMouseTake usb = usbmouse_take();
    state.mouse = mouse_connected || usb.connected;
    if (mouse >= 0 || usb.connected) {
        static MouseData events[64];
        static int last_error = 0;
        float mx = static_cast<float>(usb.dx), my = static_cast<float>(usb.dy);
        uint32_t pressed_between = usb.pressed_between;
        state.scroll -= usb.wheel * 3.f;
        state.wheel += usb.wheel * 120;
        for (int round = 0; mouse >= 0 && round < 8; round++) {
            const int n = sceMouseRead(mouse, events, 64);
            if (n < 0 && n != last_error) {
                last_error = n;
                trace("sceMouseRead failed", n);
            }
            for (int i = 0; i < n; i++) {
                mouse_connected = events[i].connected;
                if (!events[i].connected)
                    continue;
                mx += events[i].x;
                my += events[i].y;
                state.scroll -= events[i].wheel * 3.f;
                state.wheel += events[i].wheel * 120;
                pressed_between |= events[i].buttons;
                last_mouse_buttons = events[i].buttons;
            }
            if (n < 64)
                break;
        }
        if (!mouse_connected)
            last_mouse_buttons = 0;
        if (!mouse_connected && !usb.connected)
            pressed_between = 0;
        state.mouse = mouse_connected || usb.connected;
        // Windows' pointer precision: slow movement slower than the counts, quick movement up to 2.8 times
        // (its curve's shape, by counts per 8 ms, a USB mouse's report)
        const float per_report = std::sqrt(mx * mx + my * my) * (0.008f / std::max(dt, 0.001f));
        static const float SPEED[] = {0.f, 2.f, 6.f, 16.f, 40.f}, GAIN[] = {0.6f, 1.f, 1.5f, 2.2f, 2.8f};
        float precision = GAIN[4];
        for (int i = 1; i < 5; i++)
            if (per_report < SPEED[i]) {
                const float f = (per_report - SPEED[i - 1]) / (SPEED[i] - SPEED[i - 1]);
                precision = GAIN[i - 1] + (GAIN[i] - GAIN[i - 1]) * f;
                break;
            }
        state.mouse_raw_dx = mx, state.mouse_raw_dy = my;
        // Settings > Diagnostics > Mouse log (WINEPS4_MOUSE_LOG=1): a second's movement in wine.log
        static const bool mouse_log = [] {
            const char *v = std::getenv("WINEPS4_MOUSE_LOG");
            return v && !std::strcmp(v, "1");
        }();
        if (mouse_log) {
            static double since = now;
            static float sum_x = 0, sum_y = 0, largest = 0;
            static int frames = 0, moving = 0;
            sum_x += mx, sum_y += my, frames++;
            if (mx || my)
                moving++;
            largest = std::max(largest, std::max(std::fabs(mx), std::fabs(my)));
            if (now - since >= 1.0) {
                if (moving)
                    std::fprintf(stderr, "shell: mouse (%s): %+.0f, %+.0f counts in %d of %d frames, the largest %.0f a frame, buttons %x\n",
                                 usb.connected ? "USB reports" : "libSceMouse", sum_x, sum_y, moving, frames, largest,
                                 last_mouse_buttons | usb.buttons);
                since = now, sum_x = sum_y = largest = 0, frames = moving = 0;
            }
        }
        state.mouse_dx = mx * pointer_gain * precision;
        state.mouse_dy = my * pointer_gain * precision;
        dx += state.mouse_dx;
        dy += state.mouse_dy;
        // held: as the last report has it, and a button pressed and let go between two frames counts this frame
        const uint32_t buttons = last_mouse_buttons | usb.buttons | (pressed_between & ~mouse_buttons_held);
        mouse_buttons_held = buttons;
        if (buttons & 1) held |= BTN_CLICK;
        if (buttons & 2) held |= BTN_MENU;
        if (buttons & 4) held |= BTN_MIDDLE;
    }

    state.pointer_dx = dx, state.pointer_dy = dy;
    const float nx = std::clamp(state.x + dx, 0.f, static_cast<float>(SCREEN_W - 1));
    const float ny = std::clamp(state.y + dy, 0.f, static_cast<float>(SCREEN_H - 1));
    state.moved = nx != state.x || ny != state.y;
    state.x = nx;
    state.y = ny;

    state.pressed = held & ~state.held;
    state.released = state.held & ~held;
    // the D-pad again while it's held: 0.4 s, then 12 a second
    constexpr uint32_t REPEATS = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;
    state.repeat = state.pressed & REPEATS;
    if (held & REPEATS) {
        if (state.pressed & REPEATS)
            repeat_wait = 0.4f;
        else if ((repeat_wait -= dt) <= 0) {
            state.repeat = held & REPEATS;
            repeat_wait = 1.f / 12.f;
        }
    }
    state.held = held;
    return state;
}

} // namespace shell
