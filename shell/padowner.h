// Who has the controllers (v01.56): the decisions behind game mode, apart from the desktop and the PS4 so
// that tests/padowner.cpp can check them. Used by desktop.cpp (update_game_mode) and input.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "gamepad.h"

namespace shell {

// Buttons held when the controllers change owner are the old owner's: the new one gets none until all of
// that controller's were let go, as after the quick menu. (L1+L2+R1+R2 gave a game all four; the last one
// let go after giving them back was a click, R2, or the next window, R1.)
struct HeldBack {
    bool holding = false;
    void all() { holding = true; }
    uint32_t pass(uint32_t buttons) {
        if (!buttons)
            holding = false;
        return holding ? 0 : buttons;
    }
};

// The same for a controller as XInput has it (its sticks too)
struct PadHeldBack {
    HeldBack held;
    void all() { held.all(); }
    PadState pass(PadState s) {
        // (a trigger's rest isn't always 0: XInput's own threshold)
        held.pass(s.buttons | (s.left_trigger > 30 ? 1u << 16 : 0) | (s.right_trigger > 30 ? 1u << 17 : 0));
        if (held.holding) {
            const bool connected = s.connected;
            s = PadState{};
            s.connected = connected;
        }
        return s;
    }
};

// The desktop's shoulder buttons a tenth of a second late: four fingers never press L1+L2+R1+R2 at once, and
// R2 a frame before the others was a click. One pressed and let go sooner still counts, when it's let go.
struct LateButtons {
    static constexpr float WAIT = 0.1f;
    uint32_t waiting = 0, passed = 0;
    float time = 0;
    uint32_t pass(uint32_t buttons, uint32_t late, float dt) {
        const uint32_t b = buttons & late, tapped = waiting & ~b;
        passed &= b;
        waiting &= b;
        if (const uint32_t fresh = b & ~passed & ~waiting) {
            waiting |= fresh;
            time = 0;
        } else if (waiting && (time += dt) >= WAIT) {
            passed |= waiting;
            waiting = 0;
        }
        return (buttons & ~late) | passed | tapped;
    }
};

// L1+L2+R1+R2 held: the controllers change owner, once a hold. Half a second gives them to a program; taking them
// from one needs a whole second with the sticks let go (v01.57): in a car GTA IV's gas, brake, handbrake and
// shooting are these four buttons, and half a second of them left the game without its controller, for good (the
// choice is remembered).
struct PadChord {
    static constexpr float GIVE = 0.5f, TAKE = 1.f, REST = 0.4f;
    float held = 0;
    bool fired = false;
    // all: the four are held; stick: how far the farthest stick is pushed (0-1); program: one has the controllers
    bool update(bool all, float stick, bool program, float dt) {
        if (!all)
            held = 0, fired = false;
        else if (program && stick > REST && !fired)
            held = 0;
        else
            held += dt;
        if (fired || held < (program ? TAKE : GIVE))
            return false;
        return fired = true;
    }
};

// Who has the controllers now, and why (wine.log says it at each change)
struct PadFacts {
    int pid = 0;                 // the program in front (0: none)
    bool named = false;          // its file name is known
    const char *over = nullptr;  // what of the desktop's is in front of the programs ("the Library", ...)
    bool given = false, declined = false;  // the player's choice for it
    bool opened = false;         // it opened a controller (XInput, DirectInput, raw HID)
    bool opened_before = false;  // it did in an earlier run
    bool launcher = false;
    int mode = 0;                // Settings: 0 Automatic, 1 Pointer, 2 Programs
    double front_for = 0;        // since it first had a window in front (seconds)
};
struct PadOwner {
    bool on = false;    // the program in front
    bool keys = false;  // as keys and the mouse: it reads no controller
    const char *why = "";
};
// A program that hasn't opened a controller yet may still be starting: it gets keys and the mouse only
// after this long (before, a game given the controllers had W, clicks and mouse movement for its first
// seconds, then a controller)
constexpr double PAD_KEYS_AFTER = 3, PAD_KEYS_AFTER_KNOWN = 20;

inline PadOwner pad_owner(const PadFacts &f) {
    PadOwner o;
    if (f.over)
        return o.why = f.over, o;
    if (!f.pid)
        return o.why = "no program in front", o;
    if (!f.named)
        return o.why = "the program in front is just starting", o;
    if (f.mode == 1)
        return o.why = "Settings: Pointer", o;
    if (f.given)
        o.on = true, o.why = "the player gave it";
    else if (f.declined)
        o.why = "the player took it back";
    else if (f.mode == 2)
        o.on = true, o.why = "Settings: Programs";
    else if (f.launcher)
        o.why = "a launcher is in front";
    else if (f.opened)
        o.on = true, o.why = "it reads controllers";
    else
        o.why = "the program in front reads no controller";
    o.keys = o.on && !f.opened && f.front_for >= (f.opened_before ? PAD_KEYS_AFTER_KNOWN : PAD_KEYS_AFTER);
    return o;
}

// The program in front, a moment without any window kept (a game making its window again: the controller
// went to the pointer and back, a button held in between was a click on the desktop)
struct FrontProgram {
    int pid = 0;
    double seen = 0;
    // now: the active window's process (0: none); alive: `pid` still runs; over: the desktop's own is in front
    int update(int now, bool alive, bool over, double t) {
        if (now) {
            pid = now, seen = t;
            return pid;
        }
        if (over || !pid)
            return 0;
        if (alive && t - seen < 0.5)
            return pid;
        pid = 0;
        return 0;
    }
};

// The touch pad as the mouse of a program that has the controllers, for games whose menus need a pointer
// (Granny Remake's first screens take no controller button at all). Only while the program shows a
// pointer, and only once a finger was drawn some way across the pad; Cross and the touch pad's press are
// the mouse's button then. The first other button, a stick, a trigger, a hidden pointer or 6 seconds
// without a finger's movement end it: the pad's press is Back and Cross A again. A resting thumb and the
// press itself send nothing, so a game that shows the prompts of the device used last doesn't change them.
//
// A game may hide its pointer in play and show it again only when the mouse moves (Unreal): with the
// pointer hidden, a drawn finger moves the mouse by one count, once a touch, and waits for the pointer.
struct TouchMouse {
    static constexpr float START = 80;    // touch pad units (1920 across, about 37 a millimetre)
    static constexpr double IDLE = 6, ANSWER = 0.5;
    struct Out {
        float dx = 0, dy = 0;  // the finger's movement, touch pad units
        bool nudge = false;    // one count of the mouse: does the program show its pointer?
        bool click = false;    // the mouse's button held
        uint32_t taken = 0;    // the buttons that aren't the program's now
        bool active = false;
    };
    bool active = false;

