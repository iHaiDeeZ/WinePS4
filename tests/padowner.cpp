// Who has the controllers (v01.56): shell/padowner.h's decisions, and shell/input.cpp with a scripted controller.
// Run from the repository root (ORBIS: OpenOrbis' include folder):
//   clang++ -std=c++20 -fsanitize=address,undefined -idirafter $ORBIS tests/padowner.cpp -o /tmp/padowner && /tmp/padowner
#ifndef INPUT_CPP
#define INPUT_CPP "../shell/input.cpp"
#endif
#include INPUT_CPP
#include "../shell/padowner.h"

#include <algorithm>
#include <string>

using namespace shell;

// --- the PS4's side: one controller (or more) as a script sets it
namespace {
OrbisPadData pad_now[4];
int pad_result[4];
int pads_there = 1;
int failures = 0;

void check(bool ok, const char *what) {
    std::printf("%s  %s\n", ok ? "ok    " : "FAILED", what);
    failures += !ok;
}
} // namespace

extern "C" {
void ps4_boot_trace(const char *) {}
int32_t sceSysmoduleLoadModule(uint16_t) { return -1; }
int32_t sceMouseInit() { return 0; }
int32_t sceMouseOpen(int32_t, int32_t, int32_t, const MouseOpenParam *) { return -1; }
int32_t sceMouseRead(int32_t, MouseData *, int32_t) { return 0; }
int32_t sceUserServiceInitialize(void *) { return 0; }
int32_t sceUserServiceGetInitialUser(int32_t *user) { return *user = 100, 0; }
int32_t sceUserServiceGetLoginUserIdList(OrbisUserServiceLoginUserIdList *l) {
    for (int i = 0; i < 4; i++)
        l->userId[i] = i < pads_there ? 100 + i : -1;
    return 0;
}
int scePadInit(void) { return 0; }
int scePadOpen(int user, int, int, void *) { return user - 100; }
int scePadClose(int) { return 0; }
int scePadReadState(int handle, OrbisPadData *d) { return *d = pad_now[handle], pad_result[handle]; }
int scePadSetVibration(int, const OrbisPadVibeParam *) { return 0; }
}
namespace shell {
bool usbmouse_start() { return false; }
UsbMouseTake usbmouse_take() { return {}; }
bool mouse_unscale_patch() { return false; }
void gamepad_rumble(int, double, uint16_t *l, uint16_t *s) { *l = *s = 0; }
}

