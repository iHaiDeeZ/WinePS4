// The windows of Windows programs on the desktop: their display driver (wineps4.drv) sends where
// they are and their pixels (port/include/ps4_display.h); they're drawn over the desktop's own
// windows, and the pointer's input over them goes to the wineserver. A window Windows gives a title
// bar gets the desktop's own drawn over it (its look, its buttons), as Windows 11's.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ps4_canvas.h"

namespace shell {

// Listens for programs (call once, from the desktop's thread)
void winwin_start();
// Something to draw again (a window moved, showed, changed its pixels)
bool winwin_changed();
// (v01.56) Sleeps up to ms, or until a full-screen program's frame comes
void winwin_wait(int ms);
// (v01.56) The GPU's busy time for a frame of the full-screen program in hwnd, and its share of the time (0..1), over
// the last half second; false: not known (no game on the GPU, or its frames don't come whole through shared memory)
bool winwin_gpu(uint64_t hwnd, double *frame_ms, double *share);

// What the desktop draws of a program's window itself: its shadow, title bar and border
struct WinFrame {
    uint64_t hwnd = 0;
    int pid = 0;
    int x = 0, y = 0, w = 0, h = 0;      // the window on the screen
    int caption_bottom = 0;              // its title bar ends here (0: none: no frame of ours)
    int border = 0;                      // the width of Windows' frame around the client area
    bool active = false, maximized = false, can_minimize = false, can_maximize = false;
    std::string title;
};
// The active window, when it is full-screen (no title bar, the whole screen), goes over the taskbar
// with what is over it (its menus, tooltips), as Windows has it; the others under it. A window raised
// over a full-screen one is over it (a windowed game started from Steam's Big Picture).
enum class WinLayer { Normal, FullScreen };
// Draws the layer's visible windows bottom to top: under() before each one (its shadow), over()
// after it (the title bar and border over Windows' own)
// (hidden: nothing drawn, the layer only counted as in the scene, under a full-screen window)
void winwin_draw(ps4ui::Canvas &c, WinLayer layer, const std::function<void(ps4ui::Canvas &, const WinFrame &)> &under,
                 const std::function<void(ps4ui::Canvas &, const WinFrame &)> &over, bool hidden = false);
// The window under (x, y), 0 if none; *full_screen: it covers the screen (the taskbar too)
uint64_t winwin_at(float x, float y, bool *full_screen = nullptr);

// The title bar's buttons, from the right: 0 close, 1 maximize or restore, 2 minimize
constexpr int WIN_BUTTON_W = 46;
struct WinRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};
WinRect winwin_button_rect(const WinFrame &f, int button);
// The desktop's quick frame, when since the last winwin_draw nothing but programs' pixels changed (no
// window came, went, moved or was raised): their changed pixels copied into the scene as they are, when
// each change lies in its window's own part (below the title bar, inside the frame and the bottom
// corners, above taskbar_top unless the window is full-screen) and no other window, or the shadow
// shadow px around one, is over it; out gets the screen rects copied. false: nothing copied, the
// whole scene must be drawn (winwin_draw).
bool winwin_patch(ps4ui::Canvas &c, int taskbar_top, int shadow, std::vector<WinRect> &out);
// (v01.12) the full-screen program's whole-screen frame straight onto the screen (sw x sh, copy(dst, src) copies
// it whole); false: not now (draw as before)
bool winwin_direct(uint32_t *dst, int sw, int sh, const std::function<void(uint32_t *, const uint32_t *)> &copy);
// (v01.65) The frame that would be shown so is the one already on the screen
bool winwin_direct_shown();
void winwin_set_direct(bool on);
// Whether the active window is a program's full-screen one (Steam's Big Picture, a game): it covers
// the desktop and its taskbar, which need not be drawn under it
bool winwin_full_screen();
// The button of a title bar of ours at (x, y) (with its window, and whether that is maximized), or -1
int winwin_button_at(float x, float y, uint64_t *hwnd, bool *maximized = nullptr);
// A command for a window, as its title bar's buttons send it: SC_* or PS4_SC_ACTIVATE
void winwin_command(uint64_t hwnd, uint32_t command);

struct WinTask {
    uint64_t hwnd;
    int pid;
    std::string title;
    bool active;     // the top one
    bool minimized;
};
// The windows a taskbar button is for (shown, not menus or dialogs), oldest first
std::vector<WinTask> winwin_tasks();
// Alt+Tab's order: the same windows, the active one first, then down the stack, minimized ones last
// (the latest first)
std::vector<uint64_t> winwin_switch_order();

// What takes text in a program's window now, from its display driver: a caret shown or moved there
// (Windows' edit boxes), or the field Chromium's text services focus (Steam's web pages). The desktop
// opens the PS4's keyboard for a text field clicked.
struct WinTextEvent {
    uint64_t hwnd = 0;   // the top-level window (0: none had the process's focus)
    int pid = 0;
    uint32_t flags = 0;  // PS4_TEXT_* (port/include/ps4_display.h)
    int left = 0, top = 0, right = 0, bottom = 0;  // the caret on the screen (PS4_TEXT_CARET)
};
// The ones that came since the last call, oldest first
std::vector<WinTextEvent> winwin_text_events();
// The window's process (0: no such window)
int winwin_pid(uint64_t hwnd);
// The title of a shown window of the process (its active one's if it has it)
std::string winwin_title(int pid);

// The active program window (the top one with a taskbar button), 0 if none shows
uint64_t winwin_active();
// The rect of a program's window on the screen (false: no such window)
bool winwin_rect(uint64_t hwnd, WinRect *rect);

// (v01.56) The frame counter's: the frames a program's window has had. The program's own count (Vulkan: DXVK,
// VKD3D-Proton; OpenGL), with those the desktop had no time to show; a program that draws with GDI alone: how
// often its window changed.
struct WinFrames {
    uint64_t hwnd = 0;       // the window they are of (0: none)
    uint64_t count = 0;
    double at = 0;           // when the newest came (CLOCK_MONOTONIC, seconds)
    bool presented = false;  // frames it presented (false: GDI's changes)
};
// Of the window, or of another window of its process that presents frames when it doesn't itself
WinFrames winwin_frames(uint64_t hwnd);

// The mouse cursor a program last set (its display driver's SetCursor: for the window under the cursor)
struct WinCursor {
    enum Kind { Default, Hidden, System, Picture } kind = Default;
    uint32_t shape = 0;              // System: Windows' OCR_* number
    int hot_x = 0, hot_y = 0;        // Picture: its hot spot
    const ps4ui::Image *image = nullptr;  // Picture: its pixels (valid until the next winwin_cursor call)
};
WinCursor winwin_cursor(int pid);

// Input for the wineserver: the pointer (screen pixels), buttons (MOUSEEVENTF_* flags), text, keys
void winwin_mouse(float x, float y, uint32_t flags, int wheel = 0);
// The mouse's movement (a PC mouse's: Windows moves the cursor itself, within a game's clipping, and raw
// input gets the movement at the screen's edge too), buttons and wheel
void winwin_mouse_by(int dx, int dy, uint32_t flags, int wheel = 0);
void winwin_text(const std::string &utf8);
void winwin_key(uint16_t vkey, bool down, uint16_t scan = 0, bool extended = false);

} // namespace shell