    // clicks: the buttons that click while it is active; other: another button, a stick or a trigger in use
    Out update(bool allowed, bool finger, float x, float y, uint32_t buttons, uint32_t clicks, bool other, bool shown, double t) {
        Out o;
        buttons &= clicks;
        taken &= buttons;
        before &= buttons;
        if (active && (!allowed || !shown || other || (t - used > IDLE && !buttons)))
            active = false, spent = true;
        if (!allowed || !finger) {
            down = spent = asked = false;
        } else if (!down) {
            down = true;
            x0 = last_x = x, y0 = last_y = y;
        }
        if (down && !active && !spent && std::hypot(x - x0, y - y0) >= START) {
            if (shown && !other) {
                active = true, used = t;
                before = buttons;  // (pressed before: the program's until let go)
                last_x = x, last_y = y;
            } else if (other || buttons || (asked && t - asked_at > ANSWER)) {  // (buttons: the pad pressed for Back)
                spent = true;  // (not in this touch)
            } else if (!asked) {
                asked = o.nudge = true, asked_at = t;
            }
        }
        if (active) {
            if (down && (x != last_x || y != last_y))
                o.dx = x - last_x, o.dy = y - last_y, used = t;
            taken |= buttons & ~before;
            o.click = taken != 0;
            if (o.click)
                used = t;
        }
        last_x = x, last_y = y;
        o.taken = taken;  // (also after it ended: until let go)
        o.active = active;
        return o;
    }

private:
    bool down = false, spent = false, asked = false;
    float x0 = 0, y0 = 0, last_x = 0, last_y = 0;
    double used = 0, asked_at = 0;
    uint32_t taken = 0, before = 0;
};

// A controller that stops answering for a moment (its radio, the PS4's own screens) stays connected for
// programs, with nothing pressed: each loss took the controller away from Windows and made a new one
// (Windows' log lines for a new controller came three more times in nine minutes of Granny Remake)
struct PadGap {
    static constexpr double KEEP = 5;
    double lost_at = -1;  // (-1: it answers)
    // whether programs still have it: `had`, they did before this reading failed
    bool keep(bool had, double t) {
        if (!had)
            return false;
        if (lost_at < 0)
            lost_at = t;
        return t - lost_at < KEEP;
    }
    double back(double t) {  // (it answers again: how long it was gone, 0 if it wasn't)
        const double gone = lost_at < 0 ? 0 : t - lost_at;
        lost_at = -1;
        return gone;
    }
};

} // namespace shell