namespace {
constexpr uint32_t L1 = ORBIS_PAD_BUTTON_L1, L2 = ORBIS_PAD_BUTTON_L2, R1 = ORBIS_PAD_BUTTON_R1, R2 = ORBIS_PAD_BUTTON_R2,
                   CROSS = ORBIS_PAD_BUTTON_CROSS, TOUCH = ORBIS_PAD_BUTTON_TOUCH_PAD, UP = ORBIS_PAD_BUTTON_UP;

void set(int i, uint32_t buttons, uint8_t lx = 128) {
    OrbisPadData &d = pad_now[i];
    std::memset(&d, 0, sizeof d);
    d.connected = 1;
    d.buttons = buttons;
    d.leftStick = {lx, 128};
    d.rightStick = {128, 128};
    d.analogButtons.l2 = (buttons & L2) ? 255 : 0;
    d.analogButtons.r2 = (buttons & R2) ? 255 : 0;
}
void finger_at(int i, int x, int y) {
    pad_now[i].touch.fingers = 1;
    pad_now[i].touch.touch[0].x = static_cast<uint16_t>(x), pad_now[i].touch.touch[0].y = static_cast<uint16_t>(y);
}
// some frames of one state: the desktop's buttons pressed in them
uint32_t frames(int n) {
    uint32_t pressed = 0;
    for (int k = 0; k < n; k++)
        pressed |= input_poll(1 / 60.f).pressed;
    return pressed;
}

// The desktop's part of a swap (update_game_mode), for each controller: what the owner before and the owner
// after have of the buttons
struct Desk {
    bool give = false;
    PadHeldBack held[4];
    PadState program[4];
    int swaps = 0;
    uint32_t to_desktop = 0, to_program = 0;  // pressed since clear()
    void clear() { swaps = 0, to_desktop = to_program = 0; }
    void frame(bool quick_open = false) {
        static bool given = false;
        const Input &in = input_poll(1 / 60.f);
        if (in.pad_chord)
            give = !give, swaps++;
        const bool now = give && !quick_open;
        if (now != given) {
            given = now;
            input_set_game_mode(now);
            for (PadHeldBack &h : held)
                h.all();
        }
        to_desktop |= in.pressed;
        for (int i = 0; i < 4; i++) {
            const PadState was = program[i];
            program[i] = now ? held[i].pass(in.pads[i]) : PadState{};
            to_program |= program[i].buttons & ~was.buttons;
            if (program[i].left_trigger && !was.left_trigger) to_program |= 1u << 16;
            if (program[i].right_trigger && !was.right_trigger) to_program |= 1u << 17;
        }
    }
    void frames(int n, bool quick_open = false) {
        for (int k = 0; k < n; k++)
            frame(quick_open);
    }
    bool program_has_none() const {
        for (const PadState &p : program)
            if (p.buttons || p.left_trigger || p.right_trigger || p.lx > 1000 || p.lx < -1000)
                return false;
        return true;
    }
};

// Every order of pressing the four and of letting them go, `gap` frames apart, `extra` held all through on the
// same controller, `other` on a second one: which stray presses the owner after the swap got
void every_order(Desk &d, bool from_game, int gap, uint32_t extra, uint8_t stick, uint32_t other, bool again, const char *what) {
    const uint32_t B[4] = {L1, L2, R1, R2};
    int order[4] = {0, 1, 2, 3}, presses[24][4], n = 0, bad = 0, bad_swaps = 0, kept = 0;
    do
        std::copy(order, order + 4, presses[n++]);
    while (std::next_permutation(order, order + 4));
    for (const auto &down : presses)
        for (const auto &up : presses) {
            if (d.give != from_game)
                d.give = from_game;
            set(0, 0), set(1, other), d.frames(12);
            if (extra) {
                set(0, extra, stick), d.frames(3);  // (held before the chord: the first owner's)
            }
            d.clear();
            uint32_t b = extra;
            for (int i : down)
                b |= B[i], set(0, b, stick), d.frames(gap);
            const uint32_t desktop_before = d.to_desktop;
            if (from_game)
                d.to_desktop = 0;
            d.frames(75);  // (half a second for the swap, a whole one from a game, and a little more)
            // (v01.57: a game that is played, a stick pushed, keeps its controller: they are its own four buttons)
            const bool stays = from_game && stick != 128;
            bad_swaps += stays ? d.swaps != 0 || !d.give : d.swaps != 1 || d.give == from_game;
            kept += d.give ? 0 : !d.program_has_none();  // (the owner before: nothing left down)
            for (int k = 0; k < 4; k++) {
                b &= ~B[up[k]], set(0, b, stick), d.frames(gap);
                if (again && k == 1)  // (the first one let go is pressed again before the last two are let go)
                    set(0, b | B[up[0]], stick), d.frames(9), set(0, b, stick), d.frames(gap);
            }
            set(0, 0), d.frames(3);
            bad += from_game ? d.to_desktop != 0 : ((d.to_program | desktop_before | d.to_desktop) != 0);
        }
    char line[200];
    std::snprintf(line, sizeof line, "%s, %s: 576 orders, %d swaps wrong, %d with a stray press, %d with one left down",
                  from_game ? "game to pointer" : "pointer to game", what, bad_swaps, bad, kept);
    check(!bad_swaps && !bad && !kept, line);
}

void swap_with_the_chord() {
    std::printf("-- L1+L2+R1+R2 and the buttons still held\n");
    pads_there = 2;
    Desk d;
    set(0, 0), set(1, 0), d.frames(70);  // (the second user's controller is opened within a second)
    for (const bool from_game : {false, true}) {
        every_order(d, from_game, 1, 0, 128, 0, false, "a frame apart");
        every_order(d, from_game, 5, 0, 128, 0, false, "5 frames apart");
        every_order(d, from_game, 2, 0, 128, 0, true, "one pressed again before the others are let go");
        every_order(d, from_game, 2, CROSS, 128, 0, false, "Cross held");
        every_order(d, from_game, 2, ORBIS_PAD_BUTTON_SQUARE, 128, 0, false, "Square held");
        every_order(d, from_game, 2, 0, 255, 0, false, "the left stick pushed");
        every_order(d, from_game, 2, 0, 128, ORBIS_PAD_BUTTON_TRIANGLE, false, "Triangle held on a second controller");
    }
    // GTA IV in a car: gas, brake, handbrake and shooting are the four (v01.57)
    set(1, 0), set(0, 0), d.give = true, d.frames(3), d.clear();
    set(0, L1 | L2 | R1 | R2), d.frames(50), set(0, L2 | R2), d.frames(5);
    check(!d.swaps && d.give, "a game's own four buttons for 0.8 s: it keeps the controller");
    set(0, L1 | L2 | R1 | R2, 255), d.frames(600);
    check(!d.swaps && d.give, "... and for ten seconds while it steers");
    set(0, L1 | L2 | R1 | R2, 128), d.frames(50);
    check(!d.swaps && d.give, "the stick let go: not at once");
    d.frames(15);
    check(d.swaps == 1 && !d.give, "... but a second later the controller is the pointer's");
    set(0, 0), d.frames(3);
    set(1, 0), d.give = false, d.frames(3);

    set(0, R2), d.clear(), d.frames(3);
    check(!d.to_desktop, "R2 alone: a tenth of a second later");
    d.frames(5);
    check(d.to_desktop == BTN_CLICK && state.held == BTN_CLICK, "... a click, held");
    set(0, 0), d.frames(1);
    check(state.released == BTN_CLICK, "... and let go at once");
    set(0, R2), d.clear(), d.frames(2), set(0, 0), d.frames(1);
    check(d.to_desktop == BTN_CLICK, "a tap of R2 shorter than that is a click");
    d.frames(1);
    check(!state.held, "... of a frame");
    set(0, CROSS), d.clear(), d.frames(1);
    check(d.to_desktop == BTN_CLICK, "Cross clicks at once");
    set(0, 0), d.frames(1);

    d.give = true, d.frames(2);
    set(0, CROSS), d.frames(2);
    d.give = false, d.clear(), d.frames(4);  // (the game closed, or its window did, with Cross held)
    check(!d.to_desktop && d.program_has_none(), "game to pointer: Cross held when the game ends clicks nothing");
    set(0, 0), d.frames(1), set(0, CROSS), d.frames(1);
    check(d.to_desktop == BTN_CLICK, "... and clicks when pressed again");
    set(0, 0), d.frames(1);

    std::printf("-- the quick menu (touch pad + L1 + R1), with the game's controller\n");
    d.give = true, set(0, 0), d.frames(3);
    const uint32_t Q[3] = {TOUCH, L1, R1};
    int order[3] = {0, 1, 2}, bad_menu = 0, bad_game = 0, picked = 0;
    do {
        uint32_t b = TOUCH | L1 | R1;
        set(0, b), d.frame(), d.clear();
        d.frames(5, true);
        for (int i : order)
            b &= ~Q[i], set(0, b), d.frames(3, true);
        bad_menu += d.to_desktop != 0;
        d.clear(), set(0, CROSS), d.frames(2, true);
        picked += d.to_desktop == BTN_CLICK;
        d.clear(), d.frames(5);  // (it picked Resume: the menu is closed, Cross still held)
        set(0, 0), d.frames(2);
        bad_game += d.to_program != 0;
        d.clear(), set(0, CROSS), d.frames(2);
        picked += d.to_program == PS4_PAD_A;
        set(0, 0), d.frames(2);
        // closed with its own three buttons
        set(0, 0), d.frames(3, true), b = TOUCH | L1 | R1, set(0, b), d.frames(2, true), d.clear();
        for (int i : order)
            b &= ~Q[i], set(0, b), d.frames(3);
        bad_game += d.to_program != 0 || d.to_desktop != 0;
        set(0, 0), d.frames(2);
    } while (std::next_permutation(order, order + 3));
    check(!bad_menu, "opened: none of the three presses anything in the menu, in any order of letting go");
    check(!bad_game, "closed with Cross or with the three: nothing reaches the game or the desktop");
    check(picked == 12, "Cross pressed in the menu is the menu's, pressed after it the game's");

    // the left stick steps through the menu (input_set_stick_dpad), but not one pushed when it opened
    set(0, TOUCH | L1 | R1, 255), d.frames(2), d.clear();
    input_set_stick_dpad(true);
    d.frames(5, true), set(0, 0, 255), d.frames(40, true);
    check(!d.to_desktop, "opened with the stick pushed: nothing is chosen with it");
    set(0, 0), d.frames(2, true), set(0, 0, 255), d.frames(2, true);
    check(d.to_desktop == BTN_RIGHT, "... until it is let go and pushed again");
    input_set_stick_dpad(false);
    set(0, 0), d.frames(3, true);

    // a second controller that holds a button doesn't keep the first one from the game
    d.give = false, set(0, 0), set(1, 0), d.frames(3);
    set(1, UP), d.give = true, d.frames(3), set(0, CROSS), d.frames(1);
    check(d.program[0].buttons == PS4_PAD_A && !d.program[1].buttons, "a second controller's held button holds back only its own");
    set(0, 0), set(1, 0), d.give = false, d.frames(3);
    pads_there = 1, d.frames(70);

    PadHeldBack h;
    PadState s;
    s.connected = true, s.left_trigger = 9;
    h.all();
    s.lx = 20000;
    check(h.pass(s).lx == 20000, "a trigger that rests at 9 of 255 doesn't hold the controller back");
}

void lost_controller() {
    std::printf("-- a controller that stops answering\n");
    set(0, CROSS, 255), frames(2);
    pad_result[0] = -1;
    const Input &in = input_poll(1 / 60.f);
    check(in.pads[0].connected && !in.pads[0].buttons && in.pads[0].lx == 0, "still connected for programs, nothing pressed");
    pad_result[0] = 0;
    check(input_poll(1 / 60.f).pads[0].buttons == PS4_PAD_A, "back: as it is");
    pad_result[0] = -1, frames(3), pad_result[0] = 0;
    check(!frames(3), "a button held all through isn't a second click of the desktop");
    set(0, 0), frames(1);
    PadGap g;
    check(g.keep(true, 10) && g.keep(true, 14.9) && !g.keep(true, 15.1), "5 seconds, then it is gone");
    check(!g.keep(false, 15.2) && g.back(16) == 6 && g.back(17) == 0, "gone stays gone, then it is new");
}

PadOwner owner(void (*change)(PadFacts &)) {
    PadFacts f;
    f.pid = 5, f.named = true, f.front_for = 1;
    change(f);
    return pad_owner(f);
}

void who_has_it() {
    std::printf("-- who has the controllers\n");
    const auto is = [](PadOwner o, bool on, bool keys) { return o.on == on && o.keys == keys && *o.why; };
    check(is(owner([](PadFacts &f) { f.opened = true; }), true, false), "a program that reads controllers");
    check(is(owner([](PadFacts &) {}), false, false), "one that doesn't: the pointer's");
    check(is(owner([](PadFacts &f) { f.given = true; }), true, false), "given, just started: no keys and mouse yet");
    check(is(owner([](PadFacts &f) { f.given = true, f.front_for = 4; }), true, true), "given, reads none after 3 s: keys and the mouse");
    check(is(owner([](PadFacts &f) { f.given = f.opened_before = true, f.front_for = 12; }), true, false),
          "given, read controllers last time: still no keys after 12 s");
    check(is(owner([](PadFacts &f) { f.given = f.opened = true, f.front_for = 90; }), true, false), "given and opened: a controller");
    check(is(owner([](PadFacts &f) { f.declined = f.opened = true; }), false, false), "taken back: the pointer's");
    check(is(owner([](PadFacts &f) { f.launcher = f.opened = true; }), false, false), "a launcher: the pointer's");
    check(is(owner([](PadFacts &f) { f.mode = 2, f.front_for = 9; }), true, true), "Settings: Programs");
    check(is(owner([](PadFacts &f) { f.mode = 1, f.opened = f.given = true; }), false, false), "Settings: Pointer");
    check(is(owner([](PadFacts &f) { f.over = "the Library is shown", f.opened = true; }), false, false), "the Library over it");
    check(is(owner([](PadFacts &f) { f.pid = 0; }), false, false), "nothing in front");

    FrontProgram p;
    check(p.update(7, false, false, 1) == 7 && p.update(0, true, false, 1.2) == 7, "no window for a moment: still in front");
    check(p.update(0, true, false, 1.6) == 0, "... half a second later not");
    check(p.update(7, true, false, 2) == 7 && p.update(0, false, false, 2.1) == 0, "it ended: at once not");
    check(p.update(7, true, false, 3) == 7 && p.update(0, true, true, 3.1) == 0, "the Library or a menu over it: at once not");
    check(p.update(8, true, false, 4) == 8 && p.update(9, true, false, 4.01) == 9, "another program: at once that one");
}

#ifndef OLD_INPUT
void touch_pad() {
    std::printf("-- the touch pad as a game's mouse\n");
    input_set_game_mode(true);
    const auto draw = [](uint32_t b, int from, int to) {  // a finger drawn along x, 10 a frame
        float dx = 0;
        for (int x = from; x != to; x += to > from ? 10 : -10)
            set(0, b), finger_at(0, x, 400), dx += input_poll(1 / 60.f).pointer_dx;
        return dx;
    };
    const auto lift = [](int n = 2) { set(0, 0), frames(n); };

    input_set_touch_mouse(true, true);  // (a menu: the game shows its pointer)
    check(draw(0, 500, 560) == 0, "a thumb's slip moves nothing");
    set(0, TOUCH), finger_at(0, 560, 400);
    check(frames(2) == 0 && state.pads[0].buttons == PS4_PAD_BACK, "... and the pad's press is Back");
    lift();
    check(draw(0, 500, 800) > 150 && state.touch_mouse, "a finger drawn across it moves the pointer");
    set(0, CROSS);
    check(frames(2) == BTN_CLICK && !state.pads[0].buttons, "then Cross clicks and isn't the game's A");
    set(0, 0);
    input_poll(1 / 60.f);
    check(state.released == BTN_CLICK, "... let go");
    set(0, TOUCH);
    check(frames(2) == BTN_CLICK && !state.pads[0].buttons, "the pad's press too, not Back");
    lift();
    set(0, UP), frames(2);
    check(!state.touch_mouse && state.pads[0].buttons == PS4_PAD_DPAD_UP, "the D-pad ends it and is the game's");
    set(0, CROSS);
    check(frames(2) == 0 && state.pads[0].buttons == PS4_PAD_A, "Cross is A again");
    lift();

    draw(0, 500, 800), lift();
    set(0, CROSS), frames(2);
    input_set_touch_mouse(true, false);  // (the click started the level: the game hides its pointer)
    input_poll(1 / 60.f);
    check(!state.touch_mouse && state.released == BTN_CLICK && !state.pads[0].buttons,
          "the pointer hidden while Cross is held: the click ends, the game gets no A of it");
    lift();
    set(0, CROSS), frames(1);
    check(state.pads[0].buttons == PS4_PAD_A, "... the next one is A");
    lift();

    const float dx = draw(0, 300, 1500);
    check(dx == 1, "in play (no pointer): one count of the mouse for a whole swipe");
    check(!state.touch_mouse && draw(TOUCH, 1500, 1550) == 0 && state.pads[0].buttons == PS4_PAD_BACK, "... and the pad's press is Back");
    lift();
    check(draw(TOUCH, 300, 500) == 0, "in play, the pad pressed with a slip moves nothing");
    lift();
    draw(0, 300, 400);
    input_set_touch_mouse(true, true);  // (a menu opened with OPTIONS: the game shows its pointer at that one count)
    check(draw(0, 400, 700) > 150, "in a menu that hid it: the same swipe goes on moving it");
    lift();
    input_set_touch_mouse(true, true);
    set(0, 0, 255), finger_at(0, 300, 400), frames(2);
    float moved = 0;
    for (int x = 300; x < 700; x += 10)
        set(0, 0, 255), finger_at(0, x, 400), moved += std::fabs(input_poll(1 / 60.f).pointer_dx);
    check(moved == 0, "with a stick pushed the touch pad moves nothing");
    lift();
    input_set_touch_mouse(false, true);
    check(draw(0, 300, 900) == 0, "off (Settings, or keys and the mouse): as before v01.56");
    lift();
    TouchMouse m;
    m.update(true, true, 0, 0, 0, CROSS, false, true, 1);
    m.update(true, true, 100, 0, 0, CROSS, false, true, 1.1);
    check(m.active && m.update(true, false, 0, 0, 0, CROSS, false, true, 7).active &&
              !m.update(true, false, 0, 0, 0, CROSS, false, true, 7.2).active, "six seconds without it: over");
    input_set_game_mode(false);

    std::printf("-- only the second user's controller answers\n");
    pads_there = 2;
    pad_result[0] = -1, set(1, 0), frames(70);
    float d = 0;
    for (int x = 300; x < 600; x += 10)
        set(1, 0), finger_at(1, x, 400), d += input_poll(1 / 60.f).pointer_dx;
    check(d > 150, "its touch pad moves the desktop's pointer");
    pad_result[0] = 0;
}
#endif
} // namespace

int main() {
    input_open();
    swap_with_the_chord();
    lost_controller();
    who_has_it();
#ifndef OLD_INPUT
    touch_pad();
#endif
    std::printf("%d failed\n", failures);
    return failures != 0;
}
