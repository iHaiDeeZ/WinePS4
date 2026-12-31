// WinePS4's desktop (shell.h): a Windows 11-style desktop of its own (no Microsoft artwork) drawn on
// the CPU with HENkaku's canvas. Files browses the console and runs programs, Terminal shows what
// the running program prints, Settings holds the diagnostics switches (env.txt). The taskbar and the
// Start menu are see-through over a blurred copy of the wallpaper.
//
// One Windows program per run of the app: Wine can't start another process on the PS4, so running
// a program writes it to launch.txt and restarts the app, which then runs it (ps4_main.c).
#include "shell.h"
#include "startonce.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "../port/include/ps4_display.h"
#include "../port/include/ps4_engine.h"
#include "exeicon.h"
#include "fileops.h"
#include "hwkeyboard.h"
#include "usbmouse.h"
#include "input.h"
#include "keyboard.h"
#include "d3dversions.h"
#include "tricks.h"
#include "updates.h"
#include "program_imports.h"
#include "gameprofile.h"
#include "areascale.h"
#include "coverart.h"
#include "library.h"
#include "libraryview.h"
#include "nosteam.h"
#include "picture.h"
#include "padowner.h"
#include "ps4_canvas.h"
#include "screen.h"
#include "winwindows.h"

#ifndef WINEPS4_VERSION
#define WINEPS4_VERSION "00.00"
#endif

extern "C" {
int sceSystemServiceLoadExec(const char *path, const char *args[]);
void ps4_boot_trace(const char *line);
size_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAvailableDirectMemorySize(off_t start, off_t end, size_t align, off_t *start_out, size_t *size_out);
int32_t sceKernelAvailableFlexibleMemorySize(size_t *size);
int32_t sceKernelIsNeoMode(void);
int32_t sceKernelHasNeoMode(void);  // the console is a PS4 Pro
unsigned ps4_kit_cpu_mhz(void);     // (ps4-kit: measured once)
int ps4_is_open_program(const char *image);  // (port/ps4_spawn_desk.c)
int ps4_memory_census(uint64_t *flexible, uint64_t *shared);  // (port/ps4_kstate.c)
unsigned long long ps4_sections_direct(unsigned long long *bytes);  // (port/ps4_wine_vm.c)
unsigned long long ps4_vm_direct_total_free(void);                  // (port/ps4_wine_vm.c: all of it, not its largest run)
}

using namespace ps4ui;

namespace shell {
namespace {

constexpr int W = SCREEN_W, H = SCREEN_H;
constexpr int TASKBAR_H = 60;
constexpr int TITLE_H = 40;
constexpr int RADIUS = 8;
constexpr int SHADOW = 28;

// the theme: dark or light (Settings > Personalization), set by apply_theme
Color TEXT, TEXT2, TEXT3, ACCENT, ACCENT_HOT, ACCENT_BORDER, ACCENT_TEXT;
Color WINDOW_BG, CONTENT_BG, BORDER, BORDER_ACTIVE, CONTROL, HOVER, PRESSED, SELECTED, LINE, DISABLED, SCROLLBAR;
Color TASKBAR_TINT, TASK_ACTIVE, TASK_HOVER, START_TINT, START_FOOTER, SEARCH_BG, SEARCH_BORDER;
Color POPUP_BG, POPUP_BORDER, MENU_TINT, CARD_TINT, DIALOG_BG, DIALOG_FOOT;
Color BUTTON, BUTTON_HOT, BUTTON_BORDER, CARD, CARD_HOT, CARD_BORDER, TRACK, ICON_HOLE;
const Color CLOSE_RED = rgb(0xc42b1c);
bool light_theme = false;

// Settings > Bluetooth & devices: the mouse's speed (1-20, as Windows' slider) and whether the PS4's
// keyboard opens by itself for a text field clicked (a USB keyboard types straight into programs, as
// on a PC)
int pointer_speed = 10;
bool auto_keyboard = true;
// (v00.72) the left stick's pointer speed (1-20), the pointer's size (0 small .. 3 extra large), and who
// gets the controllers: Automatic (a program that opened a controller, while its window is in front),
// Pointer (never: the desktop's), Programs (whichever program is in front)
int stick_speed = 10;
int pointer_size = 1;
enum class PadMode { Automatic, Pointer, Programs };
PadMode pad_mode = PadMode::Automatic;
// (v01.31) The quick menu: the controller's buttons for it (the PS4's bits; 0: none; Settings > System >
// Quick menu, desktop.ini quick_menu=) open it over whatever is in front, a game too. It takes the
// controller while it is open: the game gets no buttons, and none until all that closed it are let go.
uint32_t quick_buttons = input_quick_combo_default();
struct QuickMenu {
    bool open = false;
    int sel = 0;              // the chosen item
    bool pointer = false;     // the pointer (touch pad, mouse) chose last, not the D-pad
    int pid = 0;              // the program in front when it opened (0: none)
    uint64_t hwnd = 0;        // its window
    std::string title, name;  // its title, its file name (lower case: game mode's choice is kept by it)
    bool game_on = false;     // the controller was its (game mode)
    std::string confirm;      // the item that asks to be picked again ("quit", "restart", "exit")
} qmenu;
// a program the quick menu asked to quit: ended if it still runs when `at` comes
struct QuitWait {
    int pid = 0;
    double at = 0;
    std::string title;
} quit_wait;
// Settings > System > Quick menu > Change: the buttons held together 2 seconds become the quick menu's
struct QuickCapture {
    bool active = false;
    bool wait_release = false;  // (the Cross that pressed Change: let go first)
    uint32_t buttons = 0;       // held now
    double since = 0, started = 0;
    std::string note;           // why the last ones were refused
} quick_set;
// (v01.56) The frame counter (the quick menu, Settings > Apps; desktop.ini frame_counter=,
// frame_counter_corner=): the program's in front, in a corner of the screen, over everything but the Library
bool frame_counter = false;
int frame_counter_corner = 0;  // 0 top left, 1 top right, 2 bottom left, 3 bottom right
// programs (file names, lower case) the player gave back to the pointer with L1+L2+R1+R2, and those
// given the controllers although they opened none (they get them as keys and the mouse)
std::set<std::string> pad_declined, pad_given;
std::set<std::string> pad_opens;  // (v01.56) those that opened a controller, in an earlier run too
// game mode now (update_game_mode)
struct GameMode {
    bool on = false;    // the controllers are the program's
    bool keys = false;  // as keys and the mouse (it opened no controller)
    int pid = 0;
    std::string name;   // its file name, lower case
} game;
// the screen's area (Settings > System > Display): the part of the TV the desktop uses, in percent of
// each side (100: all of it; the PS4's own Display Area setting when display_area_auto)
bool display_area_auto = true;
int display_area = 100;

// The Library (v01.19): the games and programs as a grid of covers over the whole screen (below, with
// the desktop's icons)
struct LibraryView {
    bool shown = false;
    bool start = true;                // Settings > System > Start screen: the Library (the default since v01.30)
    std::vector<LibraryItem> items;
    int sel = 0;                      // the chosen tile
    int header = -1;                  // a button of the top row chosen instead (-1: a tile)
    int header_last = -1;             // the button Up comes to
    int top_row = 0;                  // the first row shown
    bool pointer = false;             // a mouse or the touch pad moved last: the pointer shows, hovering chooses
    float scroll = 0;                 // the right stick's and the wheel's, not yet a row
    bool steam = false;               // Steam is installed (its button)
    int hidden = 0;                   // items the user removed
    bool adding = false;              // Add a program: Files, opened from the Library (back to it once one is added)
    int add_window = 0;               // that Files window
    // a program started from it: the Library steps aside when a window comes, and comes back when the
    // game's windows have all closed (the launchers', Steam's, may stay)
    bool following = false;
    std::set<uint64_t> before;        // the programs' windows when it started
    std::map<uint64_t, int> seen;     // windows since: 0 not known yet, 1 a launcher's, 2 the game's
    uint64_t newest = 0;
    double launched = 0, gone = 0, returned = 0;
    std::string last_launch;          // (Cross twice, a double click: started once)
    double last_launch_at = -100;
    std::string starting;             // (v01.65) the title of the program on its way, shown until its window comes
    double starting_at = 0;
};
LibraryView lib;
bool view_fades = false;  // (v01.65) the next picture comes over the last one softly: the Library, its pages, the desktop
bool programs_run = false;  // (v01.65: a Windows program runs, as updates_step last saw it)

// (v01.23) A game's settings page, over the Library: its profile (gameprofile.h, by its program's name)
// and, for a Steam game, how Cross starts it and the program Start without Steam runs
struct GamePage {
    bool open = false;
    std::string key, title, appid, folder, manifest;
    std::string program;                  // the program its profile goes by (a console path)
    bool shortcut_args = false;           // (v01.53) a shortcut with arguments: start.exe opens it, not launch()
    std::vector<SteamProgram> programs;   // a Steam game's (steam_programs)
    GameProfile profile;
    ps4_engine engine{};                  // (v01.57) the engine it's made with, and what its page says of it
    std::string engine_does;
    std::string engine_graphics;          // (v01.61) the same of its graphics settings
    std::vector<std::string> folder_dlls; // (v01.33) DLLs next to its program that Wine has its own of
    // (v01.46) Library > DLLs and Direct3D versions: that page (not a game's), and what both pages list
    bool versions = false;
    std::vector<InstalledVersion> installed[D3D_KINDS];  // downloaded DXVK / VKD3D-Proton versions
    std::vector<UserDll> dlls;                           // the DLLs in /data/WinePS4/dlls
    std::map<std::string, std::vector<std::string>> users;  // a version's users (d3d_users)
    std::string pending_delete;           // Square pressed once on it: a second press deletes it
    double pending_until = 0;
    // (v01.47) Library > Windows components: that page, its list and each one's state
    bool tricks = false;
    bool imports_read = false;
    std::set<std::string> imports;
    std::vector<std::string> import_matches;
    std::vector<Trick> trick_list;
    std::vector<std::string> trick_problems;  // catalog lines not understood
    std::vector<bool> trick_done;             // in place (trick_installed)
    std::vector<long long> trick_missing;     // bytes still to download
    int sel = 0;                          // the chosen row
    int top = 0;                          // pixels scrolled
};
GamePage gpage;
GamePage gpage_return;          // (v01.46) the game's page the versions page was opened from
bool gpage_has_return = false;
std::string game_page_hit(float px, float py);
void game_page_activate(int i);
void start_action(int action);  // (the Start menu's; the Tests pin's menu starts them too)

void apply_theme(bool light) {
    light_theme = light;
    const auto pick = [&](uint32_t dark, uint32_t lite, uint8_t a = 255) { return rgb(light ? lite : dark, a); };
    const auto over_alpha = [&](uint8_t a_dark, uint8_t a_light) { return light ? rgb(0x000000, a_light) : rgb(0xffffff, a_dark); };
    TEXT = pick(0xffffff, 0x1a1a1a);
    TEXT2 = pick(0xc8c8c8, 0x5c5c5c);
    TEXT3 = pick(0x8a8a8a, 0x7a7a7a);
    ACCENT = pick(0x4cc2ff, 0x005fb8);
    ACCENT_HOT = pick(0x6dd0ff, 0x196ebf);
    ACCENT_BORDER = pick(0x3aa6e0, 0x004a94);
    ACCENT_TEXT = pick(0x000000, 0xffffff);
    WINDOW_BG = pick(0x202020, 0xf3f3f3);
    CONTENT_BG = pick(0x1b1b1b, 0xfafafa);
    BORDER = pick(0x3a3a3a, 0xdcdcdc);
    BORDER_ACTIVE = pick(0x4a4a4a, 0xc4c4c4);
    CONTROL = pick(0x2d2d2d, 0xffffff);
    HOVER = over_alpha(0x12, 0x0a);
    PRESSED = over_alpha(0x0a, 0x06);
    SELECTED = over_alpha(0x1c, 0x10);
    LINE = over_alpha(0x16, 0x14);
    DISABLED = pick(0x6e6e6e, 0xa0a0a0);
    SCROLLBAR = over_alpha(0x50, 0x40);
    TASKBAR_TINT = pick(0x1c1c1c, 0xeeeeee, light ? 0xd6 : 0xc8);
    TASK_ACTIVE = over_alpha(0x1a, 0x10);
    TASK_HOVER = over_alpha(0x10, 0x0a);
    START_TINT = pick(0x242424, 0xf3f3f3, light ? 0xe2 : 0xd8);
    START_FOOTER = pick(0x1c1c1c, 0xe9e9e9, light ? 0xd0 : 0xb0);
    SEARCH_BG = pick(0x1d1d1d, 0xffffff);
    SEARCH_BORDER = pick(0x444444, 0xd0d0d0);
    POPUP_BG = pick(0x2c2c2c, 0xf9f9f9);
    POPUP_BORDER = pick(0x454545, 0xd8d8d8);
    MENU_TINT = pick(0x2c2c2c, 0xf9f9f9, light ? 0xf2 : 0xec);
    CARD_TINT = pick(0x262626, 0xf9f9f9, light ? 0xec : 0xe8);
    DIALOG_BG = pick(0x2b2b2b, 0xf9f9f9);
    DIALOG_FOOT = pick(0x202020, 0xf0f0f0);
    BUTTON = pick(0x333333, 0xfbfbfb);
    BUTTON_HOT = pick(0x3d3d3d, 0xf0f0f0);
    BUTTON_BORDER = pick(0x454545, 0xd0d0d0);
    CARD = pick(0x2b2b2b, 0xffffff);
    CARD_HOT = pick(0x323232, 0xf6f6f6);
    CARD_BORDER = pick(0x1d1d1d, 0xe5e5e5);
    TRACK = over_alpha(0x20, 0x18);
    ICON_HOLE = pick(0x202020, 0xf0f0f0);
}

const char *const DATA_DIR = "/data/WinePS4";
const char *const ENV_FILE = "/data/WinePS4/env.txt";
const char *const RECENT_FILE = "/data/WinePS4/recent.txt";
const char *const C_DRIVE = "/data/WinePS4/prefix/drive_c";

double now_seconds() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

std::string base_name(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string &s, const char *suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && lower(s.substr(s.size() - n)) == suffix;
}

bool is_dir(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_file(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// --- what the program's thread reports (any thread) --------------------------------------------

std::mutex program_lock;
std::deque<std::string> program_lines;
std::string program_partial;
std::string program_status;
std::map<int, std::string> programs_running;  // pid -> name
// (v01.47) tricks.exe, putting in a Windows component (Library > Windows components): its process, the
// component, and that it ended (ps4_shell_program_exited, from the port's thread)
std::atomic<int> tricks_pid{0};
std::atomic<bool> tricks_ended{false};
std::atomic<int> tricks_code{0};
// (v01.52, #59: every component stood at "installing") the last program that ended, for a tricks.exe that ended
// before launch() gave its pid; when it was started, whether it was in the process list, and since when
// it has been out of the list or its result.txt there without its end having come
std::atomic<int> last_exit_pid{0}, last_exit_code{0};
std::atomic<unsigned> exits{0};  // (v01.65) how many have ended, for a program that ends before its start is known
double tricks_started = 0, tricks_ended_since = 0;
bool tricks_seen = false, tricks_stopped = false;
std::string tricks_running_id, tricks_running_title;
std::string last_ended;                        // "<name> ended (exit code N)"
int last_ended_code = 0;
std::deque<std::string> ended_toasts;          // for the desktop's thread
std::atomic<bool> program_changed{false};
// (v01.65) programs that could not be started, for the desktop's thread: their name, and why
std::deque<std::pair<std::string, std::string>> start_errors;
std::atomic<bool> output_changed{false};  // (v01.65: the programs' text alone: only a Terminal window shows it)
// what the log thread (port/ps4_main.c) has for the Terminal, until the desktop's loop takes it: it
// waits for this lock only, never for program_lock, which the desktop's loop holds while it draws
std::mutex output_lock;
std::string output_pending;

// the log thread's text into the Terminal's lines (the desktop's loop)
void take_output() {
    std::string text;
    {
        std::lock_guard lock(output_lock);
        text.swap(output_pending);
    }
    if (text.empty())
        return;
    std::lock_guard lock(program_lock);
    for (const char ch : text) {
        if (ch == '\n') {
            // (the desktop's own lines are for wine.log only)
            if (program_partial.rfind("shell: ", 0) != 0)
                program_lines.push_back(program_partial);
            program_partial.clear();
            if (program_lines.size() > 4000)
                program_lines.pop_front();
        } else if (ch != '\r') {
            program_partial += ch;
        }
    }
}

Input last_input;  // this frame's, for drawing

// --- pixels ---------------------------------------------------------------------------------

inline uint32_t pack(Color c) {
    return c.r | (c.g << 8) | (c.b << 16) | (static_cast<uint32_t>(c.a) << 24);
}

// premultiplied s over d
inline uint32_t over(uint32_t d, uint32_t s) {
    const uint32_t sa = s >> 24;
    if (sa == 255)
        return s;
    if (sa == 0)
        return d;
    const uint32_t ia = 255 - sa;
    const auto ch = [&](int shift) {
        const uint32_t dv = (d >> shift) & 0xff, sv = (s >> shift) & 0xff;
        return std::min<uint32_t>(255, sv + (dv * ia + 127) / 255);
    };
    return ch(0) | (ch(8) << 8) | (ch(16) << 16) | 0xff000000u;
}

// coverage of the pixel at (px, py) by a rounded rectangle, antialiased
inline float round_rect_coverage(float px, float py, float x, float y, float w, float h, float r) {
    const float hw = w * 0.5f, hh = h * 0.5f;
    const float qx = std::fabs(px - (x + hw)) - (hw - r), qy = std::fabs(py - (y + hh)) - (hh - r);
    const float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
    const float d = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - r;
    return std::clamp(0.5f - d, 0.f, 1.f);
}

// --- the wallpaper (made once) and its blurred copy for the see-through panels -----------------

std::vector<uint32_t> wallpaper;
constexpr int BLUR_W = 240, BLUR_H = 135;  // 1/8 of the screen
std::vector<float> blur;                   // BLUR_W x BLUR_H x 3

// The generated backgrounds: a deep base, two soft glows and a ribbon of light sweeping across
struct Style {
    const char *name;
    float base[3];
    float gradient;  // how much lighter towards one side
    float glow1[3], glow2[3], ribbon[3], halo[3];
};
const Style STYLES[] = {
    {"Ribbon", {0.02f, 0.05f, 0.16f}, 1.f, {0.06f, 0.28f, 0.70f}, {0.30f, 0.10f, 0.55f}, {0.55f, 0.78f, 1.00f}, {0.10f, 0.30f, 0.60f}},
    {"Aurora", {0.01f, 0.05f, 0.06f}, 1.f, {0.04f, 0.40f, 0.34f}, {0.10f, 0.18f, 0.45f}, {0.40f, 1.00f, 0.72f}, {0.08f, 0.40f, 0.32f}},
    {"Graphite", {0.05f, 0.05f, 0.06f}, 0.5f, {0.10f, 0.10f, 0.12f}, {0.09f, 0.09f, 0.11f}, {0.40f, 0.42f, 0.48f}, {0.08f, 0.08f, 0.09f}},
    {"Daylight", {0.50f, 0.62f, 0.80f}, 2.f, {0.30f, 0.40f, 0.50f}, {0.40f, 0.35f, 0.50f}, {0.60f, 0.60f, 0.62f}, {0.20f, 0.24f, 0.28f}},
};

uint32_t style_pixel(const Style &st, float u, float v) {
    float r = st.base[0] + 0.03f * u * st.gradient, g = st.base[1] + 0.06f * (1.f - v) * st.gradient,
          bl = st.base[2] + 0.10f * u * st.gradient;
    const float g1 = std::exp(-((u - 0.64f) * (u - 0.64f) * 7.f + (v - 0.52f) * (v - 0.52f) * 10.f));
    const float g2 = std::exp(-((u - 0.36f) * (u - 0.36f) * 9.f + (v - 0.66f) * (v - 0.66f) * 8.f));
    const float d = v - (0.60f + 0.15f * std::sin(u * 3.1f + 0.5f));
    const float ribbon = std::exp(-d * d * 260.f) * (0.35f + 0.65f * std::exp(-(u - 0.55f) * (u - 0.55f) * 4.f));
    const float halo = std::exp(-d * d * 30.f) * 0.35f;
    r += g1 * st.glow1[0] + g2 * st.glow2[0] + ribbon * st.ribbon[0] + halo * st.halo[0];
    g += g1 * st.glow1[1] + g2 * st.glow2[1] + ribbon * st.ribbon[1] + halo * st.halo[1];
    bl += g1 * st.glow1[2] + g2 * st.glow2[2] + ribbon * st.ribbon[2] + halo * st.halo[2];
    const auto tone = [](float c) { return static_cast<uint32_t>(255.f * (1.f - std::exp(-c * 1.6f))); };
    return tone(r) | (tone(g) << 8) | (tone(bl) << 16) | 0xff000000u;
}

// The photos in the package (scripts/make-wallpapers.py)
struct Photo {
    const char *name;
    const char *path;
};
const Photo PHOTOS[] = {
    {"Mountain lake", "/app0/wallpapers/mountain-lake.jpg"}, {"Dunes", "/app0/wallpapers/dunes.jpg"},
    {"Starry night", "/app0/wallpapers/starry-night.jpg"}, {"Ocean sunset", "/app0/wallpapers/ocean-sunset.jpg"},
    {"Forest mist", "/app0/wallpapers/forest-mist.jpg"},
};

// Solid colours to pick from (0xRRGGBB)
const uint32_t SWATCHES[] = {0x0063b1, 0x2d7d9a, 0x00b294, 0x10893e, 0x498205, 0xca5010, 0xda3b01, 0xd13438,
                             0xe3008c, 0x881798, 0x744da9, 0x5c2e91, 0x4c4a48, 0x2d2d30, 0x7a7574, 0xb0b0b0};

enum class BgKind { Style, Photo, Color };
struct Background {
    BgKind kind = BgKind::Style;
    int style = 0;
    std::string photo;
    uint32_t color = 0x0063b1;
};
Background background;
const char *const DESKTOP_FILE = "/data/WinePS4/desktop.ini";

inline uint32_t from_rgb(uint32_t hex) { return ((hex >> 16) & 0xff) | (hex & 0xff00) | ((hex & 0xff) << 16) | 0xff000000u; }

// the blurred copy of the wallpaper, for the see-through panels: 8x8 averages, then three box blurs
void make_blur() {
    blur.assign(BLUR_W * BLUR_H * 3, 0.f);
    for (int by = 0; by < BLUR_H; by++)
        for (int bx = 0; bx < BLUR_W; bx++) {
            float sum[3] = {};
            for (int y = by * 8; y < by * 8 + 8; y++)
                for (int x = bx * 8; x < bx * 8 + 8; x++) {
                    const uint32_t p = wallpaper[static_cast<size_t>(y) * W + x];
                    sum[0] += p & 0xff;
                    sum[1] += (p >> 8) & 0xff;
                    sum[2] += (p >> 16) & 0xff;
                }
            for (int c = 0; c < 3; c++)
                blur[(by * BLUR_W + bx) * 3 + c] = sum[c] / 64.f;
        }
    std::vector<float> tmp(blur.size());
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < BLUR_H; y++)
            for (int x = 0; x < BLUR_W; x++)
                for (int c = 0; c < 3; c++) {
                    float sum = 0;
                    for (int k = -3; k <= 3; k++)
                        sum += blur[(y * BLUR_W + std::clamp(x + k, 0, BLUR_W - 1)) * 3 + c];
                    tmp[(y * BLUR_W + x) * 3 + c] = sum / 7.f;
                }
        for (int y = 0; y < BLUR_H; y++)
            for (int x = 0; x < BLUR_W; x++)
                for (int c = 0; c < 3; c++) {
                    float sum = 0;
                    for (int k = -3; k <= 3; k++)
                        sum += tmp[(std::clamp(y + k, 0, BLUR_H - 1) * BLUR_W + x) * 3 + c];
                    blur[(y * BLUR_W + x) * 3 + c] = sum / 7.f;
                }
    }
}

std::string background_spec(const Background &b) {
    char hex[16];
    std::snprintf(hex, sizeof hex, "%06x", b.color & 0xffffff);
    return b.kind == BgKind::Style ? "style:" + std::to_string(b.style) : b.kind == BgKind::Photo ? "photo:" + b.photo : std::string("color:") + hex;
}

void save_desktop() {
    if (FILE *f = std::fopen(DESKTOP_FILE, "w")) {
        std::fprintf(f, "theme=%s\n", light_theme ? "light" : "dark");
        std::fprintf(f, "background=%s\n", background_spec(background).c_str());
        std::fprintf(f, "pointer=%d\n", pointer_speed);
        std::fprintf(f, "keyboard_by_itself=%d\n", auto_keyboard ? 1 : 0);
        std::fprintf(f, "stick=%d\n", stick_speed);
        std::fprintf(f, "pointer_size=%d\n", pointer_size);
        std::fprintf(f, "controller=%s\n", pad_mode == PadMode::Pointer ? "pointer" : pad_mode == PadMode::Programs ? "programs" : "automatic");
        const auto join = [](const std::set<std::string> &names) {
            std::string s;
            for (const std::string &n : names)
                s += (s.empty() ? "" : "|") + n;
            return s;
        };
        std::fprintf(f, "controller_declined=%s\n", join(pad_declined).c_str());
        std::fprintf(f, "controller_given=%s\n", join(pad_given).c_str());
        std::fprintf(f, "controller_opened=%s\n", join(pad_opens).c_str());
        std::fprintf(f, "display_area=%s\n", display_area_auto ? "auto" : std::to_string(display_area).c_str());
        std::fprintf(f, "start_screen=%s\n", lib.start ? "library" : "desktop");
        if (quick_buttons)
            std::fprintf(f, "quick_menu=0x%x\n", quick_buttons);
        else
            std::fprintf(f, "quick_menu=off\n");
        std::fprintf(f, "frame_counter=%d\n", frame_counter ? 1 : 0);
        std::fprintf(f, "frame_counter_corner=%d\n", frame_counter_corner);
        std::fclose(f);
    }
}

void set_frame_counter(bool on) {
    frame_counter = on;
    save_desktop();
}

// The wallpaper (and its blurred copy) for b; false with why in error (a photo that won't load)
bool set_background(const Background &b, std::string *error = nullptr) {
    std::vector<uint32_t> px(static_cast<size_t>(W) * H);
    if (b.kind == BgKind::Photo) {
        Picture pic;
        std::string why;
        if (!load_picture(b.photo, pic, why)) {
            if (error)
                *error = why;
            return false;
        }
        cover(pic, W, H, px.data());
    } else if (b.kind == BgKind::Color) {
        std::fill(px.begin(), px.end(), from_rgb(b.color));
    } else {
        const Style &st = STYLES[std::clamp(b.style, 0, static_cast<int>(std::size(STYLES)) - 1)];
        parallel_rows(0, H, static_cast<size_t>(W) * H, [&](int a, int z) {
            for (int y = a; y < z; y++)
                for (int x = 0; x < W; x++)
                    px[static_cast<size_t>(y) * W + x] = style_pixel(st, x / static_cast<float>(W), y / static_cast<float>(H));
        });
    }
    wallpaper.swap(px);
    make_blur();
    background = b;
    return true;
}

// desktop.ini: theme=dark|light, background=style:<n>|photo:<path>|color:<rrggbb>, pointer=1-20,
// keyboard=ps4|direct
void load_desktop() {
    bool light = false;
    Background b;
    if (FILE *f = std::fopen(DESKTOP_FILE, "r")) {
        char line[1100];
        while (std::fgets(line, sizeof line, f)) {
            std::string l = line;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
                l.pop_back();
            if (l == "theme=light")
                light = true;
            else if (l.rfind("background=style:", 0) == 0)
                b.kind = BgKind::Style, b.style = std::atoi(l.c_str() + 17);
            else if (l.rfind("background=photo:", 0) == 0)
                b.kind = BgKind::Photo, b.photo = l.substr(17);
            else if (l.rfind("background=color:", 0) == 0)
                b.kind = BgKind::Color, b.color = static_cast<uint32_t>(std::strtoul(l.c_str() + 17, nullptr, 16));
            else if (l.rfind("pointer=", 0) == 0)
                pointer_speed = std::clamp(std::atoi(l.c_str() + 8), 1, 20);
            else if (l == "keyboard_by_itself=0")
                auto_keyboard = false;
            else if (l.rfind("stick=", 0) == 0)
                stick_speed = std::clamp(std::atoi(l.c_str() + 6), 1, 20);
            else if (l.rfind("pointer_size=", 0) == 0)
                pointer_size = std::clamp(std::atoi(l.c_str() + 13), 0, 3);
            else if (l == "controller=pointer")
                pad_mode = PadMode::Pointer;
            else if (l == "controller=programs")
                pad_mode = PadMode::Programs;
            else if (l.rfind("controller_declined=", 0) == 0 || l.rfind("controller_given=", 0) == 0 ||
                     l.rfind("controller_opened=", 0) == 0) {
                std::set<std::string> &names = l[11] == 'd' ? pad_declined : l[11] == 'g' ? pad_given : pad_opens;
                std::string rest = l.substr(l.find('=') + 1);
                for (size_t at = 0; at < rest.size();) {
                    const size_t bar = rest.find('|', at);
                    const std::string name = rest.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
                    if (!name.empty())
                        names.insert(name);
                    at = bar == std::string::npos ? rest.size() : bar + 1;
                }
            } else if (l.rfind("quick_menu=", 0) == 0) {
                std::string why;
                const uint32_t b = l == "quick_menu=off" ? 0u : static_cast<uint32_t>(std::strtoul(l.c_str() + 11, nullptr, 0));
                quick_buttons = b == 0 || !input_combo_taken(b, why) ? b : input_quick_combo_default();
                input_set_quick_combo(quick_buttons);
            } else if (l.rfind("frame_counter=", 0) == 0) {
                frame_counter = l != "frame_counter=0";
            } else if (l.rfind("frame_counter_corner=", 0) == 0) {
                frame_counter_corner = std::clamp(std::atoi(l.c_str() + 21), 0, 3);
            } else if (l == "start=library" || l == "start_screen=library") {
                lib.start = true;
            } else if (l == "start_screen=desktop") {
                lib.start = false;  // (an old start=desktop is skipped: the default before v01.30, written
                                    // whether it was chosen or not)
            } else if (l.rfind("display_area=", 0) == 0) {
                display_area_auto = l == "display_area=auto";
                if (!display_area_auto)
                    display_area = std::clamp(std::atoi(l.c_str() + 13), 80, 100);
            }
        }
        std::fclose(f);
    }
    input_set_pointer_speed(pointer_speed);
    input_set_stick_speed(stick_speed);
    apply_theme(light);
    if (!set_background(b))
        set_background(Background{});  // (a photo since removed: the default)
}

// the blurred wallpaper at a screen pixel (bilinear)
inline void blurred_at(int x, int y, float out[3]) {
    const float fx = std::clamp((x + 0.5f) / 8.f - 0.5f, 0.f, BLUR_W - 1.001f);
    const float fy = std::clamp((y + 0.5f) / 8.f - 0.5f, 0.f, BLUR_H - 1.001f);
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const float tx = fx - x0, ty = fy - y0;
    for (int c = 0; c < 3; c++) {
        const float a = blur[(y0 * BLUR_W + x0) * 3 + c], b = blur[(y0 * BLUR_W + x0 + 1) * 3 + c];
        const float d = blur[((y0 + 1) * BLUR_W + x0) * 3 + c], e = blur[((y0 + 1) * BLUR_W + x0 + 1) * 3 + c];
        out[c] = (a + (b - a) * tx) + ((d + (e - d) * tx) - (a + (b - a) * tx)) * ty;
    }
}

// A see-through panel: the blurred wallpaper under a tint (its alpha: how much of the tint), in a
// rounded rectangle (radius 0: square)
void acrylic(Canvas &c, int x, int y, int w, int h, int radius, Color tint) {
    const int x0 = std::max(x, 0), x1 = std::min(x + w, W), y0 = std::max(y, 0), y1 = std::min(y + h, H);
    if (x0 >= x1 || y0 >= y1)
        return;
    uint32_t *const pixels = c.data();
    const float ta = tint.a / 255.f;
    parallel_rows(y0, y1, static_cast<size_t>(x1 - x0) * (y1 - y0), [&](int a, int b) {
        for (int yy = a; yy < b; yy++) {
            uint32_t *row = pixels + static_cast<size_t>(yy) * W;
            for (int xx = x0; xx < x1; xx++) {
                const float cov = radius ? round_rect_coverage(xx + 0.5f, yy + 0.5f, x, y, w, h, radius) : 1.f;
                if (cov <= 0.f)
                    continue;
                float bl[3];
                blurred_at(xx, yy, bl);
                const float r = bl[0] + (tint.r - bl[0]) * ta, g = bl[1] + (tint.g - bl[1]) * ta, bb = bl[2] + (tint.b - bl[2]) * ta;
                const uint32_t a8 = static_cast<uint32_t>(cov * 255.f + 0.5f);
                const uint32_t src = (static_cast<uint32_t>(r * cov) & 0xff) | ((static_cast<uint32_t>(g * cov) & 0xff) << 8) |
                                     ((static_cast<uint32_t>(bb * cov) & 0xff) << 16) | (a8 << 24);
                row[xx] = over(row[xx], src);
            }
        }
    });
}

// a rounded rectangle with a 1 px border
void panel(Canvas &c, int x, int y, int w, int h, int radius, Color fill, Color border) {
    c.fill_round_rect(x, y, w, h, radius, border);
    c.fill_round_rect(x + 1, y + 1, w - 2, h - 2, std::max(radius - 1, 0), fill);
}

// --- shadows (one sprite per size) and the pointer ----------------------------------------------

Image make_shadow(int w, int h, int alpha) {
    Image s;
    s.width = w + 2 * SHADOW;
    s.height = h + 2 * SHADOW;
    s.pixels.assign(static_cast<size_t>(s.width) * s.height, 0);
    for (int y = 0; y < s.height; y++)
        for (int x = 0; x < s.width; x++) {
            // distance outside the window (moved down a little: light from above)
            const float px = x + 0.5f - SHADOW, py = y + 0.5f - SHADOW - 8.f;
            const float hw = w * 0.5f, hh = h * 0.5f;
            const float qx = std::fabs(px - hw) - (hw - RADIUS), qy = std::fabs(py - hh) - (hh - RADIUS);
            const float d = std::sqrt(std::max(qx, 0.f) * std::max(qx, 0.f) + std::max(qy, 0.f) * std::max(qy, 0.f)) - RADIUS;
            const float a = d <= 0 ? 1.f : std::exp(-(d * d) / 220.f);
            s.pixels[static_cast<size_t>(y) * s.width + x] = static_cast<uint32_t>(a * alpha) << 24;
        }
    return s;
}

const Image &shadow_for(int w, int h, bool focused) {
    static std::map<std::tuple<int, int, bool>, Image> cache;
    auto key = std::make_tuple(w, h, focused);
    auto it = cache.find(key);
    if (it == cache.end()) {
        if (cache.size() > 24)
            cache.clear();
        it = cache.emplace(key, make_shadow(w, h, focused ? 150 : 90)).first;
    }
    return it->second;
}

// The arrow: white with a dark outline, its tip at (0, 0)
// (size: Settings' pointer size, 1 the usual)
Image make_pointer(float size = 1.f) {
    static const float pts[][2] = {{0, 0}, {0, 26}, {6.5f, 20.5f}, {10.5f, 29.5f}, {14.5f, 27.8f}, {10.5f, 19}, {18.5f, 19}};
    constexpr int N = sizeof(pts) / sizeof(pts[0]);
    const float scale = 1.25f * size;
    Image img;
    img.width = static_cast<int>(28 * size + 0.99f);
    img.height = static_cast<int>(42 * size + 0.99f);
    img.pixels.assign(static_cast<size_t>(img.width) * img.height, 0);
    const auto inside = [&](float x, float y) {
        bool in = false;
        for (int i = 0, j = N - 1; i < N; j = i++) {
            const float xi = pts[i][0] * scale + 1.5f, yi = pts[i][1] * scale + 1.5f;
            const float xj = pts[j][0] * scale + 1.5f, yj = pts[j][1] * scale + 1.5f;
            if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi)
                in = !in;
        }
        return in;
    };
    const auto edge = [&](float x, float y) {
        float best = 1e9f;
        for (int i = 0, j = N - 1; i < N; j = i++) {
            const float ax = pts[j][0] * scale + 1.5f, ay = pts[j][1] * scale + 1.5f;
            const float bx = pts[i][0] * scale + 1.5f, by = pts[i][1] * scale + 1.5f;
            const float vx = bx - ax, vy = by - ay;
            const float t = std::clamp(((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy), 0.f, 1.f);
            const float dx = x - (ax + vx * t), dy = y - (ay + vy * t);
            best = std::min(best, dx * dx + dy * dy);
        }
        return std::sqrt(best);
    };
    for (int y = 0; y < img.height; y++)
        for (int x = 0; x < img.width; x++) {
            float white = 0, dark = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    const float fx = x + (sx + 0.5f) / 4.f, fy = y + (sy + 0.5f) / 4.f;
                    const float e = edge(fx, fy);
                    if (e < 1.3f)
                        dark += 1;
                    else if (inside(fx, fy))
                        white += 1;
                }
            const float a = (white + dark) / 16.f;
            const uint32_t v = static_cast<uint32_t>(255.f * white / 16.f);
            img.pixels[static_cast<size_t>(y) * img.width + x] = v | (v << 8) | (v << 16) | (static_cast<uint32_t>(a * 255.f) << 24);
        }
    return img;
}

// --- icons (drawn, not pictures) -------------------------------------------------------------

enum class Icon { Logo, Search, Folder, Terminal, Settings, Computer, Drive, Usb, Program, File, Power, Pad, Mouse, Up, User, Package, Picture, Brush, Info,
                  Keyboard, Gauge, Apps, Download, Document, Music, Video, Desktop,
                  Back, Forward, Refresh, Cut, Copy, Paste, Rename, Trash, Plus, Sort, View, Notepad, Hex, Home, Chevron, Check, Save };

void arc(Canvas &c, float cx, float cy, float r, float from, float to, float t, Color col) {
    const int steps = 24;
    for (int i = 0; i < steps; i++) {
        const float a0 = from + (to - from) * i / steps, a1 = from + (to - from) * (i + 1) / steps;
        c.line(cx + std::cos(a0) * r, cy + std::sin(a0) * r, cx + std::cos(a1) * r, cy + std::sin(a1) * r, t, col);
    }
}

void draw_icon(Canvas &c, Icon icon, float cx, float cy, float s) {
    const int x = static_cast<int>(cx - s / 2), y = static_cast<int>(cy - s / 2), is = static_cast<int>(s);
    switch (icon) {
    case Icon::Logo: {  // WinePS4's wine glass
        const Color glass = rgb(0xe9e6f2), wine = rgb(0xc8334f), wine_top = rgb(0xe0566f);
        c.fill_round_rect(x + is * 18 / 100, y + is * 4 / 100, is * 64 / 100, is * 52 / 100, is * 22 / 100, glass);
        c.fill_round_rect(x + is * 22 / 100, y + is * 22 / 100, is * 56 / 100, is * 31 / 100, is * 18 / 100, wine);
        c.fill_rect(x + is * 22 / 100, y + is * 22 / 100, is * 56 / 100, is * 5 / 100, wine_top);
        c.fill_rect(x + is * 46 / 100, y + is * 54 / 100, is * 8 / 100, is * 30 / 100, glass);
        c.fill_round_rect(x + is * 26 / 100, y + is * 84 / 100, is * 48 / 100, is * 10 / 100, is * 5 / 100, glass);
        break;
    }
    case Icon::Search:
        c.ring(cx - s * 0.08f, cy - s * 0.08f, s * 0.27f, s * 0.09f, TEXT);
        c.line(cx + s * 0.13f, cy + s * 0.13f, cx + s * 0.36f, cy + s * 0.36f, s * 0.1f, TEXT);
        break;
    case Icon::Folder:
        c.fill_round_rect(x + is * 6 / 100, y + is * 16 / 100, is * 40 / 100, is * 20 / 100, is * 6 / 100, rgb(0xd29a25));
        c.fill_round_rect(x + is * 6 / 100, y + is * 24 / 100, is * 88 / 100, is * 62 / 100, is * 8 / 100, rgb(0xf2c14b));
        c.fill_rect(x + is * 6 / 100, y + is * 34 / 100, is * 88 / 100, is * 3 / 100, rgb(0xe3ad34));
        break;
    case Icon::Terminal:
        c.fill_round_rect(x + is * 6 / 100, y + is * 12 / 100, is * 88 / 100, is * 76 / 100, is * 10 / 100, rgb(0x4a4a4a));
        c.fill_round_rect(x + is * 9 / 100, y + is * 15 / 100, is * 82 / 100, is * 70 / 100, is * 8 / 100, rgb(0x161616));
        c.line(cx - s * 0.25f, cy - s * 0.12f, cx - s * 0.08f, cy + s * 0.02f, s * 0.07f, TEXT);
        c.line(cx - s * 0.08f, cy + s * 0.02f, cx - s * 0.25f, cy + s * 0.16f, s * 0.07f, TEXT);
        c.line(cx + s * 0.0f, cy + s * 0.18f, cx + s * 0.24f, cy + s * 0.18f, s * 0.07f, ACCENT);
        break;
    case Icon::Settings: {
        const Color col = rgb(0xb8bcc4);
        for (int i = 0; i < 8; i++) {
            const float a = i * 3.14159265f / 4.f;
            c.line(cx + std::cos(a) * s * 0.22f, cy + std::sin(a) * s * 0.22f, cx + std::cos(a) * s * 0.42f,
                   cy + std::sin(a) * s * 0.42f, s * 0.13f, col);
        }
        c.fill_circle(cx, cy, s * 0.31f, col);
        c.fill_circle(cx, cy, s * 0.13f, ICON_HOLE);
        break;
    }
    case Icon::Computer:
        c.fill_round_rect(x + is * 6 / 100, y + is * 12 / 100, is * 88 / 100, is * 58 / 100, is * 7 / 100, rgb(0x9aa4b2));
        c.fill_round_rect(x + is * 10 / 100, y + is * 16 / 100, is * 80 / 100, is * 50 / 100, is * 4 / 100, rgb(0x2f7fd6));
        c.fill_rect(x + is * 44 / 100, y + is * 70 / 100, is * 12 / 100, is * 12 / 100, rgb(0x9aa4b2));
        c.fill_round_rect(x + is * 28 / 100, y + is * 82 / 100, is * 44 / 100, is * 8 / 100, is * 4 / 100, rgb(0x9aa4b2));
        break;
    case Icon::Drive:
        c.fill_round_rect(x + is * 6 / 100, y + is * 30 / 100, is * 88 / 100, is * 42 / 100, is * 8 / 100, rgb(0x9aa4b2));
        c.fill_round_rect(x + is * 10 / 100, y + is * 34 / 100, is * 80 / 100, is * 22 / 100, is * 5 / 100, rgb(0xc9d0da));
        c.fill_rect(x + is * 66 / 100, y + is * 60 / 100, is * 18 / 100, is * 5 / 100, rgb(0x52d16b));
        break;
    case Icon::Usb:
        c.fill_round_rect(x + is * 26 / 100, y + is * 30 / 100, is * 48 / 100, is * 62 / 100, is * 8 / 100, rgb(0x6f7b8c));
        c.fill_rect(x + is * 34 / 100, y + is * 8 / 100, is * 32 / 100, is * 24 / 100, rgb(0xc9d0da));
        c.fill_rect(x + is * 40 / 100, y + is * 14 / 100, is * 6 / 100, is * 6 / 100, rgb(0x6f7b8c));
        c.fill_rect(x + is * 54 / 100, y + is * 14 / 100, is * 6 / 100, is * 6 / 100, rgb(0x6f7b8c));
        break;
    case Icon::Program:
        c.fill_round_rect(x + is * 8 / 100, y + is * 14 / 100, is * 84 / 100, is * 72 / 100, is * 8 / 100, rgb(0xdfe6ef));
        c.fill_round_rect(x + is * 8 / 100, y + is * 14 / 100, is * 84 / 100, is * 18 / 100, is * 8 / 100, rgb(0x3b8ee8));
        c.fill_rect(x + is * 8 / 100, y + is * 24 / 100, is * 84 / 100, is * 8 / 100, rgb(0x3b8ee8));
        c.fill_rect(x + is * 18 / 100, y + is * 44 / 100, is * 40 / 100, is * 6 / 100, rgb(0x9aa4b2));
        c.fill_rect(x + is * 18 / 100, y + is * 58 / 100, is * 56 / 100, is * 6 / 100, rgb(0x9aa4b2));
        break;
    case Icon::Picture:  // a framed landscape
        c.fill_round_rect(x + is * 8 / 100, y + is * 16 / 100, is * 84 / 100, is * 68 / 100, is * 8 / 100, rgb(0x5fa8e8));
        c.fill_circle(x + is * 68 / 100, y + is * 34 / 100, is * 8 / 100, rgb(0xffe08a));
        c.line(x + is * 14 / 100, y + is * 76 / 100, x + is * 40 / 100, y + is * 44 / 100, is * 10 / 100, rgb(0x3d8a4f));
        c.line(x + is * 40 / 100, y + is * 44 / 100, x + is * 58 / 100, y + is * 66 / 100, is * 10 / 100, rgb(0x3d8a4f));
        c.line(x + is * 52 / 100, y + is * 72 / 100, x + is * 70 / 100, y + is * 54 / 100, is * 10 / 100, rgb(0x2f6e3e));
        c.line(x + is * 70 / 100, y + is * 54 / 100, x + is * 86 / 100, y + is * 74 / 100, is * 10 / 100, rgb(0x2f6e3e));
        break;
    case Icon::Brush:  // a brush over a palette
        c.fill_circle(cx - s * 0.06f, cy + s * 0.04f, s * 0.36f, rgb(0xe8c48a));
        c.fill_circle(cx - s * 0.22f, cy - s * 0.06f, s * 0.07f, rgb(0xd13438));
        c.fill_circle(cx - s * 0.05f, cy - s * 0.18f, s * 0.07f, rgb(0x0063b1));
        c.fill_circle(cx + s * 0.12f, cy - s * 0.08f, s * 0.07f, rgb(0x10893e));
        c.line(cx + s * 0.02f, cy + s * 0.30f, cx + s * 0.38f, cy - s * 0.34f, s * 0.08f, rgb(0x7a5230));
        break;
    case Icon::Info:
        c.ring(cx, cy, s * 0.36f, s * 0.07f, TEXT);
        c.fill_circle(cx, cy - s * 0.16f, s * 0.05f, TEXT);
        c.line(cx, cy - s * 0.04f, cx, cy + s * 0.2f, s * 0.08f, TEXT);
        break;
    case Icon::File:
        c.fill_round_rect(x + is * 20 / 100, y + is * 8 / 100, is * 60 / 100, is * 84 / 100, is * 6 / 100, rgb(0xd5dbe4));
        c.fill_rect(x + is * 30 / 100, y + is * 36 / 100, is * 40 / 100, is * 5 / 100, rgb(0x8f99a8));
        c.fill_rect(x + is * 30 / 100, y + is * 50 / 100, is * 40 / 100, is * 5 / 100, rgb(0x8f99a8));
        c.fill_rect(x + is * 30 / 100, y + is * 64 / 100, is * 26 / 100, is * 5 / 100, rgb(0x8f99a8));
        break;
    case Icon::Package:
        c.fill_round_rect(x + is * 12 / 100, y + is * 22 / 100, is * 76 / 100, is * 64 / 100, is * 8 / 100, rgb(0xb98a52));
        c.fill_rect(x + is * 12 / 100, y + is * 40 / 100, is * 76 / 100, is * 6 / 100, rgb(0x8f6638));
        c.fill_rect(x + is * 44 / 100, y + is * 22 / 100, is * 12 / 100, is * 64 / 100, rgb(0xd9b07a));
        break;
    case Icon::Power:
        arc(c, cx, cy + s * 0.04f, s * 0.30f, -1.05f, 4.19f, s * 0.09f, TEXT);
        c.line(cx, cy - s * 0.36f, cx, cy - s * 0.02f, s * 0.09f, TEXT);
        break;
    case Icon::Pad:
        c.fill_round_rect(x + is * 8 / 100, y + is * 28 / 100, is * 84 / 100, is * 44 / 100, is * 20 / 100, TEXT2);
        c.fill_circle(cx - s * 0.2f, cy, s * 0.07f, ICON_HOLE);
        c.fill_circle(cx + s * 0.2f, cy, s * 0.07f, ICON_HOLE);
        break;
    case Icon::Mouse:
        c.fill_round_rect(x + is * 28 / 100, y + is * 10 / 100, is * 44 / 100, is * 80 / 100, is * 22 / 100, TEXT2);
        c.fill_rect(x + is * 49 / 100, y + is * 14 / 100, is * 3 / 100, is * 22 / 100, ICON_HOLE);
        break;
    case Icon::Up:
        c.line(cx, cy - s * 0.3f, cx, cy + s * 0.3f, s * 0.09f, TEXT);
        c.line(cx, cy - s * 0.3f, cx - s * 0.24f, cy - s * 0.06f, s * 0.09f, TEXT);
        c.line(cx, cy - s * 0.3f, cx + s * 0.24f, cy - s * 0.06f, s * 0.09f, TEXT);
        break;
    case Icon::User:
        c.fill_circle(cx, cy, s * 0.5f, rgb(0x5a6170));
        c.fill_circle(cx, cy - s * 0.12f, s * 0.17f, TEXT2);
        c.fill_round_rect(x + is * 24 / 100, y + is * 58 / 100, is * 52 / 100, is * 28 / 100, is * 14 / 100, TEXT2);
        break;
    case Icon::Keyboard:  // a keyboard: three rows of keys and a space bar
        c.fill_round_rect(x + is * 4 / 100, y + is * 24 / 100, is * 92 / 100, is * 54 / 100, is * 9 / 100, TEXT2);
        for (int row = 0; row < 3; row++)
            for (int k = 0; k < 6; k++)
                c.fill_rect(x + is * (12 + k * 13) / 100, y + is * (32 + row * 11) / 100, is * 8 / 100, is * 6 / 100, ICON_HOLE);
        c.fill_rect(x + is * 28 / 100, y + is * 66 / 100, is * 44 / 100, is * 5 / 100, ICON_HOLE);
        break;
    case Icon::Gauge:  // Task Manager: a graph in a frame
        c.fill_round_rect(x + is * 8 / 100, y + is * 12 / 100, is * 84 / 100, is * 76 / 100, is * 10 / 100, rgb(0x2f7fd6));
        c.fill_round_rect(x + is * 13 / 100, y + is * 17 / 100, is * 74 / 100, is * 66 / 100, is * 6 / 100, rgb(0x0f2b4a));
        c.line(cx - s * 0.30f, cy + s * 0.18f, cx - s * 0.12f, cy - s * 0.02f, s * 0.07f, rgb(0x52d1ff));
        c.line(cx - s * 0.12f, cy - s * 0.02f, cx + s * 0.04f, cy + s * 0.12f, s * 0.07f, rgb(0x52d1ff));
        c.line(cx + s * 0.04f, cy + s * 0.12f, cx + s * 0.30f, cy - s * 0.22f, s * 0.07f, rgb(0x52d1ff));
        break;
    case Icon::Apps:  // four tiles
        for (int k = 0; k < 4; k++)
            c.fill_round_rect(x + is * (12 + (k % 2) * 40) / 100, y + is * (12 + (k / 2) * 40) / 100, is * 34 / 100, is * 34 / 100,
                              is * 7 / 100, k == 3 ? ACCENT : TEXT2);
        break;
    case Icon::Download:  // an arrow down onto a tray
        c.line(cx, cy - s * 0.34f, cx, cy + s * 0.14f, s * 0.1f, ACCENT);
        c.line(cx, cy + s * 0.14f, cx - s * 0.2f, cy - s * 0.06f, s * 0.1f, ACCENT);
        c.line(cx, cy + s * 0.14f, cx + s * 0.2f, cy - s * 0.06f, s * 0.1f, ACCENT);
        c.fill_round_rect(x + is * 14 / 100, y + is * 78 / 100, is * 72 / 100, is * 9 / 100, is * 4 / 100, TEXT2);
        break;
    case Icon::Document:  // a page with lines, its corner folded
        c.fill_round_rect(x + is * 20 / 100, y + is * 8 / 100, is * 60 / 100, is * 84 / 100, is * 6 / 100, rgb(0x4f8fe8));
        for (int k = 0; k < 3; k++)
            c.fill_rect(x + is * 30 / 100, y + is * (40 + k * 14) / 100, is * 40 / 100, is * 5 / 100, rgb(0xdbe8fb));
        break;
    case Icon::Music:  // a note
        c.fill_circle(cx - s * 0.14f, cy + s * 0.22f, s * 0.14f, rgb(0xe8508a));
        c.line(cx - s * 0.01f, cy + s * 0.22f, cx - s * 0.01f, cy - s * 0.34f, s * 0.08f, rgb(0xe8508a));
        c.line(cx - s * 0.01f, cy - s * 0.34f, cx + s * 0.26f, cy - s * 0.22f, s * 0.08f, rgb(0xe8508a));
        break;
    case Icon::Video:  // a film frame with a play mark
        c.fill_round_rect(x + is * 8 / 100, y + is * 18 / 100, is * 84 / 100, is * 64 / 100, is * 10 / 100, rgb(0x8a5cd6));
        c.line(cx - s * 0.08f, cy - s * 0.16f, cx - s * 0.08f, cy + s * 0.16f, s * 0.07f, rgb(0xffffff));
        c.line(cx - s * 0.08f, cy - s * 0.16f, cx + s * 0.16f, cy, s * 0.07f, rgb(0xffffff));
        c.line(cx - s * 0.08f, cy + s * 0.16f, cx + s * 0.16f, cy, s * 0.07f, rgb(0xffffff));
        break;
    case Icon::Desktop:  // a screen with a window on it
        c.fill_round_rect(x + is * 6 / 100, y + is * 14 / 100, is * 88 / 100, is * 60 / 100, is * 7 / 100, rgb(0x2f9fd6));
        c.fill_round_rect(x + is * 18 / 100, y + is * 26 / 100, is * 40 / 100, is * 28 / 100, is * 4 / 100, rgb(0xe8f4fb));
        c.fill_round_rect(x + is * 28 / 100, y + is * 80 / 100, is * 44 / 100, is * 8 / 100, is * 4 / 100, rgb(0x9aa4b2));
        break;
    // Files' and the editors' buttons: line drawings in the text colour, as Windows 11's
    case Icon::Back:
    case Icon::Forward: {
        const float d = icon == Icon::Back ? -1.f : 1.f;
        c.line(cx - s * 0.3f * d, cy, cx + s * 0.3f * d, cy, s * 0.08f, TEXT);
        c.line(cx + s * 0.3f * d, cy, cx + s * 0.06f * d, cy - s * 0.24f, s * 0.08f, TEXT);
        c.line(cx + s * 0.3f * d, cy, cx + s * 0.06f * d, cy + s * 0.24f, s * 0.08f, TEXT);
        break;
    }
    case Icon::Refresh:
        arc(c, cx, cy, s * 0.28f, -0.4f, 4.4f, s * 0.08f, TEXT);
        c.line(cx + s * 0.26f, cy - s * 0.1f, cx + s * 0.32f, cy - s * 0.34f, s * 0.08f, TEXT);
        c.line(cx + s * 0.26f, cy - s * 0.1f, cx + s * 0.04f, cy - s * 0.16f, s * 0.08f, TEXT);
        break;
    case Icon::Cut:  // scissors
        c.ring(cx - s * 0.17f, cy + s * 0.22f, s * 0.12f, s * 0.06f, TEXT);
        c.ring(cx + s * 0.17f, cy + s * 0.22f, s * 0.12f, s * 0.06f, TEXT);
        c.line(cx - s * 0.1f, cy + s * 0.12f, cx + s * 0.16f, cy - s * 0.38f, s * 0.06f, TEXT);
        c.line(cx + s * 0.1f, cy + s * 0.12f, cx - s * 0.16f, cy - s * 0.38f, s * 0.06f, TEXT);
        break;
    case Icon::Copy:  // two pages
        c.fill_round_rect(x + is * 30 / 100, y + is * 8 / 100, is * 52 / 100, is * 62 / 100, is * 8 / 100, TEXT);
        c.fill_round_rect(x + is * 35 / 100, y + is * 13 / 100, is * 42 / 100, is * 52 / 100, is * 5 / 100, ICON_HOLE);
        c.fill_round_rect(x + is * 14 / 100, y + is * 28 / 100, is * 52 / 100, is * 62 / 100, is * 8 / 100, TEXT);
        c.fill_round_rect(x + is * 19 / 100, y + is * 33 / 100, is * 42 / 100, is * 52 / 100, is * 5 / 100, ICON_HOLE);
        break;
    case Icon::Paste:  // a clipboard
        c.fill_round_rect(x + is * 16 / 100, y + is * 14 / 100, is * 68 / 100, is * 78 / 100, is * 8 / 100, TEXT);
        c.fill_round_rect(x + is * 21 / 100, y + is * 19 / 100, is * 58 / 100, is * 68 / 100, is * 5 / 100, ICON_HOLE);
        c.fill_round_rect(x + is * 34 / 100, y + is * 6 / 100, is * 32 / 100, is * 16 / 100, is * 5 / 100, TEXT);
        break;
    case Icon::Rename:  // a text box with a cursor
        c.fill_round_rect(x + is * 6 / 100, y + is * 30 / 100, is * 88 / 100, is * 40 / 100, is * 8 / 100, TEXT);
        c.fill_round_rect(x + is * 11 / 100, y + is * 35 / 100, is * 78 / 100, is * 30 / 100, is * 5 / 100, ICON_HOLE);
        c.line(cx + s * 0.12f, cy - s * 0.34f, cx + s * 0.12f, cy + s * 0.34f, s * 0.06f, TEXT);
        c.fill_rect(x + is * 20 / 100, y + is * 47 / 100, is * 22 / 100, is * 6 / 100, TEXT);
        break;
    case Icon::Trash:
        c.fill_round_rect(x + is * 14 / 100, y + is * 18 / 100, is * 72 / 100, is * 8 / 100, is * 4 / 100, TEXT);
        c.fill_round_rect(x + is * 38 / 100, y + is * 8 / 100, is * 24 / 100, is * 12 / 100, is * 4 / 100, TEXT);
        c.fill_round_rect(x + is * 22 / 100, y + is * 30 / 100, is * 56 / 100, is * 62 / 100, is * 8 / 100, TEXT);
        c.fill_round_rect(x + is * 27 / 100, y + is * 30 / 100, is * 46 / 100, is * 56 / 100, is * 5 / 100, ICON_HOLE);
        c.fill_rect(x + is * 40 / 100, y + is * 40 / 100, is * 5 / 100, is * 38 / 100, TEXT);
        c.fill_rect(x + is * 55 / 100, y + is * 40 / 100, is * 5 / 100, is * 38 / 100, TEXT);
        break;
    case Icon::Plus:
        c.line(cx - s * 0.3f, cy, cx + s * 0.3f, cy, s * 0.09f, ACCENT);
        c.line(cx, cy - s * 0.3f, cx, cy + s * 0.3f, s * 0.09f, ACCENT);
        break;
    case Icon::Sort:  // arrows up and down
        c.line(cx - s * 0.16f, cy - s * 0.32f, cx - s * 0.16f, cy + s * 0.32f, s * 0.07f, TEXT);
        c.line(cx - s * 0.16f, cy - s * 0.32f, cx - s * 0.32f, cy - s * 0.14f, s * 0.07f, TEXT);
        c.line(cx + s * 0.16f, cy - s * 0.32f, cx + s * 0.16f, cy + s * 0.32f, s * 0.07f, TEXT);
        c.line(cx + s * 0.16f, cy + s * 0.32f, cx + s * 0.32f, cy + s * 0.14f, s * 0.07f, TEXT);
        break;
    case Icon::View:  // lines of a list
        for (int k = 0; k < 3; k++) {
            c.fill_rect(x + is * 10 / 100, y + is * (22 + k * 22) / 100, is * 12 / 100, is * 9 / 100, TEXT);
            c.fill_rect(x + is * 30 / 100, y + is * (22 + k * 22) / 100, is * 60 / 100, is * 9 / 100, TEXT);
        }
        break;
    case Icon::Notepad:  // a notepad: a page with lines and a binding along the top
        c.fill_round_rect(x + is * 18 / 100, y + is * 10 / 100, is * 64 / 100, is * 82 / 100, is * 7 / 100, rgb(0xf4f6f9));
        c.fill_round_rect(x + is * 18 / 100, y + is * 10 / 100, is * 64 / 100, is * 14 / 100, is * 7 / 100, rgb(0x3b8ee8));
        for (int k = 0; k < 4; k++)
            c.fill_rect(x + is * 28 / 100, y + is * (36 + k * 13) / 100, is * 44 / 100, is * 4 / 100, rgb(0x8f99a8));
        break;
    case Icon::Hex:  // bytes: rows of digit blocks
        c.fill_round_rect(x + is * 8 / 100, y + is * 14 / 100, is * 84 / 100, is * 72 / 100, is * 8 / 100, rgb(0x2e3440));
        for (int row = 0; row < 3; row++)
            for (int k = 0; k < 3; k++)
                c.fill_rect(x + is * (16 + k * 24) / 100, y + is * (26 + row * 18) / 100, is * 16 / 100, is * 9 / 100,
                            k == 2 ? rgb(0x88c0d0) : rgb(0xa3be8c));
        break;
    case Icon::Home:  // a house
        c.line(cx - s * 0.36f, cy - s * 0.02f, cx, cy - s * 0.34f, s * 0.08f, TEXT);
        c.line(cx, cy - s * 0.34f, cx + s * 0.36f, cy - s * 0.02f, s * 0.08f, TEXT);
        c.fill_round_rect(x + is * 24 / 100, y + is * 44 / 100, is * 52 / 100, is * 44 / 100, is * 5 / 100, TEXT);
        c.fill_rect(x + is * 44 / 100, y + is * 62 / 100, is * 12 / 100, is * 26 / 100, ICON_HOLE);
        break;
    case Icon::Chevron:  // >
        c.line(cx - s * 0.12f, cy - s * 0.28f, cx + s * 0.14f, cy, s * 0.09f, TEXT2);
        c.line(cx + s * 0.14f, cy, cx - s * 0.12f, cy + s * 0.28f, s * 0.09f, TEXT2);
        break;
    case Icon::Check:
        c.line(cx - s * 0.3f, cy, cx - s * 0.08f, cy + s * 0.24f, s * 0.11f, ACCENT_TEXT);
        c.line(cx - s * 0.08f, cy + s * 0.24f, cx + s * 0.32f, cy - s * 0.24f, s * 0.11f, ACCENT_TEXT);
        break;
    case Icon::Save:  // a disk
        c.fill_round_rect(x + is * 12 / 100, y + is * 12 / 100, is * 76 / 100, is * 76 / 100, is * 8 / 100, TEXT);
        c.fill_round_rect(x + is * 18 / 100, y + is * 18 / 100, is * 64 / 100, is * 64 / 100, is * 5 / 100, ICON_HOLE);
        c.fill_rect(x + is * 28 / 100, y + is * 18 / 100, is * 40 / 100, is * 22 / 100, TEXT);
        c.fill_round_rect(x + is * 26 / 100, y + is * 54 / 100, is * 48 / 100, is * 28 / 100, is * 4 / 100, TEXT);
        break;
    }
}

// --- files ----------------------------------------------------------------------------------

struct Entry {
    std::string name;
    std::string path;  // the location's root ("" in the list of places)
    bool dir = false;
    long long size = -1;
    std::time_t modified = 0;
    Icon icon = Icon::File;
    std::string note;  // a drive's free space; in the Recycle Bin, where it was
};

// Deleted files wait here until the Recycle Bin is emptied (as on Windows); see "the Recycle Bin"
const char *const RECYCLE_DIR = "/data/WinePS4/Recycle Bin";

// The Windows user's own folders (C:\users\ps4\...), where programs save: browsers' downloads
std::string user_folder(const char *name) {
    const char *user = std::getenv("USER");
    return std::string(C_DRIVE) + "/users/" + (user ? user : "ps4") + "/" + name;
}

bool is_text_name(const std::string &name) {
    static const char *const exts[] = {".txt", ".ini", ".cfg", ".conf", ".log", ".xml", ".json", ".md", ".bat", ".cmd", ".reg",
                                       ".csv", ".yml", ".yaml", ".lua", ".py", ".js", ".c", ".h", ".cpp", ".hpp", ".sh", ".inf",
                                       ".vdf", ".nfo", ".htm", ".html", ".css", ".toml", ".properties", ".sfo.txt", ".gitignore"};
    const std::string l = lower(name);
    return std::any_of(std::begin(exts), std::end(exts), [&](const char *e) { return ends_with(l, e); });
}

Icon icon_for(const std::string &name, bool dir) {
    const std::string l = lower(name);
    if (dir)
        return Icon::Folder;
    if (ends_with(l, ".exe") || ends_with(l, ".msi") || ends_with(l, ".bat") || ends_with(l, ".cmd") || ends_with(l, ".lnk"))
        return Icon::Program;
    if (is_picture_name(name))
        return Icon::Picture;
    if (ends_with(l, ".mp3") || ends_with(l, ".wav") || ends_with(l, ".ogg") || ends_with(l, ".flac") || ends_with(l, ".at9"))
        return Icon::Music;
    if (ends_with(l, ".mp4") || ends_with(l, ".mkv") || ends_with(l, ".avi") || ends_with(l, ".webm"))
        return Icon::Video;
    if (ends_with(l, ".pkg") || ends_with(l, ".zip") || ends_with(l, ".7z") || ends_with(l, ".rar"))
        return Icon::Package;
    if (is_text_name(name))
        return Icon::Notepad;
    return Icon::File;
}

std::string gib(double bytes) {
    char s[32];
    std::snprintf(s, sizeof s, bytes >= 1e12 ? "%.1f TB" : "%.1f GB", bytes >= 1e12 ? bytes / 1099511627776.0 : bytes / 1073741824.0);
    return s;
}

// a drive's (or a folder's file system's) room: "12.3 GB free of 100 GB"
std::string space_note(const std::string &path) {
    struct statvfs fs{};
    if (statvfs(path.c_str(), &fs) != 0 || !fs.f_blocks)
        return {};
    const double unit = fs.f_frsize ? fs.f_frsize : fs.f_bsize;
    return gib(unit * fs.f_bavail) + " free of " + gib(unit * fs.f_blocks);
}

// Quick access: the Windows user's folders, where programs save
std::vector<Entry> quick_access() {
    std::vector<Entry> list;
    const std::pair<const char *, Icon> mine[] = {{"Desktop", Icon::Desktop}, {"Downloads", Icon::Download},
                                                  {"Documents", Icon::Document}, {"Pictures", Icon::Picture},
                                                  {"Music", Icon::Music}, {"Videos", Icon::Video}};
    for (const auto &[name, icon] : mine)
        if (is_dir(user_folder(name)))
            list.push_back({name, user_folder(name), true, -1, 0, icon});
    return list;
}

// This PS4: Windows' C: drive, the console's whole file system and its own folders, USB drives
std::vector<Entry> find_drives() {
    std::vector<Entry> list;
    list.push_back({"Local Disk (C:)", C_DRIVE, true, -1, 0, Icon::Drive});
    list.push_back({"PS4 (/)", "/", true, -1, 0, Icon::Computer});
    for (int i = 0; i < 8; i++) {
        const std::string usb = "/mnt/usb" + std::to_string(i);
        if (is_dir(usb))
            list.push_back({"USB drive " + std::to_string(i + 1), usb, true, -1, 0, Icon::Usb});
    }
    const struct { const char *name, *path; Icon icon; } own[] = {
        {"Data (/data)", "/data", Icon::Drive},
        {"Games and apps (/user/app)", "/user/app", Icon::Apps},
        {"Saved data (/user/home)", "/user/home", Icon::User},
        {"Captures (/user/av_contents)", "/user/av_contents", Icon::Video},
        {"System (/system)", "/system", Icon::Settings},
        {"WinePS4 (/app0)", "/app0", Icon::Package},
    };
    for (const auto &o : own)
        if (is_dir(o.path))
            list.push_back({o.name, o.path, true, -1, 0, o.icon});
    for (Entry &e : list)
        if (e.icon == Icon::Drive || e.icon == Icon::Usb || e.icon == Icon::Computer)
            e.note = space_note(e.path);
    return list;
}

// (the USB drives looked at again every 2 s, not every frame)
const std::vector<Entry> &drives() {
    static std::vector<Entry> list;
    static double when = -10;
    const double t = now_seconds();
    if (t - when > 2) {
        list = find_drives();
        when = t;
    }
    return list;
}

const std::vector<Entry> &quick() {
    static std::vector<Entry> list;
    static double when = -10;
    const double t = now_seconds();
    if (t - when > 2) {
        list = quick_access();
        when = t;
    }
    return list;
}

// The navigation pane's places, top to bottom: Home, Quick access, the Recycle Bin, This PS4's drives
std::vector<Entry> places() {
    std::vector<Entry> list{{"This PS4", "", true, -1, 0, Icon::Computer}};
    for (const Entry &e : quick())
        list.push_back(e);
    list.push_back({"Recycle Bin", RECYCLE_DIR, true, -1, 0, Icon::Trash});
    for (const Entry &e : drives())
        list.push_back(e);
    return list;
}

// where the Recycle Bin's entries were: "name in the bin" -> "where it was"
std::map<std::string, std::string> bin_origins();

std::vector<Entry> list_dir(const std::string &path) {
    std::vector<Entry> list;
    if (path.empty()) {  // Home: Quick access, then the drives
        for (const Entry &e : quick())
            list.push_back(e);
        for (const Entry &e : drives())
            list.push_back(e);
        return list;
    }
    DIR *dir = opendir(path.c_str());
    if (!dir)
        return list;
    const bool bin = path == RECYCLE_DIR;
    const auto origins = bin ? bin_origins() : std::map<std::string, std::string>{};
    while (dirent *e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name == "." || name == ".." || (bin && name == ".index"))
            continue;
        Entry entry;
        entry.name = name;
        entry.path = path == "/" ? "/" + name : path + "/" + name;
        struct stat st{};
        if (stat(entry.path.c_str(), &st) == 0) {
            entry.dir = S_ISDIR(st.st_mode);
            entry.size = entry.dir ? -1 : static_cast<long long>(st.st_size);
            entry.modified = st.st_mtime;
        }
        entry.icon = icon_for(name, entry.dir);
        if (bin) {
            auto it = origins.find(name);
            entry.note = it == origins.end() ? std::string() : it->second;
        }
        list.push_back(entry);
    }
    closedir(dir);
    return list;
}

std::string size_text(long long size) {
    if (size < 0)
        return "";
    char s[32];
    if (size < 1024)
        std::snprintf(s, sizeof s, "%lld bytes", size);
    else if (size < 1024 * 1024)
        std::snprintf(s, sizeof s, "%lld KB", (size + 1023) / 1024);
    else if (size < 1024ll * 1024 * 1024)
        std::snprintf(s, sizeof s, "%.1f MB", size / 1048576.0);
    else
        std::snprintf(s, sizeof s, "%.2f GB", size / 1073741824.0);
    return s;
}

std::string type_text(const Entry &e) {
    if (e.dir)
        return e.icon == Icon::Drive || e.icon == Icon::Usb || e.icon == Icon::Computer ? "Drive"
             : e.icon == Icon::Folder ? "File folder" : "System folder";
    const std::string l = lower(e.name);
    if (ends_with(l, ".exe"))
        return "Application";
    if (ends_with(l, ".msi"))
        return "Windows Installer";
    if (ends_with(l, ".lnk"))
        return "Shortcut";
    if (ends_with(l, ".dll"))
        return "Application extension";
    if (ends_with(l, ".txt"))
        return "Text Document";
    const size_t dot = e.name.find_last_of('.');
    if (dot == std::string::npos || dot == 0)
        return "File";
    std::string ext = e.name.substr(dot + 1);
    for (char &ch : ext)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return ext + " File";
}

std::string date_text(std::time_t t) {
    if (!t)
        return {};
    char when[32];
    std::tm local{};
    localtime_r(&t, &local);
    std::strftime(when, sizeof when, "%d/%m/%Y %H:%M", &local);
    return when;
}

// Files' order: folders first, then by name, date modified, type or size (as the header's columns)
enum SortBy { SORT_NAME, SORT_DATE, SORT_TYPE, SORT_SIZE };
void sort_entries(std::vector<Entry> &list, int by, bool down) {
    std::stable_sort(list.begin(), list.end(), [&](const Entry &a, const Entry &b) {
        if (a.dir != b.dir)
            return a.dir;
        int order = 0;
        if (by == SORT_DATE)
            order = a.modified < b.modified ? -1 : a.modified > b.modified;
        else if (by == SORT_TYPE)
            order = lower(type_text(a)).compare(lower(type_text(b)));
        else if (by == SORT_SIZE)
            order = a.size < b.size ? -1 : a.size > b.size;
        if (order == 0)
            order = lower(a.name).compare(lower(b.name));
        return down ? order > 0 : order < 0;
    });
}

// --- env.txt (Settings) and the recent programs ------------------------------------------------

std::vector<std::string> read_lines(const char *path) {
    std::vector<std::string> lines;
    if (FILE *f = std::fopen(path, "r")) {
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                s.pop_back();
            if (!s.empty())
                lines.push_back(s);
        }
        std::fclose(f);
    }
    return lines;
}

void write_lines(const char *path, const std::vector<std::string> &lines) {
    if (FILE *f = std::fopen(path, "w")) {
        for (const std::string &l : lines)
            std::fprintf(f, "%s\n", l.c_str());
        std::fclose(f);
    }
}

// (v01.65: the file's lines are kept for a second: it was opened and read at every call, for one switch once a frame
// of every full-screen game)
struct EnvLines {
    std::mutex lock;
    std::vector<std::string> lines;
    double read = -10;
};
EnvLines &env_lines = *new EnvLines;

std::string env_get(const char *key) {
    const std::string prefix = std::string(key) + "=";
    std::lock_guard lock(env_lines.lock);
    if (const double t = now_seconds(); t - env_lines.read > 1) {
        env_lines.lines = read_lines(ENV_FILE);
        env_lines.read = t;
    }
    for (const std::string &l : env_lines.lines)
        if (l.rfind(prefix, 0) == 0)
            return l.substr(prefix.size());
    return {};
}

void env_set(const char *key, const std::string &value) {
    const std::string prefix = std::string(key) + "=";
    std::vector<std::string> lines = read_lines(ENV_FILE), out;
    for (const std::string &l : lines)
        if (l.rfind(prefix, 0) != 0)
            out.push_back(l);
    if (!value.empty())
        out.push_back(prefix + value);
    write_lines(ENV_FILE, out);
    {
        std::lock_guard lock(env_lines.lock);
        env_lines.read = -10;
    }
    // (and in the desktop's own environment: programs it starts from now on have it, not only after a
    // restart of WinePS4; port/ps4_spawn_desk.c gives the live ones to programs other programs start)
    if (value.empty())
        unsetenv(key);
    else
        setenv(key, value.c_str(), 1);
}

struct Toggle {
    const char *title;
    const char *detail;
    const char *key;
    const char *on_value;  // "" for "on when the key is absent"
    const char *off_value;
};

const Toggle TOGGLES[] = {
    {"Library animations", "The Library's tiles, frame and pictures move and fade from one place to the next; off: they are there at once, as before v01.65", "WINEPS4_LIBRARY_MOTION", "", "0"},
    {"Covers from the internet", "The Library looks for a cover and a background for each game that has none here: its title (a Steam game's number) is sent to Steam's store, and to Wikipedia for a game Steam does not have; only while no program runs, kept in /data/WinePS4/covers/auto; off: nothing is asked for, as before v01.65", "WINEPS4_LIBRARY_ONLINE", "", "0"},
    {"Hang report", "Writes where Wine is stuck to hang.log when a program runs for 20 s and more", "WINEPS4_HANG_DUMP", "20", ""},
    {"Wine debug messages", "Exceptions, DLL loading and every stub's message in wine.log (WINEDEBUG=+seh,+loaddll)", "WINEDEBUG", "+seh,+loaddll", ""},
    {"Memory log", "Every mapping of WinePS4's memory layer in wine.log (slow)", "WINEPS4_VM_LOG", "1", ""},
    {"File read log", "Every 10 s, the files each program asks Wine for most and its reads on them (bytes asked and got, reads at the end of the file) in wine.log; applies to programs started after", "WINEPS4_FILE_READ_LOG", "1", ""},
    {"Budget log", "The PS4's budget for the app (open files, threads, memory) in wine.log, what holds files when they run out", "WINEPS4_FILES_LOG", "", "0"},
    {"Keyboard log", "How the USB keyboard's presses arrive and where they go, in wine.log (never which keys)", "WINEPS4_KEY_LOG", "", "0"},
    {"Socket option log", "The socket options the PS4's kernel refuses a program, each once, in wine.log", "WINEPS4_SOCKET_LOG", "", "0"},
    {"Vulkan log", "Programs' swapchains and frames a second (Vulkan, Direct3D through DXVK) in wine.log", "WINEPS4_VULKAN_LOG", "", "0"},
    {"Mouse log", "Every second the mouse moved, in wine.log: where it came from, its counts, the largest in one frame", "WINEPS4_MOUSE_LOG", "1", ""},
    {"Audio log", "Programs' sound streams in wine.log: their formats, and when one ran dry (the program wrote it late)", "WINEPS4_AUDIO_LOG", "", "0"},
    {"Thread profile", "Every 10 s in wine.log: each program's busiest threads, their CPU time and how often they ran, waited for a core, or slept and on what (the kernel's view, no signals); applies when WinePS4 starts again", "WINEPS4_THREAD_PROFILE", "1", ""},
    {"Code profile", "Every 10 s in wine.log: where each program's busiest threads run (the code they spend their time in: the program's, a DLL's, Wine's), from the kernel's profiling timer; applies to programs started after", "WINEPS4_CODE_PROFILE", "1", ""},
    {"Frame rate report", "Every 10 s in wine.log, for the program that shows frames: what a frame costs on its busiest threads (work, waits and on what, no core free), which code of the game, DXVK, Wine or the driver the time goes to, its calls into Wine, page faults and the GPU's time; costs a little of the CPU (each report says how much); applies to programs started after", "WINEPS4_FRAME_REPORT", "1", ""},
    {"Syscall profile", "Every 10 s in wine.log: the Windows calls each program crossed into Wine's Unix side for most, and how often (each crossing costs a 32-bit program two system calls on the PS4; what the 32-bit fast paths meet themselves isn't counted): what to make faster next; applies to programs started after", "WINEPS4_SYSCALL_PROFILE", "1", ""},
    {"Full-quality sound resampling", "Wine's own filter when DirectSound changes a sound's rate (GTA San Andreas' engines): smoother highs, but it took a whole PS4 core; off: straight interpolation; applies to programs started after", "WINEPS4_SOUND_FIR", "1", ""},
    {"Performance log", "Every 10 s in wine.log: each process's share of the CPU, the desktop's drawing time, free memory and who holds it", "WINEPS4_PERF_LOG", "", "0"},
    {"Freeze report", "When the desktop stands still for 6 s: where each thread of the app is (the kernel's view too), in hang.log", "WINEPS4_FREEZE_REPORT", "", "0"},
    {"Memory guard", "When the memory programs share is nearly gone, restarts a launcher's web window (Steam's) instead of the app standing still", "WINEPS4_MEMORY_GUARD", "", "0"},
    {"Crash trace", "A program that crashes ends at once with where (its module and calls) in wine.log; off: Wine's debugger comes up, two more of the PS4's 7 processes", "WINEPS4_CRASH_TRACE", "", "0"},
    {"Direct shared memory", "Tries programs' shared memory in the PS4's direct memory, not the 1 GiB all programs share (the PS4 refused it in v00.69); applies when WinePS4 starts again", "WINEPS4_SECTIONS_DIRECT", "1", ""},
    {"Threads take turns", "Programs' threads get Windows-like time slices (round robin): games' busy waits don't hold a core", "WINEPS4_THREADS_RR", "", "0"},
    {"GPU handover wait", "A GPU program started after another one ended waits 5 s and lets the PS4 finish resetting its compositor before it draws (Worms' game and GTA started twice broke the PS4's GPU)", "WINEPS4_GPU_WAIT", "", "0"},
    {"OpenGL buffer storage for 32-bit games", "Lets 32-bit games on Wine's own Direct3D keep GPU buffers mapped (the PS4's driver can't share that memory: Ultimate Spider-Man crashed); off: they map buffers the ordinary way", "WINEPS4_GL_BUFFER_STORAGE", "1", ""},
    {"Light OpenGL buffer maps for 32-bit games", "A 32-bit game's write-only buffer map copies only the parts it hands to the GPU, not the whole buffer both ways (Ultimate Spider-Man on Wine's own Direct3D drew one frame in 4 s without it)", "WINEPS4_GL_LITE_MAPS", "", "0"},
    {"Wine's Direct3D flushes on query tests", "When a game asks whether the GPU got through its work, Wine's own Direct3D sends it to the GPU first (Ultimate Spider-Man's loading screen drew one frame in 4 s without it)", "WINEPS4_WINED3D_FENCE_FLUSH", "", "0"},
    {"End a program that hangs the GPU", "When the GPU stops at a program's work for 2 s, the program is closed so the PS4 gets its GPU back (it used to stand still until it was restarted); off: it is left running", "RADV_PS4_HANG_END", "", "0"},
    {"All of the GPU's pixel units", "Games draw with all 8 of the PS4's render backends; off: with half of them, as before v01.52 (a test if a game's picture is wrong); applies to programs started after", "RADV_PS4_RASTER", "", "0"},
    {"Draws counted by the GPU", "Direct3D 12 and OpenGL games may let the GPU say how many draws to make; off: it is not offered (a test if a game's graphics freeze)", "RADV_PS4_DRAW_COUNT", "", "0"},
    {"Freed memory goes back", "Memory a program has freed goes back to the app while it runs, where its graphics can use it; off: it stays the program's until it ends, as before v01.53; applies to programs started after", "WINEPS4_VM_TRIM_MB", "", "0"},
    {"The last memory for programs too", "When a program would be told there is no memory left, it gets half of the 256 MB kept for the app's graphics first; off: it is told so at 256 MB, as before v01.65; applies to programs started after", "WINEPS4_DIRECT_LAST_MB", "", "256"},
    {"Memory from many pieces", "When the PS4's memory is in pieces, a program's new memory is put together from the short ones, and the long ones are left to its graphics; off: that is done only when no piece of 4 MB is left (v01.65). Off since v01.60: with it on, Windows' own programs were refused memory on a PS4; applies to programs started after", "WINEPS4_VM_PIECES", "1", ""},
    {"Graphics memory from many pieces", "A game's graphics memory no longer has to be one piece: when none is long enough, it is put together from several, and memory a game asks too much of at once is refused without waiting for the GPU (Granny Remake failed 80 times in a level, with 500 MB free); off: as up to v01.57; applies to programs started after", "RADV_PS4_PIECES", "", "0"},
    {"Shaders in one file", "A program's compiled shaders are kept together in one file too, and read in one go when it starts; off: from a small file each, whenever one is needed, which takes the disk seconds while a level loads; applies to programs started after", "WINEPS4_SHADER_PACK", "", "0"},
    {"Freed memory stays reserved", "The address space of memory a program gives back is never let go for a moment: in that moment another thread's memory could land there, and be lost; off: as before v01.57; applies to programs started after", "WINEPS4_VM_REPLACE", "", "0"},
    {"GPU hang trace", "Every game runs slower while this is on, and more so the more it draws: the GPU marks each draw, and finishes it before the next one (GPU hang trace waits for each draw). Only for a game that hangs the GPU: /data/Crema/gpu/gpu-hang.txt then shows the draw it stopped on, and /data/Crema/gpu/flight has what that draw used. Turn it off again once you have them", "RADV_PS4_TRACE", "1", ""},
    {"GPU flight recorder", "Games run many times slower while this is on (GTA IV in the city: 2 to 4 frames a second): all the GPU's work is written to /data/Crema/gpu/flight before the GPU does it, with the GPU hang trace's marks. Only for a game the PS4 closes (a GPU fault) before there is a gpu-hang.txt. Turn it off again right after", "RADV_PS4_FLIGHT", "1", ""},
    {"GPU hang trace waits for each draw", "With the GPU hang trace on, the GPU finishes each draw before it marks it, so a hang's report names the last draw that FINISHED (slower still); off: it marks each draw as it reaches it", "RADV_PS4_TRACE_WAIT", "", "0"},
    {"Safe pixel shader inputs", "A pixel shader that reads no interpolated value gets a barycentric pair as its required input, as the PS4's own compiler and older Mesa give it, not the line stipple one Mesa 26 tested only on newer AMD GPUs (Ultimate Spider-Man froze the GPU at a pass of such shaders); applies to programs started after", "RADV_PS4_SAFE_PS_INPUT", "", "0"},
    {"Primitive IDs only where read", "The GPU makes primitive IDs only for a pixel shader that reads them, and then with the PS4 Pro's safe input settings (DXVK's quickly linked shaders always asked for them: PROClient and Ultimate Spider-Man froze the Pro's GPU at such a draw); applies to programs started after", "RADV_PS4_PRIM_ID_SAFE", "", "0"},
    {"Compute texture uploads", "Use compute instead of drawing triangles for color texture uploads. Try this for GPU hangs during loading on PS4 Pro.", "RADV_PS4_COMPUTE_UPLOAD", "1", ""},
    {"Quick shader linking", "DXVK and Wine's own Direct3D draw with quickly linked shaders while the full ones are built (smooth); off: every new shader combination is built whole before its first draw (stutters, but never uses the quickly linked kind: a test if a game still freezes the GPU); applies to programs started after", "RADV_DEBUG", "", "nogpl"},
    {"Frames in shared memory", "A game's frames go to the desktop through memory both map: copied once, not through the socket (five copies of each 8 MiB frame before v01.10); off: through the socket; applies to programs started after", "WINEPS4_FRAMES_SHM", "", "0"},
    {"Full-screen games shown directly", "A full-screen game's frame goes from its memory straight onto the screen (one copy, not three) while nothing of the desktop is over it; off: through its window and the desktop's scene, as before v01.12", "WINEPS4_FRAMES_DIRECT", "", "0"},
    {"Low resolutions fill the screen", "A game that sets a lower display mode (800x600, 1280x720) or draws a smaller picture for the whole screen is made larger to fill it, its shape kept and the points between mixed; off: a lower mode is a small picture at the top left, as before v01.57; applies to programs started after", "WINEPS4_SCREEN_SCALE", "", "0"},
    {"Settings for known game engines", "Games made with Unreal Engine 4 or 5 or Unity are recognized, and start with what those engines need here: Direct3D 11, smaller thread stacks, fewer worker threads; a game's own settings page shows what it gets, has this switch for that game, and what you set there goes first; off: every game starts as on Windows, as before v01.57; applies to programs started after", "WINEPS4_ENGINE_DEFAULTS", "", "0"},
    {"Graphics settings for Unreal Engine games", "Games made with Unreal Engine 4 or 5 start with graphics settings the PS4 can keep up with, over the game's own menu: no bloom (one kind of it stopped the PS4's GPU), smaller shadow maps; Unreal Engine 5's also draw at two thirds of the resolution and without Lumen's light. A game's own settings page has this switch for that game; off: as the game has them; applies to games started after", "WINEPS4_ENGINE_GRAPHICS", "", "0"},
    {"Frames overlap", "A game goes on with its next frame while the GPU finishes the last one and it is copied to the desktop, and one that draws with VSync gives a frame for each refresh of the screen; off: each frame waits for the GPU and the copy, and nothing paces it but its own limit, as before v01.56; needs Frames in shared memory; applies to programs started after", "WINEPS4_FRAMES_OVERLAP", "", "0"},
    {"GDI pictures in shared memory", "What a program draws without Direct3D, Vulkan or OpenGL (GDI, DirectDraw, SDL's software drawing) goes to the desktop through the same memory; off: through the socket, a row at a time, as before v01.57; needs Frames in shared memory; applies to programs started after", "WINEPS4_GDI_SHM", "", "0"},
    {"Frame limit sleeps", "With a frame rate cap (DXVK's maxFrameRate), DXVK sleeps until a frame is due; off: it reads the clock in a loop for the last part of each frame (over a quarter of a core at 30 frames a second, two fifths at 60), as before v01.57; try off if capped frames come unevenly; applies to programs started after", "WINEPS4_LIMITER_SLEEP", "", "0"},
    {"Videos' pictures copied less", "A game's video pictures are decoded straight into its memory, and the memory of the last few is used again for the next ones; off: by way of a buffer of Wine's and new memory for each, as before v01.57; applies to programs started after", "WINEPS4_MEDIA_DIRECT", "", "0"},
    {"Frames sent apart","A game's frames go to the desktop from a thread of their own and it doesn't wait for the desktop (off: in its present, as before v00.85)", "WINEPS4_FRAMES_ASYNC", "", "0"},
    {"Touch pad moves a game's pointer", "While a game has the controller and shows a pointer (a menu that needs a mouse), a finger drawn across the touch pad moves it and Cross or the pad's press clicks; the first other button or stick, or six seconds, and they are the game's again; its pointer isn't drawn while only the controller is used; off: the touch pad is only the Back button, as before v01.56; applies at once", "WINEPS4_PAD_TOUCH", "", "0"},
    {"Controller log", "Who has the controllers in wine.log, a line at each change with its reason: the pointer, a program (as a controller or as keys and the mouse) or the quick menu, and a controller that stops answering; applies at once", "WINEPS4_PAD_LOG", "", "0"},
    {"USB mouse read directly", "The USB mouse's own reports (libSceUsbd) instead of the PS4's mouse library; applies when WinePS4 starts again. Closed other than by Power > Exit: plug the mouse in again for the PS4's menus", "WINEPS4_USB_MOUSE", "", "0"},
    {"Shared code test", "Tests whether programs' processes could share one copy of Windows' DLLs: each program, as it starts, maps the same 8 MiB of code from a file and from shared memory, runs it and says in wine.log what it cost its memory; applies when WinePS4 starts again", "WINEPS4_CODESHARE_PROBE", "1", ""},
    {"Fast waits", "Windows' events, mutexes and semaphores are kept in shared memory and every program changes and waits on them itself, not through Wine's server (as Proton's ntsync); off: every wait goes through wineserver, as before v01.09; applies when WinePS4 starts again", "WINEPS4_FAST_SYNC", "", "0"},
    {"Fast waits for 32-bit programs", "A 32-bit program's (GTA IV's) waits, SetEvent and ReleaseMutex that need no sleeping are done in wow64.dll itself, with no crossing into Wine's Unix side (two kernel calls each); off: every one crosses, as before v01.14; applies to programs started after", "WINEPS4_FAST_SYNC_32", "", "0"},
    {"Direct thread alerts", "A thread that waits for a lock of its own program sleeps on a word in memory, which nothing the program does to its handles can break; off: on an event, as before v01.57; applies to programs started after", "WINEPS4_ALERT_FUTEX", "", "0"},
    {"Threads stopped outside the heap", "A program's thread that is suspended or ended while it is in WinePS4's memory allocator or log goes on until it has left them, so that it doesn't keep their locks from the others; off: it stops at once, as before v01.57; applies to programs started after", "WINEPS4_HOLD_SIGNALS", "", "0"},
    {"Fast timer", "A program's QueryPerformanceCounter is read from the CPU's clock in its own code, with no crossing into Wine's Unix side (GTA IV reads it thousands of times a second, Unreal Engine 4 tens of thousands); off: every read crosses, as before v01.17 (64-bit programs: v01.57); for 32-bit programs it needs Fast waits for 32-bit programs; applies to programs started after", "WINEPS4_FAST_QPC", "", "0"},
    {"Fast yields for 32-bit programs", "A 32-bit program's Sleep(0) and SwitchToThread go straight to the kernel from wow64.dll, with no crossing; off: as before v01.17; needs Fast waits for 32-bit programs; applies to programs started after", "WINEPS4_FAST_YIELD", "", "0"},
    {"Fast waits: walk every wait", "The older, slower way: every SetEvent, ReleaseMutex and ReleaseSemaphore looks through all sleeping waits of all programs for those it wakes, and wakes them while it holds the table; off: only those that wait for it, as from v01.58; applies when WinePS4 starts again", "WINEPS4_SYNC_WALK", "1", ""},
    {"Fast waits: block signals","The older, slower way for fast waits' lock: every lock and unlock blocks the thread's signals (two system calls more each), as v01.09-v01.12; off: Wine's signals that come meanwhile wait until the unlock; applies when WinePS4 starts again", "WINEPS4_SYNC_SIGMASK", "1", ""},
    {"Vulkan call batching","A 32-bit program's drawing calls (DXVK's Direct3D 9-11) go to the GPU's driver in batches, not one crossing each: each crossing costs a 32-bit program two system calls on the PS4; off: one by one, as before v01.06, and Vulkan command thread and Vulkan descriptors made here are off too, in 64-bit programs as well; applies to programs started after", "WINEPS4_VK_BATCH", "", "0"},
    {"Public DNS for WinePS4's downloads", "When the PS4's own DNS does not find a server that WinePS4 itself downloads from (Windows components, Direct3D versions, updates), it is asked for at 1.1.1.1 and 8.8.8.8; programs' names are never asked for there; off: the download only says what went wrong", "WINEPS4_PUBLIC_DNS", "", "0"},
    {"Vulkan command thread", "A second thread hands DXVK's drawing calls to the GPU's driver while DXVK's own prepares the next ones: for Direct3D 9-11 games that wait for the CPU, if a core is free; where the two would only wait for each other it pauses for 10 s and says so in wine.log; off: one thread does both, as before v01.58; applies to programs started after", "WINEPS4_VK_THREAD", "", "0"},
    {"Vulkan descriptors made here", "A buffer's descriptor (four numbers, checked against the driver's own at the start) is written without calling the driver for each; off: the driver writes each, as before v01.58; applies to programs started after", "WINEPS4_VK_DESCRIPTORS", "", "0"},
    {"Vulkan batch log", "Every 10 s in wine.log: how many of a program's Vulkan calls went in batches or to the command thread, and which calls sent the batches or waited for the thread", "WINEPS4_VK_BATCH_LOG", "1", ""},
    {"Server request profile", "Every 10 s in wine.log: how many requests Wine's server (wineserver) handled, how much of a core they took, which requests took the most, how many waits had to wait, and which processes asked; applies when WinePS4 starts again", "WINEPS4_SERVER_PROFILE", "1", ""},
    {"32-bit call test","Measures what a 32-bit program's call into Wine costs (DXVK makes thousands a frame) and whether the PS4 allows the cheaper way Linux uses (an LDT selector), in wine.log as each program starts", "WINEPS4_CALL_PROBE", "1", ""},
    {"Main thread first", "A program's first thread, which runs a game's logic in most engines, gets a core before the program's other threads of the same Windows priority, and SetThreadPriority works on it; by itself for 64-bit games in light mode since v01.62; off: it takes its turn with them; applies to programs started after", "WINEPS4_MAIN_FIRST", "", "0"},
    {"Quick thread priorities", "A thread that changes its own priority (Unreal Engine 5's workers do around every task) does it without asking Wine's server; off: two requests each time, as before v01.58; applies to programs started after", "WINEPS4_QUICK_PRIORITY", "", "0"},
    {"Fast memory copies", "Copying and comparing memory in Windows' ntdll.dll and C runtimes, 16 bytes at a time with few branches; off: the slower functions as before v01.58; applies to programs started after", "WINEPS4_FAST_COPY", "", "0"},
    {"Threads wait less for messages", "A program that looks for Windows messages once a frame no longer gives its core away each time it finds none; only one that looks again and again without a pause does; off (as before v01.65): every empty look gives the core away; applies to programs started after", "WINEPS4_PEEK_YIELD", "", "1"},
    {"A program's own thread priority", "The first thread of a 32-bit program gets the priority the game asks for it, as its other threads do; off: it is ignored, as before v01.65; applies to programs started after", "WINEPS4_FIRST_PRIORITY", "", "0"},
    {"Shaders the game waits for first", "DXVK's thread for the shaders a game has just asked for has the game's own priority, not the lowest; off: as before v01.65; applies to programs started after", "WINEPS4_SHADER_FIRST", "", "0"},
    {"DirectInput asks less", "A game with DirectInput (GTA IV, Bully) no longer looks for new input from Windows' server on each read: the desktop sends it there by itself; off: two requests a frame and two for each controller report, as before v01.65; applies to programs started after", "WINEPS4_DINPUT_POLL", "", "1"},
    {"Controller driver keeps its events", "The controller's driver uses its waiting events again and does not make three new ones for each report (43 % of all requests to Wine's server while a stick moved in GTA IV); off: as before v01.65; applies when WinePS4 starts again", "WINEPS4_KEVENT_POOL", "", "0"},
    {"Controller: small movements together", "A stick held still trembles by less than 1 %, and each tremble was a report to Windows: those go out ten times a second; anything larger, and every button, at once; off: every tremble, as before v01.65; applies when WinePS4 starts again", "WINEPS4_PAD_EXACT", "", "1"},
    {"OpenGL frames turned by the GPU", "The GPU turns an OpenGL game's frame the right way up as it is read, not the CPU a row at a time; off: as before v01.65; applies to programs started after", "WINEPS4_GL_PACK_INVERT", "", "0"},
    {"Programs start on their own thread", "The desktop goes on, with a running game's controller and frames, while the PS4 starts another program (up to 15 s when memory is short); off: it waits, as before v01.65; applies when WinePS4 starts again", "WINEPS4_ASYNC_START", "", "0"},
    {"A game's settings when Steam starts it", "What a game's settings page says (frame cap, DXVK options, Windows version, heap options) reaches the game also when Steam or a launcher starts it; off: only the settings for the PS4's side did, as before v01.65; applies to programs started after", "WINEPS4_CHILD_ENV", "", "0"},
    {"DLLs beside a game", "A mod's or a fan patch's DLL in the game's folder (dinput8, version, winmm, winhttp, dsound, ddraw, opengl32) and the Visual C++ runtimes the game brings are loaded before Wine's own, as on Windows; a game's own DLL choices go first; off: only what you choose on its page, as before v01.65; applies to programs started after", "WINEPS4_GAME_DLLS", "", "0"},
    {"Known fixes for games", "Settings that a few games are known to need (The Saboteur, Need for Speed Underground 2, Black Ops II, Shadow of War), where the game's own page says nothing about them; off: none; applies to programs started after", "WINEPS4_GAME_FIXES", "", "0"},
    {"Empty heaps go back", "Memory a program's shader compilers took for a moment (64 MB at a time) goes back to the games once it is empty; off: it stays that program's until it ends, as before v01.65; applies to programs started after", "WINEPS4_HEAP_TRIM", "", "0"},
    {"Close properly after a crash", "When WinePS4's desktop itself crashes, it writes its report and closes as Power > Exit does; off: it stops at once, and the PS4 makes its own crash report first (over a minute), as before v01.65; applies when WinePS4 starts again", "WINEPS4_CRASH_EXIT", "", "0"},
    {"Look for free space at the first start", "The first start copies Windows' files (1.2 GB): without the space for them WinePS4 says so and stops; off: it tries all the same; applies when WinePS4 starts again", "WINEPS4_SPACE_CHECK", "", "0"},
    {"Start log", "Each step of WinePS4's start in start.log; a start that stopped before the first picture is kept as start-failed.log; applies when WinePS4 starts again", "WINEPS4_START_TRACE", "", "0"},
    {"Starvation guard","A program's thread left without a core for a quarter second gets a share of one until its work is done (the PS4 itself never gives it one); applies to programs started after", "WINEPS4_GUARD", "", "0"},
    {"C: drive check","At every start, the C: drive is checked for the Windows files every start needs; when some are missing (deleted over FTP, or lost when the console was switched off), the missing ones are put back from WinePS4's package and nothing you changed is replaced; off: as before v01.32; applies when WinePS4 starts again", "WINEPS4_PREFIX_REPAIR", "", "0"},
    {"GTA IV video memory","GTA IV gets 2048 MB of video memory, not 512 MB: in its process Wine's Windows graphics say 128 MB of video memory, so the game reads the shared memory (as DXVK's own GTA IV rule), and the machine is said to have 4096 MB, half of which that is; off: 512 MB, as before v01.34; applies when GTA IV starts again", "WINEPS4_GTA4_VRAM", "", "0"},
    {"Read big files ahead", "A game's reads of its big files are remembered and read into memory before it asks, next time (256 MiB of it): less waiting for the disk while it loads; better on its own page than for every program; applies to programs started after", "WINEPS4_READ_AHEAD", "256", ""},
    {"Reading ahead keeps its place", "With Read big files ahead on: a part of a file that is read a second time no longer sends it far on in the list of reads, away from the level that comes next; off: as up to v01.57; applies to programs started after", "WINEPS4_READ_AHEAD_STEADY", "", "0"},
    {"Programs see the PS4's memory","Windows programs are told the machine has the app's memory (about 5 GB), not the 636 MB the PS4's system gives (less than they were told is free: games checking for 1-2 GB of RAM took it); Chromium programs (Steam's web helper) keep 636 MB; off: 636 MB for all, as before v01.36; applies to programs started after", "WINEPS4_REAL_RAM", "", "0"},
    {"Server waits with kqueue","Wine's server (wineserver) is woken with only the descriptors that are ready (the kernel's kqueue), not by checking every open one each time; off: poll() over all of them, as before v01.20; applies when WinePS4 starts again", "WINEPS4_SERVER_KQUEUE", "", "0"},
    {"Folder change watching","A program that waits for changes in a folder (launchers, Java's watch service, editors) is told of them: the PS4 has no inotify, so watched folders are listed again every 25 ms to 2 s and compared; off: such a wait never ends, as before v01.20; applies when WinePS4 starts again", "WINEPS4_DIR_POLL", "", "0"},
    {"Heap: delay frees", "For a game that crashes using memory it has just freed: each freed heap block is held back for a while before it can be handed out again (Proton's WINE_HEAP_DELAY_FREE); costs some memory; best set for one game on its own settings page; applies to programs started after", "WINE_HEAP_DELAY_FREE", "1", ""},
    {"Heap: zero new memory", "For a game that crashes or glitches reading memory it never set: every heap block it gets is zeroed, as Windows' fresh pages often are (Proton's WINE_HEAP_ZERO_MEMORY); a little slower; best set for one game; applies to programs started after", "WINE_HEAP_ZERO_MEMORY", "1", ""},
    {"Heap: high addresses first", "For a game that crashes when its heap sits low in memory: the heap takes address space from the top down (Proton's WINE_HEAP_TOP_DOWN); best set for one game; applies to programs started after", "WINE_HEAP_TOP_DOWN", "1", ""},
    {"Hot files kept open","A file a program reads again and again (a game's archive read a little at a time) stays open in the program, up to 32 such files, so it no longer asks Wine's server for the file before every read; they count in the PS4's open-file budget like any other; off: every read asks, as before v01.25; applies when WinePS4 starts again", "WINEPS4_HOT_FILES", "", "0"},
    {"TLS log", "Each HTTPS connection a program makes through Windows' own TLS (WinHTTP, WinINet, Schannel) in wine.log: the program, the server, the protocol and cipher, or why it failed; applies to programs started after", "WINEPS4_TLS_LOG", "", "0"},
    {"Video playback", "Games' videos and cutscenes (Media Foundation, DirectShow, Windows Media: MP4, WMV, AVI, MPEG) decoded with FFmpeg; off: no picture or sound in them, as before v01.24; applies to programs started after", "WINEPS4_MEDIA", "", "0"},
    {"Video log", "Each video a program opens in wine.log: its streams and formats, the decoders it uses and the frames they gave, and why one failed; applies to programs started after", "WINEPS4_MEDIA_LOG", "1", ""},
    {"Light mode while games run", "Everything for the game: a launcher's web window (Steam's, Epic's), which holds about 1 GB of memory and one of the PS4's 7 processes, is closed once a game runs or an installer needs the room, and comes back by itself after; a 64-bit game's main thread goes before its helper threads; a game never starts in the small memory for background programs; off: as before v01.62; needs Launchers' windows wait during games", "WINEPS4_LIGHT_MODE", "", "0"},
    {"Windows in Windows' own order", "Which window lies over which is what Windows says, so that a click goes to the window you see and one that was sent to the back stays there; off: the last one shown or activated on top, as before v01.62; applies when WinePS4 starts again", "WINEPS4_WINDOW_ORDER", "", "0"},
    {"Launchers' windows wait during games","A launcher's web window (Steam's, Epic's) that starts again while a game runs waits until the game ends, before it loads anything: it no longer reloads Steam's whole window every 30 s under a game (the memory guard ended it, Steam started it again; the game stuttered each time); Steam's window comes back when the game ends; off: it starts at once, as before v01.27", "WINEPS4_WEB_HELPER_WAIT", "", "0"},
    {"Sound: 80 ms ahead","Every program's sound stream holds at least 80 ms, so a sound thread late by a few milliseconds isn't heard (XAudio2 and XACT games asked for 30 ms: Bully's sound broke up about once a second); off: the buffer each program asks for, as before v01.27; applies to programs started after", "WINEPS4_AUDIO_BUFFER_MS", "", "0"},
    {"Sound: XACT streams read ahead","An XACT game's streamed music and voices (Bully's) have their next second read from the disk ahead by a thread of its own; before, the sound mixer read it itself when it was due and all of the game's sound stopped while the disk was slow (50-70 ms each time); off: as before v01.28; applies to programs started after", "WINEPS4_XACT_READ_AHEAD", "", "0"},
    {"Sound: XACT banks read where they start","An XACT game's streamed sound banks that sit inside a bigger file (Bully keeps its music, speech and ambience that way) have their sound read from where each bank starts; before, it was read from the file's start and other data played as noise (a bug in Wine's XACT); off: as before v01.29; applies to programs started after", "WINEPS4_XACT_BANK_OFFSET", "", "0"},
};

// Settings > Diagnostics > Keyboard log: where the USB keyboard's presses went, a line a second
// while they come (how many, never which: passwords are typed with it)
struct KeyRoutes {
    int desktop = 0, program = 0, held_back = 0, switched = 0;
    std::string to;  // the desktop's window that took them
    double since = 0;
} key_routes;

bool toggle_on(const Toggle &t) {
    const std::string v = env_get(t.key);
    return *t.on_value ? v == t.on_value : v != t.off_value;
}

void toggle_flip(const Toggle &t) {
    env_set(t.key, toggle_on(t) ? t.off_value : t.on_value);
}

std::vector<std::string> recent_programs() {
    std::vector<std::string> list = read_lines(RECENT_FILE);
    if (list.size() > 6)
        list.resize(6);
    return list;
}

// --- windows ---------------------------------------------------------------------------------

enum class Kind { Files, Terminal, Settings, TaskManager, Notepad, HexEditor };

// A line of text being typed on a USB keyboard (a name in Files, its address bar, its search box):
// the cursor and the selection's other end, in bytes at character starts
struct LineEdit {
    bool active = false;
    std::string text;
    size_t cursor = 0, anchor = 0;
};

// Notepad's text: its lines (UTF-8), the cursor and the selection's other end
struct TextDoc {
    std::vector<std::string> lines{std::string()};
    bool crlf = false, final_newline = false, modified = false;
    int line = 0, anchor_line = 0;
    size_t col = 0, anchor_col = 0;
    float top = 0;  // the first line shown
    int left = 0;   // pixels scrolled sideways
    struct Step {
        std::vector<std::string> lines;
        int line;
        size_t col;
    };
    std::vector<Step> undo;
    double last_typed = 0;  // (typing within a second is one step to undo)
};

// The hex editor's file: read a page at a time, the changes kept until it is saved
struct HexDoc {
    int fd = -1;
    long long size = 0, cursor = 0, top = 0;  // top: the first row shown
    bool low = false;    // the next digit typed is the byte's second
    bool ascii = false;  // typing into the text column
    std::map<long long, uint8_t> edits;
    std::map<long long, std::vector<uint8_t>> pages;
    ~HexDoc() {
        if (fd >= 0)
            close(fd);
    }
    int byte(long long at) {  // -1 past the end
        if (at < 0 || at >= size)
            return -1;
        auto e = edits.find(at);
        if (e != edits.end())
            return e->second;
        const long long page = at & ~4095ll;
        auto it = pages.find(page);
        if (it == pages.end()) {
            if (pages.size() > 256)
                pages.clear();
            std::vector<uint8_t> data(4096);
            const ssize_t n = fd >= 0 ? pread(fd, data.data(), data.size(), page) : -1;
            data.resize(n > 0 ? static_cast<size_t>(n) : 0);
            it = pages.emplace(page, std::move(data)).first;
        }
        const size_t off = static_cast<size_t>(at - page);
        return off < it->second.size() ? it->second[off] : -1;
    }
};

struct Window {
    int id = 0;
    Kind kind = Kind::Files;
    std::string title;
    int x = 0, y = 0, w = 0, h = 0;
    int nx = 0, ny = 0, nw = 0, nh = 0;  // before maximizing
    bool minimized = false;
    bool maximized = false;
    float scroll = 0;  // lines
    // Files
    std::string path;
    std::vector<Entry> entries;       // as shown: sorted, and only the search box's matches
    std::set<std::string> chosen;     // the selected entries (paths)
    int cursor = -1, anchor = -1;     // the keyboard's entry; the other end of Shift's range
    std::vector<std::string> back, forward;
    int sort_by = SORT_NAME;
    bool sort_down = false;
    LineEdit rename, address, search;
    std::string rename_path;          // the entry rename's text is for
    std::string filter;               // the search box's text, applied
    bool banding = false;             // a selection rectangle being drawn, from:
    float band_x = 0, band_y = 0;     // (band_y: in the list's rows, scroll included)
    // Notepad, Hex editor
    std::string file;
    std::shared_ptr<TextDoc> text;
    std::shared_ptr<HexDoc> hex;
    // Settings
    int page = 0;      // SETTINGS_PAGES
    int bg_tab = 0;    // pictures, colours
    // Task Manager
    int tab = 0;       // Processes, Performance
    int chosen_pid = 0;
};

std::vector<Window> windows;  // back to front
int next_id = 1;
// the desktop's own windows over Windows programs' (one clicked or opened last), or under them
bool desktop_on_top = false;
// (v01.56) ... and no program's full-screen window covers it (a game started from Files: the controllers, the
// quick menu and clicks took the covered Files window for the one in front)
bool desktop_in_front() { return desktop_on_top && !winwin_full_screen(); }
std::vector<WinTask> program_tasks;  // Windows programs' windows with a taskbar button (this frame's)

enum class Popup { None, Start, Power };
Popup popup = Popup::None;

enum class DialogKind { Message, Delete, EmptyBin, Wallpaper, Unsaved, RemoveAll };

struct Dialog {
    bool open = false;
    DialogKind kind = DialogKind::Message;  // [OK], [Delete] [Cancel], [Close without saving] [Cancel], ...
    std::string title, text;                // text: lines split by '\n'
    std::string program;                    // the picture Wallpaper uses
    std::vector<std::string> paths;         // what Delete deletes for good
    int window = 0;                         // the editor Unsaved closes
    bool two() const { return kind != DialogKind::Message; }
    int buttons() const { return kind == DialogKind::Message ? 1 : kind == DialogKind::Unsaved ? 3 : 2; }
};
Dialog dialog;

// The right-click menu
struct MenuItem {
    std::string label;
    std::string action;  // "" for a separator
    bool enabled = true;
};
struct Menu {
    bool open = false;
    int x = 0, y = 0;
    std::vector<MenuItem> items;
    std::string target;  // what was right-clicked (a hit key)
};
Menu menu;
constexpr int MENU_W = 280, MENU_ITEM_H = 38, MENU_SEPARATOR_H = 9;

// Cut or Copy, for Paste; and text copied (Notepad, Copy as path), for Paste in Notepad and the
// address bar, and typed into a Windows program by Paste text on its taskbar button
struct Clipboard {
    std::vector<std::string> paths;
    bool cut = false;
};
Clipboard clipboard;
std::string text_clipboard;

// What the keyboard's text is for (Wine: typed into the program window with the focus; Address and
// Search: a Files window's bars; NoteText: typed into Notepad; HexGoto, HexBytes: the hex editor's)
enum class TextFor { None, Rename, Color, Wine, Address, Search, NoteText, NoteFind, HexGoto, HexBytes, LibraryName, GameEnv, GameDxvk, GameDll, GameArg };
struct TextRequest {
    TextFor what = TextFor::None;
    std::string path;  // the entry to rename
    int window = 0;    // the Files window showing it
};
TextRequest text_request;
bool input_held_back = false;  // after the keyboard closes: until the buttons that closed it are let go

// The PS4's keyboard for a text field clicked in a program (Settings: auto_keyboard): a caret its display
// driver shows near the click (Windows' text boxes), or Chromium's text services focusing a field (Steam's
// sign-in), within a few seconds of the click; what's typed goes to the program (TextFor::Wine). Not while
// a USB keyboard is connected (it types straight into programs).
// A field that had the focus before the click (Steam's sign-in focuses its first one) gives no news when
// clicked: one still focused 1.2 s after a click, with no news of the process meanwhile, was clicked again.
struct ProgramClick {
    uint64_t hwnd = 0;
    int pid = 0;
    float x = 0, y = 0;
    double when = -100;
    bool news = false;  // the process's text services told of a field after it
};
ProgramClick program_click;
std::map<int, uint32_t> program_field;  // what Chromium's text services focus, by process (PS4_TEXT_*)

void program_text_events(double t) {
    const auto open_for = [&](int pid, bool password) {
        if (!auto_keyboard || keyboard_active() || hwkeyboard_connected() || pid != program_click.pid ||
            t - program_click.when > 3)
            return;
        program_click.when = -100;  // (once a click)
        const std::string title = winwin_title(pid);
        if (keyboard_open(title.empty() ? "Type into the program" : "Type into " + title, "", password)) {
            text_request = TextRequest{};
            text_request.what = TextFor::Wine;
        }
    };
    for (const WinTextEvent &e : winwin_text_events()) {
        const uint32_t kind = e.flags & (PS4_TEXT_FIELD | PS4_TEXT_PASSWORD);
        if (!(e.flags & PS4_TEXT_CARET)) {
            uint32_t &before = program_field[e.pid];
            const bool changed = before != kind;
            before = kind;
            if (e.pid == program_click.pid)
                program_click.news = true;
            if (!kind || !changed)
                continue;
        } else if (e.hwnd != program_click.hwnd ||
                   std::fabs((e.top + e.bottom) / 2.f - program_click.y) > std::max(40, e.bottom - e.top + 24)) {
            continue;  // (a caret away from the click: not one it put there)
        }
        open_for(e.pid, kind == PS4_TEXT_PASSWORD);
    }
    if (!program_click.news && t - program_click.when > 1.2 && t - program_click.when < 3) {
        const auto it = program_field.find(program_click.pid);
        if (it != program_field.end() && it->second)
            open_for(program_click.pid, it->second == PS4_TEXT_PASSWORD);
        program_click.news = true;  // (asked once)
    }
}

// A window being resized by an edge: which ones (1 left, 2 right, 4 top, 8 bottom)
int resizing = 0, resize_edges = 0;
float resize_px = 0, resize_py = 0;
int resize_x = 0, resize_y = 0, resize_w = 0, resize_h = 0;
constexpr int MIN_W = 700, MIN_H = 380;

struct Toast {
    std::string text;
    double until = 0;
};
Toast toast;

void show_library(bool user = true, const std::string &select = std::string());
void hide_library(bool user = true);
void library_menu(const std::string &target, std::vector<MenuItem> &items);
void library_menu_action(const std::string &action, const std::string &target);
void library_add_file(const std::string &path);

// what the pointer is over, as a key: hover changes redraw, clicks compare it for double clicks
std::string hover;
std::string pressed_on;
double last_click_time = 0;
std::string last_click_key;
std::string dpad_row_key;  // (v01.37) the Files row the D-pad put the pointer on; cleared when the pointer moves
int dragging = 0;  // a window being moved by its title bar
uint32_t wine_buttons = 0;  // buttons pressed over a Windows program's window, not let go yet
// (v01.56) lets go of those of them, where the pointer is
void release_wine_buttons(uint32_t buttons) {
    const uint32_t up = wine_buttons & buttons;
    if (!up)
        return;
    wine_buttons &= ~up;
    winwin_mouse_by(0, 0, ((up & BTN_CLICK) ? 0x0004 : 0) | ((up & BTN_MENU) ? 0x0010 : 0) | ((up & BTN_MIDDLE) ? 0x0040 : 0));
}
float drag_dx = 0, drag_dy = 0;

Window *find_window(int id) {
    for (Window &w : windows)
        if (w.id == id)
            return &w;
    return nullptr;
}

Window *focused() {
    for (auto it = windows.rbegin(); it != windows.rend(); ++it)
        if (!it->minimized)
            return &*it;
    return nullptr;
}

void bring_to_front(int id) {
    auto it = std::find_if(windows.begin(), windows.end(), [&](const Window &w) { return w.id == id; });
    if (it == windows.end())
        return;
    Window w = *it;
    w.minimized = false;
    windows.erase(it);
    windows.push_back(w);
    desktop_on_top = true;
}

// The folder's list again: sorted as the window has it, only what matches its search box
void load_entries(Window &w) {
    std::vector<Entry> list = list_dir(w.path);
    if (!w.path.empty())
        sort_entries(list, w.sort_by, w.sort_down);
    if (!w.filter.empty()) {
        const std::string f = lower(w.filter);
        list.erase(std::remove_if(list.begin(), list.end(), [&](const Entry &e) { return lower(e.name).find(f) == std::string::npos; }),
                   list.end());
    }
    w.entries.swap(list);
}

std::string place_title(const std::string &path) {
    if (path.empty())
        return "This PS4";
    if (path == C_DRIVE)
        return "Local Disk (C:)";
    if (path == RECYCLE_DIR)
        return "Recycle Bin";
    if (path == "/")
        return "PS4 (/)";
    return base_name(path);
}

// To another folder ("" Home); remember: Back comes back here
void navigate(Window &w, const std::string &path, bool remember = true) {
    if (remember && path != w.path) {
        w.back.push_back(w.path);
        if (w.back.size() > 64)
            w.back.erase(w.back.begin());
        w.forward.clear();
    }
    w.path = path;
    w.filter.clear();
    w.search = w.rename = w.address = LineEdit{};
    load_entries(w);
    w.chosen.clear();
    w.cursor = w.anchor = -1;
    w.scroll = 0;
    w.title = place_title(path);
}

Window *open_window(Kind kind, const std::string &path = std::string()) {
    // Terminal, Settings and Task Manager once; Files and the editors as many as wanted
    if (kind != Kind::Files && kind != Kind::Notepad && kind != Kind::HexEditor)
        for (Window &w : windows)
            if (w.kind == kind) {
                bring_to_front(w.id);
                return &windows.back();
            }
    Window w;
    w.id = next_id++;
    w.kind = kind;
    const int n = static_cast<int>(windows.size());
    switch (kind) {
    case Kind::Files:
        w.w = 1240, w.h = 760, w.x = 220 + 30 * (n % 5), w.y = 80 + 30 * (n % 5);
        navigate(w, path, false);
        break;
    case Kind::Notepad:
        w.w = 1120, w.h = 760, w.x = 300 + 30 * (n % 5), w.y = 90 + 30 * (n % 5);
        w.file = path;
        break;
    case Kind::HexEditor:
        w.w = 1260, w.h = 780, w.x = 240 + 30 * (n % 5), w.y = 80 + 30 * (n % 5);
        w.file = path;
        break;
    case Kind::Terminal:
        w.w = 1040, w.h = 600, w.x = 420 + 30 * (n % 5), w.y = 160 + 24 * (n % 5);
        w.title = "Terminal";
        break;
    case Kind::Settings:
        w.w = 1320, w.h = 1000, w.x = 300, w.y = 30;  // (Diagnostics' switches, in two columns)
        w.bg_tab = background.kind == BgKind::Color;
        w.title = "Settings";
        break;
    case Kind::TaskManager:
        w.w = 1000, w.h = 680, w.x = 460, w.y = 140;
        w.title = "Task Manager";
        break;
    }
    windows.push_back(w);
    desktop_on_top = true;
    return &windows.back();
}

void close_window(int id) {
    windows.erase(std::remove_if(windows.begin(), windows.end(), [&](const Window &w) { return w.id == id; }), windows.end());
}

void toggle_maximize(Window &w) {
    if (w.maximized) {
        w.x = w.nx, w.y = w.ny, w.w = w.nw, w.h = w.nh;
        w.maximized = false;
    } else {
        w.nx = w.x, w.ny = w.y, w.nw = w.w, w.nh = w.h;
        w.x = 0, w.y = 0, w.w = W, w.h = H - TASKBAR_H;
        w.maximized = true;
    }
}

Icon window_icon(const Window &w) {
    switch (w.kind) {
    case Kind::Files: return Icon::Folder;
    case Kind::Terminal: return Icon::Terminal;
    case Kind::Settings: return Icon::Settings;
    case Kind::TaskManager: return Icon::Gauge;
    case Kind::Notepad: return Icon::Notepad;
    case Kind::HexEditor: return Icon::Hex;
    }
    return Icon::File;
}

// --- Windows programs: their processes, names and icons -----------------------------------------

// A Windows path (C:\..., Z:\...) as the console's (a Unix one stays as it is)
std::string console_path(const std::string &path) {
    if (path.size() < 3 || path[1] != ':' || (path[2] != '\\' && path[2] != '/'))
        return path;
    std::string rest = path.substr(2);
    std::replace(rest.begin(), rest.end(), '\\', '/');
    const char drive = static_cast<char>(std::tolower(static_cast<unsigned char>(path[0])));
    if (drive == 'c')
        return std::string(C_DRIVE) + rest;
    if (drive == 'z')
        return rest;
    return std::string(DATA_DIR) + "/prefix/dosdevices/" + drive + ":" + rest;
}

// The file at path, or the one whose names match it but for case (Windows' paths ignore case, the
// console's files don't: "Steam.exe" is steam.exe)
std::string existing_path(const std::string &path) {
    struct stat st{};
    if (path.empty() || path[0] != '/' || stat(path.c_str(), &st) == 0)
        return path;
    std::string found;
    size_t at = 1;
    while (at <= path.size()) {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string name = path.substr(at, end - at), dir = found.empty() ? "/" : found;
        std::string match;
        if (DIR *d = opendir(dir.c_str())) {
            while (dirent *e = readdir(d))
                if (lower(e->d_name) == lower(name)) {
                    match = e->d_name;
                    break;
                }
            closedir(d);
        }
        if (match.empty())
            return path;
        found += "/" + match;
        at = end + 1;
    }
    return found;
}

// An .exe's (or .dll's, .ico's) icon, size x size, premultiplied: read on a thread of its own (an exe
// on the console's disk takes a moment, a folder of them longer); nullptr until it's there, or when
// the file has none
std::mutex icons_lock;
std::condition_variable icons_wake;
std::map<std::string, Image> icons_done;       // "size:path"
std::set<std::string> icons_asked;
std::deque<std::pair<std::string, int>> icons_wanted;
std::atomic<bool> icons_changed{false};

void *icon_thread(void *) {
    set_serial(true);  // (the canvas's threads are the desktop's)
    for (;;) {
        std::pair<std::string, int> want;
        {
            std::unique_lock lock(icons_lock);
            icons_wake.wait(lock, [] { return !icons_wanted.empty(); });
            want = icons_wanted.front();
            icons_wanted.pop_front();
        }
        Image icon = file_icon(existing_path(want.first), want.second);
        if (!icon.empty())
            premultiply(icon);
        std::lock_guard lock(icons_lock);
        icons_done[std::to_string(want.second) + ":" + want.first] = std::move(icon);
        icons_changed = true;
    }
    return nullptr;
}

const Image *program_icon(const std::string &path, int size) {
    static bool started = false;
    if (!started) {
        pthread_t thread;
        if (pthread_create(&thread, nullptr, icon_thread, nullptr) == 0)
            pthread_detach(thread);
        started = true;
    }
    const std::string key = std::to_string(size) + ":" + path;
    std::lock_guard lock(icons_lock);
    auto it = icons_done.find(key);
    if (it != icons_done.end())
        return it->second.empty() ? nullptr : &it->second;
    if (icons_asked.insert(key).second) {
        icons_wanted.emplace_back(path, size);
        icons_wake.notify_one();
    }
    return nullptr;
}

bool has_program_icon(const std::string &name) {
    return ends_with(name, ".exe") || ends_with(name, ".dll") || ends_with(name, ".ico") || ends_with(name, ".scr") ||
           ends_with(name, ".cpl");
}

// The program processes, as Task Manager shows them (looked at again once a second)
struct ProcessView {
    int pid = 0;
    std::string image;     // as the process was started: a Windows path or the console's
    std::string name;      // the file's name
    double cpu = 0;        // seconds of CPU so far
    float cpu_percent = 0; // of the console's 7 cores, over the last second
    unsigned long long memory = 0;
    unsigned long long flexible = 0, shared = 0;  // its flexible and shared mappings (port/ps4_kstate.c)
    bool windows_own = false;  // C:\windows: Windows' own (services, explorer, ...)
    bool outside = false;      // started outside the PS4's 7 (port/ps4_spawn_desk.c)
    bool controller = false;   // it opened a game controller (game mode)
};
std::vector<ProcessView> process_views;
std::map<int, double> last_cpu;  // pid: CPU seconds at the last look
double processes_when = -10, desktop_cpu = 0;
float desktop_cpu_percent = 0, cpu_history[60] = {}, memory_history[60] = {};
unsigned long long memory_total = 0, memory_free = 0, memory_run = 0;  // (memory_run: the largest free run)
constexpr int APP_CORES = 7;

double process_cpu_seconds() {
    struct rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_utime.tv_sec + usage.ru_stime.tv_sec + (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
}

void refresh_processes(bool force = false) {
    const double t = now_seconds();
    if (!force && t - processes_when < 1)
        return;
    const double elapsed = std::max(0.2, t - processes_when);
    processes_when = t;
    ps4_process_info list[48];
    const int n = ps4_process_list(list, 48);
    std::vector<ProcessView> views;
    std::map<int, double> cpu_now;
    float total = 0;
    for (int i = 0; i < n; i++) {
        ProcessView v;
        v.pid = list[i].pid;
        v.image = list[i].image;
        const size_t slash = v.image.find_last_of("\\/");
        v.name = slash == std::string::npos ? v.image : v.image.substr(slash + 1);
        v.cpu = list[i].cpu_seconds;
        v.memory = list[i].memory;
        v.flexible = list[i].flexible;
        v.shared = list[i].shared;
        auto it = last_cpu.find(v.pid);
        if (it != last_cpu.end())
            v.cpu_percent = std::clamp(static_cast<float>((v.cpu - it->second) / elapsed * 100.0 / APP_CORES), 0.f, 100.f);
        v.windows_own = lower(v.image).rfind("c:\\windows\\", 0) == 0;
        v.outside = list[i].outside != 0;
        v.controller = list[i].controller != 0;
        cpu_now[v.pid] = v.cpu;
        total += v.cpu_percent;
        views.push_back(v);
    }
    const double desktop_now = process_cpu_seconds();
    if (desktop_cpu > 0)
        desktop_cpu_percent = std::clamp(static_cast<float>((desktop_now - desktop_cpu) / elapsed * 100.0 / APP_CORES), 0.f, 100.f);
    desktop_cpu = desktop_now;
    total += desktop_cpu_percent;
    last_cpu.swap(cpu_now);
    process_views.swap(views);
    memory_total = sceKernelGetDirectMemorySize();
    off_t start = 0;
    size_t free_size = 0;
    if (sceKernelAvailableDirectMemorySize(0, static_cast<off_t>(memory_total), 0x4000, &start, &free_size) == 0)
        memory_run = free_size;
    memory_free = ps4_vm_direct_total_free();  // (all of it: the largest run alone shrank as memory got cut in pieces)
    std::memmove(cpu_history, cpu_history + 1, sizeof(cpu_history) - sizeof(cpu_history[0]));
    std::memmove(memory_history, memory_history + 1, sizeof(memory_history) - sizeof(memory_history[0]));
    cpu_history[59] = std::min(total, 100.f);
    memory_history[59] = memory_total ? 100.f * (memory_total - std::min(memory_free, memory_total)) / memory_total : 0.f;
}

// Settings > Diagnostics > Performance log: every 10 s in wine.log, what had the CPU (each process's
// share of the app's 7 cores), how long the desktop took to draw, and the direct memory left
// (WINEPS4_PERF_LOG=0: off). v00.60 was "heavy and slow" with nothing in wine.log to say why.
struct PerfLog {
    double when = 0, drawing = 0, longest = 0;
    int frames = 0, quick = 0;  // (quick: only programs' changed pixels copied in, winwin_patch)
    int same = 0;               // (v01.65) copies of a game's frame that was on the screen already, left out
    WinFrames seen;             // (v01.56) the frames of the program in front, at the last line
    std::map<int, double> cpu;  // (v01.65) each process's CPU time at the last line, and the desktop's: the shares are of
    double desktop_cpu = 0;     // the 10 s between (they were of what had passed since Task Manager's last look: up to 1 s)
} perf;

void perf_frame(double seconds, bool quick) {
    perf.frames++;
    perf.quick += quick;
    perf.drawing += seconds;
    perf.longest = std::max(perf.longest, seconds);
}

void perf_tick(double t) {
    static const bool on = [] {
        const char *v = std::getenv("WINEPS4_PERF_LOG");
        return !v || std::strcmp(v, "0") != 0;
    }();
    if (!on || t - perf.when < 10)
        return;
    const bool first = perf.when == 0;
    const double elapsed = std::max(1.0, t - perf.when);
    perf.when = t;
    refresh_processes();
    std::map<int, double> cpu_now;
    for (const ProcessView &v : process_views)
        cpu_now[v.pid] = v.cpu;
    const double desktop_now = process_cpu_seconds();
    const auto share = [&](double seconds) { return std::max(0.0, seconds) * 100 / elapsed / APP_CORES; };
    if (!first) {
        std::vector<std::pair<double, const ProcessView *>> busy;
        for (const ProcessView &v : process_views) {
            const auto before = perf.cpu.find(v.pid);  // (one that started since: all it has used)
            if (const double part = share(v.cpu - (before == perf.cpu.end() ? 0 : before->second)); part >= 1)
                busy.emplace_back(part, &v);
        }
        std::sort(busy.begin(), busy.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        char text[240];
        std::snprintf(text, sizeof text, "wineps4: performance: the desktop and wineserver %.0f%%", share(desktop_now - perf.desktop_cpu));
        std::string line = text;
        for (size_t i = 0; i < busy.size() && i < 6; i++) {
            std::snprintf(text, sizeof text, ", %s %.0f%%", busy[i].second->name.c_str(), busy[i].first);
            line += text;
        }
        std::snprintf(text, sizeof text, " of the app's 7 cores; the desktop drew %d frames (%d quick, %d left out), %.1f ms each, the longest "
                      "%.0f ms; direct memory %llu MiB free", perf.frames, perf.quick, perf.same, perf.frames ? perf.drawing * 1000 / perf.frames : 0.0,
                      perf.longest * 1000, memory_free >> 20);
        line += text;
        // (its largest free run: what a 64 MiB chunk or a new process's heap needs; the figure until v00.72)
        std::snprintf(text, sizeof text, " (the largest run %llu MiB)", memory_run >> 20);
        line += text;
        // (v01.56) the frames the program in front presented, those the desktop had no time to show too
        const WinFrames now = winwin_frames(winwin_active());
        if (now.presented && now.hwnd == perf.seen.hwnd && now.count > perf.seen.count && now.at > perf.seen.at) {
            std::snprintf(text, sizeof text, "; the program in front presented %.1f frames a second",
                          (now.count - perf.seen.count) / (now.at - perf.seen.at));
            line += text;
        }
        perf.seen = now;
        unsigned long long section_bytes = 0;
        if (const unsigned long long sections = ps4_sections_direct(&section_bytes)) {
            std::snprintf(text, sizeof text, "; sections in it %llu MiB (%llu)", section_bytes >> 20, sections);
            line += text;
        }
        const unsigned long long pool = ps4_outside_pool();
        if (pool != ~0ull) {
            std::snprintf(text, sizeof text, ", the pool outside the 7 %llu MiB", pool >> 20);
            line += text;
            // what each of those holds of it (v00.77: would Windows' background programs in one process
            // give the pool back?)
            std::string outside;
            for (const ProcessView &v : process_views)
                if (v.outside) {
                    std::snprintf(text, sizeof text, "%s%s %llu+%llu", outside.empty() ? " (" : ", ", v.name.c_str(), v.flexible >> 20, v.shared >> 20);
                    outside += text;
                }
            if (!outside.empty())
                line += outside + ": their own flexible+shared)";
        }
        // the app's flexible memory, which its local processes share and which the app stood without
        // (v00.63 to v00.65), and its largest holders
        size_t flexible_free = 0;
        if (sceKernelAvailableFlexibleMemorySize(&flexible_free) == 0) {
            uint64_t desktop_flexible = 0, desktop_shared = 0;
            ps4_memory_census(&desktop_flexible, &desktop_shared);
            std::snprintf(text, sizeof text, "; flexible memory %llu MiB free (the desktop %llu+%llu MiB", static_cast<unsigned long long>(flexible_free >> 20),
                          static_cast<unsigned long long>(desktop_flexible >> 20), static_cast<unsigned long long>(desktop_shared >> 20));
            line += text;
            std::vector<const ProcessView *> holders;
            for (const ProcessView &v : process_views)
                if (!v.outside && v.flexible + v.shared)
                    holders.push_back(&v);
            std::sort(holders.begin(), holders.end(),
                      [](const ProcessView *a, const ProcessView *b) { return a->flexible + a->shared > b->flexible + b->shared; });
            for (size_t i = 0; i < holders.size() && i < 4; i++) {
                std::snprintf(text, sizeof text, ", %s %llu+%llu", holders[i]->name.c_str(), holders[i]->flexible >> 20, holders[i]->shared >> 20);
                line += text;
            }
            line += ": flexible+shared)";
        }
        char heap[120];
        ps4rt_heap_report(heap, sizeof heap);  // (the desktop process's own: wineserver's and the desktop's)
        line += std::string("; the desktop's ") + heap;
        ps4_log_line((line + "\n").c_str());  // (straight into wine.log: never waiting for the programs' pipe)
    }
    perf.cpu.swap(cpu_now);
    perf.desktop_cpu = desktop_now;
    perf.frames = perf.quick = perf.same = 0;
    perf.drawing = perf.longest = 0;
}

// A process's program icon (its .exe's), or nullptr
const Image *process_icon(int pid, int size) {
    for (const ProcessView &v : process_views)
        if (v.pid == pid)
            return program_icon(console_path(v.image), size);
    return nullptr;
}

// --- running a program: straight away, as on Windows ------------------------------------------

void show_message(const std::string &title, const std::string &text) {
    dialog = Dialog{};
    dialog.open = true;
    dialog.title = title;
    dialog.text = text;
}

std::string folder_of(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == 0 || slash == std::string::npos ? "/" : path.substr(0, slash);
}

bool is_program(const std::string &name) {
    const std::string l = lower(name);
    return ends_with(l, ".exe") || ends_with(l, ".msi") || ends_with(l, ".bat") || ends_with(l, ".cmd") || ends_with(l, ".lnk") ||
           ends_with(l, ".com");
}

// A Windows shortcut's (.lnk) program, as the console's path, its arguments and the icon it names ("" when
// it names none on a drive): its LinkInfo's local path and its StringData, as Windows' Shell Link format
// has them
std::string lnk_target(const std::string &path, std::string *args = nullptr, std::string *icon = nullptr) {
    std::vector<uint8_t> d(65536);
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return {};
    d.resize(std::fread(d.data(), 1, d.size(), f));
    std::fclose(f);
    const auto u16 = [&](size_t at) { return at + 2 <= d.size() ? static_cast<uint32_t>(d[at] | d[at + 1] << 8) : 0u; };
    const auto u32 = [&](size_t at) { return at + 4 <= d.size() ? u16(at) | u16(at + 2) << 16 : 0u; };
    if (d.size() < 76 || u32(0) != 0x4c)
        return {};
    const uint32_t flags = u32(0x14);
    size_t at = 76;
    if (flags & 1)  // HasLinkTargetIDList
        at += 2 + u16(at);
    std::string target;
    if (flags & 2) {  // HasLinkInfo: its LocalBasePath (ANSI)
        const uint32_t size = u32(at), info_flags = u32(at + 8), base = u32(at + 16);
        if ((info_flags & 1) && base && at + base < d.size())
            for (size_t i = at + base; i < d.size() && d[i]; i++)
                target += static_cast<char>(d[i]);
        at += size;
    }
    // StringData: name, relative path, working folder, arguments, icon (UTF-16 when IsUnicode)
    const bool unicode = flags & 0x80;
    for (const uint32_t bit : {0x4u, 0x8u, 0x10u, 0x20u, 0x40u}) {
        if (!(flags & bit))
            continue;
        const uint32_t count = u16(at);
        at += 2;
        std::string text;
        for (uint32_t i = 0; i < count; i++) {
            const uint32_t ch = unicode ? u16(at + i * 2) : (at + i < d.size() ? d[at + i] : 0);
            if (ch < 0x80)
                text += static_cast<char>(ch);
            else if (ch < 0x800)
                text += static_cast<char>(0xc0 | ch >> 6), text += static_cast<char>(0x80 | (ch & 0x3f));
            else
                text += static_cast<char>(0xe0 | ch >> 12), text += static_cast<char>(0x80 | ((ch >> 6) & 0x3f)),
                    text += static_cast<char>(0x80 | (ch & 0x3f));
        }
        at += count * (unicode ? 2 : 1);
        if (bit == 0x20 && args)
            *args = text;
        if (bit == 0x40 && icon && !text.empty() && text[0] != '%')  // (not "%SystemRoot%\...")
            *icon = existing_path(console_path(text));
    }
    return target.empty() ? std::string() : existing_path(console_path(target));
}

// A console path as Windows' (console_path's other way): the prefix's drive C:, the rest Z:
std::string windows_path(const std::string &path) {
    const std::string c = C_DRIVE;
    std::string w = path.rfind(c, 0) == 0 && (path.size() == c.size() || path[c.size()] == '/') ? "C:" + path.substr(c.size()) : "Z:" + path;
    std::replace(w.begin(), w.end(), '/', '\\');
    if (w.size() == 2)
        w += '\\';
    return w;
}

// Windows' Shell Link file (.lnk) for target (a Windows path), as Windows writes one for a local file:
// the path in LinkInfo (bytes as they are: lnk_target reads them back), the working folder in StringData
bool write_lnk(const std::string &file, const std::string &target, const std::string &folder) {
    std::vector<uint8_t> d;
    const auto put16 = [&](uint32_t v) { d.push_back(v & 0xff), d.push_back(v >> 8 & 0xff); };
    const auto put32 = [&](uint32_t v) { put16(v & 0xffff), put16(v >> 16); };
    // the header: its size, the Shell Link CLSID, HasLinkInfo | HasWorkingDir | IsUnicode, the archive
    // attribute, no times, size or icon index, shown normally, no hot key
    put32(0x4c);
    for (const uint8_t b : {0x01, 0x14, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46})
        d.push_back(b);
    put32(0x02 | 0x10 | 0x80);
    put32(0x20);
    d.insert(d.end(), 28, 0);  // creation, access and write times, the file's size
    put32(0);                  // icon index
    put32(1);                  // SW_SHOWNORMAL
    d.insert(d.end(), 12, 0);  // hot key and reserved
    // LinkInfo: VolumeIDAndLocalBasePath; a fixed drive without a label; the path; no suffix
    const uint32_t volume = 0x11, base_at = 0x1c + volume, suffix_at = base_at + static_cast<uint32_t>(target.size()) + 1;
    put32(suffix_at + 1);
    put32(0x1c);
    put32(1);
    put32(0x1c);
    put32(base_at);
    put32(0);
    put32(suffix_at);
    put32(volume);
    put32(3);  // DRIVE_FIXED
    put32(0);
    put32(0x10);
    d.push_back(0);
    d.insert(d.end(), target.begin(), target.end());
    d.push_back(0);
    d.push_back(0);
    // StringData: the working folder, UTF-16
    std::vector<uint16_t> wide;
    for (size_t i = 0; i < folder.size();) {
        const unsigned char b = static_cast<unsigned char>(folder[i]);
        uint32_t ch = b;
        int more = b >= 0xf0 ? 3 : b >= 0xe0 ? 2 : b >= 0xc0 ? 1 : 0;
        if (more)
            ch &= 0x3f >> more;
        for (i++; more-- > 0 && i < folder.size(); i++)
            ch = ch << 6 | (static_cast<unsigned char>(folder[i]) & 0x3f);
        if (ch >= 0x10000)
            wide.push_back(static_cast<uint16_t>(0xd800 + ((ch - 0x10000) >> 10))), ch = 0xdc00 + ((ch - 0x10000) & 0x3ff);
        wide.push_back(static_cast<uint16_t>(ch));
    }
    put16(static_cast<uint32_t>(wide.size()));
    for (const uint16_t ch : wide)
        put16(ch);
    put32(0);  // the extra data's end
    FILE *f = std::fopen(file.c_str(), "wb");
    if (!f)
        return false;
    const bool ok = std::fwrite(d.data(), 1, d.size(), f) == d.size();
    return std::fclose(f) == 0 && ok;
}

// An Internet shortcut (.url: Steam's games on the desktop, web pages): its address, and the icon it
// names (IconFile) as the console's path
struct UrlShortcut {
    std::string url, icon;
};

UrlShortcut read_url_shortcut(const std::string &path) {
    UrlShortcut u;
    bool section = false;
    for (const std::string &raw : read_lines(path.c_str())) {
        const size_t first = raw.find_first_not_of(" \t\xef\xbb\xbf");
        if (first == std::string::npos)
            continue;
        const std::string line = raw.substr(first);
        if (line[0] == '[') {
            section = lower(line).rfind("[internetshortcut]", 0) == 0;
            continue;
        }
        const size_t eq = line.find('=');
        if (!section || eq == std::string::npos)
            continue;
        std::string key = lower(line.substr(0, eq)), value = line.substr(eq + 1);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
            key.pop_back();
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
            value.pop_back();
        if (key == "url")
            u.url = value;
        else if (key == "iconfile" && !value.empty())
            u.icon = existing_path(console_path(value));
    }
    return u;
}

// The file a desktop or Files icon is taken from: a program's own, a shortcut's (the icon it names, else
// its program's), an Internet shortcut's (the icon it names); "" for none. A shortcut is read once (and
// again when it changes): the desktop draws its icons every frame.
std::string icon_source(const std::string &path, const std::string &name, bool dir) {
    const std::string l = lower(name);
    if (dir)
        return {};
    if (!ends_with(l, ".lnk") && !ends_with(l, ".url"))
        return has_program_icon(l) ? path : std::string();
    static std::map<std::string, std::pair<time_t, std::string>> known;
    struct stat st{};
    const time_t changed = stat(path.c_str(), &st) == 0 ? st.st_mtime : 0;
    auto it = known.find(path);
    if (it != known.end() && it->second.first == changed)
        return it->second.second;
    std::string icon, source;
    if (ends_with(l, ".lnk")) {
        const std::string target = lnk_target(path, nullptr, &icon);
        source = !icon.empty() && is_file(icon) ? icon : target;
    } else {
        source = read_url_shortcut(path).icon;
    }
    if (!source.empty() && (!is_file(source) || !has_program_icon(lower(base_name(source)))))
        source.clear();
    if (known.size() > 512)
        known.clear();
    known[path] = {changed, source};
    return source;
}

void refresh_all(const std::vector<std::string> &folders);  // (below, with Files)

// "Create shortcut on the desktop": a Shell Link to path in the Desktop folder, named as it is (a
// program without its .exe), "(2)" and on when the name is taken; a shortcut or an Internet shortcut is
// copied instead
void create_desktop_shortcut(const std::string &path) {
    const std::string desktop = user_folder("Desktop");
    std::string name = base_name(path), ext = ".lnk";
    const std::string l = lower(name);
    const bool copy = ends_with(l, ".lnk") || ends_with(l, ".url");
    if (copy) {
        ext = name.substr(name.size() - 4);
        name = name.substr(0, name.size() - 4);
    } else if (!is_dir(path) && (ends_with(l, ".exe") || ends_with(l, ".msi") || ends_with(l, ".bat") || ends_with(l, ".cmd") ||
                                 ends_with(l, ".com"))) {
        name = name.substr(0, name.size() - 4);
    }
    std::string file = desktop + "/" + name + ext;
    for (int n = 2; access(file.c_str(), F_OK) == 0 && n < 100; n++)
        file = desktop + "/" + name + " (" + std::to_string(n) + ")" + ext;
    bool ok;
    if (copy) {
        std::vector<char> bytes;
        if (FILE *in = std::fopen(path.c_str(), "rb")) {
            char buf[4096];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;)
                bytes.insert(bytes.end(), buf, buf + n);
            std::fclose(in);
        }
        FILE *out = bytes.empty() ? nullptr : std::fopen(file.c_str(), "wb");
        ok = out && std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
        if (out)
            ok = std::fclose(out) == 0 && ok;
    } else {
        ok = write_lnk(file, windows_path(path), windows_path(is_dir(path) ? path : folder_of(path)));
    }
    if (!ok) {
        show_message("Create shortcut", "It could not be written to the desktop: " + std::string(std::strerror(errno)));
        return;
    }
    refresh_all({desktop});
    toast = Toast{"A shortcut to " + base_name(path) + " is on the desktop", now_seconds() + 3};
}

// A Chromium browser (Chrome, Edge, Steam's web view, CEF and Electron programs) started from the
// desktop gets the switches that keep it in one process, as ntdll gives them to one a program starts
// (the PS4 runs 7 processes for the app, Windows' own 4 among them; Settings > Apps), and keep its GPU
// shader caches off the disk (their files were a quarter of the app's ~250: v00.56's web helper died of it)
void add_one_process_switches(std::vector<std::string> &args) {
    if (args.empty() || env_get("WINEPS4_CHROMIUM_ONE_PROCESS") == "0")
        return;
    const std::string exe = existing_path(console_path(args[0])), name = lower(base_name(exe)), folder = folder_of(exe);
    bool chromium = false;
    for (const char *b : {"chrome.exe", "msedge.exe", "brave.exe", "vivaldi.exe", "opera.exe", "steamwebhelper.exe", "msedgewebview2.exe"})
        chromium |= name == b;
    for (const char *m : {"libcef.dll", "v8_context_snapshot.bin", "chrome_100_percent.pak"})
        chromium |= is_file(folder + "/" + m);
    for (const std::string &a : args)
        if (a.rfind("--type=", 0) == 0 || a == "--single-process")
            chromium = false;
    if (chromium)
        args.insert(args.end(), {"--single-process", "--no-sandbox", "--in-process-gpu", "--disable-gpu", "--disable-breakpad",
                                 "--disable-gpu-shader-disk-cache", "--enable-low-end-device-mode"});
}

// (v01.53) A program's launch options from its settings ([args], gameprofile.h), after what it was started with.
// All of them or, when it was started with that very list, none: one alone can be another's value ("+r_shadows 0").
// Not for Windows' own programs (start.exe, msiexec.exe): a game's file can have the same name.
void add_profile_args(std::vector<std::string> &args) {
    if (args.empty() || env_get("WINEPS4_PROFILES") == "0" || !ends_with(lower(args[0]), ".exe") ||
        lower(args[0]).rfind("c:\\windows\\", 0) == 0)
        return;
    const std::vector<std::string> own = profile_load(args[0]).args;
    if (std::search(args.begin() + 1, args.end(), own.begin(), own.end()) == args.end())
        args.insert(args.end(), own.begin(), own.end());
}

// (v01.57) The launch options games of its engine need here (port/ps4_engine.c), where neither its settings nor what it
// was started with say something else. A program that a Windows program starts (Steam's games) gets them in ntdll.
void add_engine_args(std::vector<std::string> &args) {
    ps4_engine engine;
    if (args.empty() || !ends_with(lower(args[0]), ".exe") || !ps4_engine_detect(args[0].c_str(), &engine))
        return;
    if (!ps4_engine_on(args[0].c_str(), &engine)) {
        ps4_engine_off(&engine);
        return;
    }
    std::string have;
    for (size_t i = 1; i < args.size(); i++)
        have += (have.empty() ? "" : " ") + args[i];
    char add[256];
    if (!ps4_engine_args(args[0].c_str(), &engine, have.c_str(), 1, add, sizeof add))
        return;
    char name[64];
    std::printf("wineps4: %s: %s: started with %s (its settings page, or Settings > Diagnostics, turns this off)\n",
                base_name(args[0]).c_str(), ps4_engine_name(&engine, name, sizeof name), add);
    for (char *save, *word = strtok_r(add, " ", &save); word; word = strtok_r(nullptr, " ", &save))
        args.push_back(word);
}

// (v01.58) What is said when a program starts with the GPU hang trace or the flight recorder on, "" with neither:
// GTA IV's city ran at 2-4 frames a second for a switch left on after another game's hang. Its own settings go before the
// general ones, as program_profile (port/ps4_main.c) has it; on: as Mesa's ac_ps4_hang_trace reads them.
std::string gpu_trace_notice(const std::string &program, const std::string &name) {
    if (program.rfind("/app0/", 0) == 0)
        return {};  // (WinePS4's own tools: they draw nothing)
    GameProfile own;
    if (env_get("WINEPS4_PROFILES") != "0")
        own = profile_load(program);
    for (const char *key : {"RADV_PS4_FLIGHT", "RADV_PS4_TRACE"}) {
        const std::string v = own.has_env(key) ? own.env_value(key) : env_get(key);
        if (v.empty() || v == "0")
            continue;
        const bool flight = !std::strcmp(key, "RADV_PS4_FLIGHT");
        return std::string(flight ? "GPU flight recorder" : "GPU hang trace") + " is on: " + name + " will run " +
               (flight ? "many times slower. " : "slower. ") +
               (own.has_env(key) ? "Its settings page turns it off" : "Settings > Diagnostics turns it off");
    }
    return {};
}

// (v01.65) Programs are started by a thread of their own: the PS4 takes a good part of a second to start a process, up
// to 15 s when it is out of memory, and the desktop's loop, which gives a running game its controller and its frames their
// way to the screen, stood still that long (WINEPS4_ASYNC_START=0: as before).
extern "C" char **environ;

struct Starting {
    std::vector<std::string> args, env;  // (env: all of its environment, as it was when the user chose it)
    std::string name, trace;
    int mark;  // its place in programs_running until it has a process: below zero
};
std::mutex starting_lock;
std::condition_variable starting_wait;
std::deque<Starting> starting_queue;

// (program_lock held) a program that the desktop started has ended
void note_end(const std::string &name, int code) {
    // (v01.52) DXGI_ERROR_DEVICE_HUNG: port/ps4_wine_port.c's ac_ps4_gpu_hung ended it
    if (static_cast<uint32_t>(code) == 0x887a0006u)
        last_ended = name + " stopped the GPU, so WinePS4 closed it";
    else if (static_cast<uint32_t>(code) == 0xc0000017u)  // (v01.65: STATUS_NO_MEMORY, before its first instruction)
        last_ended = name + " could not start: no memory left. Close other programs first";
    else
        last_ended = name + " ended (exit code " + std::to_string(code) + ")";
    last_ended_code = code;
    ended_toasts.push_back(last_ended);
}

const char *const NO_PROCESS = "The PS4 gave it no process: it runs 7 Windows processes at once at most. Close a program first.";

void start_programs() {
    for (;;) {
        Starting s;
        {
            std::unique_lock guard(starting_lock);
            starting_wait.wait(guard, [] { return !starting_queue.empty(); });
            s = std::move(starting_queue.front());
            starting_queue.pop_front();
        }
        std::vector<char *> argv, envp;
        for (const std::string &a : s.args)
            argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        for (const std::string &e : s.env)
            envp.push_back(const_cast<char *>(e.c_str()));
        envp.push_back(nullptr);
        const unsigned before = exits.load();
        const int pid = ps4_launch_program_whole(argv.data(), envp.data());
        const int why = errno;
        {
            std::lock_guard guard(program_lock);
            programs_running.erase(s.mark);
            if (pid < 0) {
                // (Windows is ready when this thread starts something: the PS4 refused the process)
                start_errors.emplace_back(s.name, why == EAGAIN ? NO_PROCESS
                                                                : std::string("It could not start: ") + std::strerror(why));
            } else {
                if (!s.trace.empty())
                    ended_toasts.push_back(s.trace);  // (shown in the next frame, in place of "Starting ...")
                if (exits.load() != before && last_exit_pid.load() == pid)
                    note_end(s.name, last_exit_code.load());  // (it ended already)
                else
                    programs_running[pid] = s.name;
            }
        }
        if (pid >= 0 && !s.trace.empty())
            std::printf("wineps4: %s\n", s.trace.c_str());
        program_changed = true;
    }
}

bool start_later(const std::vector<std::string> &args, const std::vector<std::string> &env, const std::string &name,
                 const std::string &trace) {
    static const bool on = [] {
        if (env_get("WINEPS4_ASYNC_START") == "0")
            return false;
        std::thread(start_programs).detach();
        return true;
    }();
    static int mark = -1;
    if (!on)
        return false;
    Starting s{args, env, name, trace, mark--};
    // (the program's own variables go over the desktop's of the same name)
    for (char **e = environ; *e; e++) {
        const size_t key = std::strcspn(*e, "=") + 1;
        if (std::none_of(env.begin(), env.end(), [&](const std::string &own) { return own.compare(0, key, *e, std::min(key, std::strlen(*e))) == 0; }))
            s.env.push_back(*e);
    }
    {
        std::lock_guard guard(program_lock);
        programs_running[s.mark] = name;
    }
    {
        std::lock_guard guard(starting_lock);
        starting_queue.push_back(std::move(s));
    }
    starting_wait.notify_one();
    program_changed = true;
    return true;
}

// Starts a program as a process of its own (port/ps4_main.c); "" when it started, else why not. env:
// KEY=VALUE for its process only (v01.23, the Library's Start without Steam); pid_out: its process;
// own_args: with the launch options from its settings (not for an uninstaller, which can be the game's own exe)
std::string launch(std::vector<std::string> args, const std::vector<std::string> &env = {}, int *pid_out = nullptr,
                   bool own_args = true) {
    // its name: the program's, or the installer's for msiexec /i <file>, the script's for cmd /c
    const bool helper = args.size() > 2 && (args[0].find("msiexec") != std::string::npos || args[0].find("cmd.exe") != std::string::npos ||
                                            args[0].find("start.exe") != std::string::npos);
    const std::string name = args.empty() ? std::string() : base_name(helper ? args[2] : args[0]);
    add_one_process_switches(args);
    if (own_args) {
        add_profile_args(args);
        add_engine_args(args);
    }
    const std::string trace = args.empty() ? std::string() : gpu_trace_notice(args[0], name);
    if (!pid_out && ps4_wine_ready() && start_later(args, env, name, trace))
        return {};
    std::vector<char *> argv, envp;
    for (const std::string &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    for (const std::string &e : env)
        envp.push_back(const_cast<char *>(e.c_str()));
    envp.push_back(nullptr);
    ps4_desktop_phase("starting a program");
    const int pid = env.empty() ? ps4_launch_program(argv.data()) : ps4_launch_program_env(argv.data(), envp.data());
    if (pid < 0)
        return errno != EAGAIN      ? std::string("It could not start: ") + std::strerror(errno)
               : ps4_wine_ready() ? NO_PROCESS
                                    : "Windows is still being set up: try again in a moment.";
    if (!trace.empty())
        std::printf("wineps4: %s\n", trace.c_str());
    {
        std::lock_guard lock(program_lock);
        programs_running[pid] = name;
        if (!trace.empty())
            ended_toasts.push_back(trace);  // (shown in the next frame, in place of "Starting ...")
    }
    if (pid_out)
        *pid_out = pid;
    program_changed = true;
    return {};
}

// programs to start once Windows is ready: launch.txt, run.txt, and what's run while it's set up
std::mutex launch_lock;
std::vector<std::vector<std::string>> launch_queue;

void open_terminal();  // (below, with the windows' commands)
void use_background(const Background &b);  // (below, with Settings)

// Runs a program (.exe, .msi, .bat, a shortcut): its window comes up; a console program's output is in
// Terminal, which opens for it (as Windows opens a console window)
void run_program(const std::string &path) {
    std::vector<std::string> args;
    const std::string l = lower(path);
    bool console = false;
    if (ends_with(l, ".msi")) {
        args = {"C:\\windows\\system32\\msiexec.exe", "/i"};
    } else if (ends_with(l, ".bat") || ends_with(l, ".cmd")) {
        args = {"C:\\windows\\system32\\cmd.exe", "/c"};
        console = true;
    } else if (ends_with(l, ".lnk")) {
        // its program straight away (start.exe would take one of the 7 processes for a moment)
        std::string lnk_args;
        const std::string target = lnk_target(path, &lnk_args);
        if (!target.empty() && lnk_args.empty() && ends_with(lower(target), ".exe") && is_file(target)) {
            run_program(target);
            return;
        }
        if (!target.empty() && is_dir(target)) {  // (a folder's: Files, as Windows' Explorer)
            open_window(Kind::Files, target);
            return;
        }
        args = {"C:\\windows\\system32\\start.exe", "/unix"};
    } else {
        console = exe_is_console(existing_path(console_path(path)));
    }
    args.push_back(path);
    std::vector<std::string> recent = read_lines(RECENT_FILE), out{path};
    for (const std::string &r : recent)
        if (r != path && out.size() < 8)
            out.push_back(r);
    write_lines(RECENT_FILE, out);
    library_played(path);  // (one in the Library goes first in it)
    if (!ps4_wine_ready()) {
        // (Windows starts with the app: a few seconds): it starts when that's done
        std::lock_guard lock(launch_lock);
        const bool first = startonce::queue(launch_queue, args);
        toast = Toast{base_name(path) + (first ? " starts once Windows has started" : " is waiting for Windows already, and starts by itself"), now_seconds() + 6};
        return;
    }
    const std::string error = launch(args);
    if (!error.empty()) {
        show_message(base_name(path), error);
        return;
    }
    toast = Toast{"Starting " + base_name(path), now_seconds() + 3};
    if (console)
        open_terminal();
}

// An Internet shortcut opened. A steam: address goes to Steam's own program, which hands it to the
// Steam that runs (or starts Steam and then the game), as Windows' handler for steam: does
// (HKCR\steam\Shell\Open\Command); any other to start.exe, which asks Windows' handler for it.
// (v01.19: also the Library's Steam games, steam://rungameid/<appid> as their desktop shortcuts have it)
void open_url(const std::string &label, const std::string &url) {
    std::vector<std::string> args;
    if (lower(url).rfind("steam:", 0) == 0) {
        const std::string steam = existing_path(std::string(C_DRIVE) + "/Program Files (x86)/Steam/steam.exe");
        if (!is_file(steam)) {
            show_message(label, "Steam is not installed (C:\\Program Files (x86)\\Steam\\steam.exe).");
            return;
        }
        args = {steam, url};
    } else {
        args = {"C:\\windows\\system32\\start.exe", url};
    }
    if (!ps4_wine_ready()) {
        std::lock_guard lock(launch_lock);
        const bool first = startonce::queue(launch_queue, args);
        toast = Toast{label + (first ? " starts once Windows has started" : " is waiting for Windows already, and starts by itself"), now_seconds() + 6};
        return;
    }
    const std::string error = launch(args);
    if (!error.empty()) {
        show_message(label, error);
        return;
    }
    toast = Toast{"Starting " + label, now_seconds() + 3};
}

void open_url_shortcut(const std::string &path) {
    const UrlShortcut u = read_url_shortcut(path);
    std::string label = base_name(path);
    label = label.substr(0, label.size() - 4);
    if (u.url.empty()) {
        show_message(label, "This shortcut names no address.");
        return;
    }
    open_url(label, u.url);
}

// --- Files: the selection --------------------------------------------------------------------------

int files_rows(const Window &w);  // (below, with the layout)

std::vector<std::string> chosen_paths(const Window &w) {  // in the list's order
    std::vector<std::string> out;
    for (const Entry &e : w.entries)
        if (w.chosen.count(e.path))
            out.push_back(e.path);
    return out;
}

void keep_in_view(Window &w, int i) {
    const int rows = files_rows(w);
    if (i < w.scroll)
        w.scroll = static_cast<float>(i);
    else if (i >= w.scroll + rows)
        w.scroll = static_cast<float>(i - rows + 1);
}

void choose_only(Window &w, int i) {
    w.chosen.clear();
    if (i >= 0 && i < static_cast<int>(w.entries.size()))
        w.chosen.insert(w.entries[i].path);
    w.cursor = w.anchor = i;
}

// from the anchor to i (Shift)
void choose_range(Window &w, int i) {
    if (w.anchor < 0)
        w.anchor = w.cursor >= 0 ? w.cursor : i;
    w.chosen.clear();
    for (int k = std::min(w.anchor, i); k <= std::max(w.anchor, i); k++)
        if (k >= 0 && k < static_cast<int>(w.entries.size()))
            w.chosen.insert(w.entries[k].path);
    w.cursor = i;
}

void choose_toggle(Window &w, int i) {  // (Ctrl, or the row's check box)
    if (i < 0 || i >= static_cast<int>(w.entries.size()))
        return;
    const std::string &p = w.entries[i].path;
    if (!w.chosen.erase(p))
        w.chosen.insert(p);
    w.cursor = w.anchor = i;
}

void choose_all(Window &w) {
    for (const Entry &e : w.entries)
        w.chosen.insert(e.path);
}

// The entries a command is for: the chosen ones (the one the pointer is on when it isn't chosen:
// Windows' right click chooses it alone first)
std::vector<std::string> subject(Window &w, int row) {
    if (row >= 0 && row < static_cast<int>(w.entries.size()) && !w.chosen.count(w.entries[row].path))
        choose_only(w, row);
    return chosen_paths(w);
}

// --- Files: commands -----------------------------------------------------------------------------

// The list again (keeping the selection, by path): after a change in the folder; select: the entry to
// have chosen alone
void refresh(Window &w, const std::string &select = std::string()) {
    if (w.kind != Kind::Files)
        return;
    const std::string focus = !select.empty() ? select
                            : w.cursor >= 0 && w.cursor < static_cast<int>(w.entries.size()) ? w.entries[w.cursor].path : std::string();
    const float scroll = w.scroll;
    load_entries(w);
    w.scroll = scroll;
    std::set<std::string> still;
    for (const Entry &e : w.entries)
        if (select.empty() ? w.chosen.count(e.path) > 0 : e.path == select)
            still.insert(e.path);
    w.chosen.swap(still);
    w.cursor = w.anchor = -1;
    for (int i = 0; i < static_cast<int>(w.entries.size()); i++)
        if (w.entries[i].path == focus) {
            w.cursor = w.anchor = i;
            keep_in_view(w, i);
        }
}

void refresh_all(const std::vector<std::string> &folders) {
    for (Window &w : windows)
        if (w.kind == Kind::Files &&
            (folders.empty() || std::find(folders.begin(), folders.end(), w.path) != folders.end()))
            refresh(w);
}

// a path as Windows writes it when it is on C: (C:\users\ps4), else as the console's
std::string shown_path(const std::string &path) {
    if (path.empty())
        return "This PS4";
    const std::string c = C_DRIVE;
    if (path == c || path.rfind(c + "/", 0) == 0) {
        std::string rest = path.substr(c.size());
        std::replace(rest.begin(), rest.end(), '/', '\\');
        return "C:" + (rest.empty() ? std::string("\\") : rest);
    }
    return path;
}

// F2 / Rename: typed in place on a USB keyboard (the name without its extension chosen, as Windows
// does), else on the PS4's keyboard
void start_rename(Window &w, const std::string &path) {
    if (hwkeyboard_connected()) {
        const std::string name = base_name(path);
        const size_t dot = is_dir(path) ? std::string::npos : name.find_last_of('.');
        w.rename = LineEdit{true, name, dot == std::string::npos || dot == 0 ? name.size() : dot, 0};
        w.rename_path = path;
        w.address.active = w.search.active = false;
        return;
    }
    text_request = TextRequest{TextFor::Rename, path, w.id};
    if (!keyboard_open("Rename " + base_name(path), base_name(path))) {
        text_request = TextRequest{};
        show_message("Rename", "The system keyboard did not open.");
    }
}

// The name typed for path: renamed, and still chosen
void finish_rename(Window *w, const std::string &path, std::string name) {
    while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
        name.pop_back();
    while (!name.empty() && name.front() == ' ')
        name.erase(name.begin());
    if (name.empty() || name == base_name(path))
        return;
    // (Windows' rule on its C: drive; the console's file systems refuse only /)
    const bool windows_drive = path.rfind(std::string(C_DRIVE) + "/", 0) == 0;
    if (name.find('/') != std::string::npos || name == "." || name == ".." ||
        (windows_drive && name.find_first_of("\\:*?\"<>|") != std::string::npos)) {
        show_message("Rename", windows_drive ? "A file name can't contain any of these characters:  \\ / : * ? \" < > |"
                                             : "A name can't contain / or be . or ..");
        return;
    }
    const std::string to = folder_of(path) + "/" + name;
    const std::string error = rename_entry(path, to);
    if (!error.empty()) {
        show_message("Rename", error);
        return;
    }
    if (w)
        refresh(*w, to);
    refresh_all({folder_of(path)});
}

// New folder / New text document: made at once, then named (as Windows does)
void make_new(Window &w, bool folder) {
    if (w.path.empty() || w.path == RECYCLE_DIR)
        return;
    const std::string name = folder ? unique_name(w.path, "New folder", "") : unique_name(w.path, "New Text Document", ".txt");
    const std::string path = w.path + "/" + name;
    const std::string error = folder ? make_folder(path) : make_file(path);
    if (!error.empty()) {
        show_message(folder ? "New folder" : "New text document", error);
        return;
    }
    refresh(w, path);
    start_rename(w, path);
}

void cut_copy(const std::vector<std::string> &paths, bool cut) {
    if (paths.empty())
        return;
    clipboard = Clipboard{paths, cut};
    const std::string what = paths.size() == 1 ? base_name(paths[0]) : std::to_string(paths.size()) + " items";
    toast = Toast{std::string(cut ? "Cut " : "Copied ") + what + ": Paste in a folder (Ctrl+V)", now_seconds() + 3};
}

void paste_into(const std::string &folder) {
    if (clipboard.paths.empty() || folder.empty() || folder == RECYCLE_DIR)
        return;
    if (!job_paste(clipboard.paths, clipboard.cut, folder)) {
        show_message("Paste", "Wait for the copy that is running to finish.");
        return;
    }
    if (clipboard.cut)
        clipboard = Clipboard{};  // moved: nothing left to paste
}

// --- the Recycle Bin ---------------------------------------------------------------------------------
// Deleted files move into RECYCLE_DIR under a name of their own, and its .index has a line for each,
// "<its name in the bin>\t<where it was>": Restore puts it back, emptying the bin deletes them for good.
// A file on another drive than /data's (a USB drive's) is deleted for good at once, after a question,
// as Windows does for removable drives.

std::string bin_index() { return std::string(RECYCLE_DIR) + "/.index"; }

std::map<std::string, std::string> bin_origins() {
    std::map<std::string, std::string> map;
    for (const std::string &l : read_lines(bin_index().c_str())) {
        const size_t tab = l.find('\t');
        if (tab != std::string::npos)
            map[l.substr(0, tab)] = l.substr(tab + 1);
    }
    return map;
}

bool in_bin(const std::string &path) { return path.rfind(std::string(RECYCLE_DIR) + "/", 0) == 0; }

bool same_drive(const std::string &a, const std::string &b) {
    struct stat x{}, y{};
    return stat(a.c_str(), &x) == 0 && stat(b.c_str(), &y) == 0 && x.st_dev == y.st_dev;
}

// name split for unique_name: "report", ".txt" (a folder's name whole)
std::pair<std::string, std::string> stem_ext(const std::string &name, bool dir) {
    const size_t dot = dir ? std::string::npos : name.find_last_of('.');
    if (dot == std::string::npos || dot == 0)
        return {name, std::string()};
    return {name.substr(0, dot), name.substr(dot)};
}

std::string recycle(const std::vector<std::string> &paths) {
    mkdir(RECYCLE_DIR, 0777);
    std::vector<std::string> lines = read_lines(bin_index().c_str());
    std::string error;
    for (const std::string &p : paths) {
        if (p == RECYCLE_DIR || in_bin(p))
            continue;
        const auto [stem, ext] = stem_ext(base_name(p), is_dir(p));
        const std::string name = unique_name(RECYCLE_DIR, stem, ext);
        if (rename(p.c_str(), (std::string(RECYCLE_DIR) + "/" + name).c_str()) != 0) {
            error = "Could not move " + base_name(p) + " to the Recycle Bin: " + std::strerror(errno);
            break;
        }
        lines.push_back(name + "\t" + p);
    }
    write_lines(bin_index().c_str(), lines);
    return error;
}

// The bin's entries back where they were (a folder made again if it's gone; a new name if one is there)
std::string restore(const std::vector<std::string> &paths) {
    const auto origins = bin_origins();
    std::set<std::string> done;
    std::string error;
    for (const std::string &p : paths) {
        auto it = origins.find(base_name(p));
        if (it == origins.end()) {
            error = "Where " + base_name(p) + " was is not known: drag it to a folder.";
            continue;
        }
        std::string to = it->second;
        const std::string folder = folder_of(to);
        for (size_t at = 1; at != std::string::npos && at < folder.size(); at = folder.find('/', at + 1))
            mkdir(folder.substr(0, folder.find('/', at + 1)).c_str(), 0777);
        if (is_file(to) || is_dir(to)) {
            const auto [stem, ext] = stem_ext(base_name(to), is_dir(p));
            to = folder + "/" + unique_name(folder, stem, ext);
        }
        if (rename(p.c_str(), to.c_str()) != 0) {
            error = "Could not restore " + base_name(p) + ": " + std::strerror(errno);
            continue;
        }
        done.insert(base_name(p));
    }
    std::vector<std::string> lines;
    for (const std::string &l : read_lines(bin_index().c_str()))
        if (!done.count(l.substr(0, l.find('\t'))))
            lines.push_back(l);
    write_lines(bin_index().c_str(), lines);
    return error;
}

void ask_delete(const std::vector<std::string> &paths) {
    const bool one = paths.size() == 1;
    show_message(one ? "Delete " + base_name(paths[0]) + "?" : "Delete these " + std::to_string(paths.size()) + " items?",
                 std::string(one && is_dir(paths[0]) ? "The folder and everything in it are" : one ? "It is" : "They are") +
                     " deleted for good: they do not go to the Recycle Bin.");
    dialog.kind = DialogKind::Delete;
    dialog.paths = paths;
}

// Delete: into the Recycle Bin on /data's drive, else (and forever: Shift+Delete, the bin's own) for
// good after a question
void delete_paths(const std::vector<std::string> &paths, bool forever) {
    if (paths.empty())
        return;
    bool to_bin = !forever;
    for (const std::string &p : paths)
        if (in_bin(p) || p == RECYCLE_DIR || !same_drive(p, DATA_DIR))
            to_bin = false;
    if (!to_bin) {
        ask_delete(paths);
        return;
    }
    const std::string error = recycle(paths);
    std::vector<std::string> folders{RECYCLE_DIR};
    for (const std::string &p : paths)
        folders.push_back(folder_of(p));
    refresh_all(folders);
    if (!error.empty())
        show_message("Delete", error);
    else
        toast = Toast{(paths.size() == 1 ? base_name(paths[0]) : std::to_string(paths.size()) + " items") + " moved to the Recycle Bin",
                      now_seconds() + 3};
}

void empty_bin() {
    std::vector<std::string> all;
    for (const Entry &e : list_dir(RECYCLE_DIR))
        all.push_back(e.path);
    if (all.empty())
        return;
    if (!job_delete(all)) {
        show_message("Empty Recycle Bin", "Wait for the copy that is running to finish.");
        return;
    }
    write_lines(bin_index().c_str(), {});
}

// --- Files: the address bar's parts --------------------------------------------------------------

struct Crumb {
    std::string label, path;
};

std::vector<Crumb> crumbs(const std::string &path) {
    std::vector<Crumb> list{{"This PS4", ""}};
    if (path.empty())
        return list;
    std::string root, rest;
    const std::string c = C_DRIVE, bin = RECYCLE_DIR;
    if (path == bin || path.rfind(bin + "/", 0) == 0) {
        list = {{"Recycle Bin", bin}};
        rest = path.substr(bin.size());
        root = bin;
    } else if (path == c || path.rfind(c + "/", 0) == 0) {
        list.push_back({"Local Disk (C:)", c});
        rest = path.substr(c.size());
        root = c;
    } else {
        list.push_back({"PS4 (/)", "/"});
        rest = path == "/" ? std::string() : path;
    }
    std::string at = root;
    for (size_t i = 1; i <= rest.size() && !rest.empty();) {
        const size_t end = std::min(rest.find('/', i), rest.size());
        if (end > i) {
            at += "/" + rest.substr(i, end - i);
            list.push_back({rest.substr(i, end - i), at});
        }
        i = end + 1;
    }
    return list;
}

// The address typed: a folder goes there, a file opens in its folder, chosen
void open_entry(Window &w, const Entry &e);
void go_to_address(Window &w, const std::string &typed) {
    std::string t = typed;
    while (!t.empty() && t.back() == ' ')
        t.pop_back();
    if (t.empty() || lower(t) == "this ps4") {
        navigate(w, "");
        return;
    }
    std::string path = existing_path(console_path(t));
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    if (is_dir(path)) {
        navigate(w, path);
    } else if (is_file(path)) {
        navigate(w, folder_of(path));
        refresh(w, path);
    } else {
        show_message("Files", "WinePS4 can't find '" + typed + "'. Check the spelling and try again.");
    }
}

void go_up(Window &w) {
    if (w.path.empty())
        return;
    for (const Entry &p : places())
        if (w.path == p.path) {
            navigate(w, "");
            return;
        }
    navigate(w, w.path == "/" ? std::string() : folder_of(w.path));
}

void go_back(Window &w) {
    if (w.back.empty())
        return;
    const std::string to = w.back.back();
    w.back.pop_back();
    w.forward.push_back(w.path);
    navigate(w, to, false);
}

void go_forward(Window &w) {
    if (w.forward.empty())
        return;
    const std::string to = w.forward.back();
    w.forward.pop_back();
    w.back.push_back(w.path);
    navigate(w, to, false);
}

// --- dragging files: onto a folder, another Files window, a place, the desktop or the Recycle Bin ---

struct DraggedFiles {
    bool pending = false;  // pressed on an entry: a drag once the pointer has moved far enough
    bool active = false;
    float x0 = 0, y0 = 0;  // where it was pressed
    std::vector<std::string> paths;
    std::string label;
    Icon icon = Icon::File;
    int click_row = -1;  // let go without a drag: this row chosen alone (it was one of several)
    int window = 0;      // the Files window they come from
};
DraggedFiles dragged;
bool key_ctrl = false, key_shift = false, key_alt = false;  // a USB keyboard's, held

int number_after(const std::string &key, const char *prefix);  // (below, with the menus)
std::string desktop_icon_folder(int i);                          // (below, with the desktop's icons)

// The folder a drop at key goes into ("" for none): a folder's row, a place, a part of the address,
// a Files window's own folder, the desktop (the user's Desktop folder), the Recycle Bin's icon
std::string drop_folder(const std::string &key) {
    if (key == "desktop")
        return user_folder("Desktop");
    if (key.rfind("icon:", 0) == 0)
        return desktop_icon_folder(number_after(key, "icon:"));
    if (key.rfind("win:", 0) != 0)
        return {};
    Window *w = find_window(number_after(key, "win:"));
    if (!w || w->kind != Kind::Files)
        return {};
    const std::string part = key.substr(key.find(':', 4) + 1);
    if (part.rfind("row", 0) == 0 || part.rfind("check", 0) == 0) {
        const int row = number_after(part, part[0] == 'r' ? "row" : "check");
        if (row >= 0 && row < static_cast<int>(w->entries.size()) && w->entries[row].dir)
            return w->entries[row].path;
    }
    if (part.rfind("nav", 0) == 0) {
        const auto list = places();
        const int i = number_after(part, "nav");
        return i >= 0 && i < static_cast<int>(list.size()) ? list[i].path : std::string();
    }
    if (part.rfind("crumb", 0) == 0) {
        const auto list = crumbs(w->path);
        const int i = number_after(part, "crumb");
        return i >= 0 && i < static_cast<int>(list.size()) ? list[i].path : std::string();
    }
    return w->path;  // ("" for This PS4: nothing)
}

// What a drop into folder does: 0 nothing, 1 move, 2 copy, 3 into the Recycle Bin (Windows' rule:
// a move on the same drive, a copy onto another; Ctrl copies, Shift moves)
int drop_effect(const std::string &folder) {
    if (folder.empty() || dragged.paths.empty())
        return 0;
    for (const std::string &p : dragged.paths)
        if (folder == p || folder.rfind(p + "/", 0) == 0)
            return 0;  // (onto itself, into itself)
    if (folder == RECYCLE_DIR)
        return std::all_of(dragged.paths.begin(), dragged.paths.end(), in_bin) ? 0 : 3;
    if (std::all_of(dragged.paths.begin(), dragged.paths.end(), [&](const std::string &p) { return folder_of(p) == folder; }))
        return 0;  // (where they are already)
    if (key_ctrl)
        return 2;
    if (key_shift)
        return 1;
    return same_drive(dragged.paths[0], folder) ? 1 : 2;
}

// Let go over key
void drop_dragged(const std::string &key) {
    const std::string folder = drop_folder(key);
    const int effect = drop_effect(folder);
    if (effect == 3) {
        delete_paths(dragged.paths, false);
    } else if (effect && !job_paste(dragged.paths, effect == 1, folder)) {
        show_message(effect == 1 ? "Move" : "Copy", "Wait for the copy that is running to finish.");
    }
}

void draw_dragged(Canvas &c) {
    const Input &in = last_input;
    const std::string folder = drop_folder(hover);
    const int effect = drop_effect(folder);
    const int x = static_cast<int>(in.x) + 18, y = static_cast<int>(in.y) + 14;
    const std::string where = place_title(folder);
    const std::string what = effect == 1 ? "Move to " + where : effect == 2 ? "+ Copy to " + where
                           : effect == 3 ? "Move to the Recycle Bin" : dragged.label;
    const int w = std::min(560, c.text_width(what, 14) + 64);
    panel(c, x, y, w, 40, 6, POPUP_BG, POPUP_BORDER);
    draw_icon(c, dragged.icon, x + 22, y + 20, 22);
    if (dragged.paths.size() > 1) {  // the count, as Windows' badge
        const std::string n = std::to_string(dragged.paths.size());
        const int bw = std::max(20, c.text_width(n, 12, Weight::Bold) + 10);
        c.fill_round_rect(x + 26, y + 2, bw, 18, 9, ACCENT);
        c.text_centered(x + 26 + bw / 2, y + 16, n, 12, ACCENT_TEXT, Weight::Bold);
    }
    c.text(x + 44, y + 26, what, 14, TEXT, Weight::Regular, w - 52);
}

// --- Properties ------------------------------------------------------------------------------------

std::string mode_text(mode_t m) {
    std::string s = S_ISDIR(m) ? "d" : "-";
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        s += (m & (0400 >> i)) ? rwx[i] : '-';
    return s;
}

void show_properties(const std::vector<std::string> &paths, const Entry *place) {
    if (place && place->path.empty())
        return;
    if (paths.size() > 1) {
        long long items = 0, bytes = 0;
        for (const std::string &p : paths)
            bytes += folder_size(p, items);
        show_message(std::to_string(paths.size()) + " items",
                     "Location: " + shown_path(folder_of(paths[0])) + "\nSize: " + size_text(bytes) + " (" +
                         std::to_string(bytes) + " bytes)\nContains: " + std::to_string(items) + " items in all");
        return;
    }
    const std::string path = paths.empty() ? (place ? place->path : std::string()) : paths[0];
    struct stat st{};
    if (path.empty() || stat(path.c_str(), &st) != 0) {
        show_message("Properties", "It can't be read: " + std::string(std::strerror(errno)));
        return;
    }
    Entry e;
    e.name = place ? place->name : base_name(path);
    e.dir = S_ISDIR(st.st_mode);
    e.icon = place ? place->icon : icon_for(e.name, e.dir);
    std::string text = "Type: " + type_text(e) + "\nLocation: " + shown_path(folder_of(path));
    if (e.dir) {
        long long items = 0;
        const long long bytes = folder_size(path, items);
        text += "\nSize: " + size_text(bytes) + " (" + std::to_string(bytes) + " bytes)\nContains: " +
                std::to_string(std::max(0ll, items - 1)) + " items";
        const std::string room = space_note(path);
        if (!room.empty())
            text += "\nDrive: " + room;
    } else {
        text += "\nSize: " + size_text(st.st_size) + " (" + std::to_string(static_cast<long long>(st.st_size)) + " bytes)";
    }
    text += "\nModified: " + date_text(st.st_mtime) + "\nAccessed: " + date_text(st.st_atime);
    char owner[96];
    std::snprintf(owner, sizeof owner, "\nPermissions: %s (%o), owner %u, group %u", mode_text(st.st_mode).c_str(),
                  static_cast<unsigned>(st.st_mode & 07777), static_cast<unsigned>(st.st_uid), static_cast<unsigned>(st.st_gid));
    text += owner;
    show_message(e.name + " properties", text);
}

// --- opening a file ------------------------------------------------------------------------------

void open_editor(Kind kind, const std::string &path);  // (below, with Notepad and the hex editor)

// a file with no NUL in its first 4 KiB (text, as Notepad would show it)
bool looks_like_text(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    unsigned char head[4096];
    const size_t n = std::fread(head, 1, sizeof head, f);
    std::fclose(f);
    return std::find(head, head + n, 0) == head + n;
}

void open_file(const Entry &e);

void open_entry(Window &w, const Entry &e) {
    if (e.dir) {
        navigate(w, e.path);
        return;
    }
    open_file(e);
}

// A file opened (a double click): a program runs, a picture can be the background, the others open in
// Notepad (text) or the hex editor
void open_file(const Entry &e) {
    if (in_bin(e.path)) {
        toast = Toast{"Restore it first (right-click it: Restore)", now_seconds() + 3};
        return;
    }
    if (ends_with(lower(e.name), ".url")) {
        open_url_shortcut(e.path);
    } else if (is_program(e.name)) {
        run_program(e.path);
    } else if (is_picture_name(e.name)) {
        show_message("Use " + e.name + " as the background?", "It fills the desktop. Settings > Personalization has the others.");
        dialog.kind = DialogKind::Wallpaper;
        dialog.program = e.path;
    } else {
        struct stat st{};
        const bool small = stat(e.path.c_str(), &st) == 0 && st.st_size < (16 << 20);
        open_editor(small && (is_text_name(e.name) || looks_like_text(e.path)) ? Kind::Notepad : Kind::HexEditor, e.path);
    }
}

// --- Files' commands: the command bar, the right-click menu and the keyboard -------------------

void files_command(Window &w, const std::string &cmd, int row = -1) {
    const bool place = w.path.empty();
    const Entry *e = row >= 0 && row < static_cast<int>(w.entries.size()) ? &w.entries[row] : nullptr;
    if (cmd == "lib-add") {
        if (e)
            library_add_file(e->path);
        return;
    }
    if (cmd == "open" || cmd == "open-new" || cmd == "notepad" || cmd == "hex" || cmd == "wallpaper" || cmd == "shortcut") {
        if (!e && w.cursor >= 0 && w.cursor < static_cast<int>(w.entries.size()))
            e = &w.entries[w.cursor];
        if (!e)
            return;
        const Entry it = *e;
        if (cmd == "open")
            open_entry(w, it);
        else if (cmd == "shortcut")
            create_desktop_shortcut(it.path);
        else if (cmd == "open-new" && it.dir)
            open_window(Kind::Files, it.path);
        else if (cmd == "notepad" && !it.dir)
            open_editor(Kind::Notepad, it.path);
        else if (cmd == "hex" && !it.dir)
            open_editor(Kind::HexEditor, it.path);
        else if (cmd == "wallpaper") {
            Background b;
            b.kind = BgKind::Photo;
            b.photo = it.path;
            use_background(b);
        }
    } else if ((cmd == "cut" || cmd == "copy") && !place) {
        cut_copy(subject(w, row), cmd == "cut");
    } else if (cmd == "copy-path") {
        std::string text;
        for (const std::string &p : subject(w, row))
            text += (text.empty() ? "" : "\n") + shown_path(p);
        if (text.empty())
            text = shown_path(w.path);
        text_clipboard = text;
        toast = Toast{"Copied its path: paste it into a program (Ctrl+V)", now_seconds() + 3};
    } else if (cmd == "paste") {
        paste_into(w.path);
    } else if (cmd == "paste-into" && e && e->dir) {
        paste_into(e->path);
    } else if (cmd == "rename" && !place) {
        const auto list = subject(w, row);
        if (!list.empty() && !in_bin(list[0]))
            start_rename(w, list[0]);
    } else if ((cmd == "delete" || cmd == "delete-now") && !place) {
        delete_paths(subject(w, row), cmd == "delete-now");
    } else if (cmd == "restore") {
        const std::string error = restore(subject(w, row));
        refresh_all({});
        if (!error.empty())
            show_message("Restore", error);
    } else if (cmd == "empty-bin") {
        if (!list_dir(RECYCLE_DIR).empty()) {
            show_message("Empty the Recycle Bin?", "Everything in it is deleted for good.");
            dialog.kind = DialogKind::EmptyBin;
        }
    } else if (cmd == "properties") {
        if (place && e)
            show_properties({}, e);
        else if (e || !w.chosen.empty())
            show_properties(subject(w, row), nullptr);
        else if (!place)
            show_properties({w.path}, nullptr);
    } else if (cmd == "new-folder") {
        make_new(w, true);
    } else if (cmd == "new-file") {
        make_new(w, false);
    } else if (cmd.rfind("sort", 0) == 0) {
        const int by = cmd[4] - '0';
        w.sort_down = w.sort_by == by ? !w.sort_down : by == SORT_DATE || by == SORT_SIZE;
        w.sort_by = by;
        refresh(w);
    } else if (cmd == "refresh") {
        refresh(w);
    } else if (cmd == "select-all") {
        choose_all(w);
    } else if (cmd == "select-none") {
        w.chosen.clear();
    } else if (cmd == "up") {
        go_up(w);
    } else if (cmd == "back") {
        go_back(w);
    } else if (cmd == "forward") {
        go_forward(w);
    }
}

// --- the right-click menu ---------------------------------------------------------------------

int number_after(const std::string &key, const char *prefix) {
    return std::atoi(key.c_str() + std::strlen(prefix));
}

std::string selected_icon;                // a desktop icon clicked once
const std::vector<Entry> &desktop_files();  // (below, with the desktop's icons)
void open_desktop_icon(int i);

void open_menu(const std::string &target, float px, float py) {
    std::vector<MenuItem> items;
    const auto sep = [&] { items.push_back({"", "", false}); };
    if (target.rfind("dfile:", 0) == 0) {
        const int i = number_after(target, "dfile:");
        if (i >= static_cast<int>(desktop_files().size()))
            return;
        const Entry &e = desktop_files()[i];
        selected_icon = target;
        items.push_back({is_program(e.name) ? "Run" : "Open", "dfile-open"});
        if (!e.dir)
            items.push_back({"Edit in Notepad", "dfile-notepad"});
        items.push_back({"Open file location", "dfile-location"});
        if (!e.dir && library_accepts(e.path))
            items.push_back({"Add to Library", "dfile-library"});
        sep();
        items.push_back({"Cut", "dfile-cut"});
        items.push_back({"Copy", "dfile-copy"});
        items.push_back({"Rename", "dfile-rename"});
        items.push_back({"Delete", "dfile-delete"});
        sep();
        items.push_back({"Properties", "dfile-properties"});
    } else if (target == "desktop" || target.rfind("icon:", 0) == 0) {
        if (target != "desktop")
            items.push_back({"Open", "icon-open"}), sep();
        items.push_back({"Open Files", "files"});
        items.push_back({"Open Terminal", "terminal"});
        items.push_back({"Settings", "settings"});
        sep();
        items.push_back({"Paste", "paste-desktop", !clipboard.paths.empty()});
        items.push_back({"Refresh", "refresh-all"});
    } else if (target.rfind("taskbar:", 0) == 0) {
        const int i = number_after(target, "taskbar:");
        if (i <= 1) {
            items.push_back({"Files", "files"});
            items.push_back({"Terminal", "terminal"});
            items.push_back({"Settings", "settings"});
            items.push_back({"Task Manager", "taskmgr"});
            sep();
            items.push_back({"Restart WinePS4", "restart"});
            items.push_back({"Exit to the PS4 menu", "exit"});
        } else {
            const char *kinds[] = {"files", "terminal", "settings"};
            const char *names[] = {"New Files window", "Terminal", "Settings"};
            items.push_back({names[i - 2], kinds[i - 2]});
            sep();
            items.push_back({"Close window", "close-kind"});
        }
    } else if (target.rfind("edtask:", 0) == 0) {  // Notepad's or the hex editor's window
        items.push_back({"Close window", "edtask-close"});
    } else if (target.rfind("wtask:", 0) == 0) {  // a Windows program's window
        items.push_back({"Close window", "wtask-close"});
        items.push_back({"Paste text", "wtask-paste", !text_clipboard.empty()});
        items.push_back({"Create shortcut on the desktop", "wtask-shortcut"});
        sep();
        items.push_back({"End task", "wtask-end"});
        items.push_back({"Task Manager", "taskmgr"});
    } else if (target.rfind("lib", 0) == 0) {  // the Library's
        library_menu(target, items);
    } else if (target == "tests") {  // (v01.33) Start's Tests pin
        items.push_back({"Wine test (64-bit)", "test:4"});
        items.push_back({"32-bit test", "test:6"});
        items.push_back({"Window test", "test:7"});
        items.push_back({"HTTPS test", "test:12"});
        items.push_back({"Video test", "test:13"});
    } else if (target == "taskbar") {
        items.push_back({"Task Manager", "taskmgr"});
        items.push_back({"Settings", "settings"});
    } else if (target.rfind("win:", 0) == 0) {
        const int id = number_after(target, "win:");
        const std::string part = target.substr(target.find(':', 4) + 1);
        Window *w = find_window(id);
        if (!w)
            return;
        const bool row_part = part.rfind("row", 0) == 0 || part.rfind("check", 0) == 0;
        if (part == "title" || part.rfind("cap", 0) == 0 || part.rfind("edge", 0) == 0) {
            items.push_back({"Restore", "restore", w->maximized});
            items.push_back({"Minimize", "minimize"});
            items.push_back({"Maximize", "maximize", !w->maximized});
            sep();
            items.push_back({"Close", "close"});
        } else if (w->kind == Kind::Files && part == "menunew") {
            items.push_back({"Folder", "new-folder", !w->path.empty()});
            items.push_back({"Text document", "new-file", !w->path.empty()});
        } else if (w->kind == Kind::Files && part == "menusort") {
            static const char *const sorts[] = {"Name", "Date modified", "Type", "Size"};
            for (int i = 0; i < 4; i++)
                items.push_back({std::string(w->sort_by == i ? (w->sort_down ? "\xe2\x86\x93 " : "\xe2\x86\x91 ") : "    ") + sorts[i],
                                 "sort" + std::to_string(i), !w->path.empty()});
        } else if (w->kind == Kind::Files && row_part) {
            const int row = number_after(part, part[0] == 'r' ? "row" : "check");
            if (row >= static_cast<int>(w->entries.size()))
                return;
            const std::vector<std::string> list = subject(*w, row);
            const Entry &e = w->entries[row];
            const bool place = w->path.empty(), many = list.size() > 1, bin = in_bin(e.path);
            if (bin) {
                items.push_back({"Restore", "restore"});
                sep();
                items.push_back({"Cut", "cut"});
                sep();
                items.push_back({"Delete for good", "delete-now"});
            } else {
                if (!many) {
                    items.push_back({is_program(e.name) ? "Run" : "Open", "open"});
                    if (e.dir)
                        items.push_back({"Open in new window", "open-new"});
                    if (!e.dir) {
                        items.push_back({"Edit in Notepad", "notepad"});
                        items.push_back({"Open in Hex editor", "hex"});
                    }
                    if (!e.dir && is_picture_name(e.name))
                        items.push_back({"Set as desktop background", "wallpaper"});
                    if (folder_of(e.path) != user_folder("Desktop"))
                        items.push_back({"Create shortcut on the desktop", "shortcut"});
                    if (!e.dir && library_accepts(e.path))
                        items.push_back({"Add to Library", "lib-add"});
                }
                if (!place) {
                    sep();
                    items.push_back({"Cut", "cut"});
                    items.push_back({"Copy", "copy"});
                    if (e.dir && !many)
                        items.push_back({"Paste into folder", "paste-into", !clipboard.paths.empty()});
                    items.push_back({"Copy as path", "copy-path"});
                    sep();
                    items.push_back({"Rename", "rename", !many});
                    items.push_back({"Delete", "delete"});
                    items.push_back({"Delete for good", "delete-now"});
                }
            }
            sep();
            items.push_back({"Properties", "properties"});
        } else if (w->kind == Kind::Files) {
            const bool place = w->path.empty(), bin = w->path == RECYCLE_DIR;
            static const char *const sorts[] = {"Name", "Date modified", "Type", "Size"};
            for (int i = 0; i < 4; i++)
                items.push_back({std::string(w->sort_by == i ? (w->sort_down ? "\xe2\x86\x93 " : "\xe2\x86\x91 ") : "    ") + "Sort by " + sorts[i],
                                 "sort" + std::to_string(i), !place});
            items.push_back({"Refresh", "refresh"});
            if (bin) {
                sep();
                items.push_back({"Empty Recycle Bin", "empty-bin", !w->entries.empty()});
            } else if (!place) {
                sep();
                items.push_back({"Paste", "paste", !clipboard.paths.empty()});
                sep();
                items.push_back({"New folder", "new-folder"});
                items.push_back({"New text document", "new-file"});
                sep();
                items.push_back({"Select all", "select-all"});
                items.push_back({"Copy as path", "copy-path"});
                items.push_back({"Properties", "properties"});
            }
        } else if (w->kind == Kind::Terminal) {
            items.push_back({"Scroll to the end", "terminal-end"});
            sep();
            items.push_back({"Close", "close"});
        } else if (w->kind == Kind::Notepad) {
            items.push_back({"Undo", "note-undo", w->text && !w->text->undo.empty()});
            sep();
            items.push_back({"Cut", "note-cut"});
            items.push_back({"Copy", "note-copy"});
            items.push_back({"Paste", "note-paste", !text_clipboard.empty()});
            items.push_back({"Type text here", "note-type"});
            sep();
            items.push_back({"Select all", "note-all"});
            items.push_back({"Save", "note-save"});
        } else if (w->kind == Kind::HexEditor) {
            items.push_back({"Go to offset", "hex-goto"});
            items.push_back({"Write bytes here", "hex-bytes"});
            sep();
            items.push_back({"Save", "hex-save", w->hex && !w->hex->edits.empty()});
            items.push_back({"Undo all changes", "hex-revert", w->hex && !w->hex->edits.empty()});
        } else {
            items.push_back({"Close", "close"});
        }
    } else {
        return;
    }
    int h = 8;
    for (const MenuItem &it : items)
        h += it.action.empty() ? MENU_SEPARATOR_H : MENU_ITEM_H;
    menu.open = true;
    menu.items = items;
    menu.target = target;
    // at the pointer, inside the screen (above the taskbar)
    menu.x = std::min(static_cast<int>(px), W - MENU_W - 8);
    menu.y = static_cast<int>(py) + h > H - TASKBAR_H - 4 ? std::max(8, static_cast<int>(py) - h) : static_cast<int>(py);
}

void request_close(int id);              // (below, with the editors: asks first about unsaved changes)
void editor_command(Window &w, const std::string &cmd);

void menu_action(const std::string &action) {
    const std::string target = menu.target;
    menu.open = false;
    Window *w = nullptr;
    std::string part;
    if (target.rfind("win:", 0) == 0) {
        w = find_window(number_after(target, "win:"));
        part = target.substr(target.find(':', 4) + 1);
    }
    if (action.rfind("test:", 0) == 0) start_action(number_after(action, "test:"));
    else if (action == "files") open_window(Kind::Files, "");
    else if (action == "terminal") open_window(Kind::Terminal);
    else if (action == "settings") open_window(Kind::Settings);
    else if (action == "refresh-all") refresh_all({});
    else if (action == "paste-desktop") paste_into(user_folder("Desktop"));
    else if (action.rfind("dfile-", 0) == 0) {
        const int i = number_after(target, "dfile:");
        if (i >= static_cast<int>(desktop_files().size()))
            return;
        const Entry e = desktop_files()[i];
        if (action == "dfile-open") {
            if (e.dir)
                open_window(Kind::Files, e.path);
            else
                open_file(e);
        } else if (action == "dfile-notepad") {
            open_editor(Kind::Notepad, e.path);
        } else if (action == "dfile-location") {
            Window *f = open_window(Kind::Files, folder_of(e.path));
            refresh(*f, e.path);
        } else if (action == "dfile-cut" || action == "dfile-copy") {
            cut_copy({e.path}, action == "dfile-cut");
        } else if (action == "dfile-rename") {
            text_request = TextRequest{TextFor::Rename, e.path, 0};
            if (!keyboard_open("Rename " + e.name, e.name))
                text_request = TextRequest{};
        } else if (action == "dfile-delete") {
            delete_paths({e.path}, false);
        } else if (action == "dfile-properties") {
            show_properties({e.path}, nullptr);
        } else if (action == "dfile-library") {
            library_add_file(e.path);
        }
    }
    else if (action.rfind("libm-", 0) == 0) library_menu_action(action, target);
    else if (action == "restart") { ps4_end_programs(); sceSystemServiceLoadExec("/app0/eboot.bin", nullptr); }
    else if (action == "exit") { ps4_boot_trace("shell: exit to the PS4 menu"); ps4_end_programs(); usbmouse_stop(); exit(0); }
    else if (action == "icon-open") open_desktop_icon(number_after(target, "icon:"));
    else if (action == "taskmgr") open_window(Kind::TaskManager);
    else if (action == "close-kind") {
        const int i = number_after(target, "taskbar:");
        const Kind kind = i == 2 ? Kind::Files : i == 3 ? Kind::Terminal : Kind::Settings;
        windows.erase(std::remove_if(windows.begin(), windows.end(), [&](const Window &x) { return x.kind == kind; }), windows.end());
    } else if (action == "edtask-close") {
        request_close(number_after(target, "edtask:"));
    } else if (action == "wtask-close" || action == "wtask-end" || action == "wtask-paste" || action == "wtask-shortcut") {
        const uint64_t hwnd = std::strtoull(target.c_str() + 6, nullptr, 10);
        for (const WinTask &t : program_tasks)
            if (t.hwnd == hwnd) {
                if (action == "wtask-shortcut") {  // its program's, from the processes' list
                    refresh_processes(true);
                    std::string image;
                    for (const ProcessView &v : process_views)
                        if (v.pid == t.pid)
                            image = existing_path(console_path(v.image));
                    if (image.empty() || !is_file(image))
                        show_message("Create shortcut", "Its program's file was not found.");
                    else
                        create_desktop_shortcut(image);
                } else if (action == "wtask-close") {
                    winwin_command(hwnd, 0xf060);  // SC_CLOSE
                } else if (action == "wtask-paste") {  // (typed into it, as the PS4's keyboard's text is)
                    winwin_command(hwnd, PS4_SC_ACTIVATE);
                    desktop_on_top = false;
                    winwin_text(text_clipboard);
                } else {
                    ps4_local_kill(t.pid);
                }
            }
    }
    if (!w)
        return;
    if (action == "restore" && part.rfind("row", 0) != 0 && part.rfind("check", 0) != 0) {
        if (w->maximized)
            toggle_maximize(*w);
    } else if (action == "maximize" && !w->maximized) toggle_maximize(*w);
    else if (action == "minimize") w->minimized = true;
    else if (action == "close") request_close(w->id);
    else if (action == "terminal-end") w->scroll = 0;
    else if (action.rfind("note-", 0) == 0 || action.rfind("hex-", 0) == 0) editor_command(*w, action);
    else if (w->kind == Kind::Files) {
        const bool row_part = part.rfind("row", 0) == 0 || part.rfind("check", 0) == 0;
        files_command(*w, action, row_part ? number_after(part, part[0] == 'r' ? "row" : "check") : -1);
    }
}

// --- layout -----------------------------------------------------------------------------------

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

// the taskbar's buttons, centred: Start, then the apps
const Kind TASKBAR_APPS[] = {Kind::Files, Kind::Terminal, Kind::Settings};
constexpr int TB_BUTTON = 52;
constexpr int TB_FIRST_PROGRAM = 1 + 1 + 3;  // Start, Search, the apps, then Notepad's and the hex editor's windows, the programs'
// the editors' windows on the taskbar, oldest first
std::vector<int> editor_windows() {
    std::vector<int> ids;
    for (const Window &w : windows)
        if (w.kind == Kind::Notepad || w.kind == Kind::HexEditor)
            ids.push_back(w.id);
    std::sort(ids.begin(), ids.end());
    return ids;
}
int taskbar_count() { return TB_FIRST_PROGRAM + static_cast<int>(editor_windows().size() + program_tasks.size()); }
Rect taskbar_button(int i) {
    const int total = taskbar_count() * TB_BUTTON;
    return Rect{W / 2 - total / 2 + i * TB_BUTTON, H - TASKBAR_H + 4, TB_BUTTON, TASKBAR_H - 8};
}

Rect start_menu_rect() { return Rect{W / 2 - 340, H - TASKBAR_H - 12 - 700, 680, 700}; }

// the Start menu's pinned apps
struct Pin {
    const char *label;
    Icon icon;
    int action;  // see start_action
};
// (v01.33) Wine's own configuration and registry editor pinned; the five test programs in one Tests pin (its
// menu), so the pins stay two rows and the six recent programs keep their room
const Pin PINS[] = {
    {"Files", Icon::Folder, 0}, {"Terminal", Icon::Terminal, 1}, {"Settings", Icon::Settings, 2},
    {"Task Manager", Icon::Gauge, 9}, {"C: drive", Icon::Drive, 3}, {"Steam", Icon::Package, 8},
    {"Library", Icon::Pad, 11}, {"Wine config", Icon::Apps, 14}, {"Registry", Icon::Hex, 15},
    {"Tests", Icon::Program, 16},
};
// the pins in rows of 6 (as Windows 11's), "Recent programs" below them
constexpr int PINS_PER_ROW = 6, RECENT_TOP = 370;
Rect pin_rect(int i) {
    const Rect m = start_menu_rect();
    const int step = (m.w - 64) / PINS_PER_ROW;
    return Rect{m.x + 32 + (i % PINS_PER_ROW) * step, m.y + 130 + (i / PINS_PER_ROW) * 100, step - 3, 96};
}
Rect recent_rect(int i) {
    const Rect m = start_menu_rect();
    return Rect{m.x + 32 + (i % 2) * 310, m.y + RECENT_TOP + (i / 2) * 74, 300, 64};
}
Rect power_button() {
    const Rect m = start_menu_rect();
    return Rect{m.x + m.w - 32 - 48, m.y + m.h - 64, 48, 48};
}
Rect power_item(int i) {
    const Rect p = power_button();
    return Rect{p.x - 260 + 48, p.y - 112 + i * 52, 260, 48};
}

// desktop icons, down the left side
struct DesktopIcon {
    const char *label;
    Icon icon;
    int action;
};
const DesktopIcon DESKTOP_ICONS[] = {{"This PS4", Icon::Computer, 5}, {"Recycle Bin", Icon::Trash, 10}, {"C: drive", Icon::Drive, 3},
                                     {"Terminal", Icon::Terminal, 1}, {"Library", Icon::Pad, 11}};
// the desktop's icons down columns: its own first, then the Desktop folder's files (as Windows')
Rect desktop_slot(int i) {
    const int per_column = std::max(1, (H - TASKBAR_H - 16) / 116);
    return Rect{16 + (i / per_column) * 112, 16 + (i % per_column) * 116, 104, 108};
}
Rect desktop_icon_rect(int i) { return desktop_slot(i); }
Rect desktop_file_rect(int i) { return desktop_slot(static_cast<int>(std::size(DESKTOP_ICONS)) + i); }

// The user's Desktop folder (programs' shortcuts, files dropped on the desktop), looked at again
// every 2 s
const std::vector<Entry> &desktop_files() {
    static std::vector<Entry> list;
    static double when = -10;
    const double t = now_seconds();
    if (t - when > 2) {
        list = list_dir(user_folder("Desktop"));
        sort_entries(list, SORT_NAME, false);
        when = t;
    }
    return list;
}

// where files dropped on a desktop icon go ("" for none): the Recycle Bin's, C:'s
std::string desktop_icon_folder(int i) {
    if (i < 0 || i >= static_cast<int>(std::size(DESKTOP_ICONS)))
        return {};
    switch (DESKTOP_ICONS[i].action) {
    case 10: return RECYCLE_DIR;
    case 3: return C_DRIVE;
    case 11: return {};
    default: return user_folder("Desktop");
    }
}

// Steam: the client once it is installed, else its installer, put in WinePS4's folder
void start_steam() {
    const std::string folder = std::string(C_DRIVE) + "/Program Files (x86)/Steam/";
    for (const char *name : {"steam.exe", "Steam.exe"})
        if (is_file(folder + name)) {
            run_program(folder + name);
            return;
        }
    if (is_file(std::string(DATA_DIR) + "/SteamSetup.exe"))
        run_program(std::string(DATA_DIR) + "/SteamSetup.exe");
    else
        show_message("Steam", "Put SteamSetup.exe (from store.steampowered.com) in /data/WinePS4 to install Steam.");
}

void start_action(int action) {
    popup = Popup::None;
    switch (action) {
    case 0: open_window(Kind::Files); break;
    case 1: open_window(Kind::Terminal); break;
    case 2: open_window(Kind::Settings); break;
    case 3: open_window(Kind::Files, C_DRIVE); break;
    case 4: run_program("/app0/wine/hello.exe"); break;
    case 5: open_window(Kind::Files, ""); break;
    case 6: run_program("/app0/wine/hello32.exe"); break;
    case 7: run_program("/app0/wine/window.exe"); break;
    case 8: start_steam(); break;
    case 9: open_window(Kind::TaskManager); break;
    case 10: open_window(Kind::Files, RECYCLE_DIR); break;
    case 11: show_library(); break;
    case 12: run_program("/app0/wine/https-test.exe"); break;  // (and https-test32.exe from it)
    case 13: run_program("/app0/wine/mediatest.exe"); break;   // (games' videos, v01.24; mediatest32.exe from it)
    // (v01.33) Wine's winecfg (Libraries: DLL overrides for every program or one; Windows version, drives,
    // audio, graphics) and regedit, from the C: drive as Windows has them
    case 14: run_program(std::string(C_DRIVE) + "/windows/system32/winecfg.exe"); break;
    case 15: run_program(std::string(C_DRIVE) + "/windows/regedit.exe"); break;
    case 16:  // the test programs' menu, where the Tests pin was
        for (int i = 0; i < static_cast<int>(std::size(PINS)); i++)
            if (PINS[i].action == 16) {
                const Rect r = pin_rect(i);
                open_menu("tests", static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2));
            }
        break;
    }
}

void open_desktop_icon(int i) {
    if (i >= 0 && i < static_cast<int>(std::size(DESKTOP_ICONS)))
        start_action(DESKTOP_ICONS[i].action);
}

Rect menu_item_rect(int i);  // (with the dialogs, below)

// --- the Library (v01.19) ----------------------------------------------------------------------------
// The games and programs as a grid of covers over the whole screen, made for the controller: an option
// next to the desktop (Settings > System > Start screen; Start > Library, the desktop's Library icon).
// Its list and covers come from library.cpp. The D-pad or the left stick choose a tile, Cross starts it
// as Files and Start do (run_program; a Steam game through steam.exe steam://rungameid/<appid>, as its
// desktop shortcut does), Triangle, OPTIONS or Square its menu, Circle the desktop. It is drawn only
// when something in it changes; the programs' windows under it aren't drawn meanwhile.

// launchers that read controllers for themselves (Steam Input): the pointer stays theirs unless given;
// the Library doesn't wait for their windows to close
const char *const PAD_LAUNCHERS[] = {"steam.exe", "steamwebhelper.exe", "epicgameslauncher.exe", "galaxyclient.exe",
                                     "eadesktop.exe", "upc.exe", "battle.net.exe", "explorer.exe", "ubisoftconnect.exe"};

// (v01.65: how the grid looks and moves is libraryview.cpp's)
constexpr int LIB_COLS = libview::COLS, LIB_HINTS_H = libview::HINTS_H, LIB_LEFT = libview::LEFT, LIB_ROWS_SHOWN = 2;
const Color LIB_TEXT = rgb(0xffffff), LIB_TEXT2 = rgb(0xb4bccb), LIB_TEXT3 = rgb(0x7a8394), LIB_BOTTOM = rgb(0x06080c),
            LIB_ACCENT = rgb(0x4cc2ff);

std::string resolve_windows_path(const std::string &path) { return existing_path(console_path(path)); }

struct LibButton {
    const char *label, *action;
    Icon icon;
    int width;
};
std::vector<LibButton> library_buttons() {
    std::vector<LibButton> list;
    if (lib.steam)
        list.push_back({"Steam", "steam", Icon::Package, 150});
    list.push_back({"Add a program", "add", Icon::Plus, 236});
    list.push_back({"Desktop", "desktop", Icon::Desktop, 170});
    return list;
}
bool library_motion() { return env_get("WINEPS4_LIBRARY_MOTION") != "0"; }
bool library_online() { return env_get("WINEPS4_LIBRARY_ONLINE") != "0"; }
std::vector<libview::Button> library_view_buttons() {
    std::vector<libview::Button> list;
    for (const LibButton &b : library_buttons())
        list.push_back({b.label, static_cast<int>(b.icon), b.width});
    return list;
}
Rect library_button_rect(int j) {
    const libview::Box b = libview::button_box(library_view_buttons(), j);
    return Rect{b.x, b.y, b.w, b.h};
}
// The file an item's icon is in (a shortcut's: its program's)
std::string library_icon_of(const LibraryItem &it) {
    return it.icon.empty() ? std::string() : icon_source(it.icon, base_name(it.icon), false);
}
int library_add_button() {
    const std::vector<LibButton> b = library_buttons();
    for (int j = 0; j < static_cast<int>(b.size()); j++)
        if (std::strcmp(b[j].action, "add") == 0)
            return j;
    return 0;
}

int library_rows() { return (static_cast<int>(lib.items.size()) + LIB_COLS - 1) / LIB_COLS; }
Rect library_tile_rect(int i) {
    const libview::Box b = libview::tile_box(i);
    return Rect{b.x, b.y, b.w, b.h};
}
bool library_tile_shown(int i) {
    const Rect r = library_tile_rect(i);
    return r.y > libview::TOP - r.h / 3 && r.y < H - LIB_HINTS_H;
}

// stepped: the chosen tile's row comes to the top, under its title (the controller's); else only when it isn't on the
// screen (a pointer chose it: nothing moves under it)
void library_keep_in_view(bool stepped = false) {
    const int n = static_cast<int>(lib.items.size());
    lib.sel = n ? std::clamp(lib.sel, 0, n - 1) : 0;
    if (!n && lib.header < 0)
        lib.header = library_add_button();
    const int row = lib.sel / LIB_COLS;
    if (stepped || row < lib.top_row || row >= lib.top_row + LIB_ROWS_SHOWN)
        lib.top_row = row;
    lib.top_row = std::clamp(lib.top_row, 0, std::max(0, library_rows() - 1));
    lib.header = std::min(lib.header, static_cast<int>(library_buttons().size()) - 1);
}

// The list read again (Steam's manifests, recent.txt, library.txt), the chosen tile kept (or select's)
void library_refresh(const std::string &select = std::string()) {
    const std::string was = !select.empty() ? select
                          : lib.sel < static_cast<int>(lib.items.size()) ? lib.items[lib.sel].key : std::string();
    lib.items = library_scan(resolve_windows_path);
    library_covers_trim(lib.items);
    library_want_art(lib.items);
    lib.steam = is_file(resolve_windows_path("C:\\Program Files (x86)\\Steam\\steam.exe"));
    lib.hidden = library_hidden_count();
    lib.sel = 0;
    for (size_t i = 0; i < lib.items.size(); i++)
        if (lib.items[i].key == was)
            lib.sel = static_cast<int>(i);
    if (!select.empty())
        lib.header = -1;
    library_keep_in_view();
}

void show_library(bool user, const std::string &select) {
    if (user)
        lib.following = false;
    library_refresh(select);
    if (!lib.shown) {
        libview::open(now_seconds());
        view_fades = user;
    }
    lib.shown = true;
    lib.starting.clear();
    lib.pointer = false;
    lib.scroll = 0;
    popup = Popup::None;
    menu.open = false;
}

void hide_library(bool user) {
    if (lib.shown)
        view_fades = user;
    lib.shown = false;
    lib.starting.clear();
    if (user)
        lib.following = false, gpage.open = false;
}

// (v01.23) Start without Steam is on (Settings > Apps) and the package has gbe_fork
bool nosteam_on() { return env_get("WINEPS4_NOSTEAM") != "0" && nosteam_available(); }

// (v01.23) A Steam game started without the Steam client (nosteam.h): gbe_fork's folder and settings
// made, the game's program started with them. False when it couldn't (a message says why).
bool library_start_nosteam(const LibraryItem &it) {
    if (!nosteam_on()) {
        show_message("Start without Steam", nosteam_available() ? "Start without Steam is off: Settings > Apps > Steam games without Steam."
                                                                : "This WinePS4 package has no gbe_fork (/app0/wine/gbe).");
        return false;
    }
    if (!ps4_wine_ready()) {
        show_message(it.title, "Windows is still starting: try again in a moment.");
        return false;
    }
    const NoSteamStart s = nosteam_prepare(resolve_windows_path, it.appid, it.folder, it.manifest, library_choice("exe", it.key));
    if (!s.error.empty()) {
        show_message("Start without Steam: " + it.title, s.error);
        return false;
    }
    const std::string error = launch(s.args, s.env);
    if (!error.empty()) {
        show_message(it.title, error);
        return false;
    }
    toast = Toast{"Starting " + it.title + " without Steam, as " + s.account, now_seconds() + 4};
    return true;
}

// (v01.65) Its program is on its way: the Library says so until its window comes (library_step)
void library_starting(const std::string &title) {
    if (!lib.shown || dialog.open || !ps4_wine_ready())
        return;  // (it couldn't be started, or waits for Windows: a message says that)
    lib.starting = title;
    lib.starting_at = now_seconds();
    libview::launched(lib.starting_at);
    if (toast.text.rfind("Starting ", 0) == 0 && toast.text.find(" without Steam") == std::string::npos)
        toast.text.clear();
}

// A program from the Library: Files' and Start's way (run_program), a Steam game as its desktop shortcut
// (steam.exe steam://rungameid/<appid>: Steam starts it, or itself and then it). The Library stays until
// a window comes (library_follow). how (v01.23), a Steam game's: 0 as its settings page says (Cross),
// 1 with Steam, 2 without Steam.
void library_launch(int i, int how = 0) {
    if (i < 0 || i >= static_cast<int>(lib.items.size()))
        return;
    const LibraryItem it = lib.items[i];
    const double t = now_seconds();
    if (it.key == lib.last_launch && t - lib.last_launch_at < 3)
        return;  // (pressed twice)
    bool coming;
    {
        std::lock_guard lock(program_lock);
        coming = startonce::coming(it.key == lib.last_launch, lib.following, !lib.seen.empty(), programs_running, base_name(it.path));
    }
    if (coming && it.appid.empty()) {
        toast = Toast{it.title + " is still starting", now_seconds() + 4};
        return;
    }
    lib.last_launch = it.key, lib.last_launch_at = t;
    lib.following = true;
    lib.before.clear();
    for (const WinTask &k : program_tasks)
        lib.before.insert(k.hwnd);
    lib.seen.clear();
    lib.newest = 0;
    lib.launched = t, lib.gone = 0, lib.returned = 0;
    if (!it.appid.empty()) {
        if (how == 2 || (how == 0 && nosteam_on() && library_choice("start", it.key) == "nosteam")) {
            if (!library_start_nosteam(it))
                lib.following = false, lib.last_launch.clear();
        } else {
            open_url(it.title, "steam://rungameid/" + it.appid);
        }
        library_played(it.key);
        library_starting(it.title);
        return;
    }
    const std::string l = lower(it.path);
    const bool console = ends_with(l, ".bat") || ends_with(l, ".cmd") || (ends_with(l, ".exe") && exe_is_console(it.path));
    run_program(it.path);
    if (console)
        hide_library();  // (its output is in Terminal, a window of the desktop's)
    else
        library_starting(it.title);
}

// Each frame while it follows a program it started: a window of the programs' that wasn't there
// (the game's, Steam's) and the Library steps aside; once every window of the game's is gone for 4 s
// (a game's launcher handing over takes a moment) it's back. Steam's own windows don't count, nor do
// windows that were open before. Done after 3 minutes with no window, or 30 s after it came back.
bool library_follow(double t) {
    if (!lib.following)
        return false;
    bool changed = false;
    std::set<uint64_t> now;
    for (const WinTask &k : program_tasks) {
        now.insert(k.hwnd);
        if (lib.before.count(k.hwnd) || lib.seen.count(k.hwnd))
            continue;
        lib.seen[k.hwnd] = 0;
        lib.newest = k.hwnd;
        lib.gone = 0;
        if (lib.shown) {
            lib.shown = false;  // (the program's window in front)
            changed = true;
        }
    }
    bool game_seen = false, game_alive = false;
    for (auto &[hwnd, kind] : lib.seen) {
        const bool alive = now.count(hwnd) > 0;
        if (alive && kind == 0) {
            const int pid = winwin_pid(hwnd);
            for (const ProcessView &v : process_views)
                if (v.pid == pid && !v.name.empty()) {
                    const std::string name = lower(v.name);
                    kind = std::any_of(std::begin(PAD_LAUNCHERS), std::end(PAD_LAUNCHERS), [&](const char *n) { return name == n; }) ? 1 : 2;
                }
        }
        game_seen |= kind == 2;
        game_alive |= alive && kind != 1;  // (one not known yet counts as the game's)
    }
    if (game_seen && !game_alive) {
        if (lib.gone == 0)
            lib.gone = t;
        else if (t - lib.gone > 4 && !lib.shown) {
            show_library(false);
            lib.returned = t;
            changed = true;
        }
    } else {
        lib.gone = 0;
    }
    if ((lib.seen.empty() && t - lib.launched > 180) || (lib.shown && lib.returned > 0 && t - lib.returned > 30))
        lib.following = false;
    return changed;
}

// Add a program: Files at C:, and back to the Library once one is added (Add to Library on it)
void library_start_add() {
    lib.adding = true;
    hide_library();
    Window *f = open_window(Kind::Files, C_DRIVE);
    lib.add_window = f ? f->id : 0;
    toast = Toast{"Choose a program, then Square (right-click) on it: Add to Library", now_seconds() + 8};
}

void library_add_file(const std::string &path) {
    if (!library_accepts(path)) {
        show_message("Add to Library", "Only programs go into the Library (.exe, .lnk, .bat, .cmd).");
        return;
    }
    library_add(path);
    if (lib.adding) {
        lib.adding = false;
        if (find_window(lib.add_window))
            close_window(lib.add_window);
        show_library(true, path);
        toast = Toast{"Added " + base_name(path) + " to the Library", now_seconds() + 4};
    } else {
        toast = Toast{"Added " + base_name(path) + " to the Library (Start > Library)", now_seconds() + 4};
    }
}

void library_button(int j) {
    const std::vector<LibButton> b = library_buttons();
    if (j < 0 || j >= static_cast<int>(b.size()))
        return;
    const std::string action = b[j].action;
    if (action == "desktop") {
        hide_library();
    } else if (action == "add") {
        library_start_add();
    } else if (action == "steam") {
        lib.following = true;  // (Steam's window: the Library steps aside for it)
        lib.before.clear();
        for (const WinTask &k : program_tasks)
            lib.before.insert(k.hwnd);
        lib.seen.clear();
        lib.launched = now_seconds(), lib.gone = 0, lib.returned = 0;
        start_steam();
        library_starting("Steam");
    }
}

// Cross, Enter: the chosen tile started, or the chosen button pressed
void library_activate() {
    if (lib.header >= 0)
        library_button(lib.header);
    else
        library_launch(lib.sel);
}

// The D-pad's step (dx, dy), from the grid up to the top row's buttons and back
void library_move(int dx, int dy) {
    const int n = static_cast<int>(lib.items.size()), buttons = static_cast<int>(library_buttons().size());
    if (lib.header >= 0) {
        if (dx)
            lib.header = std::clamp(lib.header + dx, 0, buttons - 1);
        if (dy > 0 && n) {
            lib.header_last = lib.header;
            lib.header = -1;
        }
        return;
    }
    if (dy < 0 && lib.sel / LIB_COLS == 0) {  // (from the first row: the buttons)
        lib.header = lib.header_last >= 0 && lib.header_last < buttons ? lib.header_last : library_add_button();
        return;
    }
    int to = lib.sel + dx + dy * LIB_COLS;
    if (dy > 0 && to >= n && lib.sel / LIB_COLS < (n - 1) / LIB_COLS)
        to = n - 1;  // (down into a shorter last row)
    if (to >= 0 && to < n)
        lib.sel = to;
    library_keep_in_view(true);
}

std::string library_hit(float px, float py) {
    if (gpage.open)
        return game_page_hit(px, py);
    for (int j = 0; j < static_cast<int>(library_buttons().size()); j++)
        if (library_button_rect(j).contains(px, py))
            return "lib:btn:" + std::to_string(j);
    for (int i = 0; i < static_cast<int>(lib.items.size()); i++)
        if (library_tile_shown(i) && py < H - LIB_HINTS_H && library_tile_rect(i).contains(px, py))
            return "lib:tile:" + std::to_string(i);
    return "lib";
}

void library_click(const std::string &key) {
    if (key.rfind("lib:row:", 0) == 0) {
        if (gpage.open) {
            gpage.sel = number_after(key, "lib:row:");
            game_page_activate(gpage.sel);
        }
    } else if (key.rfind("lib:btn:", 0) == 0) {
        lib.header = number_after(key, "lib:btn:");
        library_button(lib.header);
    } else if (key.rfind("lib:tile:", 0) == 0) {
        lib.sel = number_after(key, "lib:tile:");
        lib.header = -1;
        library_launch(lib.sel);
    }
}

// The pointer over a tile or a button chooses it (a mouse, the touch pad); true when that changed
bool library_hover(const std::string &key) {
    if (key.rfind("lib:row:", 0) == 0) {
        const int i = number_after(key, "lib:row:");
        if (!gpage.open || i == gpage.sel)
            return false;
        gpage.sel = i;
        return true;
    }
    if (key.rfind("lib:tile:", 0) == 0) {
        const int i = number_after(key, "lib:tile:");
        if (i == lib.sel && lib.header < 0)
            return false;
        lib.sel = i, lib.header = -1;
        return true;
    }
    if (key.rfind("lib:btn:", 0) == 0) {
        const int j = number_after(key, "lib:btn:");
        if (j == lib.header)
            return false;
        lib.header = j;
        return true;
    }
    return false;
}

// --- a game's settings page (v01.23) ---------------------------------------------------------------------
// Over the Library: Triangle on a game > Game settings. A row per setting: the D-pad or the left stick up
// and down, left and right (or Cross) change it, Square or Triangle puts it back to its default (or takes
// a line away), Circle goes back to the grid. Each change is saved at once in the game's profile
// (gameprofile.h, by its program's file name) and read when the program next starts: its Windows version,
// the cores it sees, Direct3D through DXVK or Wine's own, DXVK's frame counter, a frame cap, vertical
// sync and texture filtering (dxvk.conf options), Settings > Diagnostics' switches that act in a
// program's process, and any other environment variable or dxvk.conf line. A Steam game's page also says
// whether Cross starts it with Steam or without, and which of its programs runs without Steam.

enum class RowKind { Heading, Choice, Action, EnvLine, DxvkLine, ArgLine, Installed };
struct PageRow {
    RowKind kind = RowKind::Heading;
    std::string id, label, detail;
    std::vector<std::string> values;  // a choice's, shown
    int value = 0;                    // the one it has
};

// Settings > Diagnostics' switches that act in a program's own process (the rest are the desktop's, or
// apply when WinePS4 starts again)
const char *const PAGE_TOGGLES[] = {"WINEPS4_REAL_RAM", "WINEPS4_READ_AHEAD", "WINEPS4_READ_AHEAD_STEADY", "WINEPS4_SYSCALL_PROFILE", "RADV_PS4_TRACE", "RADV_PS4_TRACE_WAIT", "RADV_PS4_SAFE_PS_INPUT", "RADV_PS4_PRIM_ID_SAFE", "RADV_PS4_COMPUTE_UPLOAD", "RADV_PS4_HANG_END", "RADV_PS4_RASTER", "RADV_PS4_DRAW_COUNT", "WINEPS4_VM_TRIM_MB", "WINEPS4_VM_PIECES", "RADV_PS4_PIECES", "WINEPS4_SHADER_PACK", "WINEPS4_VM_REPLACE", "RADV_DEBUG", "WINEPS4_HANG_DUMP", "WINEDEBUG", "WINEPS4_VM_LOG", "WINEPS4_FILE_READ_LOG", "WINEPS4_SOCKET_LOG",
                                    "WINEPS4_VULKAN_LOG", "WINEPS4_AUDIO_LOG", "WINEPS4_CODE_PROFILE", "WINEPS4_SOUND_FIR",
                                    "WINEPS4_CRASH_TRACE", "WINEPS4_THREADS_RR", "WINEPS4_GPU_WAIT", "WINEPS4_FRAMES_SHM",
                                    "RADV_PS4_FLIGHT",
                                    "WINEPS4_FRAMES_DIRECT", "WINEPS4_FRAMES_OVERLAP", "WINEPS4_SCREEN_SCALE", "WINEPS4_FRAMES_ASYNC", "WINEPS4_GDI_SHM", "WINEPS4_LIMITER_SLEEP", "WINEPS4_FAST_SYNC_32", "WINEPS4_ALERT_FUTEX", "WINEPS4_HOLD_SIGNALS", "WINEPS4_FAST_QPC",
                                    "WINEPS4_MAIN_FIRST", "WINEPS4_QUICK_PRIORITY", "WINEPS4_FAST_COPY",
                                    "WINEPS4_PEEK_YIELD", "WINEPS4_FIRST_PRIORITY", "WINEPS4_SHADER_FIRST", "WINEPS4_DINPUT_POLL",
                                    "WINEPS4_GL_PACK_INVERT", "WINEPS4_CHILD_ENV", "WINEPS4_GAME_DLLS", "WINEPS4_GAME_FIXES",
                                    "WINEPS4_FAST_YIELD", "WINEPS4_VK_BATCH", "WINEPS4_VK_BATCH_LOG", "WINEPS4_CALL_PROBE",
                                    "WINEPS4_VK_THREAD", "WINEPS4_VK_DESCRIPTORS",
                                    "WINEPS4_MEDIA", "WINEPS4_MEDIA_DIRECT", "WINEPS4_MEDIA_LOG", "WINEPS4_AUDIO_BUFFER_MS", "WINEPS4_XACT_READ_AHEAD", "WINEPS4_XACT_BANK_OFFSET",
                                    "WINEPS4_FRAME_REPORT", "WINE_HEAP_DELAY_FREE", "WINE_HEAP_ZERO_MEMORY",
                                    "WINE_HEAP_TOP_DOWN"};
// (Wine debug messages off for one game: the desktop's own WINEDEBUG, port/ps4_main.c, not none at all)
const char *const QUIET_WINEDEBUG = "fixme-manipulation,fixme-dwmapi,fixme-appbar,fixme-media,fixme-bcrypt";
struct PageChoice {
    const char *label, *value;
};
const PageChoice PAGE_WINVERS[] = {{"Default", ""},           {"Windows 11", "win11"}, {"Windows 10", "win10"},   {"Windows 8.1", "win81"},
                                   {"Windows 8", "win8"},     {"Windows 7", "win7"},   {"Windows Vista", "vista"}, {"Windows XP", "winxp"}};
const PageChoice PAGE_HUDS[] = {{"Default", ""}, {"Off", ""}, {"Frames per second", "fps"}, {"Frames and frame times", "fps,frametimes"},
                                {"Frames, times, GPU load", "fps,frametimes,gpuload"}, {"Everything", "full"}};
const char *const PAGE_CAPS[] = {"", "20", "25", "30", "40", "45", "50", "60"};
const char *const PAGE_ANISO[] = {"", "2", "4", "8", "16"};
// the dxvk.conf options and variables rows of their own set (the rest are listed as lines)
const char *const PAGE_DXVK_KEYS[] = {"d3d9.maxFrameRate", "dxgi.maxFrameRate", "d3d9.presentInterval", "dxgi.syncInterval",
                                      "d3d9.samplerAnisotropy", "d3d11.samplerAnisotropy"};
const char *const PAGE_ENV_KEYS[] = {"WINEPS4_WINVER", "WINEPS4_CPU_COUNT", "WINEPS4_DXVK", "DXVK_HUD",
                                     "WINEPS4_DXVK_VERSION", "WINEPS4_VKD3D_VERSION", "WINEPS4_USER_DLLS",
                                     "WINEPS4_ENGINE_DEFAULTS", "WINEPS4_ENGINE_GRAPHICS"};
// (v01.33) DLL overrides, as winecfg's Libraries tab has them for one program: Wine's load order letters and
// the page's names for them. Default: no override (Wine's own copy for a DLL Wine has, the game's otherwise; since v01.65 the game's for those of ps4_game_dlls, port/ps4_engine.c, too)
const PageChoice PAGE_DLL_MODES[] = {{"Default", ""},
                                     {"The game's own, then Wine's", "n,b"},
                                     {"The game's own only", "n"},
                                     {"Wine's own", "b"},
                                     {"Wine's, then the game's", "b,n"},
                                     {"Off (not loaded)", "d"}};
const char *const WINE_DLL_DIRS[] = {"/app0/wine/lib/wine/i386-windows", "/app0/wine/lib/wine/x86_64-windows"};

// The DLLs next to a program that Wine has its own of: those a mod or a fix puts there to replace Wine's
// (dinput8 for ASI loaders, d3d9, dsound, xinput1_3, version, winmm...), shown on its page with no typing
std::vector<std::string> game_folder_dlls(const std::string &program) {
    std::vector<std::string> found;
    const size_t slash = program.find_last_of('/');
    if (slash == std::string::npos)
        return found;
    DIR *d = opendir(program.substr(0, slash).c_str());
    if (!d)
        return found;
    while (const dirent *e = readdir(d)) {
        const std::string name = lower(e->d_name);
        if (!ends_with(name, ".dll"))
            continue;
        for (const char *dir : WINE_DLL_DIRS)
            if (is_file(std::string(dir) + "/" + name)) {
                found.push_back(dll_override_name(name));
                break;
            }
    }
    closedir(d);
    std::sort(found.begin(), found.end());
    return found;
}
constexpr int GP_TOP = 190, GP_ROW_H = 66, GP_HEAD_H = 58, GP_VALUE_W = 440;

const Toggle *toggle_by_key(const std::string &key) {
    for (const Toggle &t : TOGGLES)
        if (key == t.key)
            return &t;
    return nullptr;
}

// (v01.36) Settings > Diagnostics' "Profilers and logs off": the switches that record while programs run (each
// costs a little of the CPU games need), back to off. The light logs that are on by default (budget, keyboard,
// sockets, Vulkan, audio, performance, TLS) and the reports made only when something goes wrong stay as they are.
const char *const DIAG_KEYS[] = {"WINEDEBUG", "WINEPS4_VM_LOG", "WINEPS4_FILE_READ_LOG", "WINEPS4_MOUSE_LOG",
                                 "WINEPS4_THREAD_PROFILE", "WINEPS4_CODE_PROFILE", "WINEPS4_FRAME_REPORT", "WINEPS4_SYSCALL_PROFILE",
                                 "WINEPS4_SERVER_PROFILE", "WINEPS4_VK_BATCH_LOG", "WINEPS4_CODESHARE_PROBE",
                                 "WINEPS4_CALL_PROBE", "RADV_PS4_TRACE", "RADV_PS4_FLIGHT"};

void diagnostics_off() {
    int n = 0;
    for (const char *key : DIAG_KEYS)
        if (const Toggle *t = toggle_by_key(key))
            if (env_get(key) != t->off_value) {
                env_set(key, t->off_value);
                n++;
            }
    if (!env_get("WINEPS4_PROGRAM_CORES").empty())  // (v01.16's core mask: no setting since v01.17, still saved)
        env_set("WINEPS4_PROGRAM_CORES", "");
    toast = Toast{n ? std::to_string(n) + (n == 1 ? " profiler or log turned off" : " profilers and logs turned off") +
                          ": from the next program started"
                    : std::string("No profiler or log was on"),
                  now_seconds() + 4};
}

bool page_env_key(const std::string &key) {
    for (const char *k : PAGE_ENV_KEYS)
        if (key == k)
            return true;
    for (const char *k : PAGE_TOGGLES)
        if (key == k)
            return true;
    return false;
}

bool page_dxvk_line(const std::string &line) {
    std::string key = line.substr(0, line.find('='));
    while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
        key.pop_back();
    for (const char *k : PAGE_DXVK_KEYS)
        if (lower(key) == lower(k))
            return true;
    return false;
}

// --- (v01.46) Library > DLLs and Direct3D versions ---------------------------------------------------
// Downloaded DXVK and VKD3D-Proton releases (shell/d3dversions.cpp) and the user's DLLs in /data/WinePS4/dlls;
// the one for every program here (env.txt), a game's own on its settings page. port/ps4_main.c turns them into
// WINEPS4_DLL_FILES as a program starts, and Wine's loader loads each file in place of the system's copy.
const char *const PACKAGE_DXVK = "3.1.1";  // (app/package.sh's)

std::vector<std::string> split_list(const std::string &text) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= text.size()) {
        const size_t semi = text.find(';', at);
        const std::string part = text.substr(at, semi == std::string::npos ? std::string::npos : semi - at);
        if (!part.empty())
            out.push_back(part);
        if (semi == std::string::npos)
            break;
        at = semi + 1;
    }
    return out;
}

// A version's name as a choice shows it, without the note on one no longer downloaded
std::string version_choice_name(std::string s) {
    const char *const tail = " (not downloaded)";
    if (ends_with(s, tail))
        s.erase(s.size() - std::strlen(tail));
    return s;
}

// A Direct3D kind's own (not downloaded) copy, as the pages name it
std::string d3d_own_label(int k) {
    return k == 0 ? std::string("The app's own (DXVK ") + PACKAGE_DXVK + ")" : std::string("Wine's own (vkd3d)");
}

// What both pages list, read again (on opening, after a download or a delete)
void versions_lists_refresh() {
    for (int k = 0; k < D3D_KINDS; k++)
        gpage.installed[k] = installed_versions(static_cast<D3dKind>(k));
    gpage.dlls = user_dlls();
    gpage.users = d3d_users();
}

std::vector<PageRow> versions_page_rows() {
    std::vector<PageRow> rows;
    const auto heading = [&](const std::string &label, const std::string &detail) {
        PageRow r;
        r.label = label, r.detail = detail;
        rows.push_back(r);
    };
    const auto choice = [&](const std::string &id, const std::string &label, const std::string &detail,
                            const std::vector<std::string> &values, int value) {
        PageRow r;
        r.kind = RowKind::Choice, r.id = id, r.label = label, r.detail = detail, r.values = values;
        r.value = std::clamp(value, 0, static_cast<int>(values.size()) - 1);
        rows.push_back(r);
    };
    const auto action = [&](RowKind kind, const std::string &id, const std::string &label, const std::string &detail) {
        PageRow r;
        r.kind = kind, r.id = id, r.label = label, r.detail = detail;
        rows.push_back(r);
    };
    const D3dStatus s = d3d_status();
    if (s.running) {
        heading("Working", "");
        std::string detail = s.step;
        if (s.total > 0)
            detail += " " + std::to_string(std::min(100LL, s.done * 100 / s.total)) + "% (" + size_text(s.done) + " of " + size_text(s.total) + ")";
        else if (s.done > 0)
            detail += " " + size_text(s.done);
        action(RowKind::Action, "busy", s.title, detail);
    }
    for (int k = 0; k < D3D_KINDS; k++) {
        const D3dSource &src = d3d_source(static_cast<D3dKind>(k));
        heading(std::string(src.label) + " (" + src.what + ")",
                k == 0 ? std::string("The app's own: DXVK ") + PACKAGE_DXVK + "; downloaded ones go in " + D3D_DIR
                       : std::string("In place of Wine's own Direct3D 12 (vkd3d), on DXVK's DXGI; downloaded ones go in ") + D3D_DIR);
        std::vector<std::string> values = {d3d_own_label(k)};
        const char *now = getenv(src.env);
        int at = 0;
        for (const InstalledVersion &v : gpage.installed[k]) {
            values.push_back(v.name);
            if (now && v.name == now)
                at = static_cast<int>(values.size()) - 1;
        }
        if (now && *now && at == 0) {
            values.push_back(std::string(now) + " (not downloaded)");
            at = static_cast<int>(values.size()) - 1;
        }
        choice("all:" + std::to_string(k), "For every program", "From the next program started; a game's settings page can pick another for it",
               values, at);
        for (const InstalledVersion &v : gpage.installed[k]) {
            std::string detail = size_text(v.bytes) + ", " + std::to_string(v.dlls) + " DLLs";
            if (!v.date.empty())
                detail += ", downloaded " + v.date;
            const auto u = gpage.users.find(v.name);
            if (u == gpage.users.end()) {
                detail += "; nothing uses it";
            } else {
                detail += "; used by ";
                for (size_t i = 0; i < u->second.size() && i < 4; i++)
                    detail += (i ? ", " : "") + u->second[i];
                if (u->second.size() > 4)
                    detail += " and " + std::to_string(u->second.size() - 4) + " more";
            }
            action(RowKind::Installed, "inst:" + v.name, v.name, detail);
        }
        if (!s.listed[k]) {
            action(RowKind::Action, "list:" + std::to_string(k), "Download a version",
                   std::string("Lists ") + src.label + "'s releases on GitHub (github.com/" + src.repo + ")");
            continue;
        }
        const std::vector<Release> &list = s.releases[k];
        for (size_t i = 0; i < list.size() && i < 40; i++) {
            const std::string folder = list[i].asset.substr(0, list[i].asset.find(".tar"));
            const bool have = std::any_of(gpage.installed[k].begin(), gpage.installed[k].end(),
                                          [&](const InstalledVersion &v) { return v.name == folder; });
            action(RowKind::Action, "dl:" + std::to_string(k) + ":" + std::to_string(i),
                   "Download " + list[i].tag + (list[i].prerelease ? " (a test release)" : "") + (have ? "   (downloaded)" : ""),
                   "Released " + list[i].date + ", " + size_text(list[i].size) + ": " + list[i].asset);
        }
    }
    heading("Your DLLs", std::string("Put DLL files in ") + USER_DLLS_DIR + " (FTP, or Files from a USB stick); a game's settings page can use each one");
    for (const UserDll &u : gpage.dlls)
        action(RowKind::Action, "udl:" + u.path, (u.folder.empty() ? std::string() : u.folder + "/") + u.file,
               (u.bits ? std::to_string(u.bits) + "-bit, " : std::string("not a Windows DLL, ")) + size_text(u.bytes) + " (Cross: its folder in Files)");
    action(RowKind::Action, "dlls-reread", gpage.dlls.empty() ? "None there yet: read the folder again" : "Read the folder again",
           "After putting DLLs in it");
    action(RowKind::Action, "dlls-open", "Open the folder in Files", USER_DLLS_DIR);
    return rows;
}

std::vector<PageRow> tricks_page_rows();

// (v01.57) Its program's engine, and what a start from its page as it is now adds for it: read when the page opens and
// after each change of it, not with every frame
void game_page_engine() {
    gpage.engine_does.clear();
    if (gpage.program.empty() || !ps4_engine_detect(gpage.program.c_str(), &gpage.engine)) {
        gpage.engine = ps4_engine{};
        return;
    }
    const ps4_engine &e = gpage.engine;
    const std::string game = base_name(e.program);
    const int graphics = ps4_engine_graphics(gpage.program.c_str(), &e);  // (v01.61)
    gpage.engine_graphics = graphics < 0 ? "Not used: you have a UserEngine.ini of your own, which is left as it is"
                            : !graphics  ? "Off: as the game's own menu has them"
                            : e.major == 4 ? "No bloom, smaller shadow maps, over the game's own menu"
                                           : "No bloom, smaller shadow maps, no Lumen, drawn at two thirds of the resolution; over the game's own menu";
    if (!ps4_engine_on(gpage.program.c_str(), &e)) {
        gpage.engine_does = "Off: it starts as on Windows";
        return;
    }
    char add[256];
    std::string does;
    if (ps4_engine_args(gpage.program.c_str(), &e, "", 0, add, sizeof add))
        does = std::string(e.launcher ? "started with " : "Started with ") + add;
    const char *stack = ps4_engine_stack_kb(&e);
    if (stack && !gpage.profile.has_env("WINEPS4_THREAD_STACK_KB") && env_get("WINEPS4_THREAD_STACK_KB").empty())
        does += std::string(does.empty() ? "" : "; ") + (e.launcher && does.empty() ? "given " : "") + std::to_string(std::atoi(stack) / 1024) +
                " MiB of stack a thread";
    if (e.launcher)
        gpage.engine_does = game + ", the game itself, " + (e.launcher == 2 || does.empty() ? "gets it when this program starts it" : "is " + does);
    else
        gpage.engine_does = does.empty() ? "This game needs nothing more than your settings" : does;
}

std::vector<PageRow> game_page_rows() {
    if (gpage.versions)
        return versions_page_rows();
    if (gpage.tricks)
        return tricks_page_rows();
    std::vector<PageRow> rows;
    const GameProfile &p = gpage.profile;
    const auto heading = [&](const std::string &label, const std::string &detail) {
        PageRow r;
        r.label = label, r.detail = detail;
        rows.push_back(r);
    };
    const auto choice = [&](const std::string &id, const std::string &label, const std::string &detail,
                            const std::vector<std::string> &values, int value) {
        PageRow r;
        r.kind = RowKind::Choice, r.id = id, r.label = label, r.detail = detail, r.values = values;
        r.value = std::clamp(value, 0, static_cast<int>(values.size()) - 1);
        rows.push_back(r);
    };
    const auto action = [&](RowKind kind, const std::string &id, const std::string &label, const std::string &detail) {
        PageRow r;
        r.kind = kind, r.id = id, r.label = label, r.detail = detail;
        rows.push_back(r);
    };
    if (!gpage.appid.empty()) {
        heading("Steam", "");
        const std::string why = !nosteam_available() ? "Without Steam needs gbe_fork in the package"
                              : env_get("WINEPS4_NOSTEAM") == "0" ? "Without Steam is off: Settings > Apps"
                                                                  : "Without Steam: no Steam client running (less memory, two of the PS4's 7 processes free)";
        choice("start", "Cross starts it", why, {"With Steam", "Without Steam"}, library_choice("start", gpage.key) == "nosteam" ? 1 : 0);
        std::vector<std::string> names;
        int at = 0;
        for (size_t i = 0; i < gpage.programs.size(); i++) {
            names.push_back(base_name(gpage.programs[i].exe) + (gpage.programs[i].args.empty() ? "" : " " + gpage.programs[i].args));
            if (gpage.programs[i].exe == gpage.program)
                at = static_cast<int>(i);
        }
        if (names.empty())
            names.push_back("None found");
        choice("exe", "Program without Steam",
               gpage.programs.empty() ? "No program was found in its folder" : gpage.programs[at].label + "; the settings below go by its name",
               names, at);
        action(RowKind::Action, "go", "Start without Steam now",
               "As the account last signed in to Steam here; Steam Cloud's files stay in Steam's folder");
    }
    if (gpage.program.empty())
        return rows;
    action(RowKind::Action, "dependencies", "Windows components", "Check this program's DLL imports for Visual C++, DirectX and other components");
    if (gpage.engine.kind) {  // (v01.57)
        char name[64];
        heading(ps4_engine_name(&gpage.engine, name, sizeof name), "The engine this game is made with; what you set yourself on this page goes first");
        const Toggle *t = toggle_by_key("WINEPS4_ENGINE_DEFAULTS");
        choice("t:WINEPS4_ENGINE_DEFAULTS", "What this engine needs here", gpage.engine_does,
               {std::string("Default (") + (t && toggle_on(*t) ? "on)" : "off)"), "On", "Off"},
               !p.has_env("WINEPS4_ENGINE_DEFAULTS") ? 0 : p.env_value("WINEPS4_ENGINE_DEFAULTS") == "0" ? 2 : 1);
        if (gpage.engine.kind == PS4_ENGINE_UNREAL) {  // (v01.61)
            t = toggle_by_key("WINEPS4_ENGINE_GRAPHICS");
            choice("t:WINEPS4_ENGINE_GRAPHICS", "Graphics settings for the PS4", gpage.engine_graphics,
                   {std::string("Default (") + (t && toggle_on(*t) ? "on)" : "off)"), "On", "Off"},
                   !p.has_env("WINEPS4_ENGINE_GRAPHICS") ? 0 : p.env_value("WINEPS4_ENGINE_GRAPHICS") == "0" ? 2 : 1);
        }
    }
    heading("Windows", "Settings file: " + profile_file(gpage.program) + ", read when it starts");
    std::vector<std::string> names;
    int at = 0;
    for (size_t i = 0; i < std::size(PAGE_WINVERS); i++) {
        names.push_back(PAGE_WINVERS[i].label);
        if (i > 0 && lower(p.env_value("WINEPS4_WINVER")) == PAGE_WINVERS[i].value)
            at = static_cast<int>(i);
    }
    choice("winver", "Windows version", "What Windows' functions tell it (Wine's own default: Windows 10)", names, at);
    names = {"Default (the app's)"};
    for (int n = 1; n <= 8; n++)
        names.push_back(std::to_string(n) + (n == 1 ? " core" : " cores"));
    choice("cpus", "Processor cores it sees", "For old games that break with many cores or start a thread for each",
           names, p.has_env("WINEPS4_CPU_COUNT") ? std::atoi(p.env_value("WINEPS4_CPU_COUNT").c_str()) : 0);
    heading("Direct3D", "DXVK's options: given to it as dxvk.conf lines");
    choice("d3d", "Direct3D 8 to 11", "DXVK on the PS4's GPU, or Wine's own (no GPU here: for games that draw little)",
           {"Default", "DXVK", "Wine's own"}, !p.has_env("WINEPS4_DXVK") ? 0 : p.env_value("WINEPS4_DXVK") == "0" ? 2 : 1);
    // (v01.46) a downloaded DXVK or VKD3D-Proton for it (Library > DLLs and Direct3D versions)
    for (int k = 0; k < D3D_KINDS; k++) {
        const D3dSource &src = d3d_source(static_cast<D3dKind>(k));
        const char *all = getenv(src.env);
        std::vector<std::string> values = {"Default (" + (all && *all ? std::string(all) : d3d_own_label(k)) + ")", d3d_own_label(k)};
        const bool has = p.has_env(src.env);
        const std::string mine = p.env_value(src.env);
        at = has && mine.empty() ? 1 : 0;
        for (const InstalledVersion &v : gpage.installed[k]) {
            values.push_back(v.name);
            if (has && v.name == mine)
                at = static_cast<int>(values.size()) - 1;
        }
        if (has && !mine.empty() && at == 0) {
            values.push_back(mine + " (not downloaded)");
            at = static_cast<int>(values.size()) - 1;
        }
        choice(k == 0 ? "dxvkv" : "vkd3dv", k == 0 ? "DXVK version" : "Direct3D 12",
               k == 0 ? "A downloaded DXVK in place of the app's own (Direct3D 8 to 11 on DXVK above)"
                      : "VKD3D-Proton in place of Wine's own (it needs DXVK's DXGI, the default)",
               values, at);
    }
    action(RowKind::Action, "versions", "Download other versions", "DXVK and VKD3D-Proton releases, and your DLLs: Library > DLLs and Direct3D versions");
    names.clear();
    at = 0;
    for (size_t i = 0; i < std::size(PAGE_HUDS); i++) {
        names.push_back(PAGE_HUDS[i].label);
        if (i > 0 && p.has_env("DXVK_HUD") && p.env_value("DXVK_HUD") == PAGE_HUDS[i].value)
            at = static_cast<int>(i);
    }
    choice("hud", "DXVK's counter", "DXVK's own figures, drawn into the game (WinePS4's frame counter: the quick menu, or Settings > Apps)",
           names, at);
    names = {"Off"};
    at = 0;
    for (size_t i = 1; i < std::size(PAGE_CAPS); i++) {
        names.push_back(std::string(PAGE_CAPS[i]) + " a second");
        if (p.dxvk_value("d3d9.maxFrameRate") == PAGE_CAPS[i] || p.dxvk_value("dxgi.maxFrameRate") == PAGE_CAPS[i])
            at = static_cast<int>(i);
    }
    choice("cap", "Frame rate cap", "Frames drawn a second at most: a steadier game, a cooler PS4", names, at);
    const std::string vsync = p.dxvk_value("d3d9.presentInterval").empty() ? p.dxvk_value("dxgi.syncInterval") : p.dxvk_value("d3d9.presentInterval");
    choice("vsync", "Vertical sync", "Each frame waits for the screen's refresh (no tearing)", {"Default", "On", "Off"},
           vsync.empty() ? 0 : vsync == "0" ? 2 : 1);
    names = {"Default"};
    at = 0;
    for (size_t i = 1; i < std::size(PAGE_ANISO); i++) {
        names.push_back(std::string(PAGE_ANISO[i]) + "x");
        if (p.dxvk_value("d3d9.samplerAnisotropy") == PAGE_ANISO[i] || p.dxvk_value("d3d11.samplerAnisotropy") == PAGE_ANISO[i])
            at = static_cast<int>(i);
    }
    choice("aniso", "Anisotropic filtering", "Sharper textures at an angle (a little more GPU work)", names, at);
    for (size_t i = 0; i < p.dxvk.size(); i++)
        if (!page_dxvk_line(p.dxvk[i]))
            action(RowKind::DxvkLine, "dxvk:" + std::to_string(i), p.dxvk[i], "A dxvk.conf line of yours (Square: take it away)");
    action(RowKind::Action, "add-dxvk", "Add a dxvk.conf line", "Any of DXVK's options, written as in dxvk.conf: d3d9.deferSurfaceCreation = True");
    // (v01.33) which copy of a DLL it loads: the DLLs next to it that Wine has too, then those added by hand
    heading("DLL overrides", "Its own copy of a DLL (native) or Wine's (builtin), as Wine config's Libraries tab; for every program: Start > Wine config");
    std::vector<std::string> dll_names = gpage.folder_dlls;
    for (const auto &[name, mode] : p.dlls)
        if (std::find(dll_names.begin(), dll_names.end(), name) == dll_names.end())
            dll_names.push_back(name);
    std::vector<std::string> modes;
    for (const PageChoice &m : PAGE_DLL_MODES)
        modes.push_back(m.label);
    for (const std::string &dll : dll_names) {
        const std::string mode = p.dll_mode(dll);
        std::vector<std::string> values = modes;
        at = 0;
        for (size_t i = 1; i < std::size(PAGE_DLL_MODES); i++)
            if (mode == PAGE_DLL_MODES[i].value)
                at = static_cast<int>(i);
        if (!mode.empty() && at == 0) {  // (letters typed that aren't one of these: shown as they are)
            values.push_back(mode);
            at = static_cast<int>(values.size()) - 1;
        }
        const bool here = std::find(gpage.folder_dlls.begin(), gpage.folder_dlls.end(), dll) != gpage.folder_dlls.end();
        choice("dll:" + dll, dll + (dll.find('.') == std::string::npos ? ".dll" : ""),
               here ? "Next to the game, and Wine has its own: Default loads Wine's" : "Added by you (Default takes it away)", values, at);
    }
    action(RowKind::Action, "add-dll", "Add a DLL override", "Its name, e.g. dinput8 or xinput1_3 (the game's own, then Wine's), or name=mode, e.g. d3d9=b");
    // (v01.46) the DLLs in /data/WinePS4/dlls, each one used in place of the system's copy of its name
    heading("Your DLLs", std::string("From ") + USER_DLLS_DIR + ": one used stands in for Windows' or Wine's copy of its name (one next to the game still comes first)");
    const std::vector<std::string> used = split_list(p.env_value("WINEPS4_USER_DLLS"));
    for (const UserDll &u : gpage.dlls) {
        if (!u.bits || u.path.find(';') != std::string::npos)
            continue;
        const bool on = std::find(used.begin(), used.end(), u.path) != used.end();
        choice("udll:" + u.path, (u.folder.empty() ? std::string() : u.folder + "/") + u.file,
               std::to_string(u.bits) + "-bit, " + size_text(u.bytes) + (on ? "; in place of the system's " + lower(u.file) : ""), {"Not used", "Used"},
               on ? 1 : 0);
    }
    for (const std::string &path : used)
        if (std::none_of(gpage.dlls.begin(), gpage.dlls.end(), [&](const UserDll &u) { return u.path == path; }))
            choice("udll:" + path, base_name(path), std::string("No longer in ") + USER_DLLS_DIR + " (Square: stop using it)", {"Not used", "Used"}, 1);
    if (gpage.dlls.empty())
        action(RowKind::Action, "versions", "None yet", std::string("Put DLL files in ") + USER_DLLS_DIR + " (FTP, or Files from a USB stick)");
    heading("Switches", "Settings > Diagnostics' switches, for this game's process only");
    for (const char *key : PAGE_TOGGLES) {
        const Toggle *t = toggle_by_key(key);
        if (!t)
            continue;
        const std::string v = p.env_value(key);
        const int state = !p.has_env(key) ? 0 : (*t->on_value ? v == t->on_value : v != t->off_value) ? 1 : 2;
        choice(std::string("t:") + key, t->title, t->detail, {std::string("Default (") + (toggle_on(*t) ? "on)" : "off)"), "On", "Off"}, state);
    }
    // (v01.53) what the program is started with (Steam's own launch options are for its games started with Steam)
    heading("Launch options", gpage.shortcut_args ? "Not used by this shortcut, which has its own: add the program itself to the Library for them"
                              : gpage.appid.empty() ? "Given to the program when it is started from here or Files, in this order"
                                                  : "Given to the program when it starts without Steam (with Steam: the game's properties there)");
    for (size_t i = 0; i < p.args.size(); i++)
        action(RowKind::ArgLine, "arg:" + std::to_string(i), p.args[i], "A launch option of yours (Square: take it away)");
    action(RowKind::Action, "add-arg", "Add a launch option", "As the game wants it, e.g. -windowed or -d3d11; several with spaces between");
    heading("Environment variables", "For this game's process and the programs it starts");
    for (size_t i = 0; i < p.env.size(); i++)
        if (!page_env_key(p.env[i].first))
            action(RowKind::EnvLine, "env:" + std::to_string(i), p.env[i].first + "=" + p.env[i].second,
                   p.env[i].second.empty() ? "Taken away for it (Square: take this line away)" : "A variable of yours (Square: take it away)");
    action(RowKind::Action, "add-env", "Add a variable", "NAME=value, e.g. DXVK_ASYNC=1 or WINEDLLOVERRIDES=dinput8=n,b");
    action(RowKind::Action, "reset", "Remove this game's settings", "Everything on this page back to its default (its settings file deleted)");
    return rows;
}

// Each row's place, before scrolling (y from the top of the list)
std::vector<Rect> game_page_layout(const std::vector<PageRow> &rows) {
    std::vector<Rect> rects;
    int y = 0;
    for (const PageRow &r : rows) {
        const int h = r.kind == RowKind::Heading ? GP_HEAD_H : GP_ROW_H;
        rects.push_back(Rect{LIB_LEFT, y, W - 2 * LIB_LEFT, h - 8});
        y += h;
    }
    return rects;
}

int game_page_view_h() { return H - LIB_HINTS_H - 14 - GP_TOP; }

void game_page_keep_in_view() {
    const std::vector<PageRow> rows = game_page_rows();
    if (rows.empty())
        return;
    gpage.sel = std::clamp(gpage.sel, 0, static_cast<int>(rows.size()) - 1);
    while (gpage.sel < static_cast<int>(rows.size()) - 1 && rows[gpage.sel].kind == RowKind::Heading)
        gpage.sel++;
    const std::vector<Rect> rects = game_page_layout(rows);
    // (the heading over the chosen row shows with it)
    const int first = gpage.sel > 0 && rows[gpage.sel - 1].kind == RowKind::Heading ? gpage.sel - 1 : gpage.sel;
    if (rects[first].y < gpage.top)
        gpage.top = rects[first].y;
    const Rect &r = rects[gpage.sel];
    if (r.y + r.h > gpage.top + game_page_view_h())
        gpage.top = r.y + r.h - game_page_view_h();
    gpage.top = std::max(0, gpage.top);
}

void game_page_open(int i) {
    if (i < 0 || i >= static_cast<int>(lib.items.size()))
        return;
    const LibraryItem &it = lib.items[i];
    view_fades = true;
    gpage = GamePage{};
    gpage.open = true;
    gpage.key = it.key, gpage.title = it.title, gpage.appid = it.appid, gpage.folder = it.folder, gpage.manifest = it.manifest;
    if (!it.appid.empty()) {
        gpage.programs = steam_programs(resolve_windows_path, it.appid, it.folder);
        const std::string chosen = library_choice("exe", it.key);
        gpage.program = !chosen.empty() && is_file(chosen) ? chosen : gpage.programs.empty() ? std::string() : gpage.programs[0].exe;
    } else {
        gpage.program = it.path;
        if (ends_with(lower(it.path), ".lnk")) {  // (a shortcut: the program it starts, whose process reads it)
            std::string own;
            const std::string target = lnk_target(it.path, &own);
            if (!target.empty())
                gpage.program = target;
            gpage.shortcut_args = !own.empty();
        }
    }
    gpage.profile = profile_load(gpage.program);
    game_page_engine();
    gpage.folder_dlls = game_folder_dlls(gpage.program);
    versions_lists_refresh();
    menu.open = false;
    game_page_keep_in_view();
}

void game_page_close() {
    view_fades = true;
    if (gpage.tricks || gpage.versions) {
        if (gpage_has_return) {
            gpage = gpage_return;
            gpage_has_return = false;
            versions_lists_refresh();  // (a version downloaded or deleted there shows in its choices)
            game_page_keep_in_view();
        } else {
            gpage.open = false;
        }
        return;
    }
    gpage.open = false;
    library_refresh(gpage.key);
}

// (v01.46) Library > DLLs and Direct3D versions, from the Library's menu or a game's page (Circle goes back to it)
void versions_page_open(bool from_game) {
    gpage_has_return = from_game && gpage.open && !gpage.versions;
    if (gpage_has_return)
        gpage_return = gpage;
    gpage = GamePage{};
    gpage.open = true, gpage.versions = true;
    gpage.title = "DLLs and Direct3D versions";
    versions_lists_refresh();
    menu.open = false;
    game_page_keep_in_view();
}

// Cross on one of its rows (and a game page's "versions"); false for the rows it doesn't own
bool versions_activate(const std::string &id) {
    if (id == "versions") {
        versions_page_open(true);
        return true;
    }
    if (!gpage.versions)
        return false;
    const auto busy = [] { toast = Toast{"Wait for " + d3d_status().title + " to end", now_seconds() + 3}; };
    if (id.rfind("list:", 0) == 0) {
        const int k = std::atoi(id.c_str() + 5);
        if (k >= 0 && k < D3D_KINDS && !d3d_fetch_releases(static_cast<D3dKind>(k)))
            busy();
    } else if (id.rfind("dl:", 0) == 0) {
        const int k = std::atoi(id.c_str() + 3);
        const size_t colon = id.find(':', 3);
        const size_t i = colon == std::string::npos ? 0 : static_cast<size_t>(std::atoi(id.c_str() + colon + 1));
        const D3dStatus s = d3d_status();
        if (k >= 0 && k < D3D_KINDS && i < s.releases[k].size() && !d3d_download(static_cast<D3dKind>(k), s.releases[k][i]))
            busy();
    } else if (id.rfind("udl:", 0) == 0 || id == "dlls-open") {
        const std::string path = id == "dlls-open" ? std::string(USER_DLLS_DIR) : id.substr(4);
        gpage.open = false, gpage_has_return = false;
        hide_library();
        if (Window *f = open_window(Kind::Files, id == "dlls-open" ? path : folder_of(path)); f && id != "dlls-open")
            refresh(*f, path);
    } else if (id == "dlls-reread") {
        versions_lists_refresh();
        game_page_keep_in_view();
        toast = Toast{std::to_string(gpage.dlls.size()) + (gpage.dlls.size() == 1 ? " DLL in " : " DLLs in ") + USER_DLLS_DIR, now_seconds() + 3};
    }
    return true;
}

// Square on a downloaded version: once to ask, again within 4 s to delete it
void versions_delete(const std::string &name) {
    const double t = now_seconds();
    if (gpage.pending_delete != name || t > gpage.pending_until) {
        gpage.pending_delete = name, gpage.pending_until = t + 4;
        const bool used = gpage.users.count(name) > 0;
        toast = Toast{"Square again to delete " + name + (used ? " (what uses it gets the app's own again)" : ""), t + 4};
        return;
    }
    gpage.pending_delete.clear();
    const std::string error = d3d_delete(name);
    versions_lists_refresh();
    game_page_keep_in_view();
    if (!error.empty())
        show_message("Delete " + name, error);
    else
        toast = Toast{name + " deleted", t + 3};
}

void game_page_save() {
    const bool saved = profile_save(gpage.profile);
    game_page_engine();
    if (!saved)
        toast = Toast{"Could not save " + profile_file(gpage.program), now_seconds() + 4};
    else
        toast = Toast{"Saved: from the next time " + base_name(gpage.program) + " starts", now_seconds() + 3};
}

// A choice row set to its value v
void game_page_set(const PageRow &row, int v) {
    const int n = static_cast<int>(row.values.size());
    if (n == 0)
        return;
    v = std::clamp(v, 0, n - 1);
    GameProfile &p = gpage.profile;
    if (row.id.rfind("all:", 0) == 0) {  // (v01.46) the versions page: for every program (env.txt)
        const int k = std::atoi(row.id.c_str() + 4);
        if (k < 0 || k >= D3D_KINDS)
            return;
        const D3dSource &src = d3d_source(static_cast<D3dKind>(k));
        const std::string name = v == 0 ? std::string() : version_choice_name(row.values[v]);
        env_set(src.env, name);
        gpage.users = d3d_users();
        toast = Toast{std::string(src.label) + " for every program: " + (name.empty() ? d3d_own_label(k) : name) + ", from the next program started",
                      now_seconds() + 4};
        return;
    }
    if (row.id == "start") {
        library_choose("start", gpage.key, v == 1 ? "nosteam" : "");
        toast = Toast{v == 1 ? "Cross starts " + gpage.title + " without Steam" : "Cross starts " + gpage.title + " with Steam", now_seconds() + 3};
        return;
    }
    if (row.id == "exe") {
        if (gpage.programs.empty())
            return;
        gpage.program = gpage.programs[v].exe;
        library_choose("exe", gpage.key, v == 0 ? "" : gpage.program);
        gpage.profile = profile_load(gpage.program);
        game_page_engine();
        gpage.folder_dlls = game_folder_dlls(gpage.program);
        toast = Toast{"Without Steam: " + base_name(gpage.program), now_seconds() + 3};
        return;
    }
    if (row.id == "winver") {
        if (v == 0)
            p.remove_env("WINEPS4_WINVER");
        else
            p.set_env("WINEPS4_WINVER", PAGE_WINVERS[v].value);
    } else if (row.id == "cpus") {
        if (v == 0)
            p.remove_env("WINEPS4_CPU_COUNT");
        else
            p.set_env("WINEPS4_CPU_COUNT", std::to_string(v));
    } else if (row.id == "d3d") {
        if (v == 0)
            p.remove_env("WINEPS4_DXVK");
        else
            p.set_env("WINEPS4_DXVK", v == 2 ? "0" : "");  // ("": DXVK even when Settings > Apps has it off)
    } else if (row.id == "hud") {
        if (v == 0)
            p.remove_env("DXVK_HUD");
        else
            p.set_env("DXVK_HUD", PAGE_HUDS[v].value);
    } else if (row.id == "cap") {
        p.set_dxvk("d3d9.maxFrameRate", PAGE_CAPS[v]);
        p.set_dxvk("dxgi.maxFrameRate", PAGE_CAPS[v]);
    } else if (row.id == "vsync") {
        const char *value = v == 0 ? "" : v == 1 ? "1" : "0";
        p.set_dxvk("d3d9.presentInterval", value);
        p.set_dxvk("dxgi.syncInterval", value);
    } else if (row.id == "aniso") {
        p.set_dxvk("d3d9.samplerAnisotropy", PAGE_ANISO[v]);
        p.set_dxvk("d3d11.samplerAnisotropy", PAGE_ANISO[v]);
    } else if (row.id == "dxvkv" || row.id == "vkd3dv") {  // (v01.46) Default: the one for every program
        const D3dSource &src = d3d_source(row.id == "dxvkv" ? D3dKind::Dxvk : D3dKind::Vkd3d);
        if (v == 0)
            p.remove_env(src.env);
        else
            p.set_env(src.env, v == 1 ? std::string() : version_choice_name(row.values[v]));  // ("": the app's / Wine's own)
    } else if (row.id.rfind("udll:", 0) == 0) {  // (v01.46) one of the user's DLLs used for it, or not
        const std::string path = row.id.substr(5);
        std::vector<std::string> used = split_list(p.env_value("WINEPS4_USER_DLLS"));
        used.erase(std::remove(used.begin(), used.end(), path), used.end());
        if (v == 1)
            used.push_back(path);
        std::string joined;
        for (const std::string &u : used)
            joined += (joined.empty() ? "" : ";") + u;
        if (joined.empty())
            p.remove_env("WINEPS4_USER_DLLS");
        else
            p.set_env("WINEPS4_USER_DLLS", joined);
        game_page_save();
        game_page_keep_in_view();  // (one no longer in the folder goes from the list)
        return;
    } else if (row.id.rfind("t:", 0) == 0) {
        const std::string key = row.id.substr(2);
        const Toggle *t = toggle_by_key(key);
        if (!t)
            return;
        if (v == 0)
            p.remove_env(key);
        else if (v == 1)
            p.set_env(key, t->on_value);
        else
            p.set_env(key, key == "WINEDEBUG" && !*t->off_value ? QUIET_WINEDEBUG : t->off_value);
    } else if (row.id.rfind("dll:", 0) == 0) {  // (v01.33) Default takes the override away
        const std::string dll = row.id.substr(4);
        const std::string mode = v < static_cast<int>(std::size(PAGE_DLL_MODES)) ? PAGE_DLL_MODES[v].value : row.values[v];
        p.set_dll(dll, mode);
        game_page_save();
        game_page_keep_in_view();  // (one that isn't next to the game goes from the list)
        return;
    } else {
        return;
    }
    game_page_save();
}

// (v01.33) "Add a DLL override": its name (dinput8, dinput8.dll), or name=mode with Wine's letters
void game_page_add_dll(std::string text) {
    std::string clean;
    for (char ch : text)
        if (ch != ' ' && ch != '\t')
            clean += ch;
    if (clean.empty() || !gpage.open)
        return;
    const size_t eq = clean.find('=');
    const std::string name = dll_override_name(eq == std::string::npos ? clean : clean.substr(0, eq));
    std::string mode = eq == std::string::npos ? "n,b" : lower(clean.substr(eq + 1));
    if (mode.empty())
        mode = "d";  // (Wine's "name=": not loaded)
    const bool name_ok = !name.empty() && std::all_of(name.begin(), name.end(), [](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-' || ch == '.';
    });
    const bool mode_ok = std::all_of(mode.begin(), mode.end(), [](char ch) { return ch == 'n' || ch == 'b' || ch == 'd' || ch == ','; });
    if (!name_ok || !mode_ok) {
        show_message("Add a DLL override", "Write the DLL's name, e.g. dinput8, or name=mode with Wine's letters: n,b (the game's own, "
                                           "then Wine's), n, b, b,n or d (not loaded).");
        return;
    }
    gpage.profile.set_dll(name, mode);
    game_page_save();
    std::string how = mode;
    for (const PageChoice &m : PAGE_DLL_MODES)
        if (mode == m.value)
            how = m.label;
    toast = Toast{name + (name.find('.') == std::string::npos ? ".dll" : "") + " for " + gpage.title + ": " + how, now_seconds() + 3};
}

std::vector<std::string> split_command_line(const std::string &cmd);  // (below, with the installed apps)

// (v01.53) "Add a launch option": one or more, as typed on a command line (quotes keep a value's spaces in it). A
// line of the settings file that starts with '#', ';' or '[' is a comment or a section, so an option can't.
void game_page_add_arg(std::string text) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.pop_back();
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.erase(text.begin());
    const std::vector<std::string> words = split_command_line(text);
    if (words.empty() || !gpage.open)
        return;
    for (const std::string &w : words)
        if (w.empty() || w[0] == '#' || w[0] == ';' || w[0] == '[' || w[0] == ' ' || w.back() == ' ') {
            show_message("Add a launch option", "One can't be empty, start with #, ; or [, or begin or end with a space.");
            return;
        }
    gpage.profile.args.insert(gpage.profile.args.end(), words.begin(), words.end());
    game_page_save();
}

void game_page_add(bool dxvk, std::string text) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.pop_back();
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.erase(text.begin());
    if (text.empty() || !gpage.open)
        return;
    const size_t eq = text.find('=');
    std::string key = eq == std::string::npos ? text : text.substr(0, eq);
    while (!key.empty() && key.back() == ' ')
        key.pop_back();
    const bool name_ok = !key.empty() && std::all_of(key.begin(), key.end(), [&](char ch) {
        return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || (dxvk && ch == '.');
    });
    if (eq == std::string::npos || !name_ok) {
        show_message(dxvk ? "Add a dxvk.conf line" : "Add a variable",
                     dxvk ? "Write it as option = value, e.g. d3d9.deferSurfaceCreation = True." : "Write it as NAME=value, e.g. DXVK_ASYNC=1.");
        return;
    }
    if (dxvk) {
        std::string value = text.substr(eq + 1);
        while (!value.empty() && value.front() == ' ')
            value.erase(value.begin());
        gpage.profile.set_dxvk(key, value);
    } else {
        gpage.profile.set_env(key, text.substr(eq + 1));
    }
    game_page_save();
}

// --- (v01.47) Library > Windows components (shell/tricks.h) -----------------------------------------

void tricks_lists_refresh() {
    TrickCatalog c = tricks_catalog();
    gpage.trick_list = std::move(c.tricks);
    gpage.trick_problems = std::move(c.problems);
    gpage.import_matches.clear();
    gpage.trick_done.clear();
    gpage.trick_missing.clear();
    for (const Trick &t : gpage.trick_list) {
        gpage.import_matches.push_back(trick_imports(t, gpage.imports));
        gpage.trick_done.push_back(trick_installed(t));
        gpage.trick_missing.push_back(trick_missing_bytes(t));
    }
}

std::vector<PageRow> tricks_page_rows() {
    std::vector<PageRow> rows;
    const auto heading = [&](const std::string &label, const std::string &detail) {
        PageRow r;
        r.label = label, r.detail = detail;
        rows.push_back(r);
    };
    const auto action = [&](const std::string &id, const std::string &label, const std::string &detail) {
        PageRow r;
        r.kind = RowKind::Action, r.id = id, r.label = label, r.detail = detail;
        rows.push_back(r);
    };
    const D3dStatus s = d3d_status();
    if (tricks_pid.load() > 0) {
        heading("Working", "");
        const std::string step = trick_status_line();
        const long s = static_cast<long>(now_seconds() - tricks_started);
        char time[48];
        std::snprintf(time, sizeof time, " (%ld:%02ld; Cross twice: stop it)", s / 60, s % 60);
        action("busy", "Installing " + tricks_running_title, (step.empty() ? "Starting tricks.exe in Windows" : step) + time);
    } else if (s.running) {
        heading("Working", "");
        std::string detail = s.step;
        if (s.total > 0)
            detail += " " + std::to_string(std::min(100LL, s.done * 100 / s.total)) + "% (" + size_text(s.done) + " of " + size_text(s.total) + ")";
        else if (s.done > 0)
            detail += " " + size_text(s.done);
        action("busy", s.title, detail);
    }
    const auto &matches = gpage.import_matches;
    if (!gpage.program.empty()) {
        const bool hits = std::any_of(matches.begin(), matches.end(), [](const std::string &m) { return !m.empty(); });
        heading(base_name(gpage.program), !gpage.imports_read ? "Could not read this program's imports. All components are listed below."
            : hits ? "Matching imports first. Wine or the game may already supply these DLLs. Installs affect all programs."
                   : "No direct matches. Programs can also load DLLs at run time.");
    }
    const auto component = [&](size_t i) {
        const Trick &t = gpage.trick_list[i];
        const long long all = trick_download_bytes(t), missing = i < gpage.trick_missing.size() ? gpage.trick_missing[i] : all;
        std::string detail = matches[i].empty() ? t.about : "Imports " + matches[i];
        if (all > 0)
            detail += std::string(detail.empty() ? "" : " | ") + (missing == 0 ? size_text(all) + ", downloaded" : size_text(all) + " to download");
        const bool done = i < gpage.trick_done.size() && gpage.trick_done[i];
        action("trick:" + t.id, t.title + (done ? "   (installed)" : "") + (t.own ? "   (yours)" : ""), detail);
    };
    for (size_t i = 0; i < matches.size(); ++i)
        if (!matches[i].empty())
            component(i);
    heading("Components", "Cross installs a component for all programs. Restart the program to use it.");
    for (size_t i = 0; i < matches.size(); ++i)
        if (matches[i].empty())
            component(i);
    heading("Your own", std::string("Add components to ") + TRICKS_USER_CATALOG + ", in the form of /app0/wine/tricks.txt");
    for (size_t i = 0; i < gpage.trick_problems.size(); i++)
        action("problem:" + std::to_string(i), "Not understood", gpage.trick_problems[i]);
    action("tricks-reread", "Read the lists again", "After changing tricks.txt");
    heading("Downloaded installers", std::string("Kept in ") + TRICKS_DIR + "/downloads, to put a component in again without downloading it");
    action("tricks-clear", "Delete them", size_text(tricks_downloads_bytes()) + " (Cross twice)");
    action("tricks-log", "What was done: tricks.log", std::string(TRICKS_DIR) + "/tricks.log (Cross: its folder in Files)");
    return rows;
}

void tricks_page_open(bool from_game = false) {
    gpage_has_return = from_game;
    if (from_game)
        gpage_return = gpage;
    gpage = GamePage{};
    gpage.open = true, gpage.tricks = true;
    gpage.title = "Windows components";
    if (from_game) {
        gpage.program = gpage_return.program;
        gpage.imports_read = program_imports(gpage.program, gpage.imports);
    }
    tricks_lists_refresh();
    menu.open = false;
    game_page_keep_in_view();
}

// A component's files are downloaded (and checked): its steps go to job.txt and tricks.exe starts in Windows
void tricks_install(const std::string &id) {
    const TrickCatalog c = tricks_catalog();
    const auto it = std::find_if(c.tricks.begin(), c.tricks.end(), [&](const Trick &t) { return t.id == id; });
    if (it == c.tricks.end()) {
        show_message("Windows components", id + " is no longer in the list.");
        return;
    }
    if (!ps4_wine_ready()) {
        show_message(it->title, "Windows is still starting: Cross on it again in a moment (its files are downloaded).");
        return;
    }
    std::string error = trick_write_job(*it);
    int pid = 0;
    if (error.empty())
        error = launch({TRICKS_EXE, windows_path(std::string(TRICKS_DIR) + "/job.txt")}, {}, &pid);
    if (!error.empty()) {
        show_message(it->title, error);
        return;
    }
    tricks_running_id = id;
    tricks_running_title = it->title;
    tricks_started = now_seconds();
    tricks_ended_since = 0;
    tricks_seen = tricks_stopped = false;
    tricks_pid = pid;
    if (last_exit_pid.load() == pid) {  // (it ended already)
        tricks_code = last_exit_code.load();
        tricks_ended = true;
    }
    toast = Toast{"Installing " + it->title, now_seconds() + 3};
}

// (v01.52) Once a second while tricks.exe runs: its end may not come (a process that stands in its own exit, a
// message lost). Its result.txt there for 5 s, or its process gone from the list for 5 s, is its end too.
void tricks_watch(double t) {
    static double last = 0;
    const int pid = tricks_pid.load();
    if (pid <= 0 || t - last < 1)
        return;
    last = t;
    const bool listed = std::any_of(process_views.begin(), process_views.end(), [&](const ProcessView &v) { return v.pid == pid; });
    tricks_seen |= listed;
    const bool finished = is_file(std::string(TRICKS_DIR) + "/result.txt");
    // (v01.57) One that never got to its first step in a minute, or that Stop didn't end, is taken as ended too: the
    // page said "installing" until WinePS4 was closed
    const bool never = !listed && !tricks_seen && t - tricks_started > 60 && !is_file(std::string(TRICKS_DIR) + "/status.txt");
    if (!finished && !never && !tricks_stopped && (listed || !tricks_seen)) {
        tricks_ended_since = 0;
        return;
    }
    if (tricks_ended_since == 0)
        tricks_ended_since = t;
    if (t - tricks_ended_since < 5)
        return;
    std::fprintf(stderr, "shell: components: tricks.exe (process %d): %s, but its end never came: taken as ended\n", pid,
                 finished ? "its result is there" : tricks_stopped ? "stopped by the user" : never ? "it never started"
                                                                    : "it is gone from the process list");
    if (listed || never)  // (a late start must not run beside the next try)
        ps4_local_kill(pid);
    tricks_code = 0;
    tricks_ended = true;
}

// tricks.exe ended: what result.txt says
void tricks_installed(int code) {
    std::string why;
    bool success = trick_result(why);
    if (success) {
        const auto catalog = tricks_catalog();
        for (const auto &t : catalog.tricks)
            if (t.id == tricks_running_id && !t.installed.empty() && !trick_files_present(t)) {
                success = false;
                why = "Setup finished but some expected files are missing or still Wine built-ins.";
                if (t.id == "vcrun2010" || t.id == "vcrun2012" || t.id == "vcrun2013" || t.id == "vcrun2022")
                    why += " Try the DLLs only option for the same version.";
                break;
            }
    }
    if (success) {
        trick_record(tricks_running_id);
        toast = Toast{tricks_running_title + " is installed: programs started from now use it", now_seconds() + 5};
    } else {
        show_message(tricks_running_title + " was not installed",
                     why + "\n\n(tricks.exe's exit code " + std::to_string(code) + "; what it did: " + TRICKS_DIR + "/tricks.log)");
    }
    if (gpage.open && gpage.tricks) {
        tricks_lists_refresh();
        game_page_keep_in_view();
    }
}

// Cross on one of its rows; false for the rows it doesn't own
bool tricks_activate(const std::string &id) {
    if (id == "dependencies") {
        tricks_page_open(true);
        return true;
    }
    if (!gpage.tricks)
        return false;
    const double t = now_seconds();
    const auto busy = [&] {
        toast = Toast{"Wait for " + (tricks_pid.load() > 0 ? "the install of " + tricks_running_title : d3d_status().title) + " to end", t + 3};
    };
    const auto confirmed = [&](const std::string &what) {
        if (gpage.pending_delete == id && t <= gpage.pending_until) {
            gpage.pending_delete.clear();
            return true;
        }
        gpage.pending_delete = id, gpage.pending_until = t + 4;
        toast = Toast{what, t + 4};
        return false;
    };
    if (id == "busy") {
        if (const int pid = tricks_pid.load(); pid > 0 && confirmed("Cross again to stop the install of " + tricks_running_title)) {
            std::fprintf(stderr, "shell: components: the user stopped tricks.exe (process %d) at: %s\n", pid, trick_status_line().c_str());
            tricks_stopped = true;
            ps4_local_kill(pid);
        }
        return true;
    }
    if (id.rfind("trick:", 0) == 0) {
        const auto it = std::find_if(gpage.trick_list.begin(), gpage.trick_list.end(), [&](const Trick &k) { return "trick:" + k.id == id; });
        if (it == gpage.trick_list.end())
            return true;
        if (tricks_pid.load() > 0 || d3d_status().running) {
            busy();
            return true;
        }
        const size_t i = static_cast<size_t>(it - gpage.trick_list.begin());
        if (i < gpage.trick_done.size() && gpage.trick_done[i] && !confirmed(it->title + " is installed: Cross again to put it in again"))
            return true;
        if (!d3d_download_files(it->title, std::string(TRICKS_DIR) + "/downloads", it->files, "trick:" + it->id))
            busy();
    } else if (id == "tricks-reread") {
        tricks_lists_refresh();
        game_page_keep_in_view();
        toast = Toast{std::to_string(gpage.trick_list.size()) + " components" +
                          (gpage.trick_problems.empty() ? std::string() : ", " + std::to_string(gpage.trick_problems.size()) + " lines not understood"),
                      t + 3};
    } else if (id == "tricks-clear") {
        if (tricks_pid.load() > 0 || d3d_status().running) {
            busy();
            return true;
        }
        if (!confirmed("Cross again to delete the downloaded installers (" + size_text(tricks_downloads_bytes()) + ")"))
            return true;
        const std::string error = tricks_delete_downloads();
        tricks_lists_refresh();
        game_page_keep_in_view();
        if (!error.empty())
            show_message("Downloaded installers", error);
        else
            toast = Toast{"The downloaded installers are deleted", t + 3};
    } else if (id == "tricks-log") {
        gpage.open = false;
        hide_library();
        mkdir(TRICKS_DIR, 0777);
        if (Window *f = open_window(Kind::Files, TRICKS_DIR); f && is_file(std::string(TRICKS_DIR) + "/tricks.log"))
            refresh(*f, std::string(TRICKS_DIR) + "/tricks.log");
    }
    return true;
}

// Cross (or a click) on a row
void game_page_activate(int i) {
    const std::vector<PageRow> rows = game_page_rows();
    if (i < 0 || i >= static_cast<int>(rows.size()))
        return;
    const PageRow &row = rows[i];
    if (row.kind != RowKind::Choice && (versions_activate(row.id) || tricks_activate(row.id)))
        return;
    if (row.kind == RowKind::Choice) {
        game_page_set(row, (row.value + 1) % static_cast<int>(row.values.size()));
    } else if (row.id == "go") {
        for (int k = 0; k < static_cast<int>(lib.items.size()); k++)
            if (lib.items[k].key == gpage.key) {
                library_launch(k, 2);
                break;
            }
    } else if (row.id == "add-dll") {
        text_request = TextRequest{TextFor::GameDll, gpage.key, 0};
        if (!keyboard_open("DLL for " + gpage.profile.name + " (dinput8, or name=mode: n,b / n / b / b,n / d)", ""))
            text_request = TextRequest{};
    } else if (row.id == "add-arg") {
        text_request = TextRequest{TextFor::GameArg, gpage.key, 0};
        if (!keyboard_open("Launch option for " + gpage.profile.name + " (one)", ""))
            text_request = TextRequest{};
    } else if (row.id == "add-env" || row.id == "add-dxvk") {
        const bool dxvk = row.id == "add-dxvk";
        text_request = TextRequest{dxvk ? TextFor::GameDxvk : TextFor::GameEnv, gpage.key, 0};
        if (!keyboard_open(dxvk ? "dxvk.conf line for " + gpage.profile.name + " (option = value)"
                                : "Variable for " + gpage.profile.name + " (NAME=value)", ""))
            text_request = TextRequest{};
    } else if (row.id == "reset") {
        const std::string name = gpage.profile.name;
        gpage.profile = GameProfile{};
        gpage.profile.name = name;
        game_page_save();
        if (!gpage.appid.empty()) {
            library_choose("start", gpage.key, "");
            library_choose("exe", gpage.key, "");
            gpage.program = gpage.programs.empty() ? std::string() : gpage.programs[0].exe;
            gpage.profile = profile_load(gpage.program);
            game_page_engine();
        }
        toast = Toast{gpage.title + "'s settings are back to their defaults", now_seconds() + 3};
    }
}

// Square, Triangle, Delete on a row: a line taken away, a choice back to its default
void game_page_remove(int i) {
    if (gpage.tricks)
        return;
    const std::vector<PageRow> rows = game_page_rows();
    if (i < 0 || i >= static_cast<int>(rows.size()))
        return;
    const PageRow &row = rows[i];
    if (row.kind == RowKind::Installed) {
        versions_delete(row.id.substr(5));
        return;
    }
    if (row.kind == RowKind::Choice) {
        if (row.value != 0)
            game_page_set(row, 0);
        return;
    }
    const size_t at = static_cast<size_t>(std::atoi(row.id.c_str() + row.id.find(':') + 1));
    if (row.kind == RowKind::EnvLine && at < gpage.profile.env.size())
        gpage.profile.env.erase(gpage.profile.env.begin() + static_cast<long>(at));
    else if (row.kind == RowKind::DxvkLine && at < gpage.profile.dxvk.size())
        gpage.profile.dxvk.erase(gpage.profile.dxvk.begin() + static_cast<long>(at));
    else if (row.kind == RowKind::ArgLine && at < gpage.profile.args.size())
        gpage.profile.args.erase(gpage.profile.args.begin() + static_cast<long>(at));
    else
        return;
    game_page_save();
    game_page_keep_in_view();
}

// Up and down over the rows that can be chosen
void game_page_move(int d) {
    const std::vector<PageRow> rows = game_page_rows();
    int i = gpage.sel;
    for (int steps = std::abs(d); steps > 0; steps--) {
        int to = i;
        do
            to += d > 0 ? 1 : -1;
        while (to >= 0 && to < static_cast<int>(rows.size()) && rows[to].kind == RowKind::Heading);
        if (to < 0 || to >= static_cast<int>(rows.size()))
            break;
        i = to;
    }
    gpage.sel = i;
    game_page_keep_in_view();
}

std::string game_page_hit(float px, float py) {
    if (py < GP_TOP || py > H - LIB_HINTS_H)
        return "lib";
    const std::vector<PageRow> rows = game_page_rows();
    const std::vector<Rect> rects = game_page_layout(rows);
    for (size_t i = 0; i < rows.size(); i++) {
        Rect r = rects[i];
        r.y += GP_TOP - gpage.top;
        if (rows[i].kind != RowKind::Heading && r.contains(px, py))
            return "lib:row:" + std::to_string(i);
    }
    return "lib";
}

// The controller on the page (library_input's for it)
bool game_page_input(Input &in) {
    constexpr uint32_t DIRS = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;
    bool changed = false;
    if (in.pointer_dx != 0 || in.pointer_dy != 0) {
        if (!lib.pointer)
            changed = true;
        lib.pointer = true;
    }
    if (in.repeat & DIRS) {
        lib.pointer = false;
        if (in.repeat & BTN_UP) game_page_move(-1);
        if (in.repeat & BTN_DOWN) game_page_move(1);
        if (in.repeat & (BTN_LEFT | BTN_RIGHT)) {
            const std::vector<PageRow> rows = game_page_rows();
            if (gpage.sel < static_cast<int>(rows.size()) && rows[gpage.sel].kind == RowKind::Choice) {
                const PageRow &row = rows[gpage.sel];
                const int v = row.value + ((in.repeat & BTN_RIGHT) ? 1 : -1);
                if (v >= 0 && v < static_cast<int>(row.values.size()))
                    game_page_set(row, v);
            }
        }
        changed = true;
    }
    in.repeat &= ~DIRS;
    lib.scroll += in.scroll;
    in.scroll = 0;
    for (; lib.scroll >= 1; lib.scroll -= 1)
        game_page_move(1), changed = true;
    for (; lib.scroll <= -1; lib.scroll += 1)
        game_page_move(-1), changed = true;
    if (in.pressed & (BTN_PREV | BTN_NEXT)) {
        game_page_move((in.pressed & BTN_NEXT) ? 8 : -8);
        changed = true;
    }
    if (!lib.pointer && (in.pressed & BTN_CLICK)) {
        in.pressed &= ~BTN_CLICK;
        game_page_activate(gpage.sel);
        changed = true;
    }
    if (in.pressed & (BTN_MENU | BTN_SWITCH)) {  // (also with the pointer: no menu on the page)
        game_page_remove(gpage.sel);
        changed = true;
    }
    if (in.pressed & BTN_BACK) {
        game_page_close();
        changed = true;
    }
    in.pressed &= ~(BTN_START | BTN_SWITCH | BTN_MENU | BTN_PREV | BTN_NEXT | BTN_BACK);
    return changed;
}

void draw_game_page(Canvas &c) {
    // (v01.65: a game's own page over its picture, dark enough to read on)
    const bool own = !gpage.versions && !gpage.tricks && lib.sel < static_cast<int>(lib.items.size()) && lib.items[lib.sel].key == gpage.key;
    const std::shared_ptr<const Image> back = own ? library_backdrop(lib.items[lib.sel], library_icon_of) : nullptr;
    if (back && back->width == W && back->height == H) {
        parallel_rows(0, H, static_cast<size_t>(W) * H, [&](int a, int b) {
            std::memcpy(c.data() + static_cast<size_t>(a) * W, &back->pixels[static_cast<size_t>(a) * W], static_cast<size_t>(b - a) * W * 4);
        });
        c.fill_rect(0, 0, W, H, rgb(0x0a0e15, 0xb8));
    } else {
        c.clear_gradient(rgb(0x1b2433), LIB_BOTTOM);
    }
    if (gpage.versions) {
        c.text(LIB_LEFT, 108, gpage.title, 46, LIB_TEXT, Weight::Bold);
        c.text(LIB_LEFT, 146, "Other DXVK and VKD3D-Proton versions, and your own DLLs: a game's settings page picks what it uses", 17, LIB_TEXT2,
               Weight::Regular, W - 2 * LIB_LEFT);
    } else if (gpage.tricks) {
        c.text(LIB_LEFT, 108, gpage.title, 46, LIB_TEXT, Weight::Bold);
        c.text(LIB_LEFT, 146, "Runtimes, DirectX parts and fonts many games want, downloaded and put in Windows (C:) as winetricks does", 17,
               LIB_TEXT2, Weight::Regular, W - 2 * LIB_LEFT);
    } else {
        c.text(LIB_LEFT, 108, "Game settings", 46, LIB_TEXT, Weight::Bold);
        c.text(LIB_LEFT, 146, gpage.title + (gpage.program.empty() ? std::string() : "   |   " + base_name(gpage.program)), 17, LIB_TEXT2,
               Weight::Regular, W - 2 * LIB_LEFT);
    }
    const std::vector<PageRow> rows = game_page_rows();
    const std::vector<Rect> rects = game_page_layout(rows);
    const int bottom = H - LIB_HINTS_H - 10;
    if (rows.empty())
        c.text(LIB_LEFT, GP_TOP + 40, "Nothing to set for it.", 20, LIB_TEXT2);
    for (size_t i = 0; i < rows.size(); i++) {
        const PageRow &row = rows[i];
        Rect r = rects[i];
        r.y += GP_TOP - gpage.top;
        if (r.y < GP_TOP - 4 || r.y + r.h > bottom)
            continue;
        if (row.kind == RowKind::Heading) {
            const int lw = c.text(r.x, r.y + 38, row.label, 24, LIB_TEXT, Weight::Bold);
            if (!row.detail.empty())
                c.text(r.x + lw + 20, r.y + 38, row.detail, 14, LIB_TEXT3, Weight::Regular, r.w - lw - 20);
            continue;
        }
        const bool on = static_cast<int>(i) == gpage.sel;
        if (on) {
            c.fill_round_rect(r.x - 4, r.y - 4, r.w + 8, r.h + 8, 15, LIB_ACCENT);
            c.fill_round_rect(r.x, r.y, r.w, r.h, 12, rgb(0x161c28));
        } else {
            c.fill_round_rect(r.x, r.y, r.w, r.h, 12, rgb(0xffffff, 0x10));
        }
        const int text_w = r.w - GP_VALUE_W - 40;
        c.text(r.x + 22, r.y + 26, row.label, 18, LIB_TEXT, on ? Weight::Bold : Weight::Regular, text_w);
        c.text(r.x + 22, r.y + 48, row.detail, 13, LIB_TEXT3, Weight::Regular, text_w);
        const int vx = r.x + r.w - GP_VALUE_W, cy = r.y + r.h / 2;
        if (row.kind == RowKind::Choice) {
            const std::string &value = row.values[static_cast<size_t>(row.value)];
            c.text_centered(vx + GP_VALUE_W / 2, cy + 7, value, 18, row.value == 0 ? LIB_TEXT2 : LIB_TEXT, row.value == 0 ? Weight::Regular : Weight::Bold);
            if (on) {
                const Color left = row.value > 0 ? LIB_TEXT : rgb(0xffffff, 0x30);
                const Color right = row.value + 1 < static_cast<int>(row.values.size()) ? LIB_TEXT : rgb(0xffffff, 0x30);
                c.line(vx + 30.f, cy - 9.f, vx + 22.f, static_cast<float>(cy), 3.f, left);
                c.line(vx + 22.f, static_cast<float>(cy), vx + 30.f, cy + 9.f, 3.f, left);
                c.line(vx + GP_VALUE_W - 30.f, cy - 9.f, vx + GP_VALUE_W - 22.f, static_cast<float>(cy), 3.f, right);
                c.line(vx + GP_VALUE_W - 22.f, static_cast<float>(cy), vx + GP_VALUE_W - 30.f, cy + 9.f, 3.f, right);
            }
            // (how many values, where this one is: a dot each, up to 9)
            const int n = static_cast<int>(row.values.size());
            if (n <= 9)
                for (int k = 0; k < n; k++)
                    c.fill_circle(vx + GP_VALUE_W / 2.f + (k - (n - 1) / 2.f) * 12.f, cy + 20.f, 3.f,
                                  k == row.value ? LIB_ACCENT : rgb(0xffffff, 0x30));
        } else if (on) {
            if (row.kind == RowKind::Action) {
                c.cross_button(vx + GP_VALUE_W - 40.f, static_cast<float>(cy), 13.f);
            } else {
                c.square_button(vx + GP_VALUE_W - 40.f, static_cast<float>(cy), 13.f);
                c.text(vx + GP_VALUE_W - 130, cy + 6, row.kind == RowKind::Installed ? "Delete" : "Remove", 16, LIB_TEXT2);
            }
        }
    }
    if (gpage.top > 0)  // (more above, more below: a line)
        c.fill_rect(0, GP_TOP - 6, W, 1, rgb(0xffffff, 0x18));
    if (!rects.empty() && rects.back().y + rects.back().h - gpage.top > game_page_view_h())
        c.fill_rect(0, bottom, W, 1, rgb(0xffffff, 0x18));
    // the buttons' hints
    c.fill_rect(0, H - LIB_HINTS_H, W, LIB_HINTS_H, rgb(0x000000, 0xb0));
    c.fill_rect(0, H - LIB_HINTS_H, W, 1, rgb(0xffffff, 0x18));
    int x = LIB_LEFT;
    const int cy = H - LIB_HINTS_H / 2;
    const auto hint = [&](void (Canvas::*glyph)(float, float, float), const char *label) {
        (c.*glyph)(static_cast<float>(x + 14), static_cast<float>(cy), 14.f);
        x += 36;
        x += c.text(x, cy + 6, label, 17, LIB_TEXT2) + 34;
    };
    const bool choice = gpage.sel < static_cast<int>(rows.size()) && rows[gpage.sel].kind == RowKind::Choice;
    hint(&Canvas::cross_button, choice ? "Next" : "Select");
    if (choice)
        x += c.text(x, cy + 6, "Left / Right  Choose", 17, LIB_TEXT2) + 34;
    hint(&Canvas::square_button, choice ? "Default" : "Remove");
    hint(&Canvas::circle_button, "Back");
}

// A tile's menu (its own items, then the Library's), or the Library's alone
void library_menu(const std::string &target, std::vector<MenuItem> &items) {
    const int i = target.rfind("lib:tile:", 0) == 0 ? number_after(target, "lib:tile:") : -1;
    if (i >= 0 && i < static_cast<int>(lib.items.size())) {
        const LibraryItem &it = lib.items[i];
        lib.sel = i, lib.header = -1;
        if (it.appid.empty()) {
            items.push_back({"Play", "libm-play"});
        } else {  // (v01.23) a Steam game: either way, whichever Cross does
            items.push_back({"Start with Steam", "libm-steam"});
            items.push_back({"Start without Steam", "libm-nosteam", nosteam_on()});
        }
        const std::string l = lower(it.path);
        items.push_back({"Game settings", "libm-settings", !ends_with(l, ".bat") && !ends_with(l, ".cmd")});
        items.push_back({"Open file location", "libm-folder", !it.folder.empty() && is_dir(it.folder)});
        items.push_back({"Rename", "libm-rename"});
        items.push_back({"Cover and background", "libm-cover"});
        items.push_back({"Remove from Library", "libm-remove"});
        items.push_back({"", "", false});
    }
    items.push_back({"Add a program", "libm-add"});
    items.push_back({"DLLs and Direct3D versions", "libm-versions"});
    items.push_back({"Windows components", "libm-tricks"});
    if (lib.hidden)
        items.push_back({"Show removed items (" + std::to_string(lib.hidden) + ")", "libm-unhide"});
    items.push_back({"Read the list again", "libm-refresh"});
    items.push_back({std::string("Covers from the internet: ") + (library_online() ? "on" : "off"), "libm-online"});
    items.push_back({std::string("Animations: ") + (library_motion() ? "on" : "off"), "libm-motion"});
    items.push_back({"Desktop", "libm-desktop"});
}

// The chosen tile's menu at its right edge (the controller: the pointer is hidden)
void library_menu_for_selection() {
    if (gpage.open)
        return;
    if (lib.header >= 0 || lib.items.empty()) {
        const Rect b = library_button_rect(std::max(0, lib.header));
        open_menu("lib", static_cast<float>(b.x), static_cast<float>(b.y + b.h + 6));
    } else {
        const Rect r = library_tile_rect(lib.sel);
        open_menu("lib:tile:" + std::to_string(lib.sel), static_cast<float>(r.x + r.w - 30), static_cast<float>(r.y + 40));
    }
    if (menu.open && !menu.items.empty()) {  // (the pointer on its first item: Cross picks it)
        const Rect r = menu_item_rect(0);
        input_warp(r.x + 40.f, r.y + r.h / 2.f);
    }
}

void library_menu_action(const std::string &action, const std::string &target) {
    const int i = target.rfind("lib:tile:", 0) == 0 ? number_after(target, "lib:tile:") : -1;
    const bool on_item = i >= 0 && i < static_cast<int>(lib.items.size());
    const LibraryItem it = on_item ? lib.items[i] : LibraryItem{};
    if (action == "libm-play" && on_item) {
        library_launch(i);
    } else if ((action == "libm-steam" || action == "libm-nosteam") && on_item) {
        library_launch(i, action == "libm-steam" ? 1 : 2);
    } else if (action == "libm-settings" && on_item) {
        game_page_open(i);
    } else if (action == "libm-folder" && on_item) {
        hide_library();
        if (Window *f = open_window(Kind::Files, it.folder); f && !it.path.empty())
            refresh(*f, it.path);
    } else if (action == "libm-rename" && on_item) {
        text_request = TextRequest{TextFor::LibraryName, it.key, 0};
        if (!keyboard_open("Name in the Library (empty: its own)", it.title))
            text_request = TextRequest{};
    } else if (action == "libm-cover" && on_item) {
        const std::string covers = LIBRARY_COVERS;
        const std::string name = it.appid.empty() ? base_name(it.path).substr(0, base_name(it.path).find_last_of('.')) : it.appid;
        std::string text = "To give your own, put pictures (JPEG or PNG) in\n" + covers + "\n   " + name + ".jpg   the cover (2:3, like 600 x 900)\n   " +
                           name + "-background.jpg   the wide one behind it (like 1920 x 620)\n";
        text += "or cover.jpg and background.jpg in its own folder, then Read the list again.\n";
        const auto from = [&](const std::string &file, const char *none) {
            return file.empty()                                    ? std::string(none)
                 : file.rfind(covers + "/auto/", 0) == 0           ? std::string("from the internet")
                 : file.find("librarycache") != std::string::npos ? std::string("Steam's own")
                                                                   : "yours, " + base_name(file);
        };
        text += "Now: cover " + from(it.cover, "none (its icon on a tile)") + "; background " + from(it.background, "none (its cover's colours)") + ".";
        show_message("Cover and background for " + it.title, text);
    } else if (action == "libm-remove" && on_item) {
        library_remove(it.key);
        library_refresh();
        toast = Toast{it.title + " is no longer in the Library (its files stay)", now_seconds() + 4};
    } else if (action == "libm-add") {
        library_start_add();
    } else if (action == "libm-unhide") {
        library_unhide_all();
        library_refresh();
        toast = Toast{"The removed items are back in the Library", now_seconds() + 3};
    } else if (action == "libm-refresh") {
        library_refresh();
    } else if (action == "libm-online") {
        env_set("WINEPS4_LIBRARY_ONLINE", library_online() ? "0" : "");
        toast = Toast{library_online() ? "Covers and backgrounds are looked for by the games' titles: Steam's store, then Wikipedia"
                                       : "Nothing is asked for on the internet; the pictures already here stay", now_seconds() + 5};
    } else if (action == "libm-motion") {
        env_set("WINEPS4_LIBRARY_MOTION", library_motion() ? "0" : "");
    } else if (action == "libm-versions") {
        versions_page_open(false);
    } else if (action == "libm-tricks") {
        tricks_page_open();
    } else if (action == "libm-desktop") {
        hide_library();
    }
}

void library_finish_rename(const std::string &key, std::string text) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.pop_back();
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.erase(text.begin());
    library_rename(key, text);
    library_refresh(key);
}

// The controller in the Library (also with its menu or a message over it): the D-pad and the left
// stick step, Cross starts, Triangle, OPTIONS and Square give the menu, L1 and R1 a page, Circle the
// desktop. The buttons it takes are cleared from in. True when something changed.
bool library_input(Input &in) {
    constexpr uint32_t DIRS = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;
    bool changed = false;
    if (menu.open || dialog.open) {
        // (the menu's own: the D-pad steps it, Cross picks, Circle closes; OPTIONS and Triangle close it too)
        if ((in.pressed & (BTN_START | BTN_SWITCH)) && menu.open)
            menu.open = false, changed = true;
        in.pressed &= ~(BTN_START | BTN_SWITCH | BTN_PREV | BTN_NEXT);
        return changed;
    }
    if (gpage.open)
        return game_page_input(in);
    if (in.pointer_dx != 0 || in.pointer_dy != 0) {
        if (!lib.pointer)
            changed = true;
        lib.pointer = true;
    }
    if (in.repeat & DIRS) {
        lib.pointer = false;
        lib.starting.clear();  // (goes on choosing while a program starts)
        if (in.repeat & BTN_LEFT) library_move(-1, 0);
        if (in.repeat & BTN_RIGHT) library_move(1, 0);
        if (in.repeat & BTN_UP) library_move(0, -1);
        if (in.repeat & BTN_DOWN) library_move(0, 1);
        changed = true;
    }
    in.repeat &= ~DIRS;
    lib.scroll += in.scroll;
    in.scroll = 0;
    for (; lib.scroll >= 1; lib.scroll -= 1)
        library_move(0, 1), changed = true;
    for (; lib.scroll <= -1; lib.scroll += 1)
        library_move(0, -1), changed = true;
    if (in.pressed & (BTN_PREV | BTN_NEXT)) {
        for (int k = 0; k < LIB_ROWS_SHOWN; k++)
            library_move(0, (in.pressed & BTN_NEXT) ? 1 : -1);
        if (lib.header >= 0 && (in.pressed & BTN_PREV))
            lib.header = -1, library_keep_in_view(true);  // (a page up stops at the first row)
        lib.pointer = false;
        changed = true;
    }
    if (!lib.pointer && (in.pressed & BTN_CLICK)) {
        in.pressed &= ~BTN_CLICK;
        library_activate();
        changed = true;
    }
    if ((in.pressed & (BTN_START | BTN_SWITCH)) || (!lib.pointer && (in.pressed & BTN_MENU))) {
        in.pressed &= ~BTN_MENU;
        library_menu_for_selection();
        changed = true;
    }
    if (in.pressed & BTN_BACK) {
        hide_library();
        changed = true;
    }
    in.pressed &= ~(BTN_START | BTN_SWITCH | BTN_PREV | BTN_NEXT | BTN_BACK);
    return changed;
}

// --- the Library's look: dark, as a console's, whatever the desktop's theme

// What it shows now
const libview::State &library_view() {
    static libview::State s;
    s.items = &lib.items;
    s.sel = lib.sel, s.header = lib.header, s.top_row = lib.top_row;
    s.buttons = library_view_buttons();
    const int n = static_cast<int>(lib.items.size());
    int steam = 0;
    for (const LibraryItem &it : lib.items)
        steam += !it.appid.empty();
    s.count = !ps4_wine_ready() ? std::string("Windows is starting: what you start now waits for it")
            : n == 0            ? std::string()
                                : std::to_string(steam) + (steam == 1 ? " Steam game, " : " Steam games, ") + std::to_string(n - steam) +
                                      (n - steam == 1 ? " program" : " programs");
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char clock[16];
    std::strftime(clock, sizeof clock, "%H:%M", &local);
    s.clock = clock;
    s.now = now;
    s.starting = lib.starting;
    s.motion = library_motion();
    s.icon_of = library_icon_of;
    s.draw_icon = [](Canvas &c, int icon, float cx, float cy, float size) { draw_icon(c, static_cast<Icon>(icon), cx, cy, size); };
    return s;
}

// (v01.65) Once a turn: its next step, the pictures that came from the internet, the program that is on its way.
// True: it has to be drawn.
bool library_step(double t) {
    static double filled = 0;
    static bool arrived = false;
    art_turn(library_online(), programs_run);
    arrived |= art_arrived();
    bool draw = false;
    if (arrived && t - filled > 1 && !lib.items.empty()) {
        arrived = false;
        filled = t;
        if (library_fill_art(lib.items)) {
            library_want_art(lib.items);
            draw = lib.shown;
        }
    }
    if (!lib.starting.empty() && (!lib.shown || gpage.open || dialog.open || menu.open || !lib.following || t - lib.starting_at > 60 ||
                                  (t - lib.starting_at > 5 && !programs_run))) {
        lib.starting.clear();
        draw = lib.shown;  // (with the animations off no step says so)
    }
    if (!lib.shown || gpage.open)
        return draw;
    return libview::step(library_view(), t) || draw;
}

void draw_library(Canvas &c) {
    if (gpage.open) {
        draw_game_page(c);
        return;
    }
    // (the input since library_step may have changed the list or the choice: what is drawn belongs to this state)
    const libview::State &s = library_view();
    libview::step(s, now_seconds());
    libview::draw(c, s);
}

Rect caption_button(const Window &w, int i) {  // 0 close, 1 maximize, 2 minimize
    return Rect{w.x + w.w - 46 * (i + 1), w.y, 46, TITLE_H};
}

// Files' parts, as Windows 11's File Explorer: the command bar, the address row (Back, Forward, Up,
// Refresh, the address, the search box), the navigation pane, the list with its header, the status bar
constexpr int FILES_NAV_W = 240, FILES_CMD_H = 50, FILES_ADDR_H = 48, FILES_HEADER_H = 32, ROW_H = 34, FILES_STATUS_H = 28;
constexpr int NAV_ROW_H = 32, NAV_GAP = 10, SEARCH_W = 250, CHECK_X = 12;

// the command bar's buttons: key (files_command's, or a drop-down menu's), label (none: an icon only)
struct CmdButton {
    const char *key;
    const char *label;
    Icon icon;
    int w;  // a separator when key is ""
};
const CmdButton FILES_CMDS[] = {{"new", "New", Icon::Plus, 96}, {"", nullptr, Icon::File, 14}, {"cut", nullptr, Icon::Cut, 46},
                                {"copy", nullptr, Icon::Copy, 46}, {"paste", nullptr, Icon::Paste, 46}, {"rename", nullptr, Icon::Rename, 46},
                                {"delete", nullptr, Icon::Trash, 46}, {"", nullptr, Icon::File, 14}, {"sort", "Sort", Icon::Sort, 96},
                                {"", nullptr, Icon::File, 14}, {"properties", "Properties", Icon::Info, 132}};
const CmdButton BIN_CMDS[] = {{"empty-bin", "Empty Recycle Bin", Icon::Trash, 196}, {"", nullptr, Icon::File, 14},
                              {"restore", "Restore", Icon::Back, 120}, {"delete-now", "Delete", Icon::Trash, 112},
                              {"", nullptr, Icon::File, 14}, {"properties", "Properties", Icon::Info, 132}};

const CmdButton *files_cmds(const Window &w, int &count) {
    const bool bin = w.path == RECYCLE_DIR;
    count = bin ? static_cast<int>(std::size(BIN_CMDS)) : static_cast<int>(std::size(FILES_CMDS));
    return bin ? BIN_CMDS : FILES_CMDS;
}
Rect files_cmd_rect(const Window &w, int i) {
    int count = 0, x = w.x + 12;
    const CmdButton *cmds = files_cmds(w, count);
    for (int k = 0; k < i && k < count; k++)
        x += cmds[k].w;
    return Rect{x, w.y + TITLE_H + 7, i < count ? cmds[i].w - 4 : 0, FILES_CMD_H - 14};
}
// Back, Forward, Up, Refresh
Rect files_nav_button(const Window &w, int i) { return Rect{w.x + 10 + i * 42, w.y + TITLE_H + FILES_CMD_H + 6, 38, 36}; }
Rect files_address(const Window &w) {
    const int x = w.x + 10 + 4 * 42 + 6;
    return Rect{x, w.y + TITLE_H + FILES_CMD_H + 6, w.x + w.w - 16 - SEARCH_W - 10 - x, 36};
}
Rect files_search(const Window &w) { return Rect{w.x + w.w - 16 - SEARCH_W, w.y + TITLE_H + FILES_CMD_H + 6, SEARCH_W, 36}; }
int files_top(const Window &w) { return w.y + TITLE_H + FILES_CMD_H + FILES_ADDR_H; }
Rect files_nav_item(const Window &w, int i) {
    const int quick_n = static_cast<int>(quick().size());
    const int y = files_top(w) + 8 + i * NAV_ROW_H + (i > quick_n ? NAV_GAP : 0) + (i > quick_n + 1 ? NAV_GAP : 0);
    return Rect{w.x + 8, y, FILES_NAV_W - 16, NAV_ROW_H - 2};
}
Rect files_header(const Window &w) { return Rect{w.x + FILES_NAV_W, files_top(w), w.w - FILES_NAV_W - 1, FILES_HEADER_H}; }
Rect files_list(const Window &w) {
    const int top = files_top(w) + FILES_HEADER_H;
    return Rect{w.x + FILES_NAV_W, top, w.w - FILES_NAV_W - 1, w.y + w.h - FILES_STATUS_H - top};
}
int files_rows(const Window &w) { return std::max(1, files_list(w).h / ROW_H); }
// the columns: Name, Date modified, Type, Size (the Recycle Bin: where it was instead of Type;
// This PS4: Type, then the free space)
int files_column_x(const Window &w, int i) {
    const Rect l = files_list(w);
    static const int at[] = {0, 47, 67, 85};
    return l.x + (i == 0 ? 44 : l.w * at[i] / 100);
}
void clamp_scroll(Window &w, int count, int visible) {
    w.scroll = std::clamp(w.scroll, 0.f, static_cast<float>(std::max(0, count - visible)));
}

// Settings: a page at a time, chosen on the left (as Windows 11's)
const char *const SETTINGS_PAGES[] = {"System", "Bluetooth & devices", "Personalization", "Apps", "Diagnostics"};
enum SettingsPage { PAGE_SYSTEM, PAGE_DEVICES, PAGE_PERSONALIZE, PAGE_APPS, PAGE_DIAGNOSTICS };
constexpr int SET_NAV_W = 260, TILE_W = 176, TILE_H = 99, TILE_GAP = 14, TILE_LABEL = 26, SWATCH = 58;

Rect settings_area(const Window &w) { return Rect{w.x + SET_NAV_W + 16, w.y + TITLE_H + 20, w.w - SET_NAV_W - 44, w.h - TITLE_H - 40}; }
Rect settings_page_rect(const Window &w, int i) { return Rect{w.x + 12, w.y + TITLE_H + 76 + i * 46, SET_NAV_W - 24, 42}; }
Rect theme_card(const Window &w) { const Rect a = settings_area(w); return Rect{a.x, a.y + 56, a.w, 76}; }
Rect bg_card(const Window &w) { const Rect a = settings_area(w); return Rect{a.x, a.y + 144, a.w, 76}; }
Rect segment(const Rect &card, int i, int n, int width) {
    return Rect{card.x + card.w - 20 - n * width + i * width, card.y + 20, width - 4, 36};
}
Rect tile_rect(const Window &w, int i) {
    const Rect a = settings_area(w);
    const int per_row = std::max(1, (a.w + TILE_GAP) / (TILE_W + TILE_GAP));
    return Rect{a.x + (i % per_row) * (TILE_W + TILE_GAP), a.y + 244 + (i / per_row) * (TILE_H + TILE_GAP + TILE_LABEL), TILE_W, TILE_H};
}
Rect swatch_rect(const Window &w, int i) {
    const Rect a = settings_area(w);
    return Rect{a.x + (i % 8) * (SWATCH + 16), a.y + 244 + (i / 8) * (SWATCH + 16), SWATCH, SWATCH};
}
Rect diag_off_rect(const Window &w) { const Rect a = settings_area(w); return Rect{a.x + a.w - 260, a.y + 6, 260, 40}; }
Rect custom_color_rect(const Window &w) { const Rect a = settings_area(w); return Rect{a.x, a.y + 244 + 2 * (SWATCH + 16) + 10, 240, 40}; }
// Diagnostics' switches (v01.05): two columns, each row as tall as its longer description, 14 px between rows
// (v01.04's three columns of 92 px cards: descriptions of 5-6 lines ran into the card below). The page scrolls
// by rows (the D-pad, the right stick, the wheel); drawing lays it out, and clicks use the cards it drew.
constexpr int TOGGLE_COLUMNS = 2, TOGGLE_ROWS = (static_cast<int>(std::size(TOGGLES)) + TOGGLE_COLUMNS - 1) / TOGGLE_COLUMNS,
              TOGGLE_GAP = 14, TOGGLE_TITLE_H = 52, TOGGLE_LINE_H = 18, TOGGLE_PAD = 18;
Rect toggle_drawn[std::size(TOGGLES)];  // where each switch was drawn (h 0: not shown)
Rect toggle_rect(const Window &, int i) { return toggle_drawn[i]; }
bool toggle_shown(const Window &, int i) { return toggle_drawn[i].h > 0; }
// a page's cards, one under the other (System, Bluetooth & devices)
Rect card_at(const Window &w, int top, int h) { const Rect a = settings_area(w); return Rect{a.x, a.y + top, a.w, h}; }
// the programs given the controllers (true) or the pointer (false) with L1+L2+R1+R2, by name
std::vector<std::pair<std::string, bool>> pad_programs() {
    std::vector<std::pair<std::string, bool>> list;
    for (const std::string &n : pad_given)
        list.emplace_back(n, true);
    for (const std::string &n : pad_declined)
        list.emplace_back(n, false);
    if (list.size() > 3)
        list.resize(3);  // (the card's room: the oldest names first)
    return list;
}
void apply_display_area();  // (with the screen, below)
Rect mouse_card(const Window &w) { return card_at(w, 56, 84); }
Rect stick_card(const Window &w) { return card_at(w, 148, 84); }
Rect size_card(const Window &w) { return card_at(w, 240, 76); }
Rect keyboard_card(const Window &w) { return card_at(w, 324, 96); }
Rect autokb_card(const Window &w) { return card_at(w, 428, 72); }
Rect controller_card(const Window &w) { return card_at(w, 508, 380); }
Rect slider_button(const Rect &c, int i) {  // 0 slower, 1 faster: the bar between them
    return Rect{i ? c.x + c.w - 60 : c.x + c.w - 380, c.y + 24, 40, 36};
}
Rect speed_button(const Window &w, int i) { return slider_button(mouse_card(w), i); }
Rect stick_button(const Window &w, int i) { return slider_button(stick_card(w), i); }
// (the controller card's programs chosen with L1+L2+R1+R2: a row each, with Forget)
Rect pad_program_row(const Window &w, int i) { const Rect c = controller_card(w); return Rect{c.x + 22, c.y + 250 + i * 40, c.w - 44, 36}; }
Rect pad_program_forget(const Window &w, int i) { const Rect r = pad_program_row(w, i); return Rect{r.x + r.w - 110, r.y + 2, 106, 32}; }
// System: the screen's area, removing WinePS4's files
// (v01.58) memory and storage side by side: the room is the Updates card's
Rect meter_card(const Window &w, int i) { Rect r = card_at(w, 166, 88); r.w = (r.w - 10) / 2; r.x += i * (r.w + 10); return r; }
Rect display_card(const Window &w) { return card_at(w, 264, 84); }
Rect start_card(const Window &w) { return card_at(w, 358, 84); }  // (v01.19) the Start screen: Desktop or Library
Rect remove_card(const Window &w) { return card_at(w, 452, 84); }
// (v01.31) the quick menu's buttons: Change, Default, Off
Rect quick_card(const Window &w) { return card_at(w, 546, 84); }
Rect quick_button(const Window &w, int i) { const Rect r = quick_card(w); return Rect{r.x + r.w - 20 - (3 - i) * 128, r.y + 24, 122, 36}; }
Rect remove_button(const Window &w) { const Rect r = remove_card(w); return Rect{r.x + r.w - 200, r.y + 24, 180, 36}; }
// (v01.58) WinePS4's own updates (shell/updates.h): Check now (0, at the right), Download now or Stop (1), two switches
Rect updates_card(const Window &w) { return card_at(w, 640, 168); }
Rect updates_button(const Window &w, int i) { const Rect r = updates_card(w); return Rect{r.x + r.w - 20 - (i + 1) * 158, r.y + 24, 152, 36}; }
Rect updates_switch(const Window &w, int i) { const Rect r = updates_card(w); return Rect{r.x + i * (r.w / 2), r.y + 124, r.w / 2, 36}; }
// Apps: a row for each program installed, with its Uninstall button
// (under the cards for Chromium programs in one process, for helpers left out and for processes
// outside the PS4's 7: the PS4 runs 7 processes for the app)
Rect chromium_card(const Window &w) { return card_at(w, 56, 84); }
Rect rules_card(const Window &w) { return card_at(w, 150, 84); }
Rect outside_card(const Window &w) { return card_at(w, 244, 84); }
Rect dxvk_card(const Window &w) { return card_at(w, 338, 84); }
Rect fps_card(const Window &w) { return card_at(w, 432, 84); }
constexpr int FPS_SEGMENT_W = 112;
// (v01.23) Steam games without the Steam client, and per-game settings: two half cards
Rect nosteam_card(const Window &w) { Rect r = card_at(w, 526, 84); r.w = (r.w - 10) / 2; return r; }
Rect profiles_card(const Window &w) {
    const Rect r = card_at(w, 526, 84), left = nosteam_card(w);
    return Rect{left.x + left.w + 10, r.y, r.w - left.w - 10, r.h};
}
Rect app_row(const Window &w, int i) { return card_at(w, 666 + i * 70, 62); }
Rect app_uninstall(const Window &w, int i) { const Rect r = app_row(w, i); return Rect{r.x + r.w - 140, r.y + 13, 120, 36}; }

// --- typing on a USB keyboard: characters, edit boxes ---------------------------------------------

// Virtual keys (Windows' VK_*) the desktop's own windows use
enum : uint16_t {
    VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0d, VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12, VK_CAPITAL = 0x14,
    VK_ESCAPE = 0x1b, VK_SPACE = 0x20, VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_END = 0x23, VK_HOME = 0x24, VK_LEFT = 0x25,
    VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2d, VK_DELETE = 0x2e, VK_F2 = 0x71, VK_F3 = 0x72,
    VK_F5 = 0x74, VK_LSHIFT = 0xa0, VK_RSHIFT = 0xa1, VK_LCONTROL = 0xa2, VK_RCONTROL = 0xa3, VK_LMENU = 0xa4, VK_RMENU = 0xa5,
    VK_APPS = 0x5d,
};
bool caps_lock = false;

// The character a key types on a US keyboard layout (0: none)
char key_char(uint16_t vk, bool shift) {
    const bool upper = shift != caps_lock;
    if (vk >= 'A' && vk <= 'Z')
        return static_cast<char>(upper ? vk : vk + 32);
    if (vk >= '0' && vk <= '9')
        return shift ? ")!@#$%^&*("[vk - '0'] : static_cast<char>(vk);
    if (vk >= 0x60 && vk <= 0x69)  // the number pad's
        return static_cast<char>('0' + vk - 0x60);
    switch (vk) {
    case VK_SPACE: return ' ';
    case 0x6a: return '*';
    case 0x6b: return '+';
    case 0x6d: return '-';
    case 0x6e: return '.';
    case 0x6f: return '/';
    case 0xba: return shift ? ':' : ';';
    case 0xbb: return shift ? '+' : '=';
    case 0xbc: return shift ? '<' : ',';
    case 0xbd: return shift ? '_' : '-';
    case 0xbe: return shift ? '>' : '.';
    case 0xbf: return shift ? '?' : '/';
    case 0xc0: return shift ? '~' : '`';
    case 0xdb: return shift ? '{' : '[';
    case 0xdc: return shift ? '|' : '\\';
    case 0xdd: return shift ? '}' : ']';
    case 0xde: return shift ? '"' : '\'';
    }
    return 0;
}

// UTF-8: the start of the character after / before byte at
size_t next_char(const std::string &s, size_t at) {
    if (at >= s.size())
        return s.size();
    at++;
    while (at < s.size() && (static_cast<unsigned char>(s[at]) & 0xc0) == 0x80)
        at++;
    return at;
}
size_t prev_char(const std::string &s, size_t at) {
    if (at == 0)
        return 0;
    at--;
    while (at > 0 && (static_cast<unsigned char>(s[at]) & 0xc0) == 0x80)
        at--;
    return at;
}

// A key for an edit box; false when it isn't one (Enter, Escape, Tab: the caller's)
bool edit_key(LineEdit &e, const KeyEvent &k) {
    const size_t from = std::min(e.cursor, e.anchor), to = std::max(e.cursor, e.anchor);
    const auto erase_selection = [&] {
        e.text.erase(from, to - from);
        e.cursor = e.anchor = from;
    };
    const auto move = [&](size_t at) {
        e.cursor = at;
        if (!key_shift)
            e.anchor = at;
    };
    if (key_ctrl) {
        if (k.vkey == 'A') {
            e.anchor = 0, e.cursor = e.text.size();
        } else if (k.vkey == 'C' || k.vkey == 'X') {
            if (to > from)
                text_clipboard = e.text.substr(from, to - from);
            if (k.vkey == 'X')
                erase_selection();
        } else if (k.vkey == 'V') {
            std::string paste = text_clipboard.substr(0, text_clipboard.find('\n'));
            erase_selection();
            e.text.insert(e.cursor, paste);
            e.cursor = e.anchor = e.cursor + paste.size();
        } else {
            return false;
        }
        return true;
    }
    switch (k.vkey) {
    case VK_LEFT: move(from != to && !key_shift ? from : prev_char(e.text, e.cursor)); return true;
    case VK_RIGHT: move(from != to && !key_shift ? to : next_char(e.text, e.cursor)); return true;
    case VK_HOME: move(0); return true;
    case VK_END: move(e.text.size()); return true;
    case VK_BACK:
        if (to > from)
            erase_selection();
        else if (e.cursor > 0) {
            const size_t p = prev_char(e.text, e.cursor);
            e.text.erase(p, e.cursor - p);
            e.cursor = e.anchor = p;
        }
        return true;
    case VK_DELETE:
        if (to > from)
            erase_selection();
        else if (e.cursor < e.text.size())
            e.text.erase(e.cursor, next_char(e.text, e.cursor) - e.cursor);
        return true;
    }
    if (const char ch = key_char(k.vkey, key_shift)) {
        erase_selection();
        e.text.insert(e.cursor, 1, ch);
        e.cursor = e.anchor = e.cursor + 1;
        return true;
    }
    return false;
}

// An edit box drawn in r: its text, the selection, the cursor
void draw_edit(Canvas &c, const Rect &r, const LineEdit &e, int px) {
    const int tx = r.x + 10, base = r.y + r.h / 2 + px / 2 - 1;
    const size_t from = std::min(e.cursor, e.anchor), to = std::max(e.cursor, e.anchor);
    // (a long text: its end, where the cursor is, stays in the box)
    int shift = 0;
    const int cursor_x = c.text_width(e.text.substr(0, e.cursor), px);
    if (cursor_x > r.w - 24)
        shift = cursor_x - (r.w - 24);
    size_t first = 0;
    while (first < e.text.size() && c.text_width(e.text.substr(0, first), px) < shift)
        first = next_char(e.text, first);
    const int skipped = c.text_width(e.text.substr(0, first), px);
    if (to > from) {
        const int sx = std::max(0, c.text_width(e.text.substr(0, from), px) - skipped);
        const int ex = std::min(r.w - 16, c.text_width(e.text.substr(0, to), px) - skipped);
        if (ex > sx)
            c.fill_rect(tx + sx, r.y + 6, ex - sx, r.h - 12, rgb(0x0078d4, 0xa0));
    }
    c.text(tx, base, e.text.substr(first), px, TEXT, Weight::Regular, r.w - 20);
    c.fill_rect(tx + cursor_x - skipped, r.y + 7, 2, r.h - 14, TEXT);
}

// --- Notepad: text files ---------------------------------------------------------------------------

constexpr int NOTE_BAR_H = 44, NOTE_STATUS_H = 28, NOTE_LINE_H = 24, NOTE_PX = 16, NOTE_LEFT = 16;
Canvas *metrics = nullptr;  // the scene: text widths for the pointer's clicks

std::string expand_tabs(const std::string &s) {
    std::string out;
    for (char ch : s)
        out += ch == '\t' ? std::string("    ") : std::string(1, ch);
    return out;
}
// pixels from a line's start to col (past 20000 bytes, guessed: a minified file's one long line)
int text_x(const std::string &line, size_t col) {
    if (!metrics)
        return 0;
    col = std::min(col, line.size());
    const size_t measured = std::min<size_t>(col, 20000);
    return metrics->text_width(expand_tabs(line.substr(0, measured)), NOTE_PX) + static_cast<int>(col - measured) * 8;
}

// the column nearest to x (pixels from the text's left): the last character starting left of it,
// found by halves, or the one after it when x is past its middle
size_t col_at(const std::string &line, int x) {
    if (x <= 0 || line.empty())
        return 0;
    size_t lo = 0, hi = line.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo + 1) / 2;
        while (mid > lo && mid < line.size() && (static_cast<unsigned char>(line[mid]) & 0xc0) == 0x80)
            mid--;
        if (mid == lo)
            break;
        if (text_x(line, mid) <= x)
            lo = mid;
        else
            hi = mid - 1;
    }
    const size_t next = next_char(line, lo);
    return next > lo && x > (text_x(line, lo) + text_x(line, next)) / 2 ? next : lo;
}

bool load_text(const std::string &path, TextDoc &doc, std::string &error) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        error = std::strerror(errno);
        return false;
    }
    std::string data;
    char buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0 && data.size() < (32u << 20))
        data.append(buffer, n);
    std::fclose(f);
    doc = TextDoc{};
    doc.lines.clear();
    if (data.size() >= 3 && !data.compare(0, 3, "\xef\xbb\xbf"))
        data.erase(0, 3);  // (a byte order mark: not shown)
    doc.crlf = data.find("\r\n") != std::string::npos;
    doc.final_newline = !data.empty() && data.back() == '\n';
    size_t start = 0;
    for (;;) {
        const size_t end = data.find('\n', start);
        std::string line = data.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (end == std::string::npos) {
            if (!line.empty() || doc.lines.empty())
                doc.lines.push_back(line);
            break;
        }
        doc.lines.push_back(line);
        start = end + 1;
    }
    if (doc.lines.empty())
        doc.lines.emplace_back();
    return true;
}

bool save_text(const std::string &path, TextDoc &doc, std::string &error) {
    const std::string tmp = path + ".wineps4-save";
    FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        error = std::strerror(errno);
        return false;
    }
    const char *eol = doc.crlf ? "\r\n" : "\n";
    bool ok = true;
    for (size_t i = 0; i < doc.lines.size() && ok; i++) {
        ok = std::fwrite(doc.lines[i].data(), 1, doc.lines[i].size(), f) == doc.lines[i].size();
        if (ok && (i + 1 < doc.lines.size() || doc.final_newline))
            ok = std::fputs(eol, f) >= 0;
    }
    ok = std::fclose(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        error = std::strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    doc.modified = false;
    return true;
}

void note_title(Window &w) { w.title = (w.text && w.text->modified ? "*" : "") + base_name(w.file) + " - Notepad"; }

bool note_has_selection(const TextDoc &d) { return d.line != d.anchor_line || d.col != d.anchor_col; }

// the selection's ends, in order
void note_range(const TextDoc &d, int &l0, size_t &c0, int &l1, size_t &c1) {
    const bool cursor_first = d.line < d.anchor_line || (d.line == d.anchor_line && d.col < d.anchor_col);
    l0 = cursor_first ? d.line : d.anchor_line, c0 = cursor_first ? d.col : d.anchor_col;
    l1 = cursor_first ? d.anchor_line : d.line, c1 = cursor_first ? d.anchor_col : d.col;
}

std::string note_selected(const TextDoc &d) {
    int l0, l1;
    size_t c0, c1;
    note_range(d, l0, c0, l1, c1);
    if (l0 == l1)
        return d.lines[l0].substr(c0, c1 - c0);
    std::string out = d.lines[l0].substr(c0);
    for (int l = l0 + 1; l < l1; l++)
        out += "\n" + d.lines[l];
    return out + "\n" + d.lines[l1].substr(0, c1);
}

// before a change: a step to undo (typing in a burst is one), for files that aren't huge
void note_remember(TextDoc &d, bool typing) {
    const double t = now_seconds();
    // (each step is a copy of the whole text: 50 for a small file, fewer for bigger ones, none past 4 MB)
    size_t bytes = 0;
    for (const std::string &l : d.lines)
        bytes += l.size() + 1;
    const size_t keep = bytes < (256u << 10) ? 50 : bytes < (1u << 20) ? 10 : bytes < (4u << 20) ? 3 : 0;
    if (!(typing && t - d.last_typed < 1.0) && keep) {
        d.undo.push_back({d.lines, d.line, d.col});
        while (d.undo.size() > keep)
            d.undo.erase(d.undo.begin());
    }
    d.last_typed = typing ? t : 0;
    d.modified = true;
}

void note_erase_selection(TextDoc &d) {
    if (!note_has_selection(d))
        return;
    int l0, l1;
    size_t c0, c1;
    note_range(d, l0, c0, l1, c1);
    d.lines[l0] = d.lines[l0].substr(0, c0) + d.lines[l1].substr(c1);
    d.lines.erase(d.lines.begin() + l0 + 1, d.lines.begin() + l1 + 1);
    d.line = d.anchor_line = l0;
    d.col = d.anchor_col = c0;
}

void note_insert(TextDoc &d, const std::string &text) {
    note_erase_selection(d);
    std::string &line = d.lines[d.line];
    const std::string tail = line.substr(d.col);
    line.erase(d.col);
    size_t start = 0;
    for (;;) {
        const size_t end = text.find('\n', start);
        std::string piece = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!piece.empty() && piece.back() == '\r')
            piece.pop_back();
        d.lines[d.line] += piece;
        if (end == std::string::npos)
            break;
        d.lines.insert(d.lines.begin() + d.line + 1, std::string());
        d.line++;
        start = end + 1;
    }
    d.col = d.lines[d.line].size();
    d.lines[d.line] += tail;
    d.anchor_line = d.line, d.anchor_col = d.col;
}

int note_rows(const Window &w) { return std::max(1, (w.h - TITLE_H - NOTE_BAR_H - NOTE_STATUS_H - 8) / NOTE_LINE_H); }
Rect note_area(const Window &w) {
    return Rect{w.x + 1, w.y + TITLE_H + NOTE_BAR_H, w.w - 2, w.h - TITLE_H - NOTE_BAR_H - NOTE_STATUS_H};
}

// the cursor kept on the screen
void note_follow(Window &w) {
    TextDoc &d = *w.text;
    const int rows = note_rows(w);
    if (d.line < d.top)
        d.top = static_cast<float>(d.line);
    else if (d.line >= d.top + rows)
        d.top = static_cast<float>(d.line - rows + 1);
    const int x = text_x(d.lines[d.line], d.col), visible = w.w - 2 * NOTE_LEFT - 20;
    if (x < d.left)
        d.left = std::max(0, x - visible / 3);
    else if (x > d.left + visible)
        d.left = x - visible + visible / 3;
}

void note_save(Window &w) {
    std::string error;
    if (!w.text || !save_text(w.file, *w.text, error))
        show_message("Notepad", "Could not save " + base_name(w.file) + ": " + error);
    else
        toast = Toast{"Saved " + base_name(w.file), now_seconds() + 2};
    note_title(w);
    refresh_all({folder_of(w.file)});
}

void notepad_key(Window &w, const KeyEvent &k) {
    TextDoc &d = *w.text;
    const auto move = [&](int line, size_t col) {
        d.line = std::clamp(line, 0, static_cast<int>(d.lines.size()) - 1);
        d.col = std::min(col, d.lines[d.line].size());
        if (!key_shift)
            d.anchor_line = d.line, d.anchor_col = d.col;
    };
    const int rows = note_rows(w);
    if (key_ctrl) {
        switch (k.vkey) {
        case 'S': note_save(w); return;
        case 'A': d.anchor_line = 0, d.anchor_col = 0, d.line = static_cast<int>(d.lines.size()) - 1, d.col = d.lines.back().size(); return;
        case 'C':
        case 'X':
            if (note_has_selection(d)) {
                text_clipboard = note_selected(d);
                if (k.vkey == 'X')
                    note_remember(d, false), note_erase_selection(d);
            }
            break;
        case 'V':
            if (!text_clipboard.empty())
                note_remember(d, false), note_insert(d, text_clipboard);
            break;
        case 'Z':
            if (!d.undo.empty()) {
                d.lines = d.undo.back().lines;
                d.line = d.anchor_line = std::min(d.undo.back().line, static_cast<int>(d.lines.size()) - 1);
                d.col = d.anchor_col = std::min(d.undo.back().col, d.lines[d.line].size());
                d.undo.pop_back();
                d.modified = true;
            }
            break;
        case VK_HOME: move(0, 0); break;
        case VK_END: move(static_cast<int>(d.lines.size()) - 1, std::string::npos); break;
        default: return;
        }
        note_follow(w);
        note_title(w);
        return;
    }
    switch (k.vkey) {
    case VK_LEFT:
        if (note_has_selection(d) && !key_shift) {
            int l0, l1;
            size_t c0, c1;
            note_range(d, l0, c0, l1, c1);
            move(l0, c0);
        } else if (d.col > 0) move(d.line, prev_char(d.lines[d.line], d.col));
        else if (d.line > 0) move(d.line - 1, std::string::npos);
        break;
    case VK_RIGHT:
        if (note_has_selection(d) && !key_shift) {
            int l0, l1;
            size_t c0, c1;
            note_range(d, l0, c0, l1, c1);
            move(l1, c1);
        } else if (d.col < d.lines[d.line].size()) move(d.line, next_char(d.lines[d.line], d.col));
        else if (d.line + 1 < static_cast<int>(d.lines.size())) move(d.line + 1, 0);
        break;
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT: {  // (to the same place across, as near as the line has one)
        const int step = k.vkey == VK_UP ? -1 : k.vkey == VK_DOWN ? 1 : k.vkey == VK_PRIOR ? -rows : rows;
        const int x = text_x(d.lines[d.line], d.col);
        const int to = std::clamp(d.line + step, 0, static_cast<int>(d.lines.size()) - 1);
        move(to, col_at(d.lines[to], x));
        break;
    }
    case VK_HOME: {  // the first letter of the line, then its start (as Notepad does)
        size_t first = 0;
        while (first < d.lines[d.line].size() && (d.lines[d.line][first] == ' ' || d.lines[d.line][first] == '\t'))
            first++;
        move(d.line, d.col == first ? 0 : first);
        break;
    }
    case VK_END: move(d.line, std::string::npos); break;
    case VK_RETURN: note_remember(d, false), note_insert(d, "\n"); break;
    case VK_TAB: note_remember(d, true), note_insert(d, "\t"); break;
    case VK_BACK:
        note_remember(d, true);
        if (note_has_selection(d)) note_erase_selection(d);
        else if (d.col > 0) {
            const size_t p = prev_char(d.lines[d.line], d.col);
            d.lines[d.line].erase(p, d.col - p);
            d.col = d.anchor_col = p;
        } else if (d.line > 0) {
            d.col = d.anchor_col = d.lines[d.line - 1].size();
            d.lines[d.line - 1] += d.lines[d.line];
            d.lines.erase(d.lines.begin() + d.line);
            d.line = --d.anchor_line;
        }
        break;
    case VK_DELETE:
        note_remember(d, true);
        if (note_has_selection(d)) note_erase_selection(d);
        else if (d.col < d.lines[d.line].size()) d.lines[d.line].erase(d.col, next_char(d.lines[d.line], d.col) - d.col);
        else if (d.line + 1 < static_cast<int>(d.lines.size())) {
            d.lines[d.line] += d.lines[d.line + 1];
            d.lines.erase(d.lines.begin() + d.line + 1);
        }
        break;
    default:
        if (const char ch = key_char(k.vkey, key_shift)) {
            note_remember(d, true);
            note_insert(d, std::string(1, ch));
        } else {
            return;
        }
    }
    note_follow(w);
    note_title(w);
}

// --- the hex editor: any file, byte by byte ---------------------------------------------------------

constexpr int HEX_BAR_H = 44, HEX_STATUS_H = 28, HEX_ROW_H = 24, HEX_PX = 15, HEX_CELL = 30, HEX_CHAR = 12;
int hex_rows(const Window &w) { return std::max(1, (w.h - TITLE_H - HEX_BAR_H - HEX_STATUS_H - 40) / HEX_ROW_H); }
int hex_offset_x(const Window &w) { return w.x + 18; }
int hex_bytes_x(const Window &w) { return w.x + 130; }
int hex_cell_x(const Window &w, int i) { return hex_bytes_x(w) + i * HEX_CELL + (i >= 8 ? 10 : 0); }
int hex_text_x(const Window &w) { return hex_cell_x(w, 16) + 24; }
int hex_top(const Window &w) { return w.y + TITLE_H + HEX_BAR_H + 34; }

void hex_title(Window &w) { w.title = (w.hex && !w.hex->edits.empty() ? "*" : "") + base_name(w.file) + " - Hex editor"; }

void hex_follow(Window &w) {
    HexDoc &h = *w.hex;
    const long long row = h.cursor / 16, rows = hex_rows(w);
    if (row < h.top)
        h.top = row;
    else if (row >= h.top + rows)
        h.top = row - rows + 1;
}

void hex_save(Window &w) {
    HexDoc &h = *w.hex;
    const int fd = open(w.file.c_str(), O_WRONLY);
    std::string error;
    if (fd < 0)
        error = std::strerror(errno);
    for (const auto &[at, value] : h.edits)
        if (error.empty() && pwrite(fd, &value, 1, at) != 1)
            error = std::strerror(errno);
    if (fd >= 0)
        close(fd);
    if (!error.empty()) {
        show_message("Hex editor", "Could not save " + base_name(w.file) + ": " + error);
        return;
    }
    h.edits.clear();
    h.pages.clear();
    hex_title(w);
    toast = Toast{"Saved " + base_name(w.file), now_seconds() + 2};
}

void hex_set(HexDoc &h, long long at, uint8_t value) {
    if (at < 0 || at >= h.size)
        return;
    h.edits[at] = value;
}

// hex digits typed (spaces between them or not) written from the cursor on
void hex_write(Window &w, const std::string &text) {
    HexDoc &h = *w.hex;
    std::string digits;
    for (char ch : text)
        if (std::isxdigit(static_cast<unsigned char>(ch)))
            digits += ch;
    for (size_t i = 0; i + 2 <= digits.size(); i += 2, h.cursor++)
        hex_set(h, h.cursor, static_cast<uint8_t>(std::strtoul(digits.substr(i, 2).c_str(), nullptr, 16)));
    h.cursor = std::min(h.cursor, std::max(0ll, h.size - 1));
    hex_follow(w);
    hex_title(w);
}

void hex_goto(Window &w, const std::string &text) {
    HexDoc &h = *w.hex;
    std::string t = text;
    t.erase(std::remove(t.begin(), t.end(), ' '), t.end());
    if (t.empty())
        return;
    // 0x1f40 or 1f40h: hex; plain digits: decimal (as most hex editors read them)
    const bool hex = t.rfind("0x", 0) == 0 || t.rfind("0X", 0) == 0 || t.back() == 'h' || t.find_first_of("abcdefABCDEF") != std::string::npos;
    if (t.back() == 'h')
        t.pop_back();
    const long long at = std::strtoll(t.c_str(), nullptr, hex ? 16 : 10);
    h.cursor = std::clamp(at, 0ll, std::max(0ll, h.size - 1));
    h.low = false;
    hex_follow(w);
}

void hex_key(Window &w, const KeyEvent &k) {
    HexDoc &h = *w.hex;
    const long long last = std::max(0ll, h.size - 1), rows = hex_rows(w);
    const auto go = [&](long long at) {
        h.cursor = std::clamp(at, 0ll, last);
        h.low = false;
        hex_follow(w);
    };
    if (key_ctrl) {
        if (k.vkey == 'S')
            hex_save(w);
        else if (k.vkey == 'G')
            editor_command(w, "hex-goto");
        else if (k.vkey == VK_HOME)
            go(0);
        else if (k.vkey == VK_END)
            go(last);
        else if (k.vkey == 'Z')
            h.edits.erase(h.cursor), hex_title(w);
        return;
    }
    switch (k.vkey) {
    case VK_LEFT: go(h.cursor - 1); return;
    case VK_RIGHT: go(h.cursor + 1); return;
    case VK_UP: go(h.cursor - 16); return;
    case VK_DOWN: go(h.cursor + 16); return;
    case VK_PRIOR: go(h.cursor - 16 * rows); return;
    case VK_NEXT: go(h.cursor + 16 * rows); return;
    case VK_HOME: go(h.cursor & ~15ll); return;
    case VK_END: go(h.cursor | 15); return;
    case VK_TAB: h.ascii = !h.ascii, h.low = false; return;
    case VK_BACK: go(h.cursor - 1); return;
    }
    const char ch = key_char(k.vkey, key_shift);
    if (!ch || h.size == 0)
        return;
    if (h.ascii) {
        hex_set(h, h.cursor, static_cast<uint8_t>(ch));
        go(h.cursor + 1);
    } else if (std::isxdigit(static_cast<unsigned char>(ch))) {
        const int digit = std::isdigit(static_cast<unsigned char>(ch)) ? ch - '0' : std::tolower(ch) - 'a' + 10;
        const int old = std::max(0, h.byte(h.cursor));
        if (!h.low) {
            hex_set(h, h.cursor, static_cast<uint8_t>((digit << 4) | (old & 0x0f)));
            h.low = true;
        } else {
            hex_set(h, h.cursor, static_cast<uint8_t>((old & 0xf0) | digit));
            go(h.cursor + 1);
        }
    }
    hex_title(w);
}

// --- the editors' windows: opening, their bars, closing ----------------------------------------------

struct EditorButton {
    const char *key;
    const char *label;
    Icon icon;
    int w;
};
const EditorButton NOTE_BUTTONS[] = {{"note-save", "Save", Icon::Save, 96},     {"note-undo", "Undo", Icon::Back, 96},
                                     {"note-cut", nullptr, Icon::Cut, 46},       {"note-copy", nullptr, Icon::Copy, 46},
                                     {"note-paste", nullptr, Icon::Paste, 46},   {"note-type", "Type text", Icon::Keyboard, 132},
                                     {"note-find", "Find", Icon::Search, 92},    {"note-hex", "Hex view", Icon::Hex, 122}};
const EditorButton HEX_BUTTONS[] = {{"hex-save", "Save", Icon::Save, 96},        {"hex-revert", "Undo all", Icon::Back, 120},
                                    {"hex-goto", "Go to offset", Icon::Forward, 150}, {"hex-bytes", "Write bytes", Icon::Keyboard, 150},
                                    {"hex-text", "Text column", Icon::Rename, 150},   {"hex-note", "Notepad view", Icon::Notepad, 160}};

const EditorButton *editor_buttons(const Window &w, int &count) {
    count = w.kind == Kind::Notepad ? static_cast<int>(std::size(NOTE_BUTTONS)) : static_cast<int>(std::size(HEX_BUTTONS));
    return w.kind == Kind::Notepad ? NOTE_BUTTONS : HEX_BUTTONS;
}
Rect editor_button_rect(const Window &w, int i) {
    int count = 0, x = w.x + 10;
    const EditorButton *buttons = editor_buttons(w, count);
    for (int k = 0; k < i; k++)
        x += buttons[k].w;
    return Rect{x, w.y + TITLE_H + 5, buttons[i].w - 4, (w.kind == Kind::Notepad ? NOTE_BAR_H : HEX_BAR_H) - 10};
}

void open_editor(Kind kind, const std::string &path) {
    for (Window &w : windows)  // (open already: to the front)
        if (w.kind == kind && w.file == path) {
            bring_to_front(w.id);
            return;
        }
    if (kind == Kind::Notepad) {
        auto doc = std::make_shared<TextDoc>();
        std::string error;
        if (!load_text(path, *doc, error)) {
            show_message("Notepad", "Could not open " + base_name(path) + ": " + error);
            return;
        }
        Window *w = open_window(Kind::Notepad, path);
        w->text = doc;
        note_title(*w);
    } else {
        auto doc = std::make_shared<HexDoc>();
        doc->fd = open(path.c_str(), O_RDONLY);
        struct stat st{};
        if (doc->fd < 0 || fstat(doc->fd, &st) != 0) {
            show_message("Hex editor", "Could not open " + base_name(path) + ": " + std::strerror(errno));
            return;
        }
        doc->size = st.st_size;
        Window *w = open_window(Kind::HexEditor, path);
        w->hex = doc;
        hex_title(*w);
    }
}

void open_terminal() {
    if (Window *w = open_window(Kind::Terminal))
        w->scroll = 0;
}

// the close button: an editor with changes not saved asks first
void request_close(int id) {
    Window *w = find_window(id);
    if (w && ((w->text && w->text->modified) || (w->hex && !w->hex->edits.empty()))) {
        show_message("Save changes to " + base_name(w->file) + "?", "Your changes are lost if you don't save them.");
        dialog.kind = DialogKind::Unsaved;
        dialog.window = id;
        return;
    }
    close_window(id);
}

void editor_command(Window &w, const std::string &cmd) {
    if (w.text) {
        TextDoc &d = *w.text;
        if (cmd == "note-save") {
            note_save(w);
        } else if (cmd == "note-undo") {
            KeyEvent z{'Z', 0, false, true};
            const bool ctrl = key_ctrl;
            key_ctrl = true;
            notepad_key(w, z);
            key_ctrl = ctrl;
        } else if ((cmd == "note-cut" || cmd == "note-copy") && note_has_selection(d)) {
            text_clipboard = note_selected(d);
            if (cmd == "note-cut")
                note_remember(d, false), note_erase_selection(d);
        } else if (cmd == "note-paste" && !text_clipboard.empty()) {
            note_remember(d, false), note_insert(d, text_clipboard);
        } else if (cmd == "note-all") {
            d.anchor_line = 0, d.anchor_col = 0, d.line = static_cast<int>(d.lines.size()) - 1, d.col = d.lines.back().size();
        } else if (cmd == "note-type" || cmd == "note-find") {
            const bool find = cmd == "note-find";
            text_request = TextRequest{find ? TextFor::NoteFind : TextFor::NoteText, w.file, w.id};
            if (!keyboard_open(find ? "Find" : "Type into " + base_name(w.file), find ? note_selected(d) : ""))
                text_request = TextRequest{};
        } else if (cmd == "note-hex") {
            open_editor(Kind::HexEditor, w.file);
        }
        note_follow(w);
        note_title(w);
    } else if (w.hex) {
        HexDoc &h = *w.hex;
        if (cmd == "hex-save" && !h.edits.empty()) {
            hex_save(w);
        } else if (cmd == "hex-revert") {
            h.edits.clear();
        } else if (cmd == "hex-goto" || cmd == "hex-bytes") {
            char at[32];
            std::snprintf(at, sizeof at, "0x%llX", h.cursor);
            const bool go = cmd == "hex-goto";
            text_request = TextRequest{go ? TextFor::HexGoto : TextFor::HexBytes, w.file, w.id};
            if (!keyboard_open(go ? "Go to offset (0x1F40 hex, 8000 decimal)" : std::string("Bytes to write at ") + at + " (hex: 4D 5A 90)",
                               go ? at : ""))
                text_request = TextRequest{};
        } else if (cmd == "hex-text") {
            h.ascii = !h.ascii, h.low = false;
        } else if (cmd == "hex-note") {
            if (h.size < (16 << 20))
                open_editor(Kind::Notepad, w.file);
            else
                show_message("Notepad", "It opens files up to 16 MB.");
        }
        hex_title(w);
    }
}

// Find in Notepad: the next match after the cursor (from the top again at the end), chosen
void note_find(Window &w, const std::string &what) {
    if (!w.text || what.empty())
        return;
    TextDoc &d = *w.text;
    const std::string needle = lower(what);
    const int n = static_cast<int>(d.lines.size());
    for (int k = 0; k <= n; k++) {
        const int l = (d.line + k) % n;
        const size_t from = k == 0 ? std::max(d.col, d.anchor_col) : 0;
        const size_t at = lower(d.lines[l]).find(needle, from);
        if (at != std::string::npos) {
            d.anchor_line = d.line = l;
            d.anchor_col = at;
            d.col = at + needle.size();
            note_follow(w);
            return;
        }
    }
    toast = Toast{"Can't find \"" + what + "\"", now_seconds() + 3};
}

std::string editor_hit(const Window &w, float px, float py) {
    int count = 0;
    const EditorButton *buttons = editor_buttons(w, count);
    for (int i = 0; i < count; i++)
        if (editor_button_rect(w, i).contains(px, py))
            return std::string("ed:") + buttons[i].key;
    if (w.kind == Kind::Notepad && note_area(w).contains(px, py))
        return "text";
    if (w.kind == Kind::HexEditor && py >= hex_top(w) && py < w.y + w.h - HEX_STATUS_H)
        return "bytes";
    return {};
}

int selecting = 0;  // a Notepad window whose text the pointer is choosing (pressed in it, not let go)
int note_type_window = 0;  // a Notepad window clicked: the PS4's keyboard opens for it (the main loop)
double note_type_when = 0;

// the pointer at (px, py) in Notepad's text: the line and column there
void note_point(Window &w, float px, float py, bool extend) {
    TextDoc &d = *w.text;
    const Rect a = note_area(w);
    const int line = std::clamp(static_cast<int>(d.top) + static_cast<int>((py - a.y - 4) / NOTE_LINE_H), 0,
                                static_cast<int>(d.lines.size()) - 1);
    d.line = line;
    d.col = col_at(d.lines[line], static_cast<int>(px) - a.x - NOTE_LEFT + d.left);
    if (!extend)
        d.anchor_line = d.line, d.anchor_col = d.col;
}

void editor_click(Window &w, const std::string &part, bool twice, float px, float py) {
    if (part.rfind("ed:", 0) == 0) {
        editor_command(w, part.substr(3));
    } else if (part == "text" && w.text) {
        note_point(w, px, py, key_shift);
        if (twice) {  // a word
            TextDoc &d = *w.text;
            const std::string &line = d.lines[d.line];
            const auto word = [&](size_t i) { return i < line.size() && (std::isalnum(static_cast<unsigned char>(line[i])) || line[i] == '_'); };
            size_t a = d.col, b = d.col;
            while (a > 0 && word(a - 1))
                a--;
            while (word(b))
                b++;
            d.anchor_col = a, d.col = b;
        } else {
            selecting = w.id;
        }
    } else if (part == "bytes" && w.hex) {
        HexDoc &h = *w.hex;
        const long long row = h.top + static_cast<long long>((py - hex_top(w)) / HEX_ROW_H);
        int col = -1;
        h.ascii = px >= hex_text_x(w) - 6;
        for (int i = 0; i < 16; i++)
            if (h.ascii ? px < hex_text_x(w) + (i + 1) * HEX_CHAR : px < hex_cell_x(w, i) + HEX_CELL - 4) {
                col = i;
                break;
            }
        if (col < 0)
            col = 15;
        h.cursor = std::clamp(row * 16 + col, 0ll, std::max(0ll, h.size - 1));
        h.low = false;
        if (twice && !h.ascii)
            editor_command(w, "hex-bytes");
    }
}

void draw_editor_bar(Canvas &c, const Window &w) {
    const int bar_h = w.kind == Kind::Notepad ? NOTE_BAR_H : HEX_BAR_H;
    c.fill_rect(w.x + 1, w.y + TITLE_H, w.w - 2, bar_h, WINDOW_BG);
    c.fill_rect(w.x + 1, w.y + TITLE_H + bar_h - 1, w.w - 2, 1, BORDER);
    int count = 0;
    const EditorButton *buttons = editor_buttons(w, count);
    const std::string id = "win:" + std::to_string(w.id) + ":ed:";
    for (int i = 0; i < count; i++) {
        const Rect r = editor_button_rect(w, i);
        const bool on = w.hex && std::strcmp(buttons[i].key, "hex-text") == 0 && w.hex->ascii;
        if (on)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, SELECTED);
        else if (hover == id + buttons[i].key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
        draw_icon(c, buttons[i].icon, r.x + 22, r.y + r.h / 2.f, 18);
        if (buttons[i].label)
            c.text(r.x + 40, r.y + r.h / 2 + 5, buttons[i].label, 14, TEXT);
    }
}

void draw_notepad(Canvas &c, Window &w) {
    if (!w.text)
        return;
    TextDoc &d = *w.text;
    draw_editor_bar(c, w);
    const Rect a = note_area(w);
    c.fill_rect(a.x, a.y, a.w, a.h, CONTENT_BG);
    const int rows = note_rows(w);
    d.top = std::clamp(d.top, 0.f, static_cast<float>(std::max(0, static_cast<int>(d.lines.size()) - rows)));
    int l0, l1;
    size_t c0, c1;
    note_range(d, l0, c0, l1, c1);
    const bool chosen = note_has_selection(d);
    const int tx = a.x + NOTE_LEFT, right = a.x + a.w - 14;
    for (int r = 0; r < rows; r++) {
        const int l = static_cast<int>(d.top) + r;
        if (l >= static_cast<int>(d.lines.size()))
            break;
        const std::string &line = d.lines[l];
        const int y = a.y + 4 + r * NOTE_LINE_H;
        // the selection on this line
        if (chosen && l >= l0 && l <= l1) {
            const int sx = l == l0 ? text_x(line, c0) : 0;
            const int ex = l == l1 ? text_x(line, c1) : std::min(text_x(line, line.size()) + 8, d.left + right - tx);
            const int x0 = std::max(tx, tx + sx - d.left), x1 = std::min(right, tx + ex - d.left);
            if (x1 > x0)
                c.fill_rect(x0, y + 2, x1 - x0, NOTE_LINE_H - 3, rgb(0x0078d4, 0x80));
        }
        // (scrolled sideways: the line from its first letter at the left edge on)
        size_t first = d.left > 0 ? col_at(line, d.left) : 0;
        if (first > 0 && text_x(line, first) > d.left)
            first = prev_char(line, first);
        const int x = tx + text_x(line, first) - d.left;
        if (first < line.size())
            c.text(x, y + 17, expand_tabs(line.substr(first, 1500)), NOTE_PX, TEXT, Weight::Regular, std::max(1, right - x));
        if (l == d.line && (w.id == windows.back().id)) {
            const int cx = tx + text_x(line, d.col) - d.left;
            if (cx >= tx - 1 && cx <= right)
                c.fill_rect(cx, y + 3, 2, NOTE_LINE_H - 5, TEXT);
        }
    }
    // the scroll bar
    const int total = static_cast<int>(d.lines.size());
    if (total > rows) {
        const int bh = std::max(30, a.h * rows / total);
        const int by = a.y + static_cast<int>((a.h - bh) * (d.top / std::max(1, total - rows)));
        c.fill_round_rect(a.x + a.w - 8, by, 4, bh, 2, SCROLLBAR);
    }
    // the status bar: where the cursor is, the file's line ends
    const int sy = w.y + w.h - NOTE_STATUS_H;
    c.fill_rect(w.x + 1, sy, w.w - 2, NOTE_STATUS_H - 1, WINDOW_BG);
    c.fill_rect(w.x + 1, sy, w.w - 2, 1, BORDER);
    size_t chars = 0;
    for (const std::string &l : d.lines)
        chars += l.size();
    const std::string where = "Ln " + std::to_string(d.line + 1) + ", Col " + std::to_string(d.col + 1);
    c.text(w.x + 16, sy + 19, where, 13, TEXT2);
    c.text(w.x + 200, sy + 19, std::to_string(chars) + " characters", 13, TEXT2);
    const std::string kind = std::string(d.crlf ? "Windows (CRLF)" : "Unix (LF)") + "    UTF-8";
    c.text(w.x + w.w - 16 - c.text_width(kind, 13), sy + 19, kind, 13, TEXT2);
}

void draw_hex(Canvas &c, Window &w) {
    if (!w.hex)
        return;
    HexDoc &h = *w.hex;
    draw_editor_bar(c, w);
    const int top = w.y + TITLE_H + HEX_BAR_H, bottom = w.y + w.h - HEX_STATUS_H;
    c.fill_rect(w.x + 1, top, w.w - 2, bottom - top, CONTENT_BG);
    // the header: the offsets across
    const int hy = top + 24;
    c.text(hex_offset_x(w), hy, "Offset", 13, TEXT3);
    char digit[8];
    for (int i = 0; i < 16; i++) {
        std::snprintf(digit, sizeof digit, "%02X", i);
        c.text(hex_cell_x(w, i) + 2, hy, digit, 13, TEXT3);
    }
    c.text(hex_text_x(w), hy, "Text", 13, TEXT3);
    c.fill_rect(w.x + 12, top + 32, w.w - 24, 1, BORDER);
    const int rows = hex_rows(w);
    const long long total_rows = (h.size + 15) / 16;
    h.top = std::clamp(h.top, 0ll, std::max(0ll, total_rows - rows));
    const bool wide = h.size > 0xffffffffll;
    for (int r = 0; r < rows; r++) {
        const long long row = h.top + r;
        if (row >= total_rows)
            break;
        const int y = hex_top(w) + r * HEX_ROW_H;
        char off[24];
        std::snprintf(off, sizeof off, wide ? "%010llX" : "%08llX", row * 16);
        c.text(hex_offset_x(w), y + 17, off, HEX_PX, TEXT3);
        for (int i = 0; i < 16; i++) {
            const long long at = row * 16 + i;
            const int b = h.byte(at);
            if (b < 0)
                break;
            const bool here = at == h.cursor, changed = h.edits.count(at) > 0;
            const int cx = hex_cell_x(w, i), ax = hex_text_x(w) + i * HEX_CHAR;
            if (here) {
                c.fill_round_rect(cx - 2, y + 1, HEX_CELL - 4, HEX_ROW_H - 2, 4, h.ascii ? SELECTED : ACCENT);
                c.fill_round_rect(ax - 1, y + 1, HEX_CHAR + 1, HEX_ROW_H - 2, 3, h.ascii ? ACCENT : SELECTED);
            }
            std::snprintf(digit, sizeof digit, "%02X", b);
            const Color col = here && !h.ascii ? ACCENT_TEXT : changed ? rgb(0xff8c42) : b == 0 ? TEXT3 : TEXT;
            c.text(cx + 1, y + 17, digit, HEX_PX, col);
            const char shown[2] = {b >= 0x20 && b < 0x7f ? static_cast<char>(b) : '.', 0};
            c.text(ax, y + 17, shown, HEX_PX, here && h.ascii ? ACCENT_TEXT : changed ? rgb(0xff8c42) : b >= 0x20 && b < 0x7f ? TEXT2 : TEXT3);
        }
    }
    if (total_rows > rows) {
        const int area = bottom - hex_top(w);
        const int bh = std::max(30, static_cast<int>(area * rows / static_cast<double>(total_rows)));
        const int by = hex_top(w) + static_cast<int>((area - bh) * (static_cast<double>(h.top) / std::max(1ll, total_rows - rows)));
        c.fill_round_rect(w.x + w.w - 10, by, 4, bh, 2, SCROLLBAR);
    }
    // the status bar: the byte under the cursor
    c.fill_rect(w.x + 1, bottom, w.w - 2, HEX_STATUS_H - 1, WINDOW_BG);
    c.fill_rect(w.x + 1, bottom, w.w - 2, 1, BORDER);
    const int b = h.byte(h.cursor);
    char status[160];
    std::snprintf(status, sizeof status, "Offset 0x%llX (%lld)    Byte 0x%02X = %d%s", h.cursor, h.cursor, std::max(0, b), std::max(0, b),
                  h.ascii ? "    Typing: text" : "    Typing: hex digits");
    c.text(w.x + 16, bottom + 19, status, 13, TEXT2);
    const std::string right = size_text(h.size) + (h.edits.empty() ? std::string() : "    " + std::to_string(h.edits.size()) + " bytes changed");
    c.text(w.x + w.w - 16 - c.text_width(right, 13), bottom + 19, right, 13, TEXT2);
}

// --- the PS4 keyboard's text, for what asked for it -------------------------------------------------

void use_background(const Background &b);

void finish_text(const std::string &text) {
    const TextRequest request = text_request;
    text_request = TextRequest{};
    Window *w = find_window(request.window);
    switch (request.what) {
    case TextFor::Color: {
        std::string hex;
        for (char ch : text)
            if (std::isxdigit(static_cast<unsigned char>(ch)))
                hex += ch;
        if (hex.size() != 6) {
            show_message("Background color", "A color is six hex digits, like 1E64C8 (red, green, blue).");
            return;
        }
        Background b;
        b.kind = BgKind::Color;
        b.color = static_cast<uint32_t>(std::strtoul(hex.c_str(), nullptr, 16));
        use_background(b);
        return;
    }
    case TextFor::Wine: winwin_text(text); return;
    case TextFor::Rename: finish_rename(w, request.path, text); return;
    case TextFor::LibraryName: library_finish_rename(request.path, text); return;
    case TextFor::GameEnv: game_page_add(false, text); return;
    case TextFor::GameDxvk: game_page_add(true, text); return;
    case TextFor::GameDll: game_page_add_dll(text); return;
    case TextFor::GameArg: game_page_add_arg(text); return;
    case TextFor::Address:
        if (w)
            go_to_address(*w, text);
        return;
    case TextFor::Search:
        if (w) {
            w->filter = w->search.text = text;
            load_entries(*w);
            w->scroll = 0;
            w->chosen.clear();
            w->cursor = w->anchor = -1;
        }
        return;
    case TextFor::NoteText:
        if (w && w->text) {
            note_remember(*w->text, false);
            note_insert(*w->text, text);
            note_follow(*w);
            note_title(*w);
        }
        return;
    case TextFor::NoteFind:
        if (w)
            note_find(*w, text);
        return;
    case TextFor::HexGoto:
        if (w && w->hex)
            hex_goto(*w, text);
        return;
    case TextFor::HexBytes:
        if (w && w->hex)
            hex_write(*w, text);
        return;
    case TextFor::None: return;
    }
}

// --- Files: the pointer's parts and clicks -----------------------------------------------------------

std::map<int, std::vector<Rect>> drawn_crumbs;  // each Files window's address parts, as drawn last

std::string files_hit(const Window &w, float px, float py) {
    int count = 0;
    const CmdButton *cmds = files_cmds(w, count);
    for (int i = 0; i < count; i++)
        if (*cmds[i].key && files_cmd_rect(w, i).contains(px, py))
            return std::string("cmd:") + cmds[i].key;
    static const char *const nav_buttons[] = {"back", "forward", "up", "refresh"};
    for (int i = 0; i < 4; i++)
        if (files_nav_button(w, i).contains(px, py))
            return nav_buttons[i];
    if (files_address(w).contains(px, py)) {
        auto it = drawn_crumbs.find(w.id);
        if (!w.address.active && it != drawn_crumbs.end())
            for (int i = 0; i < static_cast<int>(it->second.size()); i++)
                if (it->second[i].contains(px, py))
                    return "crumb" + std::to_string(i);
        return "addr";
    }
    if (files_search(w).contains(px, py))
        return "search";
    const auto nav = places();
    for (int i = 0; i < static_cast<int>(nav.size()); i++)
        if (files_nav_item(w, i).contains(px, py))
            return "nav" + std::to_string(i);
    if (files_header(w).contains(px, py)) {
        for (int i = 3; i > 0; i--)
            if (px >= files_column_x(w, i) - 10)
                return "col" + std::to_string(i);
        return "col0";
    }
    const Rect list = files_list(w);
    if (list.contains(px, py)) {
        const int row = static_cast<int>((py - list.y) / ROW_H) + static_cast<int>(w.scroll);
        if (row < static_cast<int>(w.entries.size()))
            return (px < list.x + 36 ? "check" : "row") + std::to_string(row);
        return "list";
    }
    return {};
}

void commit_rename(Window &w) {
    if (!w.rename.active)
        return;
    w.rename.active = false;
    finish_rename(&w, w.rename_path, w.rename.text);
}

// The address bar to type into: on a USB keyboard there, else on the PS4's keyboard
void start_address(Window &w) {
    commit_rename(w);
    if (hwkeyboard_connected()) {
        const std::string text = shown_path(w.path);
        w.address = LineEdit{true, text, text.size(), 0};
        w.search.active = false;
        return;
    }
    text_request = TextRequest{TextFor::Address, std::string(), w.id};
    if (!keyboard_open("Go to (C:\\users\\ps4, /data, ...)", w.path.empty() ? std::string() : shown_path(w.path)))
        text_request = TextRequest{};
}

void start_search(Window &w) {
    commit_rename(w);
    if (hwkeyboard_connected()) {
        w.search.active = true;
        w.search.cursor = w.search.text.size(), w.search.anchor = 0;
        w.address.active = false;
        return;
    }
    text_request = TextRequest{TextFor::Search, std::string(), w.id};
    if (!keyboard_open("Search " + place_title(w.path), w.filter))
        text_request = TextRequest{};
}

void files_click(Window &w, const std::string &part, bool twice, float px, float py) {
    // a click elsewhere ends typing in a box (the name typed is kept, as Windows does)
    if (w.rename.active && part.rfind("row", 0) != 0)
        commit_rename(w);
    if (part != "addr")
        w.address.active = false;
    if (part != "search")
        w.search.active = false;
    if (part.rfind("cmd:", 0) == 0) {
        const std::string cmd = part.substr(4);
        if (cmd == "new" || cmd == "sort") {  // their drop-down menus
            int count = 0;
            const CmdButton *cmds = files_cmds(w, count);
            for (int i = 0; i < count; i++)
                if (cmd == cmds[i].key) {
                    const Rect r = files_cmd_rect(w, i);
                    open_menu("win:" + std::to_string(w.id) + ":menu" + cmd, static_cast<float>(r.x), static_cast<float>(r.y + r.h + 4));
                }
            return;
        }
        files_command(w, cmd);
    } else if (part == "back" || part == "forward" || part == "up" || part == "refresh") {
        files_command(w, part);
    } else if (part.rfind("crumb", 0) == 0) {
        const auto list = crumbs(w.path);
        const int i = number_after(part, "crumb");
        if (i >= 0 && i < static_cast<int>(list.size()))
            navigate(w, list[i].path);
    } else if (part == "addr") {
        if (!w.address.active)
            start_address(w);
    } else if (part == "search") {
        if (!w.search.active)
            start_search(w);
    } else if (part.rfind("nav", 0) == 0) {
        const auto list = places();
        const int i = number_after(part, "nav");
        if (i >= 0 && i < static_cast<int>(list.size()))
            navigate(w, list[i].path);
    } else if (part.rfind("col", 0) == 0) {
        if (!w.path.empty())
            files_command(w, "sort" + std::to_string(number_after(part, "col")));
    } else if (part.rfind("check", 0) == 0) {
        choose_toggle(w, number_after(part, "check"));
    } else if (part.rfind("row", 0) == 0) {
        const int row = number_after(part, "row");
        if (row >= static_cast<int>(w.entries.size()))
            return;
        const Entry e = w.entries[row];
        if (w.rename.active && w.rename_path == e.path)
            return;  // (a click in the name being typed)
        commit_rename(w);
        if (twice && w.chosen.count(e.path) && !key_ctrl && !key_shift) {
            open_entry(w, e);
            return;
        }
        int click_row = -1;
        if (key_ctrl)
            choose_toggle(w, row);
        else if (key_shift)
            choose_range(w, row);
        else if (!w.chosen.count(e.path))
            choose_only(w, row);
        else  // (one of several chosen: they drag together; let go without a drag, it's chosen alone)
            w.cursor = w.anchor = row, click_row = row;
        if (!w.path.empty() && w.chosen.count(e.path)) {
            const auto list = chosen_paths(w);
            dragged = DraggedFiles{true, false, px, py, list, list.size() == 1 ? e.name : std::to_string(list.size()) + " items", e.icon};
            dragged.click_row = click_row;
            dragged.window = w.id;
        }
    } else if (part == "list") {
        // empty space: the selection goes (not with Ctrl), and a selection rectangle starts
        if (!key_ctrl)
            w.chosen.clear();
        w.cursor = -1;
        const Rect list = files_list(w);
        w.banding = true;
        w.band_x = px;
        w.band_y = (py - list.y) / ROW_H + w.scroll;
    }
}

// --- the USB keyboard in the desktop's own windows -------------------------------------------------

void click(const std::string &key, bool twice, float px, float py);  // (below)

void files_key(Window &w, const KeyEvent &k) {
    // typing in one of its boxes
    if (w.rename.active) {
        if (k.vkey == VK_RETURN)
            commit_rename(w);
        else if (k.vkey == VK_ESCAPE)
            w.rename.active = false;
        else
            edit_key(w.rename, k);
        return;
    }
    if (w.address.active) {
        if (k.vkey == VK_RETURN) {
            w.address.active = false;
            go_to_address(w, w.address.text);
        } else if (k.vkey == VK_ESCAPE) {
            w.address.active = false;
        } else {
            edit_key(w.address, k);
        }
        return;
    }
    if (w.search.active) {
        if (k.vkey == VK_ESCAPE) {
            w.search = LineEdit{};
            w.filter.clear();
            refresh(w);
        } else if (k.vkey == VK_RETURN || k.vkey == VK_DOWN) {
            w.search.active = false;
            if (!w.entries.empty())
                choose_only(w, 0);
        } else if (edit_key(w.search, k)) {
            w.filter = w.search.text;
            load_entries(w);
            w.scroll = 0;
            w.chosen.clear();
            w.cursor = w.anchor = -1;
        }
        return;
    }
    const int n = static_cast<int>(w.entries.size());
    const auto go = [&](int i) {
        if (n == 0)
            return;
        i = std::clamp(i, 0, n - 1);
        if (key_shift)
            choose_range(w, i);
        else if (key_ctrl)
            w.cursor = i;  // (Ctrl moves the focus only; Ctrl+Space chooses)
        else
            choose_only(w, i);
        keep_in_view(w, i);
    };
    if (key_alt) {
        if (k.vkey == VK_LEFT) go_back(w);
        else if (k.vkey == VK_RIGHT) go_forward(w);
        else if (k.vkey == VK_UP) go_up(w);
        else if (k.vkey == VK_RETURN) files_command(w, "properties", w.cursor);
        else if (k.vkey == 'D') start_address(w);
        return;
    }
    if (key_ctrl) {
        switch (k.vkey) {
        case 'A': choose_all(w); return;
        case 'C': files_command(w, "copy"); return;
        case 'X': files_command(w, "cut"); return;
        case 'V': files_command(w, "paste"); return;
        case 'N':
            if (key_shift) make_new(w, true);
            else open_window(Kind::Files, w.path);
            return;
        case 'W': request_close(w.id); return;
        case 'F':
        case 'E': start_search(w); return;
        case 'L': start_address(w); return;
        case VK_SPACE: choose_toggle(w, w.cursor); return;
        }
    }
    switch (k.vkey) {
    case VK_UP: go(w.cursor < 0 ? 0 : w.cursor - 1); return;
    case VK_DOWN: go(w.cursor < 0 ? 0 : w.cursor + 1); return;
    case VK_PRIOR: go(w.cursor - files_rows(w)); return;
    case VK_NEXT: go(w.cursor + files_rows(w)); return;
    case VK_HOME: go(0); return;
    case VK_END: go(n - 1); return;
    case VK_RETURN:
        if (w.cursor >= 0 && w.cursor < n)
            open_entry(w, Entry(w.entries[w.cursor]));
        return;
    case VK_BACK: go_back(w); return;
    case VK_DELETE: files_command(w, key_shift ? "delete-now" : "delete"); return;
    case VK_F2: files_command(w, "rename", w.cursor); return;
    case VK_F3: start_search(w); return;
    case VK_F5: refresh(w); return;
    case VK_ESCAPE: w.chosen.clear(); return;
    case VK_APPS: {  // the context menu key: the entry's menu, by it
        const Rect list = files_list(w);
        const int row = w.cursor >= 0 ? w.cursor : -1;
        const float y = row >= 0 ? list.y + (row - w.scroll) * ROW_H + ROW_H : list.y + 20.f;
        open_menu("win:" + std::to_string(w.id) + (row >= 0 ? ":row" + std::to_string(row) : std::string(":list")),
                  static_cast<float>(list.x + 80), y);
        return;
    }
    }
    // letters: the next entry whose name starts with what was typed (as Explorer's)
    if (const char ch = key_char(k.vkey, false); ch && ch != ' ' && n > 0) {
        static std::string typed;
        static double typed_at = 0;
        const double t = now_seconds();
        if (t - typed_at > 1.0)
            typed.clear();
        typed_at = t;
        typed += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const int from = w.cursor < 0 ? 0 : w.cursor + (typed.size() == 1 ? 1 : 0);
        for (int k2 = 0; k2 < n; k2++) {
            const int i = (from + k2) % n;
            if (lower(w.entries[i].name).rfind(typed, 0) == 0) {
                choose_only(w, i);
                keep_in_view(w, i);
                break;
            }
        }
    }
}

// A USB keyboard's key for the desktop's own windows (the one in front), its menus and dialogs
// the desktop's window (or menu, dialog) a USB keyboard's press went to, for the Keyboard log
std::string key_target() {
    if (dialog.open)
        return "dialog";
    if (menu.open)
        return "menu";
    if (popup != Popup::None)
        return "Start or flyout";
    const Window *w = focused();
    if (!w)
        return "desktop (no window open)";
    switch (w->kind) {
    case Kind::Files: return "Files";
    case Kind::Terminal: return "Terminal";
    case Kind::Settings: return "Settings";
    case Kind::TaskManager: return "Task Manager";
    case Kind::Notepad: return w->text ? "Notepad" : "Notepad (no document)";
    case Kind::HexEditor: return "hex editor";
    }
    return "window";
}

// a line a second while presses come (Settings > Diagnostics > Keyboard log)
void log_key_routes(double now) {
    static const bool on = env_get("WINEPS4_KEY_LOG") != "0";
    KeyRoutes &r = key_routes;
    if (!on || now - r.since < 1)
        return;
    if (r.desktop || r.program || r.held_back || r.switched) {
        std::string top = "none";
        for (const WinTask &t : program_tasks)
            if (t.active)
                top = t.title.empty() ? "untitled" : t.title;
        std::fprintf(stderr,
                     "shell: keyboard: %d presses to the desktop's %s, %d to programs (the top one: %s), %d held back "
                     "(the PS4's keyboard up), %d windows switched (Alt+Tab)\n",
                     r.desktop, r.to.empty() ? "-" : r.to.c_str(), r.program, top.c_str(), r.held_back, r.switched);
    }
    r = KeyRoutes{};
    r.since = now;
}

// The game settings page on a USB keyboard: arrows, Page Up/Down, Enter or Space, Delete, Esc or Backspace
void game_page_key(const KeyEvent &k) {
    switch (k.vkey) {
    case VK_UP: game_page_move(-1); break;
    case VK_DOWN: game_page_move(1); break;
    case VK_PRIOR: game_page_move(-8); break;
    case VK_NEXT: game_page_move(8); break;
    case VK_LEFT: case VK_RIGHT: {
        const std::vector<PageRow> rows = game_page_rows();
        if (gpage.sel < static_cast<int>(rows.size()) && rows[gpage.sel].kind == RowKind::Choice) {
            const PageRow &row = rows[gpage.sel];
            const int v = row.value + (k.vkey == VK_RIGHT ? 1 : -1);
            if (v >= 0 && v < static_cast<int>(row.values.size()))
                game_page_set(row, v);
        }
        break;
    }
    case VK_RETURN: case VK_SPACE: game_page_activate(gpage.sel); break;
    case VK_DELETE: game_page_remove(gpage.sel); break;
    case VK_ESCAPE: case VK_BACK: game_page_close(); break;
    default: break;
    }
    lib.pointer = false;
}

// The Library on a USB keyboard: the arrows step, Enter starts, the menu key (or Shift+F10) gives the
// menu, Delete removes, F2 renames, F5 reads the list again, Esc the desktop
void library_key(const KeyEvent &k) {
    if (gpage.open) {
        game_page_key(k);
        return;
    }
    switch (k.vkey) {
    case VK_LEFT: library_move(-1, 0); break;
    case VK_RIGHT: library_move(1, 0); break;
    case VK_UP: library_move(0, -1); break;
    case VK_DOWN: library_move(0, 1); break;
    case VK_PRIOR: for (int i = 0; i < LIB_ROWS_SHOWN; i++) library_move(0, -1); break;
    case VK_NEXT: for (int i = 0; i < LIB_ROWS_SHOWN; i++) library_move(0, 1); break;
    case VK_RETURN: case VK_SPACE: library_activate(); break;
    case VK_ESCAPE: hide_library(); break;
    case 0x5d: library_menu_for_selection(); break;  // VK_APPS
    case 0x74: library_refresh(); break;              // VK_F5
    case VK_F2:
        if (lib.header < 0 && !lib.items.empty())
            library_menu_action("libm-rename", "lib:tile:" + std::to_string(lib.sel));
        break;
    case VK_DELETE:
        if (lib.header < 0 && !lib.items.empty())
            library_menu_action("libm-remove", "lib:tile:" + std::to_string(lib.sel));
        break;
    default:
        if (k.vkey == 0x79 && key_shift)  // Shift+F10
            library_menu_for_selection();
        break;
    }
    lib.pointer = false;
}

void desktop_key(const KeyEvent &k) {
    if (!k.down)
        return;
    if (dialog.open) {
        if (k.vkey == VK_RETURN)
            click("dialog:0", false, 0, 0);
        else if (k.vkey == VK_ESCAPE)
            dialog.open = false;
        return;
    }
    if (menu.open) {
        if (k.vkey == VK_ESCAPE)
            menu.open = false;
        else if (k.vkey == VK_RETURN && hover.rfind("menu:", 0) == 0)
            click(hover, false, 0, 0);
        return;
    }
    if (lib.shown) {
        library_key(k);
        return;
    }
    if (popup != Popup::None) {
        if (k.vkey == VK_ESCAPE)
            popup = Popup::None;
        return;
    }
    Window *w = focused();
    if (!w)
        return;
    if (key_alt && k.vkey == 0x73) {  // Alt+F4
        request_close(w->id);
        return;
    }
    switch (w->kind) {
    case Kind::Files: files_key(*w, k); break;
    case Kind::Notepad:
        if (w->text)
            notepad_key(*w, k);
        break;
    case Kind::HexEditor:
        if (w->hex)
            hex_key(*w, k);
        break;
    case Kind::Terminal:
        if (k.vkey == VK_PRIOR) w->scroll += 10;
        else if (k.vkey == VK_NEXT) w->scroll = std::max(0.f, w->scroll - 10);
        else if (k.vkey == VK_END) w->scroll = 0;
        break;
    default: break;
    }
}

// --- installed programs: the uninstall entries in the registry's files ------------------------

struct InstalledApp {
    std::string name, publisher, version, uninstall, icon;
};

// a value on a registry file's line ("name"="text" or "name"=str(2):"text"), unescaped
std::string reg_string(const std::string &line, const char *name) {
    const std::string key = std::string("\"") + name + "\"=";
    if (line.rfind(key, 0) != 0)
        return {};
    size_t at = key.size();
    if (line.compare(at, 7, "str(2):") == 0)
        at += 7;
    if (at >= line.size() || line[at] != '"')
        return {};
    std::string out;
    for (size_t i = at + 1; i < line.size() && line[i] != '"'; i++) {
        if (line[i] == '\\' && i + 1 < line.size())
            i++;
        out += line[i];
    }
    return out;
}

// what the programs registered (HKLM, its 32-bit view and HKCU; wineserver writes the files out
// every half minute, so a program just installed may come a moment later)
std::vector<InstalledApp> read_installed_apps() {
    std::vector<InstalledApp> apps;
    for (const char *file : {"/prefix/system.reg", "/prefix/user.reg"}) {
        FILE *f = std::fopen((std::string(DATA_DIR) + file).c_str(), "r");
        if (!f)
            continue;
        char buf[4096];
        bool entry = false, hidden = false;
        InstalledApp app;
        const auto finish = [&] {
            if (entry && !hidden && !app.name.empty() && !app.uninstall.empty())
                apps.push_back(app);
            entry = hidden = false;
            app = InstalledApp{};
        };
        while (std::fgets(buf, sizeof buf, f)) {
            std::string l = buf;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
                l.pop_back();
            if (!l.empty() && l[0] == '[') {
                finish();
                entry = l.find("Microsoft\\\\Windows\\\\CurrentVersion\\\\Uninstall\\\\") != std::string::npos;
                continue;
            }
            if (!entry)
                continue;
            if (l.rfind("\"DisplayName\"=", 0) == 0) app.name = reg_string(l, "DisplayName");
            else if (l.rfind("\"Publisher\"=", 0) == 0) app.publisher = reg_string(l, "Publisher");
            else if (l.rfind("\"DisplayVersion\"=", 0) == 0) app.version = reg_string(l, "DisplayVersion");
            else if (l.rfind("\"UninstallString\"=", 0) == 0) app.uninstall = reg_string(l, "UninstallString");
            else if (l.rfind("\"DisplayIcon\"=", 0) == 0) app.icon = reg_string(l, "DisplayIcon");
            else if (l == "\"SystemComponent\"=dword:00000001") hidden = true;
        }
        finish();
        std::fclose(f);
    }
    std::sort(apps.begin(), apps.end(), [](const InstalledApp &a, const InstalledApp &b) { return lower(a.name) < lower(b.name); });
    apps.erase(std::unique(apps.begin(), apps.end(), [](const InstalledApp &a, const InstalledApp &b) { return a.name == b.name; }), apps.end());
    return apps;
}

const std::vector<InstalledApp> &installed_apps() {
    static std::vector<InstalledApp> apps;
    static double when = -10;
    if (now_seconds() - when > 5) {
        apps = read_installed_apps();
        when = now_seconds();
    }
    return apps;
}

// A Windows command line's words (the quotes taken out): what an uninstall entry runs
std::vector<std::string> split_command_line(const std::string &cmd) {
    std::vector<std::string> words;
    std::string word;
    bool quoted = false, any = false;
    for (char ch : cmd) {
        if (ch == '"') {
            quoted = !quoted;
            any = true;
        } else if ((ch == ' ' || ch == '\t') && !quoted) {
            if (any || !word.empty())
                words.push_back(word);
            word.clear();
            any = false;
        } else {
            word += ch;
        }
    }
    if (any || !word.empty())
        words.push_back(word);
    return words;
}

// An app's icon file: its DisplayIcon ("path,index"), else the program its uninstaller is
std::string app_icon_path(const InstalledApp &app) {
    std::string path = app.icon;
    if (!path.empty() && path.front() == '"') {
        const auto words = split_command_line(path);
        path = words.empty() ? std::string() : words.front();
    }
    const size_t comma = path.rfind(',');
    if (comma != std::string::npos && path.find_first_not_of("-0123456789", comma + 1) == std::string::npos)
        path.resize(comma);
    if (path.empty()) {
        const auto words = split_command_line(app.uninstall);
        if (!words.empty())
            path = words.front();
    }
    return console_path(path);
}

// The background tiles: the photos, the styles, the user's own photo (when it's one), Browse
struct Tile {
    std::string key;    // "photo:<path>", "style:<n>", "browse"
    std::string label;
};
std::vector<Tile> settings_tiles() {
    std::vector<Tile> tiles;
    for (const Photo &p : PHOTOS)
        tiles.push_back({std::string("photo:") + p.path, p.name});
    for (int i = 0; i < static_cast<int>(std::size(STYLES)); i++)
        tiles.push_back({"style:" + std::to_string(i), STYLES[i].name});
    if (background.kind == BgKind::Photo &&
        std::none_of(std::begin(PHOTOS), std::end(PHOTOS), [](const Photo &p) { return background.photo == p.path; }))
        tiles.push_back({"photo:" + background.photo, "Your photo"});
    tiles.push_back({"browse", "Browse photos"});
    return tiles;
}

// a tile's picture, made once (photos read and shrunk; styles drawn small)
const Image &tile_image(const std::string &key) {
    static std::map<std::string, Image> cache;
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    Image img;
    img.width = TILE_W;
    img.height = TILE_H;
    img.pixels.assign(static_cast<size_t>(TILE_W) * TILE_H, 0xff606060u);
    if (key.rfind("style:", 0) == 0) {
        const Style &st = STYLES[std::clamp(std::atoi(key.c_str() + 6), 0, static_cast<int>(std::size(STYLES)) - 1)];
        for (int y = 0; y < TILE_H; y++)
            for (int x = 0; x < TILE_W; x++)
                img.pixels[static_cast<size_t>(y) * TILE_W + x] = style_pixel(st, (x + 0.5f) / TILE_W, (y + 0.5f) / TILE_H);
    } else if (key.rfind("photo:", 0) == 0) {
        Picture pic;
        std::string why;
        if (load_picture(key.substr(6), pic, why)) {
            Image big;
            big.width = TILE_W * 2;
            big.height = TILE_H * 2;
            big.pixels.resize(static_cast<size_t>(big.width) * big.height);
            cover(pic, big.width, big.height, big.pixels.data());
            img = shrink_image(big, TILE_W, TILE_H);
        }
    }
    return cache.emplace(key, img).first->second;
}

bool tile_selected(const std::string &key) {
    return (background.kind == BgKind::Photo && key == "photo:" + background.photo) ||
           (background.kind == BgKind::Style && key == "style:" + std::to_string(background.style));
}

// What in Settings is under the pointer ("" for nothing)
std::string settings_hit(const Window &w, float px, float py) {
    for (int i = 0; i < static_cast<int>(std::size(SETTINGS_PAGES)); i++)
        if (settings_page_rect(w, i).contains(px, py))
            return "page" + std::to_string(i);
    if (w.page == PAGE_DEVICES) {
        for (int i = 0; i < 2; i++) {
            if (speed_button(w, i).contains(px, py))
                return "speed" + std::to_string(i);
            if (stick_button(w, i).contains(px, py))
                return "stick" + std::to_string(i);
        }
        for (int i = 0; i < 4; i++)
            if (segment(size_card(w), i, 4, 120).contains(px, py))
                return "psize" + std::to_string(i);
        for (int i = 0; i < 3; i++)
            if (segment(controller_card(w), i, 3, 130).contains(px, py))
                return "padmode" + std::to_string(i);
        const auto programs = pad_programs();
        for (int i = 0; i < static_cast<int>(programs.size()); i++)
            if (pad_program_forget(w, i).contains(px, py))
                return "padforget" + std::to_string(i);
        if (autokb_card(w).contains(px, py))
            return "autokb";
    } else if (w.page == PAGE_SYSTEM) {
        for (int i = 0; i < 5; i++)
            if (segment(display_card(w), i, 5, 96).contains(px, py))
                return "area" + std::to_string(i);
        for (int i = 0; i < 2; i++)
            if (segment(start_card(w), i, 2, 130).contains(px, py))
                return "startscreen" + std::to_string(i);
        if (remove_button(w).contains(px, py))
            return "removeall";
        for (int i = 0; i < 3; i++)
            if (quick_button(w, i).contains(px, py))
                return "quickbtn" + std::to_string(i);
        for (int i = 0; i < 2; i++) {
            if (updates_button(w, i).contains(px, py))
                return "updbtn" + std::to_string(i);
            if (updates_switch(w, i).contains(px, py))
                return "updsw" + std::to_string(i);
        }
    } else if (w.page == PAGE_APPS) {
        for (int i = 0; i < 5; i++)
            if (segment(fps_card(w), i, 5, FPS_SEGMENT_W).contains(px, py))
                return "fps" + std::to_string(i);
        if (nosteam_card(w).contains(px, py))
            return "nosteam";
        if (profiles_card(w).contains(px, py))
            return "profiles";
        if (chromium_card(w).contains(px, py))
            return "chromium";
        if (rules_card(w).contains(px, py))
            return "rules";
        if (outside_card(w).contains(px, py))
            return "outside";
        if (dxvk_card(w).contains(px, py))
            return "dxvk";
        for (int i = 0; i < static_cast<int>(installed_apps().size()); i++)
            if (app_uninstall(w, i).contains(px, py))
                return "uninstall" + std::to_string(i);
    } else if (w.page == PAGE_PERSONALIZE) {
        for (int i = 0; i < 2; i++) {
            if (segment(theme_card(w), i, 2, 116).contains(px, py))
                return "theme" + std::to_string(i);
            if (segment(bg_card(w), i, 2, 140).contains(px, py))
                return "bgtab" + std::to_string(i);
        }
        if (w.bg_tab == 0) {
            const auto tiles = settings_tiles();
            for (int i = 0; i < static_cast<int>(tiles.size()); i++)
                if (tile_rect(w, i).contains(px, py))
                    return "tile" + std::to_string(i);
        } else {
            for (int i = 0; i < static_cast<int>(std::size(SWATCHES)); i++)
                if (swatch_rect(w, i).contains(px, py))
                    return "swatch" + std::to_string(i);
            if (custom_color_rect(w).contains(px, py))
                return "customcolor";
        }
    } else if (w.page == PAGE_DIAGNOSTICS) {
        if (diag_off_rect(w).contains(px, py))
            return "diagoff";
        for (int i = 0; i < static_cast<int>(std::size(TOGGLES)); i++)
            if (toggle_shown(w, i) && toggle_rect(w, i).contains(px, py))
                return "toggle" + std::to_string(i);
    }
    return {};
}

// Dialog buttons
int dialog_lines() { return 1 + static_cast<int>(std::count(dialog.text.begin(), dialog.text.end(), '\n')); }
Rect dialog_rect() {
    const int h = 200 + 26 * std::max(0, dialog_lines() - 1) + (dialog.text.size() > 60 && dialog_lines() == 1 ? 22 : 0);
    return Rect{W / 2 - 300, H / 2 - h / 2, 600, h};
}
Rect dialog_button(int i) {  // 0 primary (OK, Delete, Save), then Don't save, Cancel
    const Rect d = dialog_rect();
    const int n = dialog.buttons(), bw = (540 - (n - 1) * 16) / n;
    return Rect{d.x + 30 + i * (bw + 16), d.y + d.h - 64, bw, 44};
}

// The right-click menu's items (separators are thinner)
Rect menu_item_rect(int i) {
    int y = menu.y + 4;
    for (int k = 0; k < i; k++)
        y += menu.items[k].action.empty() ? MENU_SEPARATOR_H : MENU_ITEM_H;
    return Rect{menu.x + 4, y, MENU_W - 8, menu.items[i].action.empty() ? MENU_SEPARATOR_H : MENU_ITEM_H};
}
Rect menu_rect() {
    int h = 8;
    for (const MenuItem &it : menu.items)
        h += it.action.empty() ? MENU_SEPARATOR_H : MENU_ITEM_H;
    return Rect{menu.x, menu.y, MENU_W, h};
}

// A window's edge under the pointer: 1 left, 2 right, 4 top, 8 bottom (0: none). The grip reaches
// a little outside the window, as on Windows.
constexpr int GRIP_OUT = 8, GRIP_IN = 5;
int edge_at(const Window &w, float px, float py) {
    if (w.maximized || w.minimized)
        return 0;
    if (px < w.x - GRIP_OUT || py < w.y - GRIP_OUT || px >= w.x + w.w + GRIP_OUT || py >= w.y + w.h + GRIP_OUT)
        return 0;
    int edges = 0;
    if (px < w.x + GRIP_IN) edges |= 1;
    if (px >= w.x + w.w - GRIP_IN) edges |= 2;
    if (py < w.y + GRIP_IN) edges |= 4;
    if (py >= w.y + w.h - GRIP_IN) edges |= 8;
    return edges;
}

// --- hit testing and clicks -------------------------------------------------------------------

std::string taskmgr_hit(const Window &w, float px, float py);  // (below, with Task Manager)

std::string hit(float px, float py) {
    if (dialog.open) {
        for (int i = 0; i < dialog.buttons(); i++)
            if (dialog_button(i).contains(px, py))
                return "dialog:" + std::to_string(i);
        return "dialog";
    }
    if (menu.open) {
        if (menu_rect().contains(px, py)) {
            for (int i = 0; i < static_cast<int>(menu.items.size()); i++)
                if (!menu.items[i].action.empty() && menu_item_rect(i).contains(px, py))
                    return "menu:" + std::to_string(i);
            return "menu";
        }
        return "outside-menu";
    }
    if (lib.shown)
        return library_hit(px, py);
    if (popup == Popup::Power)
        for (int i = 0; i < 2; i++)
            if (power_item(i).contains(px, py))
                return "power:" + std::to_string(i);
    if (popup != Popup::None) {
        const Rect m = start_menu_rect();
        if (m.contains(px, py)) {
            for (int i = 0; i < static_cast<int>(std::size(PINS)); i++)
                if (pin_rect(i).contains(px, py))
                    return "pin:" + std::to_string(i);
            const auto recent = recent_programs();
            for (int i = 0; i < static_cast<int>(recent.size()); i++)
                if (recent_rect(i).contains(px, py))
                    return "recent:" + std::to_string(i);
            if (power_button().contains(px, py))
                return "powerbutton";
            return "start";
        }
    }
    if (py >= H - TASKBAR_H) {
        const auto editors = editor_windows();
        const int first_program = TB_FIRST_PROGRAM + static_cast<int>(editors.size());
        for (int i = 0; i < taskbar_count(); i++)
            if (taskbar_button(i).contains(px, py))
                return i < TB_FIRST_PROGRAM ? "taskbar:" + std::to_string(i)
                     : i < first_program    ? "edtask:" + std::to_string(editors[i - TB_FIRST_PROGRAM])
                                            : "wtask:" + std::to_string(program_tasks[i - first_program].hwnd);
        return "taskbar";
    }
    for (auto it = windows.rbegin(); it != windows.rend(); ++it) {
        const Window &w = *it;
        const std::string id = "win:" + std::to_string(w.id) + ":";
        if (const int edges = edge_at(w, px, py))
            return id + "edge" + std::to_string(edges);
        if (w.minimized || !Rect{w.x, w.y, w.w, w.h}.contains(px, py))
            continue;
        for (int i = 0; i < 3; i++)
            if (caption_button(w, i).contains(px, py))
                return id + "cap" + std::to_string(i);
        if (py < w.y + TITLE_H)
            return id + "title";
        if (w.kind == Kind::Files) {
            const std::string part = files_hit(w, px, py);
            if (!part.empty())
                return id + part;
        }
        if (w.kind == Kind::Notepad || w.kind == Kind::HexEditor) {
            const std::string part = editor_hit(w, px, py);
            if (!part.empty())
                return id + part;
        }
        if (w.kind == Kind::Settings) {
            const std::string part = settings_hit(w, px, py);
            if (!part.empty())
                return id + part;
        }
        if (w.kind == Kind::TaskManager) {
            const std::string part = taskmgr_hit(w, px, py);
            if (!part.empty())
                return id + part;
        }
        return id + "body";
    }
    for (int i = 0; i < static_cast<int>(std::size(DESKTOP_ICONS)); i++)
        if (desktop_icon_rect(i).contains(px, py))
            return "icon:" + std::to_string(i);
    for (int i = 0; i < static_cast<int>(desktop_files().size()); i++)
        if (desktop_file_rect(i).contains(px, py))
            return "dfile:" + std::to_string(i);
    return "desktop";
}


// A background chosen: shown (a photo may take a moment to read) and kept for the next start
void use_background(const Background &b) {
    std::string why;
    if (!set_background(b, &why)) {
        show_message("Background", "That picture could not be used: " + why + ".");
        return;
    }
    save_desktop();
    toast = Toast{"Background changed", now_seconds() + 2};
}

// (v01.58) WinePS4's updates (shell/updates.h). WINEPS4_UPDATE_VERSION=01.50 in env.txt: taken for that version
std::string update_version() {
    static const std::string given = env_get("WINEPS4_UPDATE_VERSION");
    return parse_version("v" + given) ? given : WINEPS4_VERSION;  // ("v01.50" isn't one here)
}

// The Updates card's switches, in env.txt (on when the line is absent)
const char *const UPDATE_KEYS[] = {"WINEPS4_UPDATE_CHECK", "WINEPS4_UPDATE_DOWNLOAD"};
bool update_switch[2] = {true, true};  // (as env.txt has them: read once, the card is drawn often)

void updates_click(const std::string &part) {
    const UpdateStatus s = updates_status();
    if (part == "updbtn0" && !s.checking) {
        updates_check_now();
    } else if (part == "updbtn1") {
        if (s.can_stop)
            updates_stop_download();
        else if (s.can_download)
            updates_download_now();
    } else if (part.rfind("updsw", 0) == 0) {
        const int i = std::clamp(number_after(part, "updsw"), 0, 1);
        update_switch[i] = !update_switch[i];
        env_set(UPDATE_KEYS[i], update_switch[i] ? "" : "0");
        updates_switches(update_switch[0], update_switch[1]);
    }
}

void settings_click(Window &w, const std::string &part) {
    if (part.rfind("page", 0) == 0) {
        w.page = number_after(part, "page");
        w.scroll = 0;
    } else if (part.rfind("theme", 0) == 0) {
        apply_theme(number_after(part, "theme") == 1);
        save_desktop();
    } else if (part.rfind("bgtab", 0) == 0) {
        w.bg_tab = number_after(part, "bgtab");
    } else if (part.rfind("tile", 0) == 0) {
        const auto tiles = settings_tiles();
        const int i = number_after(part, "tile");
        if (i >= static_cast<int>(tiles.size()))
            return;
        const std::string &key = tiles[i].key;
        Background b;
        if (key == "browse") {
            open_window(Kind::Files, "");
            toast = Toast{"Double-click a picture, or right-click it: Set as desktop background", now_seconds() + 6};
            return;
        }
        if (key.rfind("style:", 0) == 0)
            b.kind = BgKind::Style, b.style = std::atoi(key.c_str() + 6);
        else
            b.kind = BgKind::Photo, b.photo = key.substr(6);
        use_background(b);
    } else if (part.rfind("swatch", 0) == 0) {
        Background b;
        b.kind = BgKind::Color;
        b.color = SWATCHES[number_after(part, "swatch")];
        use_background(b);
    } else if (part == "customcolor") {
        char hex[16];
        std::snprintf(hex, sizeof hex, "%06X", background.color & 0xffffff);
        text_request = TextRequest{TextFor::Color, std::string(), w.id};
        if (!keyboard_open("Background color (RRGGBB)", background.kind == BgKind::Color ? hex : ""))
            text_request = TextRequest{};
    } else if (part == "diagoff") {
        diagnostics_off();
    } else if (part.rfind("toggle", 0) == 0) {
        toggle_flip(TOGGLES[number_after(part, "toggle")]);
        toast = Toast{"Applies the next time a program starts", now_seconds() + 3};
    } else if (part.rfind("speed", 0) == 0) {
        pointer_speed = std::clamp(pointer_speed + (number_after(part, "speed") ? 1 : -1), 1, 20);
        input_set_pointer_speed(pointer_speed);
        save_desktop();
    } else if (part.rfind("stick", 0) == 0) {
        stick_speed = std::clamp(stick_speed + (number_after(part, "stick") ? 1 : -1), 1, 20);
        input_set_stick_speed(stick_speed);
        save_desktop();
    } else if (part.rfind("psize", 0) == 0) {
        pointer_size = std::clamp(number_after(part, "psize"), 0, 3);
        save_desktop();
    } else if (part.rfind("padmode", 0) == 0) {
        const int m = number_after(part, "padmode");
        pad_mode = m == 1 ? PadMode::Pointer : m == 2 ? PadMode::Programs : PadMode::Automatic;
        save_desktop();
    } else if (part.rfind("padforget", 0) == 0) {
        const auto programs = pad_programs();
        const int i = number_after(part, "padforget");
        if (i >= 0 && i < static_cast<int>(programs.size())) {
            pad_given.erase(programs[i].first);
            pad_declined.erase(programs[i].first);
            save_desktop();
        }
    } else if (part.rfind("quickbtn", 0) == 0) {
        const int i = number_after(part, "quickbtn");
        if (i == 0) {  // Change: the buttons held together 2 seconds (quick_input)
            quick_set = QuickCapture{};
            quick_set.active = quick_set.wait_release = true;
            quick_set.started = now_seconds();
        } else {
            quick_set = QuickCapture{};
            quick_buttons = i == 1 ? input_quick_combo_default() : 0u;
            input_set_quick_combo(quick_buttons);
            save_desktop();
            toast = Toast{quick_buttons ? "Quick menu: " + input_buttons_name(quick_buttons) : std::string("No buttons open the quick menu"),
                          now_seconds() + 3};
        }
    } else if (part.rfind("upd", 0) == 0) {
        updates_click(part);
    } else if (part.rfind("startscreen", 0) == 0) {
        lib.start = number_after(part, "startscreen") == 1;
        save_desktop();
        toast = Toast{lib.start ? "WinePS4 starts in the Library (Start > Library, the desktop's Library icon open it too)"
                                : "WinePS4 starts on the desktop", now_seconds() + 4};
    } else if (part.rfind("area", 0) == 0) {
        static const int AREAS[] = {0, 100, 95, 90, 85};
        const int i = std::clamp(number_after(part, "area"), 0, 4);
        display_area_auto = i == 0;
        if (i)
            display_area = AREAS[i];
        save_desktop();
        apply_display_area();
    } else if (part == "removeall") {
        dialog = Dialog{};
        dialog.open = true;
        dialog.kind = DialogKind::RemoveAll;
        dialog.title = "Remove WinePS4's files?";
        dialog.text = "All of /data/WinePS4 is deleted for good: the C: drive,\n"
                      "installed programs and games, Steam, settings and logs.\n"
                      "WinePS4 closes; its next start sets Windows up again.\n"
                      "(Not over FTP: the Z: drive in it links to the whole PS4.)";
    } else if (part == "nosteam") {
        if (!nosteam_available()) {
            toast = Toast{"This package has no gbe_fork: built without scripts/build-gbe.ps1", now_seconds() + 4};
        } else {
            const bool on = env_get("WINEPS4_NOSTEAM") == "0";
            env_set("WINEPS4_NOSTEAM", on ? "" : "0");
            toast = Toast{on ? "Steam games can start without Steam: Triangle on a game in the Library"
                             : "Steam games start with Steam only", now_seconds() + 3};
        }
    } else if (part == "profiles") {
        const bool on = env_get("WINEPS4_PROFILES") == "0";
        env_set("WINEPS4_PROFILES", on ? "" : "0");
        toast = Toast{on ? "Games read their own settings (Library > Triangle > Game settings): from the next game started"
                         : "Games' own settings are left unread: from the next game started", now_seconds() + 3};
    } else if (part.rfind("fps", 0) == 0) {  // Off, or on in a corner
        const int i = number_after(part, "fps");
        if (i > 0)
            frame_counter_corner = std::clamp(i - 1, 0, 3);
        set_frame_counter(i > 0);
        if (i > 0)
            toast = Toast{"The frame counter shows over the program in front", now_seconds() + 3};
    } else if (part == "autokb") {
        auto_keyboard = !auto_keyboard;
        save_desktop();
    } else if (part == "chromium" || part == "rules" || part == "outside") {
        const char *key = part == "chromium" ? "WINEPS4_CHROMIUM_ONE_PROCESS"
                          : part == "rules"  ? "WINEPS4_PROCESS_RULES"
                                             : "WINEPS4_OUTSIDE";
        env_set(key, env_get(key) != "0" ? "0" : "");
        toast = Toast{"Applies the next time WinePS4 starts", now_seconds() + 3};
    } else if (part == "dxvk") {
        env_set("WINEPS4_DXVK", env_get("WINEPS4_DXVK") != "0" ? "0" : "");
        toast = Toast{"Applies the next time a program starts", now_seconds() + 3};
    } else if (part.rfind("uninstall", 0) == 0) {
        const auto &apps = installed_apps();
        const int i = number_after(part, "uninstall");
        if (i < 0 || i >= static_cast<int>(apps.size()))
            return;
        std::vector<std::string> args = split_command_line(apps[i].uninstall);
        const std::string error = args.empty() ? "It has no uninstaller." : launch(args, {}, nullptr, false);
        if (!error.empty())
            show_message("Uninstall " + apps[i].name, error);
        else
            toast = Toast{"Starting " + apps[i].name + "'s uninstaller", now_seconds() + 4};
    }
}

// --- Task Manager: the processes (Windows programs as the PS4 runs them), and how busy it is ----

constexpr int TM_NAV_W = 210, TM_ROW_H = 38;
const char *const TM_TABS[] = {"Processes", "Performance"};
double desktop_started = 0;  // (Performance's up time)

Rect tm_tab_rect(const Window &w, int i) { return Rect{w.x + 10, w.y + TITLE_H + 20 + i * 46, TM_NAV_W - 20, 42}; }
Rect tm_end_button(const Window &w) { return Rect{w.x + w.w - 24 - 130, w.y + TITLE_H + 18, 130, 38}; }
int tm_rows_top(const Window &w) { return w.y + TITLE_H + 112; }

// Processes' rows, top to bottom: section titles (pid 0) and processes; the desktop's own last
struct TmRow {
    std::string section;      // a section's title row ("" for a process)
    const ProcessView *view = nullptr;
    bool desktop = false;     // WinePS4's own process (the desktop and wineserver)
};
std::vector<TmRow> tm_rows() {
    std::vector<TmRow> rows;
    for (const bool own : {false, true}) {
        int n = 0;
        for (const ProcessView &v : process_views)
            n += v.windows_own == own;
        if (!n)
            continue;
        rows.push_back({std::string(own ? "Windows processes" : "Apps") + " (" + std::to_string(n) + ")"});
        for (const ProcessView &v : process_views)
            if (v.windows_own == own)
                rows.push_back({std::string(), &v});
    }
    rows.push_back({"WinePS4 (1)"});
    rows.push_back({std::string(), nullptr, true});
    return rows;
}

std::string taskmgr_hit(const Window &w, float px, float py) {
    for (int i = 0; i < 2; i++)
        if (tm_tab_rect(w, i).contains(px, py))
            return "tmtab" + std::to_string(i);
    if (w.tab != 0)
        return {};
    if (tm_end_button(w).contains(px, py))
        return "tmend";
    const auto rows = tm_rows();
    const int row = static_cast<int>((py - tm_rows_top(w)) / TM_ROW_H);
    if (px > w.x + TM_NAV_W && py >= tm_rows_top(w) && row >= 0 && row < static_cast<int>(rows.size()) && rows[row].view)
        return "tmrow" + std::to_string(rows[row].view->pid);
    return {};
}

void taskmgr_click(Window &w, const std::string &part) {
    if (part.rfind("tmtab", 0) == 0) {
        w.tab = number_after(part, "tmtab");
    } else if (part.rfind("tmrow", 0) == 0) {
        w.chosen_pid = number_after(part, "tmrow");
    } else if (part == "tmend") {
        for (const ProcessView &v : process_views)
            if (v.pid == w.chosen_pid) {
                ps4_local_kill(v.pid);
                toast = Toast{"Ended " + v.name, now_seconds() + 3};
                w.chosen_pid = 0;
                refresh_processes(true);
                break;
            }
    }
}

// Settings > System > Remove WinePS4's files (#10, #11): every program ended, then /data/WinePS4 deleted
// without following its links (prefix/dosdevices/z: is the PS4's root: an FTP client that follows it
// deletes elsewhere, or never ends), then the app closes. (The wineserver's open files go with it.)
int remove_tree(const std::string &path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0)
        return 0;
    int failed = 0;
    if (S_ISDIR(st.st_mode)) {
        if (DIR *d = opendir(path.c_str())) {
            std::vector<std::string> names;
            while (dirent *e = readdir(d))
                if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, ".."))
                    names.push_back(e->d_name);
            closedir(d);
            for (const std::string &n : names)
                failed += remove_tree(path + "/" + n);
        }
        if (rmdir(path.c_str()) != 0)
            failed++;
    } else {
        if (!(st.st_mode & S_IWUSR))
            chmod(path.c_str(), st.st_mode | S_IWUSR);  // (copies of the package's read-only files)
        if (unlink(path.c_str()) != 0)
            failed++;
    }
    return failed;
}

void remove_all_and_exit() {
    ps4_boot_trace("shell: removing /data/WinePS4, then exit");
    ps4_end_programs();
    updates_end(true);
    remove_tree("/data/WinePS4");  // (nothing written there after this: a log would make the folder again)
    exit(0);
}

void click(const std::string &key, bool twice, float px, float py) {
    if (key.rfind("dialog:", 0) == 0) {
        const int i = number_after(key, "dialog:");
        const Dialog d = dialog;
        dialog.open = false;
        if (i == 0 && d.kind == DialogKind::Delete && !job_delete(d.paths))
            show_message("Delete", "Wait for the copy that is running to finish.");
        else if (i == 0 && d.kind == DialogKind::EmptyBin)
            empty_bin();
        else if (i == 0 && d.kind == DialogKind::RemoveAll)
            remove_all_and_exit();
        else if (d.kind == DialogKind::Unsaved && i < 2) {  // Save, Don't save (Cancel keeps it open)
            if (Window *ed = find_window(d.window)) {
                if (i == 0 && ed->text) {
                    std::string error;
                    if (!save_text(ed->file, *ed->text, error)) {
                        show_message("Notepad", "Could not save " + base_name(ed->file) + ": " + error);
                        return;
                    }
                } else if (i == 0 && ed->hex) {
                    hex_save(*ed);
                    if (!ed->hex->edits.empty())
                        return;
                }
                close_window(d.window);
            }
        }
        else if (i == 0 && d.kind == DialogKind::Wallpaper) {
            Background b;
            b.kind = BgKind::Photo;
            b.photo = d.program;
            use_background(b);
        }
        return;
    }
    if (key == "dialog")
        return;
    if (key.rfind("menu:", 0) == 0) {
        const int i = number_after(key, "menu:");
        if (i < static_cast<int>(menu.items.size()) && menu.items[i].enabled)
            menu_action(menu.items[i].action);
        return;
    }
    if (key == "menu")
        return;
    if (key == "outside-menu") {
        menu.open = false;  // (a click away from a menu only closes it, as on Windows)
        return;
    }
    if (key.rfind("lib", 0) == 0) {
        library_click(key);
        return;
    }
    if (key.rfind("power:", 0) == 0) {
        const int i = number_after(key, "power:");
        popup = Popup::None;
        if (i == 0) {
            ps4_end_programs();
            const int r = sceSystemServiceLoadExec("/app0/eboot.bin", nullptr);
            char text[120];
            std::snprintf(text, sizeof text, "WinePS4 could not restart itself (%08x).", static_cast<unsigned>(r));
            show_message("Restart WinePS4", text);
        } else {
            ps4_boot_trace("shell: exit to the PS4 menu");
            ps4_end_programs();
            exit(0);
        }
        return;
    }
    if (key == "powerbutton") {
        popup = popup == Popup::Power ? Popup::Start : Popup::Power;
        return;
    }
    if (key.rfind("pin:", 0) == 0) {
        start_action(PINS[number_after(key, "pin:")].action);
        return;
    }
    if (key.rfind("recent:", 0) == 0) {
        const auto recent = recent_programs();
        const int i = number_after(key, "recent:");
        popup = Popup::None;
        if (i < static_cast<int>(recent.size()))
            run_program(recent[i]);
        return;
    }
    if (key == "start") {
        if (popup == Popup::Power)
            popup = Popup::Start;
        return;
    }
    // anything else closes the Start menu
    const bool was_open = popup != Popup::None;
    popup = Popup::None;
    if (key.rfind("taskbar:", 0) == 0) {
        const int i = number_after(key, "taskbar:");
        if (i == 0) {
            popup = was_open ? Popup::None : Popup::Start;
            return;
        }
        if (i == 1) {  // search: the Start menu for now
            popup = was_open ? Popup::None : Popup::Start;
            return;
        }
        const Kind kind = TASKBAR_APPS[i - 2];
        Window *top = focused();
        Window *mine = nullptr;
        for (auto it = windows.rbegin(); it != windows.rend(); ++it)
            if (it->kind == kind) {
                mine = &*it;
                break;
            }
        if (!mine)
            open_window(kind, kind == Kind::Files ? "" : std::string());
        else if (top == mine)
            mine->minimized = true;
        else
            bring_to_front(mine->id);
        return;
    }
    if (key.rfind("edtask:", 0) == 0) {  // Notepad's or the hex editor's window
        const int id = number_after(key, "edtask:");
        Window *w = find_window(id);
        if (w && w == focused() && desktop_on_top && !w->minimized)
            w->minimized = true;
        else if (w)
            bring_to_front(id);
        return;
    }
    if (key.rfind("wtask:", 0) == 0) {  // a Windows program's window: to the front, or minimized
        const uint64_t hwnd = std::strtoull(key.c_str() + 6, nullptr, 10);
        for (const WinTask &t : program_tasks)
            if (t.hwnd == hwnd) {
                const bool minimize = t.active && !t.minimized && !desktop_on_top;
                winwin_command(hwnd, minimize ? 0xf020 /* SC_MINIMIZE */ : PS4_SC_ACTIVATE);
                desktop_on_top = false;
            }
        return;
    }
    if (key.rfind("icon:", 0) == 0) {
        if (twice)
            start_action(DESKTOP_ICONS[number_after(key, "icon:")].action), selected_icon.clear();
        else
            selected_icon = key;
        return;
    }
    if (key.rfind("dfile:", 0) == 0) {
        const int i = number_after(key, "dfile:");
        if (i >= static_cast<int>(desktop_files().size()))
            return;
        const Entry e = desktop_files()[i];
        if (twice) {
            selected_icon.clear();
            if (e.dir)
                open_window(Kind::Files, e.path);
            else
                open_file(e);
        } else {
            selected_icon = key;
            dragged = DraggedFiles{true, false, px, py, {e.path}, e.name, e.icon};
        }
        return;
    }
    selected_icon.clear();
    if (key.rfind("win:", 0) != 0)
        return;
    const int id = number_after(key, "win:");
    const std::string part = key.substr(key.find(':', 4) + 1);
    bring_to_front(id);
    Window *w = find_window(id);
    if (!w)
        return;
    if (part.rfind("edge", 0) == 0) {
        resizing = id;
        resize_edges = number_after(part, "edge");
        resize_px = px, resize_py = py;
        resize_x = w->x, resize_y = w->y, resize_w = w->w, resize_h = w->h;
    } else if (part == "cap0") {
        request_close(id);
    } else if (part == "cap1") {
        toggle_maximize(*w);
    } else if (part == "cap2") {
        w->minimized = true;
    } else if (part == "title") {
        if (twice) {
            toggle_maximize(*w);
        } else if (!w->maximized) {
            dragging = id;
            drag_dx = px - w->x;
            drag_dy = py - w->y;
        }
    } else if (w->kind == Kind::Files) {
        files_click(*w, part, twice, px, py);
    } else if (w->kind == Kind::Notepad || w->kind == Kind::HexEditor) {
        editor_click(*w, part, twice, px, py);
    } else if (w->kind == Kind::TaskManager) {
        taskmgr_click(*w, part);
    } else if (w->kind == Kind::Settings) {
        settings_click(*w, part);
    }
}

// --- drawing ---------------------------------------------------------------------------------

void draw_desktop_icons(Canvas &c) {
    for (int i = 0; i < static_cast<int>(std::size(DESKTOP_ICONS)); i++) {
        const Rect r = desktop_icon_rect(i);
        const std::string key = "icon:" + std::to_string(i);
        if (selected_icon == key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 6, rgb(0x6fb8ff, 0x40));
        else if (hover == key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 6, rgb(0xffffff, 0x20));
        draw_icon(c, DESKTOP_ICONS[i].icon, r.x + r.w / 2.f, r.y + 38, 54);
        // white on any wallpaper, with a soft shadow
        c.text_centered(r.x + r.w / 2 + 1, r.y + 95, DESKTOP_ICONS[i].label, 16, rgb(0x000000, 0x90));
        c.text_centered(r.x + r.w / 2, r.y + 94, DESKTOP_ICONS[i].label, 16, rgb(0xffffff));
    }
    const auto &files = desktop_files();
    for (int i = 0; i < static_cast<int>(files.size()); i++) {
        const Rect r = desktop_file_rect(i);
        if (r.x > W - 120)
            break;
        const Entry &e = files[i];
        const std::string key = "dfile:" + std::to_string(i);
        if (selected_icon == key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 6, rgb(0x6fb8ff, 0x40));
        else if (hover == key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 6, rgb(0xffffff, 0x20));
        // a shortcut: its program's icon, with Windows' little arrow
        const bool shortcut = ends_with(lower(e.name), ".lnk") || ends_with(lower(e.name), ".url");
        const std::string program = icon_source(e.path, e.name, e.dir);
        if (const Image *icon = program.empty() ? nullptr : program_icon(program, 48))
            c.blit(*icon, r.x + r.w / 2 - 24, r.y + 14);
        else
            draw_icon(c, e.icon, r.x + r.w / 2.f, r.y + 38, 54);
        if (shortcut) {
            const float ax = r.x + r.w / 2 - 24.f, ay = r.y + 46.f;
            c.fill_round_rect(static_cast<int>(ax), static_cast<int>(ay), 16, 16, 3, rgb(0xffffff));
            c.line(ax + 4, ay + 12, ax + 12, ay + 4, 2.f, rgb(0x2060c0));
            c.line(ax + 7, ay + 4, ax + 12, ay + 4, 2.f, rgb(0x2060c0));
            c.line(ax + 12, ay + 4, ax + 12, ay + 9, 2.f, rgb(0x2060c0));
        }
        std::string label = shortcut ? e.name.substr(0, e.name.size() - 4) : e.name;
        while (label.size() > 4 && c.text_width(label, 14) > r.w - 4)
            label = label.substr(0, prev_char(label, label.size() - 3)) + "...";
        c.text_centered(r.x + r.w / 2 + 1, r.y + 95, label, 14, rgb(0x000000, 0x90));
        c.text_centered(r.x + r.w / 2, r.y + 94, label, 14, rgb(0xffffff));
    }
}

// --- Windows programs' windows: the desktop's title bar and border over Windows' own ----------
// (Windows 11's look: one colour from the title bar down the edges, rounded corners, its buttons)

int hovered_wbutton = -1, pressed_wbutton = -1;  // a title bar button under the pointer, pressed
uint64_t hovered_wbutton_hwnd = 0, pressed_wbutton_hwnd = 0;

void outline_square(Canvas &c, float x, float y, float s, Color col) {
    c.line(x, y, x + s, y, 1.2f, col);
    c.line(x + s, y, x + s, y + s, 1.2f, col);
    c.line(x + s, y + s, x, y + s, 1.2f, col);
    c.line(x, y + s, x, y, 1.2f, col);
}

void draw_program_under(Canvas &c, const WinFrame &f) {
    if (!f.caption_bottom || f.maximized)
        return;
    c.blit(shadow_for(f.w, f.h, f.active), f.x - SHADOW, f.y - SHADOW);
    c.fill_round_rect(f.x - 1, f.y - 1, f.w + 2, f.h + 2, RADIUS + 1, f.active ? BORDER_ACTIVE : BORDER);
}

void draw_program_over(Canvas &c, const WinFrame &f) {
    const int top = std::max(f.y, 0), cap_h = f.caption_bottom - top;
    if (!f.caption_bottom || cap_h <= 0)
        return;
    // the title bar, then Windows' frame around the client area in its colour
    if (f.maximized || cap_h <= RADIUS) {
        c.fill_rect(f.x, top, f.w, cap_h, WINDOW_BG);
    } else {
        c.fill_round_rect(f.x, top, f.w, cap_h, RADIUS, WINDOW_BG);
        c.fill_rect(f.x, top + RADIUS, f.w, cap_h - RADIUS, WINDOW_BG);
    }
    if (f.border > 0) {
        const int bottom = f.y + f.h, cut = f.maximized ? 0 : RADIUS;
        c.fill_rect(f.x, f.caption_bottom, f.border, bottom - f.caption_bottom - cut, WINDOW_BG);
        c.fill_rect(f.x + f.w - f.border, f.caption_bottom, f.border, bottom - f.caption_bottom - cut, WINDOW_BG);
        c.fill_rect(f.x + cut, bottom - f.border, f.w - 2 * cut, f.border, WINDOW_BG);
    }
    // its icon and title
    const float cy = top + cap_h / 2.f;
    const int buttons = (f.can_minimize || f.can_maximize) ? 3 : 1;
    if (const Image *icon = process_icon(f.pid, 16))
        c.blit(*icon, f.x + 14, static_cast<int>(cy) - 8);
    else
        draw_icon(c, Icon::Program, f.x + 22, cy, 16);
    c.text(f.x + 40, static_cast<int>(cy) + 5, f.title, 13, f.active ? TEXT : TEXT3, Weight::Regular,
           std::max(1, f.w - 48 - buttons * WIN_BUTTON_W));
    // minimize, maximize or restore, close
    for (int i = 0; i < buttons; i++) {
        const WinRect b = winwin_button_rect(f, i);
        const bool enabled = i == 0 || (i == 1 ? f.can_maximize : f.can_minimize);
        const bool hot = enabled && hovered_wbutton == i && hovered_wbutton_hwnd == f.hwnd;
        const bool down = hot && pressed_wbutton == i && pressed_wbutton_hwnd == f.hwnd;
        if (hot) {
            const Color bg = i == 0 ? (down ? rgb(0x94261b) : CLOSE_RED) : (down ? PRESSED : HOVER);
            if (i == 0 && !f.maximized && b.h > RADIUS) {  // (in the window's rounded corner)
                c.fill_round_rect(b.x, b.y, b.w, b.h, RADIUS, bg);
                c.fill_rect(b.x, b.y, b.w - RADIUS, b.h, bg);
                c.fill_rect(b.x, b.y + RADIUS, b.w, b.h - RADIUS, bg);
            } else {
                c.fill_rect(b.x, b.y, b.w, b.h, bg);
            }
        }
        const float bx = b.x + b.w / 2.f, by = b.y + b.h / 2.f;
        const Color col = !enabled ? DISABLED : (hot && i == 0) ? rgb(0xffffff) : f.active ? TEXT : TEXT3;
        if (i == 0) {
            c.line(bx - 5, by - 5, bx + 5, by + 5, 1.3f, col);
            c.line(bx - 5, by + 5, bx + 5, by - 5, 1.3f, col);
        } else if (i == 1 && f.maximized) {  // restore: a square with another behind it
            outline_square(c, bx - 5, by - 3, 8, col);
            c.line(bx - 3, by - 5, bx + 5, by - 5, 1.2f, col);
            c.line(bx + 5, by - 5, bx + 5, by + 3, 1.2f, col);
        } else if (i == 1) {
            outline_square(c, bx - 5, by - 5, 10, col);
        } else {
            c.line(bx - 5, by, bx + 5, by, 1.3f, col);
        }
    }
}

// a title bar button let go over: what Windows' own would do (the program may say no to Close)
void program_button(uint64_t hwnd, int button, bool maximized) {
    constexpr uint32_t SC_MINIMIZE = 0xf020, SC_MAXIMIZE = 0xf030, SC_CLOSE = 0xf060, SC_RESTORE = 0xf120;
    winwin_command(hwnd, button == 0 ? SC_CLOSE : button == 2 ? SC_MINIMIZE : maximized ? SC_RESTORE : SC_MAXIMIZE);
}

void draw_caption(Canvas &c, const Window &w, bool active) {
    draw_icon(c, window_icon(w), w.x + 26, w.y + TITLE_H / 2.f, 20);
    c.text(w.x + 46, w.y + 26, w.title, 15, active ? TEXT : TEXT3, Weight::Regular, w.w - 46 - 46 * 3 - 10);
    const std::string id = "win:" + std::to_string(w.id) + ":cap";
    for (int i = 0; i < 3; i++) {
        const Rect b = caption_button(w, i);
        if (hover == id + std::to_string(i)) {
            if (i == 0)
                c.fill_round_rect(b.x, b.y + 1, b.w - 1, b.h - 1, 6, CLOSE_RED);
            else
                c.fill_rect(b.x, b.y + 1, b.w, b.h - 1, HOVER);
        }
        const float cx = b.x + b.w / 2.f, cy = b.y + b.h / 2.f;
        const Color col = active ? TEXT : TEXT3;
        if (i == 0) {
            c.line(cx - 6, cy - 6, cx + 6, cy + 6, 1.4f, col);
            c.line(cx - 6, cy + 6, cx + 6, cy - 6, 1.4f, col);
        } else if (i == 1) {
            c.fill_round_rect(static_cast<int>(cx) - 6, static_cast<int>(cy) - 6, 12, 12, 2, col);
            c.fill_round_rect(static_cast<int>(cx) - 5, static_cast<int>(cy) - 5, 10, 10, 1, WINDOW_BG);
        } else {
            c.line(cx - 6, cy, cx + 6, cy, 1.4f, col);
        }
    }
}

// a disabled button: its colours faded into the bar's
void fade(Canvas &c, const Rect &r, Color bg) { c.fill_rect(r.x, r.y, r.w, r.h, Color{bg.r, bg.g, bg.b, 0xa8}); }

void draw_files(Canvas &c, Window &w) {
    const std::string id = "win:" + std::to_string(w.id) + ":";
    const bool place = w.path.empty(), bin = w.path == RECYCLE_DIR;
    const std::string drop = dragged.active ? drop_folder(hover) : std::string();
    const bool drop_ok = dragged.active && drop_effect(drop) != 0;
    const int n = static_cast<int>(w.entries.size());

    // the command bar
    c.fill_rect(w.x + 1, w.y + TITLE_H, w.w - 2, FILES_CMD_H, WINDOW_BG);
    int count = 0;
    const CmdButton *cmds = files_cmds(w, count);
    const bool any = !w.chosen.empty();
    for (int i = 0; i < count; i++) {
        const Rect r = files_cmd_rect(w, i);
        if (!*cmds[i].key) {
            c.fill_rect(r.x + r.w / 2 + 2, r.y + 6, 1, r.h - 12, BORDER);
            continue;
        }
        const std::string key = cmds[i].key;
        const bool enabled = key == "new" ? !place && !bin
                           : key == "cut" || key == "copy" || key == "delete" || key == "delete-now" || key == "restore" ? any && !place
                           : key == "rename" ? w.chosen.size() == 1 && !place
                           : key == "paste" ? !clipboard.paths.empty() && !place && !bin
                           : key == "sort" ? !place
                           : key == "empty-bin" ? n > 0
                           : true;
        if (enabled && hover == id + "cmd:" + key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
        draw_icon(c, cmds[i].icon, r.x + (cmds[i].label ? 20.f : r.w / 2.f), r.y + r.h / 2.f, 18);
        if (cmds[i].label)
            c.text(r.x + 38, r.y + r.h / 2 + 5, cmds[i].label, 14, TEXT);
        if (!enabled)
            fade(c, r, WINDOW_BG);
    }

    // the address row: Back, Forward, Up, Refresh, the address, the search box
    const int ay = w.y + TITLE_H + FILES_CMD_H;
    c.fill_rect(w.x + 1, ay, w.w - 2, FILES_ADDR_H, WINDOW_BG);
    c.fill_rect(w.x + 1, ay + FILES_ADDR_H - 1, w.w - 2, 1, BORDER);
    const Icon nav_icons[] = {Icon::Back, Icon::Forward, Icon::Up, Icon::Refresh};
    const bool nav_on[] = {!w.back.empty(), !w.forward.empty(), !place, true};
    static const char *const nav_keys[] = {"back", "forward", "up", "refresh"};
    for (int i = 0; i < 4; i++) {
        const Rect r = files_nav_button(w, i);
        if (nav_on[i] && hover == id + nav_keys[i])
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
        draw_icon(c, nav_icons[i], r.x + r.w / 2.f, r.y + r.h / 2.f, 18);
        if (!nav_on[i])
            fade(c, r, WINDOW_BG);
    }
    const Rect a = files_address(w);
    panel(c, a.x, a.y, a.w, a.h, 5, CONTROL, w.address.active ? ACCENT : BORDER);
    std::vector<Rect> &crumb_rects = drawn_crumbs[w.id];
    crumb_rects.clear();
    if (w.address.active) {
        draw_edit(c, a, w.address, 15);
    } else {
        // the folder's icon, then its path's parts (the first ones left out when they don't fit)
        draw_icon(c, place ? Icon::Computer : bin ? Icon::Trash : Icon::Folder, a.x + 20, a.y + a.h / 2.f, 18);
        const auto list = crumbs(w.path);
        std::vector<int> widths;
        int total = 0;
        for (const Crumb &cr : list) {
            widths.push_back(c.text_width(cr.label, 14) + 16);
            total += widths.back() + 18;
        }
        int first = 0;
        while (first < static_cast<int>(list.size()) - 1 && total > a.w - 50)
            total -= widths[first] + 18, first++;
        crumb_rects.assign(list.size(), Rect{});
        int x = a.x + 36;
        for (int i = first; i < static_cast<int>(list.size()); i++) {
            const Rect r{x, a.y + 4, std::min(widths[i], a.x + a.w - 4 - x), a.h - 8};
            crumb_rects[i] = r;
            const std::string key = id + "crumb" + std::to_string(i);
            if (hover == key)
                c.fill_round_rect(r.x, r.y, r.w, r.h, 4, drop_ok ? SELECTED : HOVER);
            c.text(r.x + 8, a.y + a.h / 2 + 5, list[i].label, 14, TEXT, Weight::Regular, std::max(1, r.w - 8));
            x += r.w;
            if (i + 1 < static_cast<int>(list.size())) {
                draw_icon(c, Icon::Chevron, x + 9, a.y + a.h / 2.f, 12);
                x += 18;
            }
        }
    }
    const Rect sr = files_search(w);
    panel(c, sr.x, sr.y, sr.w, sr.h, 5, CONTROL, w.search.active ? ACCENT : BORDER);
    draw_icon(c, Icon::Search, sr.x + 18, sr.y + sr.h / 2.f, 14);
    if (w.search.active)
        draw_edit(c, Rect{sr.x + 26, sr.y, sr.w - 26, sr.h}, w.search, 14);
    else
        c.text(sr.x + 36, sr.y + sr.h / 2 + 5, w.filter.empty() ? "Search " + place_title(w.path) : w.filter, 14,
               w.filter.empty() ? TEXT3 : TEXT, Weight::Regular, sr.w - 46);

    // the navigation pane: the place holding the folder marked (the longest path that matches)
    const int top = files_top(w), bottom = w.y + w.h - FILES_STATUS_H;
    c.fill_rect(w.x + 1, top, FILES_NAV_W - 1, bottom - top, WINDOW_BG);
    c.fill_rect(w.x + FILES_NAV_W - 1, top, 1, bottom - top, BORDER);
    const auto nav = places();
    int current = -1;
    size_t best = 0;
    for (int i = 0; i < static_cast<int>(nav.size()); i++) {
        const std::string &p = nav[i].path;
        if (p.empty()) {
            if (place)
                current = i;
            continue;
        }
        if (w.path.rfind(p, 0) == 0 && (w.path.size() == p.size() || w.path[p.size()] == '/' || p == "/") && p.size() > best)
            current = i, best = p.size();
    }
    const int quick_n = static_cast<int>(quick().size());
    for (int i = 0; i < static_cast<int>(nav.size()); i++) {
        const Rect r = files_nav_item(w, i);
        if (r.y + r.h > bottom - 4)
            break;
        const std::string key = id + "nav" + std::to_string(i);
        if (i == current || (hover == key && drop_ok))
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, SELECTED);
        else if (hover == key)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
        if (i == current)
            c.fill_round_rect(r.x, r.y + 8, 3, r.h - 16, 2, ACCENT);
        draw_icon(c, nav[i].icon, r.x + 24, r.y + r.h / 2.f, 18);
        c.text(r.x + 44, r.y + r.h / 2 + 5, nav[i].name, 14, TEXT, Weight::Regular, r.w - 52);
        if (i == quick_n || i == quick_n + 1)  // (between Quick access, the Recycle Bin and the drives)
            c.fill_rect(r.x + 10, r.y + r.h + NAV_GAP / 2, r.w - 20, 1, BORDER);
    }

    // the list's header: its columns, the one it is sorted by with an arrow
    const Rect hd = files_header(w);
    c.fill_rect(hd.x, hd.y, hd.w, hd.h, CONTENT_BG);
    const char *const titles[] = {"Name", bin ? "Original location" : place ? "Type" : "Date modified", place ? "Free space" : bin ? "Date modified" : "Type",
                                  place ? "" : "Size"};
    for (int i = 0; i < 4; i++) {
        const int x = files_column_x(w, i), next = i < 3 ? files_column_x(w, i + 1) : hd.x + hd.w;
        if (!place && hover == id + "col" + std::to_string(i))
            c.fill_rect(x - 10, hd.y + 2, next - x, hd.h - 4, HOVER);
        if (i > 0)
            c.fill_rect(x - 10, hd.y + 8, 1, hd.h - 16, BORDER);
        c.text(x, hd.y + 21, titles[i], 13, TEXT2);
        if (!place && !bin && w.sort_by == i) {  // a small arrow, up for A to Z
            const float tx = x + c.text_width(titles[i], 13) + 12, ty = hd.y + hd.h / 2.f, d = w.sort_down ? 3.f : -3.f;
            c.line(tx - 4, ty - d, tx, ty + d, 1.4f, TEXT3);
            c.line(tx, ty + d, tx + 4, ty - d, 1.4f, TEXT3);
        }
    }
    c.fill_rect(hd.x + 8, hd.y + hd.h - 1, hd.w - 16, 1, BORDER);

    // the rows
    const Rect list = files_list(w);
    c.fill_rect(list.x, list.y, list.w, list.h, CONTENT_BG);
    const int visible = files_rows(w);
    clamp_scroll(w, n, visible);
    const int first = static_cast<int>(w.scroll);
    if (!n) {
        const char *why = !w.filter.empty() ? "No items match your search."
                        : bin ? "The Recycle Bin is empty."
                        : place ? ""
                        : access(w.path.c_str(), R_OK | X_OK) != 0 ? "This folder can't be opened: the PS4 doesn't let the app read it."
                        : "This folder is empty.";
        c.text_centered(list.x + list.w / 2, list.y + 60, why, 15, TEXT3);
    }
    const bool checks = any;
    for (int i = first; i < n && i < first + visible; i++) {
        const Entry &e = w.entries[i];
        const int ry = list.y + (i - first) * ROW_H;
        const std::string row_key = id + "row" + std::to_string(i), check_key = id + "check" + std::to_string(i);
        const bool chosen = w.chosen.count(e.path) > 0, hot = hover == row_key || hover == check_key;
        const bool target = drop_ok && e.dir && drop == e.path && hot;
        if (chosen || target)
            c.fill_round_rect(list.x + 6, ry + 1, list.w - 14, ROW_H - 2, 5, SELECTED);
        else if (hot)
            c.fill_round_rect(list.x + 6, ry + 1, list.w - 14, ROW_H - 2, 5, HOVER);
        if (i == w.cursor && !chosen && hwkeyboard_connected()) {  // the keyboard's place, outlined
            c.fill_rect(list.x + 8, ry + 2, list.w - 18, 1, TEXT3);
            c.fill_rect(list.x + 8, ry + ROW_H - 3, list.w - 18, 1, TEXT3);
        }
        // the check box (Windows' item check boxes): on the row under the pointer, and on all once one is chosen
        if (chosen || hot || checks) {
            const int bx = list.x + CHECK_X, by = ry + ROW_H / 2 - 9;
            if (chosen) {
                c.fill_round_rect(bx, by, 18, 18, 4, ACCENT);
                draw_icon(c, Icon::Check, bx + 9.f, by + 9.f, 14);
            } else {
                c.fill_round_rect(bx, by, 18, 18, 4, TEXT3);
                c.fill_round_rect(bx + 1, by + 1, 16, 16, 3, CONTENT_BG);
            }
        }
        const std::string source = icon_source(e.path, e.name, e.dir);
        const Image *icon = source.empty() ? nullptr : program_icon(source, 24);
        if (icon)
            c.blit(*icon, list.x + 46, ry + ROW_H / 2 - 12);
        else
            draw_icon(c, e.icon, list.x + 58, ry + ROW_H / 2.f, 22);
        // (a cut entry is shown faded until it is pasted)
        const bool cut = clipboard.cut && std::find(clipboard.paths.begin(), clipboard.paths.end(), e.path) != clipboard.paths.end();
        if (cut)
            c.fill_rect(list.x + 44, ry + 5, 28, ROW_H - 10, Color{CONTENT_BG.r, CONTENT_BG.g, CONTENT_BG.b, 0x90});
        const int nx = list.x + 78, col1 = files_column_x(w, 1), col2 = files_column_x(w, 2), col3 = files_column_x(w, 3);
        if (w.rename.active && w.rename_path == e.path) {
            const Rect box{nx - 6, ry + 3, col1 - nx - 4, ROW_H - 6};
            panel(c, box.x, box.y, box.w, box.h, 4, CONTROL, ACCENT);
            draw_edit(c, box, w.rename, 15);
        } else {
            c.text(nx, ry + 22, e.name, 15, cut ? TEXT3 : TEXT, Weight::Regular, col1 - nx - 14);
        }
        if (place) {
            c.text(col1, ry + 22, type_text(e), 14, TEXT2, Weight::Regular, col2 - col1 - 14);
            c.text(col2, ry + 22, e.note, 14, TEXT2, Weight::Regular, list.x + list.w - col2 - 16);
            continue;
        }
        c.text(col1, ry + 22, bin ? shown_path(folder_of(e.note)) : date_text(e.modified), 14, TEXT2, Weight::Regular, col2 - col1 - 14);
        c.text(col2, ry + 22, bin ? date_text(e.modified) : type_text(e), 14, TEXT2, Weight::Regular, col3 - col2 - 14);
        if (!e.dir) {  // (sizes to the right, as Windows')
            const std::string size = size_text(e.size);
            c.text(list.x + list.w - 22 - c.text_width(size, 14), ry + 22, size, 14, TEXT2);
        }
    }
    // a selection rectangle being drawn
    if (w.banding) {
        const Input &in = last_input;
        const float y0 = list.y + (w.band_y - w.scroll) * ROW_H;
        const int x0 = static_cast<int>(std::clamp(std::min(w.band_x, in.x), static_cast<float>(list.x), static_cast<float>(list.x + list.w)));
        const int x1 = static_cast<int>(std::clamp(std::max(w.band_x, in.x), static_cast<float>(list.x), static_cast<float>(list.x + list.w)));
        const int y_0 = static_cast<int>(std::clamp(std::min(y0, in.y), static_cast<float>(list.y), static_cast<float>(list.y + list.h)));
        const int y_1 = static_cast<int>(std::clamp(std::max(y0, in.y), static_cast<float>(list.y), static_cast<float>(list.y + list.h)));
        if (x1 - x0 > 3 && y_1 - y_0 > 3) {
            c.fill_rect(x0, y_0, x1 - x0, y_1 - y_0, Color{ACCENT.r, ACCENT.g, ACCENT.b, 0x30});
            c.fill_rect(x0, y_0, x1 - x0, 1, ACCENT);
            c.fill_rect(x0, y_1 - 1, x1 - x0, 1, ACCENT);
            c.fill_rect(x0, y_0, 1, y_1 - y_0, ACCENT);
            c.fill_rect(x1 - 1, y_0, 1, y_1 - y_0, ACCENT);
        }
    }
    // a drop into the folder itself: the list outlined
    if (drop_ok && drop == w.path && hover.rfind(id, 0) == 0) {
        c.fill_rect(list.x + 2, list.y, list.w - 4, 2, ACCENT);
        c.fill_rect(list.x + 2, list.y + list.h - 2, list.w - 4, 2, ACCENT);
        c.fill_rect(list.x + 2, list.y, 2, list.h, ACCENT);
        c.fill_rect(list.x + list.w - 4, list.y, 2, list.h, ACCENT);
    }
    // the scroll bar
    if (n > visible) {
        const float total = static_cast<float>(n);
        const int bh = std::max(30, static_cast<int>(list.h * visible / total));
        const int by = list.y + static_cast<int>((list.h - bh) * (w.scroll / (total - visible)));
        c.fill_round_rect(list.x + list.w - 8, by, 4, bh, 2, SCROLLBAR);
    }

    // the status bar: how many, what's chosen, the drive's room
    const int sy = w.y + w.h - FILES_STATUS_H;
    c.fill_rect(w.x + 1, sy, w.w - 2, FILES_STATUS_H - 1, WINDOW_BG);
    c.fill_rect(w.x + 1, sy, w.w - 2, 1, BORDER);
    std::string status = std::to_string(n) + (n == 1 ? " item" : " items");
    if (any) {
        long long bytes = 0;
        bool files_only = true;
        for (const Entry &e : w.entries)
            if (w.chosen.count(e.path)) {
                if (e.dir)
                    files_only = false;
                else
                    bytes += std::max(0ll, e.size);
            }
        status += "      " + std::to_string(w.chosen.size()) + (w.chosen.size() == 1 ? " item selected" : " items selected") +
                  (files_only && bytes ? "  " + size_text(bytes) : std::string());
    }
    c.text(w.x + 16, sy + 19, status, 13, TEXT2);
    if (!place) {
        const std::string room = space_note(w.path);
        c.text(w.x + w.w - 16 - c.text_width(room, 13), sy + 19, room, 13, TEXT2);
    }
}

void draw_terminal(Canvas &c, Window &w) {
    c.fill_rect(w.x + 1, w.y + TITLE_H, w.w - 2, w.h - TITLE_H - 1, rgb(0x0c0c0c));
    std::lock_guard lock(program_lock);
    // what runs, and how it went
    std::string head;
    Color head_col = rgb(0xc8c8c8);  // (the terminal is dark in both themes)
    if (!program_status.empty()) {
        head = "Windows: " + program_status;
        head_col = rgb(0x4cc2ff);
    } else if (!programs_running.empty()) {
        head = "Running:";
        for (const auto &[pid, name] : programs_running)
            head += " " + name + (pid < 0 ? " (starting)" : " (" + std::to_string(pid) + ")");
        head_col = rgb(0x4cc2ff);
    } else if (!last_ended.empty()) {
        head = last_ended;
        head_col = last_ended_code == 0 ? rgb(0x6ccb5f) : rgb(0xff99a4);
    } else {
        head = "No program is running. Open one from Files or the Start menu.";
    }
    c.text(w.x + 18, w.y + TITLE_H + 28, head, 15, head_col, Weight::Bold, w.w - 36);
    c.fill_rect(w.x + 12, w.y + TITLE_H + 42, w.w - 24, 1, rgb(0x333333));
    const int line_h = 22, top = w.y + TITLE_H + 52;
    const int visible = std::max(1, (w.h - TITLE_H - 60) / line_h);
    std::vector<std::string> lines(program_lines.begin(), program_lines.end());
    if (!program_partial.empty())
        lines.push_back(program_partial);
    // scroll: lines up from the bottom (0 follows the output)
    const int count = static_cast<int>(lines.size());
    w.scroll = std::clamp(w.scroll, 0.f, static_cast<float>(std::max(0, count - visible)));
    const int last = count - static_cast<int>(w.scroll);
    const int first = std::max(0, last - visible);
    for (int i = first; i < last; i++)
        c.text(w.x + 18, top + (i - first + 1) * line_h - 6, lines[i], 15, rgb(0xcccccc), Weight::Regular, w.w - 36);
}

// a two-or-three-way choice (Dark | Light), the chosen one in the accent colour
void draw_segments(Canvas &c, const Rect &card, const char *const *labels, int n, int width, int chosen, const std::string &key) {
    for (int i = 0; i < n; i++) {
        const Rect r = segment(card, i, n, width);
        const bool on = i == chosen, hot = hover == key + std::to_string(i);
        panel(c, r.x, r.y, r.w, r.h, 5, on ? (hot ? ACCENT_HOT : ACCENT) : (hot ? BUTTON_HOT : BUTTON), on ? ACCENT_BORDER : BUTTON_BORDER);
        c.text_centered(r.x + r.w / 2, r.y + 24, labels[i], 15, on ? ACCENT_TEXT : TEXT);
    }
}

void draw_switch(Canvas &c, const Rect &r, bool on) {
    const int sx = r.x + r.w - 84, sy = r.y + r.h / 2 - 12;
    if (on) {
        c.fill_round_rect(sx, sy, 48, 24, 12, ACCENT);
        c.fill_circle(sx + 36, sy + 12, 7, ACCENT_TEXT);
    } else {
        c.fill_round_rect(sx, sy, 48, 24, 12, TEXT2);
        c.fill_round_rect(sx + 1, sy + 1, 46, 22, 11, CARD);
        c.fill_circle(sx + 12, sy + 12, 6, TEXT2);
    }
    c.text(sx - 40, r.y + r.h / 2 + 6, on ? "On" : "Off", 15, TEXT2);
}

void draw_system_page(Canvas &c, const Window &w);   // (below)
void draw_devices_page(Canvas &c, const Window &w);
void draw_apps_page(Canvas &c, const Window &w);

void draw_settings(Canvas &c, Window &w) {
    const std::string id = "win:" + std::to_string(w.id) + ":";
    // the pages, on the left
    c.fill_rect(w.x + 1, w.y + TITLE_H, SET_NAV_W, w.h - TITLE_H - 1, WINDOW_BG);
    draw_icon(c, Icon::User, w.x + 40, w.y + TITLE_H + 34, 36);
    c.text(w.x + 70, w.y + TITLE_H + 32, "PS4 user", 16, TEXT, Weight::Bold);
    c.text(w.x + 70, w.y + TITLE_H + 52, "WinePS4 " WINEPS4_VERSION, 13, TEXT3);
    const Icon page_icons[] = {Icon::Computer, Icon::Keyboard, Icon::Brush, Icon::Apps, Icon::Settings};
    for (int i = 0; i < static_cast<int>(std::size(SETTINGS_PAGES)); i++) {
        const Rect r = settings_page_rect(w, i);
        if (w.page == i)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, SELECTED), c.fill_round_rect(r.x, r.y + 11, 3, r.h - 22, 2, ACCENT);
        else if (hover == id + "page" + std::to_string(i))
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
        draw_icon(c, page_icons[i], r.x + 24, r.y + r.h / 2.f, 22);
        c.text(r.x + 46, r.y + 27, SETTINGS_PAGES[i], 15, TEXT);
    }
    // the page
    c.fill_rect(w.x + SET_NAV_W + 1, w.y + TITLE_H, w.w - SET_NAV_W - 2, w.h - TITLE_H - 1, CONTENT_BG);
    const Rect a = settings_area(w);
    c.text(a.x, a.y + 34, SETTINGS_PAGES[w.page], 26, TEXT, Weight::Bold);
    if (w.page == PAGE_SYSTEM) {
        draw_system_page(c, w);
    } else if (w.page == PAGE_DEVICES) {
        draw_devices_page(c, w);
    } else if (w.page == PAGE_APPS) {
        draw_apps_page(c, w);
    } else if (w.page == PAGE_PERSONALIZE) {
        const Rect tc = theme_card(w), bc = bg_card(w);
        panel(c, tc.x, tc.y, tc.w, tc.h, 6, CARD, CARD_BORDER);
        c.text(tc.x + 22, tc.y + 32, "Theme", 16, TEXT);
        c.text(tc.x + 22, tc.y + 56, "Dark or light windows, menus and taskbar", 14, TEXT3);
        const char *const themes[] = {"Dark", "Light"};
        draw_segments(c, tc, themes, 2, 116, light_theme ? 1 : 0, id + "theme");
        panel(c, bc.x, bc.y, bc.w, bc.h, 6, CARD, CARD_BORDER);
        c.text(bc.x + 22, bc.y + 32, "Background", 16, TEXT);
        c.text(bc.x + 22, bc.y + 56, "A picture (any of yours too), or a solid color", 14, TEXT3);
        const char *const tabs[] = {"Picture", "Solid color"};
        draw_segments(c, bc, tabs, 2, 140, w.bg_tab, id + "bgtab");
        if (w.bg_tab == 0) {
            const auto tiles = settings_tiles();
            for (int i = 0; i < static_cast<int>(tiles.size()); i++) {
                const Rect r = tile_rect(w, i);
                const bool chosen = tile_selected(tiles[i].key), hot = hover == id + "tile" + std::to_string(i);
                if (chosen || hot)
                    c.fill_round_rect(r.x - 4, r.y - 4, r.w + 8, r.h + 8, 8, chosen ? ACCENT : HOVER);
                if (tiles[i].key == "browse") {
                    panel(c, r.x, r.y, r.w, r.h, 5, CARD, CARD_BORDER);
                    draw_icon(c, Icon::Folder, r.x + r.w / 2.f, r.y + r.h / 2.f, 44);
                } else {
                    c.draw_image(tile_image(tiles[i].key), r.x, r.y);
                }
                c.text(r.x, r.y + r.h + 20, tiles[i].label, 14, chosen ? TEXT : TEXT2, Weight::Regular, r.w);
            }
        } else {
            for (int i = 0; i < static_cast<int>(std::size(SWATCHES)); i++) {
                const Rect r = swatch_rect(w, i);
                const bool chosen = background.kind == BgKind::Color && background.color == SWATCHES[i];
                if (chosen || hover == id + "swatch" + std::to_string(i))
                    c.fill_round_rect(r.x - 4, r.y - 4, r.w + 8, r.h + 8, 10, chosen ? ACCENT : HOVER);
                c.fill_round_rect(r.x, r.y, r.w, r.h, 7, rgb(SWATCHES[i]));
            }
            const Rect cr = custom_color_rect(w);
            const bool hot = hover == id + "customcolor";
            panel(c, cr.x, cr.y, cr.w, cr.h, 5, hot ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
            c.text_centered(cr.x + cr.w / 2, cr.y + 26, "Custom color...", 15, TEXT);
            if (background.kind == BgKind::Color) {
                char hex[24];
                std::snprintf(hex, sizeof hex, "Now: #%06X", background.color & 0xffffff);
                c.fill_round_rect(cr.x + cr.w + 24, cr.y + 4, 32, 32, 6, rgb(background.color & 0xffffff));
                c.text(cr.x + cr.w + 68, cr.y + 26, hex, 15, TEXT2);
            }
        }
    } else if (w.page == PAGE_DIAGNOSTICS) {
        const int n = static_cast<int>(std::size(TOGGLES));
        const int cw = (a.w - 20 * (TOGGLE_COLUMNS - 1)) / TOGGLE_COLUMNS, text_w = cw - 44;
        const int top = a.y + 64, bottom = a.y + a.h;
        const char *const note = "The switches go to /data/WinePS4/env.txt and apply the next time a program starts. "
                                 "Logs: /data/WinePS4/wine.log, crash.log, hang.log.";
        {  // (v01.36) every profiler and log that runs while programs do, off with one press
            const Rect br = diag_off_rect(w);
            panel(c, br.x, br.y, br.w, br.h, 5, hover == id + "diagoff" ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
            c.text_centered(br.x + br.w / 2, br.y + 26, "Profilers and logs off", 15, TEXT);
        }
        // each row's height: its longer description's lines
        int row_h[TOGGLE_ROWS];
        for (int r = 0; r < TOGGLE_ROWS; r++) {
            int lines = 1;
            for (int k = 0; k < TOGGLE_COLUMNS; k++) {
                const int i = r * TOGGLE_COLUMNS + k;
                if (i < n)
                    lines = std::max(lines, c.wrapped_lines(TOGGLES[i].detail, 13, text_w));
            }
            row_h[r] = TOGGLE_TITLE_H + lines * TOGGLE_LINE_H + TOGGLE_PAD;
        }
        const int note_h = 60;
        // the furthest first row that still fills the page down to the note
        int scroll_max = 0, below = note_h;
        for (int r = TOGGLE_ROWS - 1; r >= 0; r--) {
            below += row_h[r] + TOGGLE_GAP;
            if (below > bottom - top) {
                scroll_max = r + 1;
                break;
            }
        }
        const int first = std::clamp(static_cast<int>(w.scroll), 0, scroll_max);
        w.scroll = static_cast<float>(first);  // (kept within the page: scrolling back is at once)
        for (Rect &r : toggle_drawn)
            r = Rect{0, 0, 0, 0};
        int y = top, last_row = first - 1;
        for (int r = first; r < TOGGLE_ROWS && y + row_h[r] <= bottom; r++) {
            for (int k = 0; k < TOGGLE_COLUMNS; k++) {
                const int i = r * TOGGLE_COLUMNS + k;
                if (i >= n)
                    break;
                const Rect rc{a.x + k * (cw + 20), y, cw, row_h[r]};
                toggle_drawn[i] = rc;
                panel(c, rc.x, rc.y, rc.w, rc.h, 6, hover == id + "toggle" + std::to_string(i) ? CARD_HOT : CARD, CARD_BORDER);
                c.text(rc.x + 22, rc.y + 32, TOGGLES[i].title, 16, TEXT, Weight::Regular, rc.w - 150);
                c.text_wrapped(rc.x + 22, rc.y + TOGGLE_TITLE_H + 12, TOGGLES[i].detail, 13, TEXT3, text_w, TOGGLE_LINE_H);
                draw_switch(c, Rect{rc.x, rc.y, rc.w, TOGGLE_TITLE_H}, toggle_on(TOGGLES[i]));
            }
            y += row_h[r] + TOGGLE_GAP;
            last_row = r;
        }
        if (last_row == TOGGLE_ROWS - 1 && y + note_h <= bottom + TOGGLE_GAP)
            c.text_wrapped(a.x, y + 16, note, 14, TEXT3, a.w, 22);
        if (scroll_max > 0) {
            // the scroll bar, at the page's right edge, and a hint while more is below
            const int h = bottom - top - 8;
            const int bh = std::max(40, h * (last_row - first + 1) / TOGGLE_ROWS);
            const int by = top + (h - bh) * first / scroll_max;
            c.fill_round_rect(a.x + a.w + 10, top, 6, h, 3, CARD);
            c.fill_round_rect(a.x + a.w + 10, by, 6, bh, 3, TEXT3);
            if (first < scroll_max) {  // (left of the button: it was drawn over it)
                const char *const hint = "More below: D-pad, right stick or wheel";
                c.text(diag_off_rect(w).x - 16 - c.text_width(hint, 13), a.y + 32, hint, 13, TEXT3);
            }
        }
    }
}

// a bar of how full something is (memory, storage): used of total
void usage_bar(Canvas &c, int x, int y, int w, double used, double total) {
    c.fill_round_rect(x, y, w, 8, 4, TRACK);
    if (total > 0)
        c.fill_round_rect(x, y, std::max(8, static_cast<int>(w * std::clamp(used / total, 0.0, 1.0))), 8, 4, ACCENT);
}

std::string gib_text(double bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f GB", bytes / (1024.0 * 1024 * 1024));
    return text;
}

// The console, its CPU's clock (measured) and whether a Pro runs the app in its own mode (v01.52: the package
// no longer asks for it; its Boost Mode, a setting of the PS4's, gives the faster CPU)
std::string console_text() {
    const unsigned mhz = ps4_kit_cpu_mhz();
    char clock[32];
    std::snprintf(clock, sizeof clock, "CPU at %.1f GHz", mhz / 1000.0);
    if (sceKernelIsNeoMode() == 1)
        return std::string("PlayStation 4 Pro, in its own (NEO) mode: ") + clock;
    if (sceKernelHasNeoMode() == 1)
        return std::string("PlayStation 4 Pro: ") + clock +
               (mhz >= 1900 ? " (Boost Mode)" : ". Boost Mode in the PS4's Settings > System makes it faster");
    return std::string("PlayStation 4: ") + clock;
}

// (v01.58) WinePS4's updates: what is known, the download's progress, what is new or what went wrong
void draw_updates_card(Canvas &c, const Window &w) {
    const std::string id = "win:" + std::to_string(w.id) + ":";
    const UpdateStatus s = updates_status();
    const Rect r = updates_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    c.text(r.x + 22, r.y + 32, "Updates", 16, TEXT);
    char clock[24] = "";
    if (s.checked > 0) {
        const std::time_t t = static_cast<std::time_t>(s.checked), now = std::time(nullptr);
        std::tm local{}, today{};
        localtime_r(&t, &local);
        localtime_r(&now, &today);
        const bool same_day = local.tm_yday == today.tm_yday && local.tm_year == today.tm_year;
        std::strftime(clock, sizeof clock, same_day ? "%H:%M" : "%d/%m/%Y %H:%M", &local);
    }
    c.text(r.x + 22, r.y + 56, update_text(s, update_version(), clock), 14, TEXT3, Weight::Regular, r.w - 370);
    const bool second = s.can_stop || s.can_download;
    const char *const labels[] = {"Check now", s.can_stop ? "Stop" : "Download now"};
    for (int i = 0; i < (second ? 2 : 1); i++) {
        const Rect b = updates_button(w, i);
        const bool live = i || !s.checking;
        panel(c, b.x, b.y, b.w, b.h, 5, live && hover == id + "updbtn" + std::to_string(i) ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
        c.text_centered(b.x + b.w / 2, b.y + 24, labels[i], 15, live ? TEXT : TEXT3);
    }
    if (s.done > 0 && s.step != UpdateStep::Ready)
        usage_bar(c, r.x + 22, r.y + 72, r.w - 44, static_cast<double>(s.done), static_cast<double>(s.total));
    if (!s.error.empty()) {
        c.text(r.x + 22, r.y + 102, s.error, 13, TEXT2, Weight::Regular, r.w - 44);
    } else {
        for (size_t i = 0; i < s.notes.size() && i < 2; i++)
            c.text(r.x + 22, r.y + 98 + static_cast<int>(i) * 19, (i ? "" : "What's new: ") + s.notes[i], 13, TEXT3, Weight::Regular, r.w - 44);
    }
    const char *const switches[] = {"Check for updates", "Download them by itself"};
    for (int i = 0; i < 2; i++) {
        const Rect b = updates_switch(w, i);
        c.text(b.x + 22, b.y + 24, switches[i], 15, hover == id + "updsw" + std::to_string(i) ? TEXT : TEXT2);
        draw_switch(c, b, update_switch[i]);
    }
}

// System: this console as Windows sees it, its memory and storage, and WinePS4
void draw_system_page(Canvas &c, const Window &w) {
    const Rect a = settings_area(w);
    const char *name = std::getenv("WINEPS4_HOSTNAME");
    Rect r = card_at(w, 56, 96);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    draw_icon(c, Icon::Computer, r.x + 48, r.y + r.h / 2.f, 48);
    c.text(r.x + 92, r.y + 38, name ? name : "PS4", 22, TEXT, Weight::Bold);
    c.text(r.x + 92, r.y + 66, console_text(), 14, TEXT3);
    // memory (the direct memory programs get) and the PS4's storage (/data: the C: drive is in it)
    struct statvfs fs{};
    const double disk_total = statvfs("/data", &fs) == 0 ? static_cast<double>(fs.f_blocks) * fs.f_frsize : 0;
    const double disk_free = disk_total > 0 ? static_cast<double>(fs.f_bavail) * fs.f_frsize : 0;
    const double mem_total = static_cast<double>(memory_total), mem_used = mem_total - std::min<double>(memory_free, mem_total);
    const struct {
        const char *title;
        double used, total;
    } meters[] = {{"Memory for Windows programs", mem_used, mem_total}, {"Storage (/data)", disk_total - disk_free, disk_total}};
    for (int i = 0; i < 2; i++) {
        r = meter_card(w, i);
        panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
        c.text(r.x + 22, r.y + 32, meters[i].title, 16, TEXT);
        const std::string figures = gib_text(meters[i].used) + " used of " + gib_text(meters[i].total);
        c.text(r.x + r.w - 22 - c.text_width(figures, 14), r.y + 32, figures, 14, TEXT2);
        usage_bar(c, r.x + 22, r.y + 54, r.w - 44, meters[i].used, meters[i].total);
    }
    // the screen's area: for a TV that cuts the picture's edges (#20)
    const std::string id = "win:" + std::to_string(w.id) + ":";
    r = display_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    c.text(r.x + 22, r.y + 32, "Screen area", 16, TEXT);
    c.text(r.x + 22, r.y + 56, "1920 x 1080, 60 Hz, made smaller when the TV cuts its edges (PS4's: Settings > Sound and Screen)", 14,
           TEXT3, Weight::Regular, r.w - 540);
    const char *const areas[] = {"PS4's", "100%", "95%", "90%", "85%"};
    const int area_choice = display_area_auto ? 0 : display_area >= 100 ? 1 : display_area >= 95 ? 2 : display_area >= 90 ? 3 : 4;
    draw_segments(c, r, areas, 5, 96, area_choice, id + "area");
    // (v01.19) what WinePS4 shows when it starts
    r = start_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    c.text(r.x + 22, r.y + 32, "Start screen", 16, TEXT);
    c.text(r.x + 22, r.y + 56, "What WinePS4 shows when it starts: this desktop, or the Library of your games", 14, TEXT3,
           Weight::Regular, r.w - 340);
    const char *const starts[] = {"Desktop", "Library"};
    draw_segments(c, r, starts, 2, 130, lib.start ? 1 : 0, id + "startscreen");
    // removing WinePS4's files (#10, #11)
    r = remove_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    c.text(r.x + 22, r.y + 32, "Remove WinePS4's files", 16, TEXT);
    c.text(r.x + 22, r.y + 56, "Deletes /data/WinePS4 (the C: drive, programs, settings) before you delete the app", 14, TEXT3,
           Weight::Regular, r.w - 240);
    const Rect rb = remove_button(w);
    panel(c, rb.x, rb.y, rb.w, rb.h, 5, hover == id + "removeall" ? rgb(0xe0453a) : CLOSE_RED, rgb(0xa32317));
    c.text_centered(rb.x + rb.w / 2, rb.y + 24, "Remove...", 15, rgb(0xffffff));
    // (v01.31) the quick menu's buttons
    r = quick_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, quick_set.active ? CARD_HOT : CARD, quick_set.active ? ACCENT : CARD_BORDER);
    c.text(r.x + 22, r.y + 32, quick_set.active ? "Quick menu: hold the buttons you want together for 2 seconds" : "Quick menu", 16, TEXT,
           Weight::Regular, r.w - 440);
    std::string about;
    if (quick_set.active)
        about = quick_set.wait_release ? (quick_set.note.empty() ? "Let go of every button first" : quick_set.note)
              : quick_set.buttons    ? input_buttons_name(quick_set.buttons) + "..."
                                     : "Two buttons or more (not L1+L2+R1+R2 nor OPTIONS+touch pad); one alone cancels";
    else
        about = quick_buttons ? input_buttons_name(quick_buttons) + " opens it, in games too: quit the game, the controller, the keyboard"
                              : "Off: no buttons open it";
    c.text(r.x + 22, r.y + 56, about, 14, TEXT3, Weight::Regular, r.w - 440);
    const char *const quick_labels[] = {"Change", "Default", "Off"};
    for (int i = 0; i < 3; i++) {
        const Rect b = quick_button(w, i);
        panel(c, b.x, b.y, b.w, b.h, 5, hover == id + "quickbtn" + std::to_string(i) ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
        c.text_centered(b.x + b.w / 2, b.y + 24, quick_labels[i], 15, TEXT);
    }
    draw_updates_card(c, w);
    int y = a.y + 838;
    const char *const lines[] = {
        "WinePS4 " WINEPS4_VERSION ": Windows programs on the PS4. Wine 11.0 (64-bit and 32-bit), wineserver in the app,",
        "each program a process of its own, Windows' memory in the PS4's direct memory.",
        "Wine (LGPL 2.1), FFmpeg (LGPL 2.1), stb (public domain), Roboto (SIL OFL), Mozilla's root certificates (MPL 2.0).",
        "Data: /data/WinePS4 (the Windows C: drive is /data/WinePS4/prefix/drive_c).",
    };
    for (const char *line : lines) {
        c.text(a.x, y, line, 14, TEXT3, Weight::Regular, a.w);
        y += 24;
    }
}

// Bluetooth & devices: the mouse's speed, the keyboard, the controller
void draw_devices_page(Canvas &c, const Window &w) {
    const std::string id = "win:" + std::to_string(w.id) + ":";
    const Input &in = last_input;
    // a slider of 1-20 between its - and + buttons
    const auto slider = [&](const Rect &r, const std::string &key, int value) {
        for (int i = 0; i < 2; i++) {
            const Rect b = slider_button(r, i);
            panel(c, b.x, b.y, b.w, b.h, 5, hover == id + key + std::to_string(i) ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
            c.line(b.x + 13, b.y + b.h / 2.f, b.x + 27, b.y + b.h / 2.f, 2.f, TEXT);
            if (i)
                c.line(b.x + 20, b.y + 11, b.x + 20, b.y + 25, 2.f, TEXT);
        }
        const Rect lo = slider_button(r, 0), hi = slider_button(r, 1);
        const int bx = lo.x + lo.w + 16, bw = hi.x - 16 - bx;
        c.fill_round_rect(bx, lo.y + 15, bw, 6, 3, TRACK);
        c.fill_round_rect(bx, lo.y + 15, bw * value / 20, 6, 3, ACCENT);
        c.fill_circle(bx + bw * value / 20.f, lo.y + 18, 9, ACCENT);
        c.text_centered(bx + bw / 2, lo.y - 4, std::to_string(value), 13, TEXT2);
    };
    Rect r = mouse_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    draw_icon(c, Icon::Mouse, r.x + 34, r.y + r.h / 2.f, 30);
    c.text(r.x + 64, r.y + 34, "Mouse speed", 16, TEXT);
    c.text(r.x + 64, r.y + 58, in.mouse ? "A mouse is connected (also games' mouse look)" : "No mouse connected", 14, TEXT3,
           Weight::Regular, r.w - 470);
    slider(r, "speed", pointer_speed);

    r = stick_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    draw_icon(c, Icon::Pad, r.x + 34, r.y + r.h / 2.f, 30);
    c.text(r.x + 64, r.y + 34, "Left stick and touch pad speed", 16, TEXT);
    c.text(r.x + 64, r.y + 58, "How fast the controller moves the pointer", 14, TEXT3, Weight::Regular, r.w - 470);
    slider(r, "stick", stick_speed);

    r = size_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    c.text(r.x + 22, r.y + 32, "Pointer size", 16, TEXT);
    c.text(r.x + 22, r.y + 54, "The desktop's pointer (programs' own cursors keep theirs)", 14, TEXT3, Weight::Regular, r.w - 520);
    const char *const sizes[] = {"Small", "Medium", "Large", "Extra large"};
    draw_segments(c, r, sizes, 4, 120, pointer_size, id + "psize");

    r = keyboard_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    draw_icon(c, Icon::Keyboard, r.x + 34, r.y + 38, 30);
    c.text(r.x + 64, r.y + 34, hwkeyboard_connected() ? "A keyboard is connected" : "Keyboard", 16, TEXT);
    c.text_wrapped(r.x + 64, r.y + 62,
                   "A USB keyboard plugged into the PS4 types straight into the program in front, as on a PC (ENG on the "
                   "taskbar); Alt+Tab switches programs. Without one, Triangle over a program opens the PS4's keyboard.",
                   14, TEXT3, r.w - 88, 20);

    r = autokb_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, hover == id + "autokb" ? CARD_HOT : CARD, CARD_BORDER);
    c.text(r.x + 22, r.y + 30, "Open the PS4's keyboard for a text field clicked", 16, TEXT);
    c.text(r.x + 22, r.y + 54,
           "In programs (Steam's sign-in, Windows' text boxes) and Notepad; not while a USB keyboard is connected.",
           14, TEXT3, Weight::Regular, r.w - 140);
    draw_switch(c, r, auto_keyboard);

    // the controllers: the pointer's, or games' (game mode)
    r = controller_card(w);
    panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
    draw_icon(c, Icon::Pad, r.x + 34, r.y + 40, 32);
    int pads = 0;
    for (const PadState &p : in.pads)
        pads += p.connected ? 1 : 0;
    const std::string who = pads == 0 ? "No controller connected"
                          : pads == 1 ? "Controller connected"
                                      : std::to_string(pads) + " controllers connected (one for each signed-in user)";
    c.text(r.x + 64, r.y + 34, who, 16, TEXT, Weight::Regular, r.w - 520);
    c.text(r.x + 64, r.y + 58, game.on ? (game.keys ? "Now a program's, as keys and the mouse" : "Now a program's, as an Xbox controller")
                                       : "Now the pointer's",
           14, TEXT3, Weight::Regular, r.w - 520);
    const char *const modes[] = {"Automatic", "Pointer", "Programs"};
    draw_segments(c, r, modes, 3, 130, pad_mode == PadMode::Pointer ? 1 : pad_mode == PadMode::Programs ? 2 : 0, id + "padmode");
    const char *const lines[] = {
        "Automatic: a game that reads controllers (XInput, DirectInput) gets them as Xbox controllers while it is in",
        "front; the desktop's windows, Start and Steam keep the pointer. Programs: whichever program is in front.",
        "Hold L1+L2+R1+R2: the controller to the program in front or back (remembered); OPTIONS+touch pad: close it.",
        "A game without controller support gets it as keys: left stick WASD, right stick mouse, R2/L2 clicks,",
        "R1/L1 wheel, Cross Space, Square E, Circle Ctrl, Triangle R, OPTIONS Esc, touch pad Tab, L3 Shift, D-pad 1-4.",
        "Pointer: left stick or touch pad moves it, Cross clicks, Square right-clicks, Triangle keyboard, OPTIONS Start.",
    };
    int y = r.y + 100;
    for (const char *line : lines) {
        c.text(r.x + 22, y, line, 13, TEXT3, Weight::Regular, r.w - 44);
        y += 22;
    }
    const auto programs = pad_programs();
    for (int i = 0; i < static_cast<int>(programs.size()); i++) {
        const Rect row = pad_program_row(w, i);
        c.fill_round_rect(row.x, row.y, row.w, row.h, 4, TRACK);
        c.text(row.x + 12, row.y + 24, programs[i].first + (programs[i].second ? ": gets the controller" : ": keeps the pointer"), 14,
               TEXT, Weight::Regular, row.w - 140);
        const Rect b = pad_program_forget(w, i);
        panel(c, b.x, b.y, b.w, b.h, 5, hover == id + "padforget" + std::to_string(i) ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
        c.text_centered(b.x + b.w / 2, b.y + 22, "Forget", 14, TEXT);
    }
}

// Apps: the Windows programs installed, each with its Uninstall
void draw_apps_page(Canvas &c, const Window &w) {
    const std::string id = "win:" + std::to_string(w.id) + ":";
    const Rect a = settings_area(w);
    const auto &apps = installed_apps();
    // Chromium programs (Steam, Chrome, Edge, Discord, ...) in one process each
    const Rect cr = chromium_card(w);
    panel(c, cr.x, cr.y, cr.w, cr.h, 6, hover == id + "chromium" ? CARD_HOT : CARD, CARD_BORDER);
    draw_icon(c, Icon::Apps, cr.x + 34, cr.y + cr.h / 2.f, 26);
    c.text(cr.x + 66, cr.y + 34, "Chromium programs in one process", 16, TEXT);
    c.text(cr.x + 66, cr.y + 58, "Steam, Chrome, Edge, Discord: the PS4 runs 7 processes for the app, they would take more", 13, TEXT3,
           Weight::Regular, cr.w - 180);
    draw_switch(c, cr, env_get("WINEPS4_CHROMIUM_ONE_PROCESS") != "0");
    // helper programs that would only take processes (Steam's start-up probes, its overlay)
    const Rect rr = rules_card(w);
    panel(c, rr.x, rr.y, rr.w, rr.h, 6, hover == id + "rules" ? CARD_HOT : CARD, CARD_BORDER);
    draw_icon(c, Icon::Gauge, rr.x + 34, rr.y + rr.h / 2.f, 26);
    c.text(rr.x + 66, rr.y + 34, "Leave out helpers that only take processes", 16, TEXT);
    c.text(rr.x + 66, rr.y + 58, "Steam's start-up probes, overlay window, error reporter and hardware updater", 13, TEXT3,
           Weight::Regular, rr.w - 180);
    draw_switch(c, rr, env_get("WINEPS4_PROCESS_RULES") != "0");
    // Windows' background programs and helpers outside the PS4's 7, and any program once 7 run
    const Rect orr = outside_card(w);
    panel(c, orr.x, orr.y, orr.w, orr.h, 6, hover == id + "outside" ? CARD_HOT : CARD, CARD_BORDER);
    draw_icon(c, Icon::Program, orr.x + 34, orr.y + orr.h / 2.f, 26);
    c.text(orr.x + 66, orr.y + 34, "More than 7 processes (test)", 16, TEXT);
    c.text(orr.x + 66, orr.y + 58, "Windows' services and helpers run outside the PS4's 7, which stay for programs and games. "
                                   "Close WinePS4 with Power > Exit", 13, TEXT3, Weight::Regular, orr.w - 180);
    draw_switch(c, orr, env_get("WINEPS4_OUTSIDE") != "0");
    // Direct3D 8-11 through DXVK on the PS4's GPU (Vulkan, RADV), else Wine's own (which has no GPU here)
    const Rect dr = dxvk_card(w);
    panel(c, dr.x, dr.y, dr.w, dr.h, 6, hover == id + "dxvk" ? CARD_HOT : CARD, CARD_BORDER);
    draw_icon(c, Icon::Gauge, dr.x + 34, dr.y + dr.h / 2.f, 26);
    c.text(dr.x + 66, dr.y + 34, "3D games on the PS4's GPU (DXVK)", 16, TEXT);
    c.text(dr.x + 66, dr.y + 58, "Direct3D 8 to 11 through DXVK and Vulkan; off: Wine's own Direct3D, which has no GPU here", 13,
           TEXT3, Weight::Regular, dr.w - 180);
    draw_switch(c, dr, env_get("WINEPS4_DXVK") != "0");
    // the frame counter (#3; v01.56: WinePS4's own, for every program, at once)
    const Rect fr = fps_card(w);
    panel(c, fr.x, fr.y, fr.w, fr.h, 6, CARD, CARD_BORDER);
    draw_icon(c, Icon::Gauge, fr.x + 34, fr.y + fr.h / 2.f, 26);
    c.text(fr.x + 66, fr.y + 34, "Frame counter", 16, TEXT);
    c.text(fr.x + 66, fr.y + 58, "Frames a second and the time of each, of the program in front", 13, TEXT3, Weight::Regular,
           fr.w - 100 - 5 * FPS_SEGMENT_W);
    const char *const corners[] = {"Off", "Top left", "Top right", "Bottom left", "Bottom right"};
    draw_segments(c, fr, corners, 5, FPS_SEGMENT_W, frame_counter ? frame_counter_corner + 1 : 0, id + "fps");
    // (v01.23) Steam games without the Steam client (gbe_fork), games' own settings (the Library's page)
    const Rect nr = nosteam_card(w);
    panel(c, nr.x, nr.y, nr.w, nr.h, 6, hover == id + "nosteam" ? CARD_HOT : CARD, CARD_BORDER);
    draw_icon(c, Icon::Apps, nr.x + 34, nr.y + nr.h / 2.f, 26);
    c.text(nr.x + 66, nr.y + 34, "Steam games without Steam", 16, TEXT);
    c.text(nr.x + 66, nr.y + 58, nosteam_available() ? "Library: Triangle > Start without Steam (gbe_fork)" : "Not in this package (gbe_fork)",
           13, TEXT3, Weight::Regular, nr.w - 170);
    draw_switch(c, nr, nosteam_available() && env_get("WINEPS4_NOSTEAM") != "0");
    const Rect pr = profiles_card(w);
    panel(c, pr.x, pr.y, pr.w, pr.h, 6, hover == id + "profiles" ? CARD_HOT : CARD, CARD_BORDER);
    draw_icon(c, Icon::Gauge, pr.x + 34, pr.y + pr.h / 2.f, 26);
    c.text(pr.x + 66, pr.y + 34, "Per-game settings", 16, TEXT);
    c.text(pr.x + 66, pr.y + 58, "Library: Triangle > Game settings; off: all are left unread", 13, TEXT3, Weight::Regular, pr.w - 170);
    draw_switch(c, pr, env_get("WINEPS4_PROFILES") != "0");
    c.text(a.x, a.y + 642, apps.empty() ? "No Windows programs are installed yet: run an installer (.exe or .msi) from Files."
                                        : "Installed apps (" + std::to_string(apps.size()) + ")",
           15, TEXT2);
    for (int i = 0; i < static_cast<int>(apps.size()); i++) {
        const Rect r = app_row(w, i);
        if (r.y + r.h > w.y + w.h - 10)
            break;
        panel(c, r.x, r.y, r.w, r.h, 6, CARD, CARD_BORDER);
        if (const Image *icon = program_icon(app_icon_path(apps[i]), 32))
            c.blit(*icon, r.x + 18, r.y + r.h / 2 - 16);
        else
            draw_icon(c, Icon::Program, r.x + 34, r.y + r.h / 2.f, 32);
        c.text(r.x + 66, r.y + 27, apps[i].name, 16, TEXT, Weight::Regular, r.w - 230);
        std::string detail = apps[i].publisher;
        if (!apps[i].version.empty())
            detail += (detail.empty() ? "" : "  |  ") + apps[i].version;
        c.text(r.x + 66, r.y + 49, detail, 13, TEXT3, Weight::Regular, r.w - 230);
        const Rect b = app_uninstall(w, i);
        panel(c, b.x, b.y, b.w, b.h, 5, hover == id + "uninstall" + std::to_string(i) ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
        c.text_centered(b.x + b.w / 2, b.y + 24, "Uninstall", 14, TEXT);
    }
}

std::string mib_text(unsigned long long bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MB", bytes / (1024.0 * 1024));
    return text;
}

// a graph of the last minute (0-100 %), as Task Manager's Performance draws it
void draw_graph(Canvas &c, const Rect &r, const float *values, int n, Color line) {
    panel(c, r.x, r.y, r.w, r.h, 4, CONTROL, BORDER);
    for (int g = 1; g < 4; g++)
        c.fill_rect(r.x + 1, r.y + r.h * g / 4, r.w - 2, 1, LINE);
    const Color fill = Color{line.r, line.g, line.b, 0x30};
    for (int i = 0; i < n - 1; i++) {
        const float x0 = r.x + 2 + (r.w - 4) * i / float(n - 1), x1 = r.x + 2 + (r.w - 4) * (i + 1) / float(n - 1);
        const float y0 = r.y + r.h - 2 - (r.h - 4) * values[i] / 100.f, y1 = r.y + r.h - 2 - (r.h - 4) * values[i + 1] / 100.f;
        const int fx = static_cast<int>(x0), fy = static_cast<int>(std::min(y0, y1));
        c.fill_rect(fx, fy, std::max(1, static_cast<int>(x1) - fx), r.y + r.h - 2 - fy, fill);
        c.line(x0, y0, x1, y1, 2.f, line);
    }
}

void draw_taskmgr(Canvas &c, Window &w) {
    const std::string id = "win:" + std::to_string(w.id) + ":";
    // the tabs, on the left
    c.fill_rect(w.x + 1, w.y + TITLE_H, TM_NAV_W, w.h - TITLE_H - 1, WINDOW_BG);
    const Icon tab_icons[] = {Icon::Apps, Icon::Gauge};
    for (int i = 0; i < 2; i++) {
        const Rect r = tm_tab_rect(w, i);
        if (w.tab == i)
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, SELECTED), c.fill_round_rect(r.x, r.y + 11, 3, r.h - 22, 2, ACCENT);
        else if (hover == id + "tmtab" + std::to_string(i))
            c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
        draw_icon(c, tab_icons[i], r.x + 24, r.y + r.h / 2.f, 22);
        c.text(r.x + 46, r.y + 27, TM_TABS[i], 15, TEXT);
    }
    const int x0 = w.x + TM_NAV_W + 1, cw = w.w - TM_NAV_W - 2;
    c.fill_rect(x0, w.y + TITLE_H, cw, w.h - TITLE_H - 1, CONTENT_BG);
    c.text(x0 + 24, w.y + TITLE_H + 46, TM_TABS[w.tab], 22, TEXT, Weight::Bold);
    if (w.tab == 0) {
        // End task, for the process chosen
        const bool can_end = std::any_of(process_views.begin(), process_views.end(), [&](const ProcessView &v) { return v.pid == w.chosen_pid; });
        const Rect e = tm_end_button(w);
        panel(c, e.x, e.y, e.w, e.h, 5, can_end && hover == id + "tmend" ? BUTTON_HOT : BUTTON, BUTTON_BORDER);
        c.text_centered(e.x + e.w / 2, e.y + 25, "End task", 15, can_end ? TEXT : DISABLED);
        const int name_x = x0 + 24, pid_x = x0 + cw - 330, cpu_x = x0 + cw - 220, mem_x = x0 + cw - 120;
        const int hy = tm_rows_top(w) - 14;
        c.text(name_x, hy, "Name", 14, TEXT2);
        c.text(pid_x, hy, "PID", 14, TEXT2);
        c.text(cpu_x, hy, "CPU", 14, TEXT2);
        c.text(mem_x, hy, "Memory", 14, TEXT2);
        c.fill_rect(x0 + 12, hy + 8, cw - 24, 1, BORDER);
        const auto rows = tm_rows();
        for (int i = 0; i < static_cast<int>(rows.size()); i++) {
            const int ry = tm_rows_top(w) + i * TM_ROW_H;
            if (ry + TM_ROW_H > w.y + w.h - 8)
                break;
            const TmRow &row = rows[i];
            if (!row.section.empty()) {
                c.text(name_x, ry + 26, row.section, 14, TEXT2, Weight::Bold);
                continue;
            }
            const int pid = row.view ? row.view->pid : static_cast<int>(getpid());
            if (row.view && w.chosen_pid == pid)
                c.fill_round_rect(x0 + 8, ry + 1, cw - 16, TM_ROW_H - 2, 5, SELECTED);
            else if (row.view && hover == id + "tmrow" + std::to_string(pid))
                c.fill_round_rect(x0 + 8, ry + 1, cw - 16, TM_ROW_H - 2, 5, HOVER);
            const Image *icon = row.view ? program_icon(console_path(row.view->image), 16) : nullptr;
            if (icon)
                c.blit(*icon, name_x + 4, ry + TM_ROW_H / 2 - 8);
            else
                draw_icon(c, row.desktop ? Icon::Logo : row.view->windows_own ? Icon::Settings : Icon::Program, name_x + 12, ry + TM_ROW_H / 2.f, 18);
            const std::string name = row.desktop ? "Desktop and Windows server"
                                     : row.view->outside ? row.view->name + "  (outside the 7)" : row.view->name;
            const float cpu = row.desktop ? desktop_cpu_percent : row.view->cpu_percent;
            const unsigned long long memory = row.desktop ? ps4_vm_backed_bytes() : row.view->memory;
            char cpu_text[16];
            std::snprintf(cpu_text, sizeof cpu_text, "%.1f %%", cpu);
            c.text(name_x + 32, ry + 25, name, 15, TEXT, Weight::Regular, pid_x - name_x - 40);
            c.text(pid_x, ry + 25, std::to_string(pid), 15, TEXT2);
            c.text(cpu_x, ry + 25, cpu_text, 15, cpu >= 50 ? ACCENT : TEXT2);
            c.text(mem_x, ry + 25, mib_text(memory), 15, TEXT2);
        }
    } else {
        // the CPU and memory over the last minute, then the figures
        const int gw = (cw - 72) / 2, gy = w.y + TITLE_H + 110, gh = 220;
        char now[64];
        std::snprintf(now, sizeof now, "CPU  %.0f %%", cpu_history[59]);
        c.text(x0 + 24, gy - 14, now, 16, TEXT, Weight::Bold);
        draw_graph(c, Rect{x0 + 24, gy, gw, gh}, cpu_history, 60, ACCENT);
        const double used = memory_total - std::min(memory_free, memory_total);
        c.text(x0 + 48 + gw, gy - 14, "Memory  " + gib_text(used) + " of " + gib_text(memory_total), 16, TEXT, Weight::Bold);
        draw_graph(c, Rect{x0 + 48 + gw, gy, gw, gh}, memory_history, 60, rgb(0xb36ae2));
        c.text(x0 + 24, gy + gh + 22, "60 seconds", 13, TEXT3);
        const long up = static_cast<long>(now_seconds() - desktop_started);
        char up_text[32];
        std::snprintf(up_text, sizeof up_text, "%ld:%02ld:%02ld", up / 3600, up / 60 % 60, up % 60);
        char speed[48];
        std::snprintf(speed, sizeof speed, "%.2f GHz%s", ps4_kit_cpu_mhz() / 1000.0,
                      sceKernelHasNeoMode() != 1 ? "" : ps4_kit_cpu_mhz() >= 1900 ? " (PS4 Pro, Boost Mode)" : " (PS4 Pro, Boost Mode off)");
        int outside = 0;
        for (const ProcessView &v : process_views)
            outside += v.outside;
        const int local = static_cast<int>(process_views.size()) - outside;
        const std::string lines[][2] = {
            {"Windows processes", std::to_string(local) + " of the PS4's 7" +
                                      (outside ? ", " + std::to_string(outside) + " outside them" : std::string())},
            {"Cores", std::to_string(APP_CORES) + " for apps (AMD Jaguar)"},
            {"CPU speed", speed},
            {"Up time", up_text},
        };
        int y = gy + gh + 64;
        for (const auto &line : lines) {
            c.text(x0 + 24, y, line[0], 14, TEXT3);
            c.text(x0 + 220, y, line[1], 15, TEXT);
            y += 32;
        }
    }
}

void draw_window(Canvas &c, Window &w, bool active) {
    const Image &shadow = shadow_for(w.w, w.h, active);
    c.blit(shadow, w.x - SHADOW, w.y - SHADOW);
    panel(c, w.x, w.y, w.w, w.h, w.maximized ? 0 : RADIUS, WINDOW_BG, active ? BORDER_ACTIVE : BORDER);
    switch (w.kind) {
    case Kind::Files: draw_files(c, w); break;
    case Kind::Terminal: draw_terminal(c, w); break;
    case Kind::Settings: draw_settings(c, w); break;
    case Kind::TaskManager: draw_taskmgr(c, w); break;
    case Kind::Notepad: draw_notepad(c, w); break;
    case Kind::HexEditor: draw_hex(c, w); break;
    }
    draw_caption(c, w, active);
}

void draw_taskbar(Canvas &c) {
    acrylic(c, 0, H - TASKBAR_H, W, TASKBAR_H, 0, TASKBAR_TINT);
    c.fill_rect(0, H - TASKBAR_H, W, 1, LINE);
    Window *top = focused();
    const auto editors = editor_windows();
    const int first_program = TB_FIRST_PROGRAM + static_cast<int>(editors.size());
    for (int i = 0; i < taskbar_count(); i++) {
        const Rect r = taskbar_button(i);
        if (i >= TB_FIRST_PROGRAM && i < first_program) {  // Notepad's or the hex editor's window
            const Window *w = find_window(editors[i - TB_FIRST_PROGRAM]);
            if (!w)
                continue;
            const bool active = w == top && desktop_on_top;
            if (active)
                c.fill_round_rect(r.x + 2, r.y, r.w - 4, r.h, 6, TASK_ACTIVE);
            else if (hover == "edtask:" + std::to_string(w->id))
                c.fill_round_rect(r.x + 2, r.y, r.w - 4, r.h, 6, TASK_HOVER);
            const float cx = r.x + r.w / 2.f, cy = r.y + r.h / 2.f;
            draw_icon(c, window_icon(*w), cx, cy, 26);
            const int lw = active ? 16 : 6;
            c.fill_round_rect(static_cast<int>(cx) - lw / 2, r.y + r.h - 4, lw, 3, 2, active ? ACCENT : TEXT3);
            continue;
        }
        if (i >= first_program) {  // a Windows program's window: its program's icon
            const WinTask &t = program_tasks[i - first_program];
            const bool active = t.active && !t.minimized;
            if (active)
                c.fill_round_rect(r.x + 2, r.y, r.w - 4, r.h, 6, TASK_ACTIVE);
            else if (hover == "wtask:" + std::to_string(t.hwnd))
                c.fill_round_rect(r.x + 2, r.y, r.w - 4, r.h, 6, TASK_HOVER);
            const float cx = r.x + r.w / 2.f, cy = r.y + r.h / 2.f;
            if (const Image *icon = process_icon(t.pid, 24))
                c.blit(*icon, static_cast<int>(cx) - 12, static_cast<int>(cy) - 12);
            else
                draw_icon(c, Icon::Program, cx, cy, 26);
            const int lw = active ? 16 : 6;
            c.fill_round_rect(static_cast<int>(cx) - lw / 2, r.y + r.h - 4, lw, 3, 2, active ? ACCENT : TEXT3);
            continue;
        }
        const std::string key = "taskbar:" + std::to_string(i);
        const bool active = (i == 0 && popup != Popup::None) ||
                            (i >= 2 && top && top->kind == TASKBAR_APPS[i - 2]);
        if (active)
            c.fill_round_rect(r.x + 2, r.y, r.w - 4, r.h, 6, TASK_ACTIVE);
        else if (hover == key)
            c.fill_round_rect(r.x + 2, r.y, r.w - 4, r.h, 6, TASK_HOVER);
        const float cx = r.x + r.w / 2.f, cy = r.y + r.h / 2.f;
        if (i == 0)
            draw_icon(c, Icon::Logo, cx, cy, 30);
        else if (i == 1)
            draw_icon(c, Icon::Search, cx, cy, 26);
        else {
            const Kind kind = TASKBAR_APPS[i - 2];
            draw_icon(c, kind == Kind::Files ? Icon::Folder : kind == Kind::Terminal ? Icon::Terminal : Icon::Settings, cx, cy, 28);
            const bool open = std::any_of(windows.begin(), windows.end(), [&](const Window &w) { return w.kind == kind; });
            if (open) {
                const int lw = active ? 16 : 6;
                c.fill_round_rect(static_cast<int>(cx) - lw / 2, r.y + r.h - 4, lw, 3, 2, active ? ACCENT : TEXT3);
            }
        }
    }
    // the tray: what controls the desktop, then the time
    const Input &in = last_input;
    int tx = W - 170;
    if (hwkeyboard_connected()) {  // a USB keyboard types straight into programs
        draw_icon(c, Icon::Keyboard, tx, H - TASKBAR_H / 2.f, 24);
        c.text(tx + 16, H - TASKBAR_H / 2 + 5, "ENG", 13, TEXT2, Weight::Bold);
        tx -= 40;
    }
    if (in.mouse) {
        draw_icon(c, Icon::Mouse, tx, H - TASKBAR_H / 2.f, 22);
        tx -= 34;
    }
    if (in.pad)
        draw_icon(c, Icon::Pad, tx, H - TASKBAR_H / 2.f, 24);
    std::time_t t = std::time(nullptr);
    std::tm local{};
    localtime_r(&t, &local);
    char clock[16], date[16];
    std::strftime(clock, sizeof clock, "%H:%M", &local);
    std::strftime(date, sizeof date, "%d/%m/%Y", &local);
    const int rx = W - 24;
    c.text(rx - c.text_width(clock, 15), H - TASKBAR_H + 27, clock, 15, TEXT);
    c.text(rx - c.text_width(date, 15), H - TASKBAR_H + 49, date, 15, TEXT);
}

void draw_start_menu(Canvas &c) {
    const Rect m = start_menu_rect();
    const Image &shadow = shadow_for(m.w, m.h, true);
    c.blit(shadow, m.x - SHADOW, m.y - SHADOW);
    acrylic(c, m.x, m.y, m.w, m.h, RADIUS, START_TINT);
    // search box
    panel(c, m.x + 32, m.y + 28, m.w - 64, 40, 20, SEARCH_BG, SEARCH_BORDER);
    draw_icon(c, Icon::Search, m.x + 58, m.y + 48, 18);
    c.text(m.x + 80, m.y + 54, "Search for programs and files", 15, TEXT3);
    c.text(m.x + 52, m.y + 112, "Pinned", 16, TEXT, Weight::Bold);
    for (int i = 0; i < static_cast<int>(std::size(PINS)); i++) {
        const Rect r = pin_rect(i);
        if (hover == "pin:" + std::to_string(i))
            c.fill_round_rect(r.x, r.y, r.w, r.h, 6, HOVER);
        draw_icon(c, PINS[i].icon, r.x + r.w / 2.f, r.y + 36, 40);
        c.text_centered(r.x + r.w / 2, r.y + 82, PINS[i].label, 14, TEXT);
    }
    c.text(m.x + 52, m.y + RECENT_TOP - 18, "Recent programs", 16, TEXT, Weight::Bold);
    const auto recent = recent_programs();
    if (recent.empty())
        c.text(m.x + 52, m.y + RECENT_TOP + 20, "Programs you run show here.", 14, TEXT3);
    for (int i = 0; i < static_cast<int>(recent.size()); i++) {
        const Rect r = recent_rect(i);
        if (hover == "recent:" + std::to_string(i))
            c.fill_round_rect(r.x, r.y, r.w, r.h, 6, HOVER);
        if (const Image *icon = program_icon(recent[i], 32))
            c.blit(*icon, r.x + 16, r.y + r.h / 2 - 16);
        else
            draw_icon(c, Icon::Program, r.x + 32, r.y + r.h / 2.f, 32);
        c.text(r.x + 60, r.y + 28, base_name(recent[i]), 15, TEXT, Weight::Regular, r.w - 70);
        c.text(r.x + 60, r.y + 50, recent[i], 13, TEXT3, Weight::Regular, r.w - 70);
    }
    // bottom: the user, and power
    c.fill_rect(m.x, m.y + m.h - 80, m.w, 1, LINE);
    acrylic(c, m.x, m.y + m.h - 79, m.w, 79, 0, START_FOOTER);
    draw_icon(c, Icon::User, m.x + 64, m.y + m.h - 40, 34);
    c.text(m.x + 92, m.y + m.h - 34, "PS4 user", 15, TEXT);
    const Rect p = power_button();
    if (hover == "powerbutton" || popup == Popup::Power)
        c.fill_round_rect(p.x, p.y, p.w, p.h, 6, HOVER);
    draw_icon(c, Icon::Power, p.x + p.w / 2.f, p.y + p.h / 2.f, 22);
    if (popup == Popup::Power) {
        const Rect a = power_item(0);
        panel(c, a.x - 4, a.y - 4, a.w + 8, 2 * 52 + 4, 8, POPUP_BG, POPUP_BORDER);
        const char *labels[] = {"Restart WinePS4", "Exit to the PS4 menu"};
        for (int i = 0; i < 2; i++) {
            const Rect r = power_item(i);
            if (hover == "power:" + std::to_string(i))
                c.fill_round_rect(r.x, r.y, r.w, r.h, 5, HOVER);
            c.text(r.x + 18, r.y + 30, labels[i], 15, TEXT);
        }
    }
}

void draw_dialog(Canvas &c) {
    c.fill_rect(0, 0, W, H, rgb(0x000000, 0x60));
    const Rect d = dialog_rect();
    const Image &shadow = shadow_for(d.w, d.h, true);
    c.blit(shadow, d.x - SHADOW, d.y - SHADOW);
    panel(c, d.x, d.y, d.w, d.h, RADIUS, DIALOG_BG, POPUP_BORDER);
    c.fill_round_rect(d.x + 1, d.y + d.h - 88, d.w - 2, 87, RADIUS - 1, DIALOG_FOOT);
    c.fill_rect(d.x + 1, d.y + d.h - 88, d.w - 2, 10, DIALOG_FOOT);
    c.text(d.x + 30, d.y + 48, dialog.title, 20, TEXT, Weight::Bold, d.w - 60);
    if (dialog_lines() == 1) {
        c.text_wrapped(d.x + 30, d.y + 84, dialog.text, 15, TEXT2, d.w - 60, 22);
    } else {
        size_t start = 0;
        for (int line = 0; start <= dialog.text.size(); line++) {
            const size_t end = dialog.text.find('\n', start);
            const std::string piece = dialog.text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            c.text(d.x + 30, d.y + 84 + line * 26, piece, 15, TEXT2, Weight::Regular, d.w - 60);
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
    }
    for (int i = 0; i < dialog.buttons(); i++) {
        const Rect b = dialog_button(i);
        const bool primary = i == 0;
        const bool hot = hover == "dialog:" + std::to_string(i);
        const bool danger = primary && (dialog.kind == DialogKind::Delete || dialog.kind == DialogKind::EmptyBin ||
                                        dialog.kind == DialogKind::RemoveAll);
        const Color fill = danger ? (hot ? rgb(0xe0453a) : CLOSE_RED) : primary ? (hot ? ACCENT_HOT : ACCENT)
                                                                     : (hot ? BUTTON_HOT : BUTTON);
        panel(c, b.x, b.y, b.w, b.h, 5, fill, danger ? rgb(0xa32317) : primary ? ACCENT_BORDER : BUTTON_BORDER);
        const char *label = i == dialog.buttons() - 1 && i > 0     ? "Cancel"
                            : dialog.kind == DialogKind::Unsaved   ? (primary ? "Save" : "Don't save")
                            : dialog.kind == DialogKind::Delete    ? "Delete"
                            : dialog.kind == DialogKind::EmptyBin  ? "Empty"
                            : dialog.kind == DialogKind::RemoveAll ? "Remove and close"
                            : dialog.kind == DialogKind::Wallpaper ? "Set as background"
                                                                   : "OK";
        c.text_centered(b.x + b.w / 2, b.y + 28, label, 15, danger ? rgb(0xffffff) : primary ? ACCENT_TEXT : TEXT);
    }
}

void draw_menu(Canvas &c) {
    const Rect m = menu_rect();
    c.blit(shadow_for(m.w, m.h, true), m.x - SHADOW, m.y - SHADOW);
    acrylic(c, m.x, m.y, m.w, m.h, RADIUS, MENU_TINT);
    c.fill_round_rect(m.x, m.y, m.w, 1, 0, LINE);
    for (int i = 0; i < static_cast<int>(menu.items.size()); i++) {
        const MenuItem &it = menu.items[i];
        const Rect r = menu_item_rect(i);
        if (it.action.empty()) {
            c.fill_rect(r.x + 8, r.y + r.h / 2, r.w - 16, 1, LINE);
            continue;
        }
        if (it.enabled && hover == "menu:" + std::to_string(i))
            c.fill_round_rect(r.x, r.y + 1, r.w, r.h - 2, 5, HOVER);
        c.text(r.x + 16, r.y + 25, it.label, 15, it.enabled ? TEXT : DISABLED);
    }
}

// a copy, move or delete running: a card above the taskbar with its progress
void draw_job(Canvas &c) {
    const JobStatus s = job_status();
    if (!s.running)
        return;
    const int w = 440, h = 104, x = W - w - 16, y = H - TASKBAR_H - 16 - h;
    c.blit(shadow_for(w, h, true), x - SHADOW, y - SHADOW);
    acrylic(c, x, y, w, h, RADIUS, CARD_TINT);
    c.text(x + 22, y + 32, s.title, 16, TEXT, Weight::Bold, w - 44);
    c.text(x + 22, y + 56, s.current, 14, TEXT2, Weight::Regular, w - 44);
    const float f = s.total > 0 ? std::clamp(static_cast<float>(s.done) / s.total, 0.f, 1.f) : 0.f;
    c.fill_round_rect(x + 22, y + 74, w - 44, 6, 3, TRACK);
    c.fill_round_rect(x + 22, y + 74, std::max(6, static_cast<int>((w - 44) * f)), 6, 3, ACCENT);
    const std::string amount = s.title.rfind("Deleting", 0) == 0
                                   ? std::to_string(s.done) + " of " + std::to_string(s.total)
                                   : size_text(s.done) + " of " + size_text(s.total);
    c.text(x + 22, y + 98, amount, 13, TEXT3);
}

void draw_toast(Canvas &c) {
    if (toast.text.empty() || now_seconds() > toast.until)
        return;
    const int tw = c.text_width(toast.text, 15) + 48;
    const int x = W - tw - 16, y = H - TASKBAR_H - 16 - 56;
    c.blit(shadow_for(tw, 56, true), x - SHADOW, y - SHADOW);
    acrylic(c, x, y, tw, 56, RADIUS, CARD_TINT);
    c.text(x + 24, y + 34, toast.text, 15, TEXT);
}

void draw_quick_menu(Canvas &c);  // (v01.31, with game mode below)

// Whether nothing of the desktop's lies over the programs' windows this frame, so that their changed
// pixels may go straight into the scene (winwin_patch): no menu, Start, dialog, toast, copy, dragged
// files, or desktop window over them
// (v01.65: with_toast: one may be up; present_direct draws it over the game's frame itself)
bool quick_frame_allowed(bool with_toast = false) {
    if (lib.shown || qmenu.open)
        return false;  // (the Library covers the programs' windows; the quick menu lies over them)
    if (popup != Popup::None || dragged.active || menu.open || dialog.open || (!with_toast && !toast.text.empty()) || job_status().running)
        return false;
    if (desktop_in_front())  // (v01.56: a Files window under a full-screen game made every frame a whole one)
        for (const Window &w : windows)
            if (!w.minimized)
                return false;
    return true;
}

void draw_scene(Canvas &c) {
    // a program's full-screen window (Steam's Big Picture, a game) covers all of it: what is under it
    // is not drawn (the wallpaper, icons, windows and taskbar took most of a scene's 12-14 ms); the
    // Library covers all of the desktop and the programs' windows (v01.19)
    if (lib.shown) {
        draw_library(c);
    } else if (!winwin_full_screen()) {
        std::memcpy(c.data(), wallpaper.data(), wallpaper.size() * 4);
        draw_desktop_icons(c);
        Window *top = focused();
        const auto desktop_windows = [&] {
            for (Window &w : windows)
                if (!w.minimized)
                    draw_window(c, w, &w == top && popup == Popup::None);
        };
        // Windows programs' windows with the desktop's title bars: over the desktop's own, or under
        // them when one of those was clicked last; a full-screen one (a game's) over the taskbar too
        if (!desktop_on_top)
            desktop_windows();
        winwin_draw(c, WinLayer::Normal, draw_program_under, draw_program_over);
        if (desktop_on_top)
            desktop_windows();
        draw_taskbar(c);
    } else {
        winwin_draw(c, WinLayer::Normal, [](Canvas &, const WinFrame &) {}, [](Canvas &, const WinFrame &) {}, true);
    }
    if (!lib.shown)
        winwin_draw(c, WinLayer::FullScreen, [](Canvas &, const WinFrame &) {}, [](Canvas &, const WinFrame &) {});
    if (popup != Popup::None)
        draw_start_menu(c);
    if (dragged.active)
        draw_dragged(c);
    draw_job(c);
    if (!job_status().running)
        draw_toast(c);
    if (menu.open)
        draw_menu(c);
    if (dialog.open)
        draw_dialog(c);
    if (qmenu.open)
        draw_quick_menu(c);  // (over everything)
}

// The resize pointers: a double arrow along (dx, dy), white with a dark outline, centred
// A pointer drawn as white strokes with a dark outline (segments ax, ay, bx, by)
template <typename Seg>
Image stroke_pointer(int w, int h, const Seg *segs, size_t count, float size) {
    Image img;
    img.width = w, img.height = h;
    img.pixels.assign(static_cast<size_t>(w) * h, 0);
    const float white_w = 1.6f * std::max(1.f, size * 0.9f), all_w = white_w + 1.6f;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float best = 1e9f;
            for (size_t i = 0; i < count; i++) {
                const Seg &s = segs[i];
                const float vx = s.bx - s.ax, vy = s.by - s.ay;
                const float t = std::clamp(((x + 0.5f - s.ax) * vx + (y + 0.5f - s.ay) * vy) / std::max(1e-6f, vx * vx + vy * vy), 0.f, 1.f);
                const float ex = x + 0.5f - (s.ax + vx * t), ey = y + 0.5f - (s.ay + vy * t);
                best = std::min(best, std::sqrt(ex * ex + ey * ey));
            }
            const float white = std::clamp(white_w - best, 0.f, 1.f);
            const float all = std::clamp(all_w - best, 0.f, 1.f);
            const uint32_t v = static_cast<uint32_t>(255.f * white);
            img.pixels[static_cast<size_t>(y) * w + x] = v | (v << 8) | (v << 16) | (static_cast<uint32_t>(all * 255.f) << 24);
        }
    return img;
}

// (size: Settings' pointer size, 1 the usual)
Image make_resize_pointer(float dx, float dy, float size = 1.f) {
    const float len = std::sqrt(dx * dx + dy * dy);
    dx /= len, dy /= len;
    const float nx = -dy, ny = dx;  // across it
    const int S = static_cast<int>(34 * size + 0.5f);
    const float c = S / 2.f, l = 12 * size, h = 6 * size;
    struct Seg { float ax, ay, bx, by; };
    const Seg segs[] = {
        {c - dx * l, c - dy * l, c + dx * l, c + dy * l},
        {c + dx * l, c + dy * l, c + dx * h + nx * h, c + dy * h + ny * h},
        {c + dx * l, c + dy * l, c + dx * h - nx * h, c + dy * h - ny * h},
        {c - dx * l, c - dy * l, c - dx * h + nx * h, c - dy * h + ny * h},
        {c - dx * l, c - dy * l, c - dx * h - nx * h, c - dy * h - ny * h},
    };
    return stroke_pointer(S, S, segs, std::size(segs), size);
}

// The text pointer (Windows' I-beam), over programs' text fields, centred
Image make_ibeam_pointer(float size = 1.f) {
    const int S = static_cast<int>(34 * size + 0.5f);
    const float c = S / 2.f, l = 11 * size, w = 4 * size;
    struct Seg { float ax, ay, bx, by; };
    const Seg segs[] = {
        {c, c - l, c, c + l},
        {c - w, c - l, c + w, c - l},
        {c - w, c + l, c + w, c + l},
    };
    return stroke_pointer(S, S, segs, std::size(segs), size);
}

// --- the screen's area (v00.72): the scene smaller in the middle of the screen, for TVs that cut its edges

// (libSceSystemService: the PS4's Settings > Sound and Screen > Display Area Settings, 0.9 to 1.0)
struct SafeAreaInfo {
    float ratio;
    uint8_t reserved[128];
};
extern "C" int32_t ps4_display_safe_area(SafeAreaInfo *info) __asm__("sceSystemServiceGetDisplaySafeAreaInfo");

int area_x = 0, area_y = 0, area_w = W, area_h = H;  // where the scene goes on the screen
AreaScale area_scale;

float display_area_ratio() {
    if (!display_area_auto)
        return display_area / 100.f;
    SafeAreaInfo info{};
    if (ps4_display_safe_area(&info) == 0 && info.ratio >= 0.8f && info.ratio <= 1.f)
        return info.ratio;
    return 1.f;
}

void scene_changed();

void apply_display_area() {
    const float ratio = display_area_ratio();
    area_w = std::clamp(static_cast<int>(W * ratio + 0.5f) & ~1, W * 8 / 10, W);
    area_h = std::clamp(static_cast<int>(H * ratio + 0.5f) & ~1, H * 8 / 10, H);
    area_x = (W - area_w) / 2, area_y = (H - area_h) / 2;
    area_scale.set(W, H, area_x, area_y, area_w, area_h);
    static int told = -1;
    if (told != area_w) {
        told = area_w;
        std::fprintf(stderr, "shell: the screen's area: %d x %d, %.0f %% (%s)\n", area_w, area_h, ratio * 100,
                     display_area_auto ? "the PS4's Display Area Settings" : "set in Settings > Display");
    }
    scene_changed();
}

// the screen's pixels in [x0, x1) x [y0, y1) from the scene, scaled into the area (v01.65: areascale.h; a full-screen
// game's frame on a PS4 with a Display Area below 100 % took 25-30 ms of the CPU's time here, before the game's threads)
void resample_rect(uint32_t *dst, const uint32_t *src, int x0, int y0, int x1, int y1) {
    x0 = std::max(x0, area_x), y0 = std::max(y0, area_y);
    x1 = std::min(x1, area_x + area_w), y1 = std::min(y1, area_y + area_h);
    if (x0 >= x1 || y0 >= y1)
        return;
    const size_t pixels = static_cast<size_t>(x1 - x0) * (y1 - y0);
    const auto rows = [&](int a, int b) { area_scale.rows(dst, W, src, x0, x1, a, b); };
    if (pixels > 64 * 1024)
        parallel_rows(y0, y1, pixels, rows);
    else
        rows(y0, y1);
}

void black_around_area(uint32_t *dst) {
    for (int y = 0; y < H; y++) {
        uint32_t *row = dst + static_cast<size_t>(y) * W;
        if (y < area_y || y >= area_y + area_h) {
            std::fill(row, row + W, 0xff000000u);
        } else {
            std::fill(row, row + area_x, 0xff000000u);
            std::fill(row + area_x + area_w, row + W, 0xff000000u);
        }
    }
}

// a scene rect's place on the screen (a pixel more around it: the blend reaches its neighbours)
WinRect area_of(const WinRect &r) {
    const float sx = static_cast<float>(area_w) / W, sy = static_cast<float>(area_h) / H;
    const int x0 = area_x + static_cast<int>(std::floor(r.x * sx)) - 1, y0 = area_y + static_cast<int>(std::floor(r.y * sy)) - 1;
    const int x1 = area_x + static_cast<int>(std::ceil((r.x + r.w) * sx)) + 1, y1 = area_y + static_cast<int>(std::ceil((r.y + r.h) * sy)) + 1;
    return WinRect{x0, y0, x1 - x0, y1 - y0};
}

// The frame on the screen: the scene, then the pointer on top (the pointer moves without the
// scene being drawn again); (hx, hy) is the pointer picture's hot spot
// What each of the screen's two buffers lacks of the scene since it was last shown (all of it, or
// rects), and where the pointer was drawn in it: a frame copies only those, and a pointer that moved
// over a scene that did not change, its two places (v00.62 copied all 8 MiB each time)
struct BufferState {
    bool all = true;
    std::vector<WinRect> rects;
    WinRect pointer{};
    WinRect counter{};  // (v01.56) where the frame counter was drawn in it
};
BufferState buffer_state[2];

void scene_changed() {
    for (BufferState &b : buffer_state)
        b.all = true, b.rects.clear();
}

void scene_changed(const WinRect &r) {
    for (BufferState &b : buffer_state)
        if (!b.all) {
            b.rects.push_back(r);
            if (b.rects.size() > 48)
                b.all = true, b.rects.clear();
        }
}

void copy_rect(uint32_t *dst, const uint32_t *src, const WinRect &r) {
    const int x0 = std::max(0, r.x), x1 = std::min(W, r.x + r.w), y0 = std::max(0, r.y), y1 = std::min(H, r.y + r.h);
    if (x0 >= x1 || y0 >= y1)
        return;
    const auto rows = [&](int a, int b) {
        for (int y = a; y < b; y++)
            std::memcpy(dst + static_cast<size_t>(y) * W + x0, src + static_cast<size_t>(y) * W + x0, static_cast<size_t>(x1 - x0) * 4);
    };
    const size_t pixels = static_cast<size_t>(x1 - x0) * (y1 - y0);
    if (pixels > 256 * 1024)
        parallel_rows(y0, y1, pixels, rows);
    else
        rows(y0, y1);
}

// --- the frame counter (v01.56): the frames a second the program in front presents, and the time of each

// Drawn once (a sprite, premultiplied) for each new text, twice a second, and put over the scene as it goes to
// the screen, as the pointer is: it costs its own few thousand pixels a frame, also when a game's frame goes
// straight from its memory to the screen (present_direct), and the scene never has it in it.
struct FrameCounter {
    WinFrames seen;           // at the last look
    double looked = -10;
    double fps = -1, ms = 0;  // (-1: not known yet)
    double gpu_ms = -1;       // (a third figure, the GPU's time for a frame: shown once something sets it)
    std::string text;         // what the sprite shows
    Image sprite;             // (empty: not shown)
    int x = 0, y = 0;         // on the scene
} counter;

// What draw draws on a canvas of w x h, as a premultiplied sprite: drawn over black and over white, which tells
// each pixel's alpha (the canvas itself is opaque)
template <typename Draw>
Image make_sprite(int w, int h, const Draw &draw) {
    Canvas black(w, h), white(w, h);
    black.fill_rect(0, 0, w, h, rgb(0x000000));
    white.fill_rect(0, 0, w, h, rgb(0xffffff));
    draw(black);
    draw(white);
    Image img;
    img.width = w, img.height = h;
    img.pixels.resize(static_cast<size_t>(w) * h);
    const uint32_t *const b = black.data(), *const t = white.data();
    for (size_t i = 0; i < img.pixels.size(); i++) {
        if (b[i] == t[i]) {
            img.pixels[i] = b[i];  // (opaque)
            continue;
        }
        const int alpha = 255 - std::max(0, static_cast<int>((t[i] >> 8) & 0xff) - static_cast<int>((b[i] >> 8) & 0xff));
        img.pixels[i] = (b[i] & 0x00ffffffu) | (static_cast<uint32_t>(alpha) << 24);
    }
    return img;
}

constexpr int COUNTER_H = 46, COUNTER_MARGIN = 24;

// "60 FPS | 16.7 ms": white on a dark pill, readable over any picture; each figure in a place of its own width,
// so the pill keeps its size
Image counter_sprite(double fps, double ms, double gpu_ms) {
    struct Part {
        std::string figure, unit;
        const char *widest;
    };
    char s[32];
    std::vector<Part> parts;
    std::snprintf(s, sizeof s, "%.0f", std::min(fps, 999.0));
    parts.push_back({s, "FPS", fps >= 99.5 ? "000" : "00"});
    std::snprintf(s, sizeof s, ms >= 999.5 ? "999" : ms >= 99.95 ? "%.0f" : "%.1f", ms);
    parts.push_back({fps > 0 ? s : "-", "ms", "00.0"});
    if (gpu_ms >= 0) {
        std::snprintf(s, sizeof s, gpu_ms >= 999.5 ? "999" : gpu_ms >= 99.95 ? "%.0f" : "%.1f", gpu_ms);
        parts.push_back({s, "ms GPU", "00.0"});
    }
    constexpr int PX = 26, UNIT_PX = 17, PAD = 16, GAP = 6, BETWEEN = 25;
    static Canvas measure(1, 1);
    int w = 2 * PAD - BETWEEN;
    for (const Part &p : parts)
        w += measure.text_width(p.widest, PX, Weight::Bold) + GAP + measure.text_width(p.unit, UNIT_PX) + BETWEEN;
    return make_sprite(w, COUNTER_H, [&](Canvas &c) {
        c.fill_round_rect(0, 0, w, COUNTER_H, 10, rgb(0x000000, 0xb8));
        int x = PAD;
        for (size_t i = 0; i < parts.size(); i++) {
            const Part &p = parts[i];
            if (i)
                c.fill_rect(x - BETWEEN / 2 - 1, 13, 1, COUNTER_H - 26, rgb(0xffffff, 0x40));
            x += c.text_width(p.widest, PX, Weight::Bold);
            c.text(x - c.text_width(p.figure, PX, Weight::Bold), 32, p.figure, PX, rgb(0xffffff), Weight::Bold);
            x += GAP;
            x += c.text(x, 32, p.unit, UNIT_PX, rgb(0xd0d0d0)) + BETWEEN;
        }
    });
}

// Once a turn of the loop: the program in front looked at twice a second. True when what is shown changed.
bool counter_tick(double t) {
    // (a game started from Files leaves desktop_on_top set: its full-screen window covers that)
    const bool hidden = !frame_counter || lib.shown || (desktop_on_top && !winwin_full_screen());
    const uint64_t front = hidden ? 0 : winwin_active();
    if (!front) {
        const bool shown = !counter.sprite.empty();
        if (shown || counter.fps >= 0 || counter.seen.hwnd)
            counter = FrameCounter{};
        return shown;
    }
    if (t - counter.looked < 0.5)
        return false;
    counter.looked = t;
    double gpu_share = 0;
    if (!winwin_gpu(front, &counter.gpu_ms, &gpu_share))
        counter.gpu_ms = -1;
    const WinFrames now = winwin_frames(front);
    if (now.hwnd != counter.seen.hwnd || now.presented != counter.seen.presented || now.count < counter.seen.count) {
        counter.fps = -1;  // (another window: from its next frames)
        counter.seen = now;
    } else if (now.count > counter.seen.count) {
        // (from the last frame of the last look to the newest: whole frames, not how many fell in half a second)
        if (counter.seen.count && now.at > counter.seen.at) {
            counter.ms = (now.at - counter.seen.at) * 1000 / (now.count - counter.seen.count);
            counter.fps = 1000 / counter.ms;
        }
        counter.seen = now;
    } else if (t - now.at > 1.5) {
        counter.fps = 0;  // (none for a while: loading, stopped, or nothing to draw)
    }
    if (counter.fps < 0) {
        const bool shown = !counter.sprite.empty();
        counter.sprite = Image{};
        counter.text.clear();
        return shown;
    }
    char text[80];
    std::snprintf(text, sizeof text, "%.0f %.1f %.1f", counter.fps, counter.fps > 0 ? counter.ms : 0.0, counter.gpu_ms);
    if (counter.text != text)
        counter.sprite = counter_sprite(counter.fps, counter.ms, counter.gpu_ms);
    const bool right = frame_counter_corner & 1, bottom = frame_counter_corner & 2;
    const int x = right ? W - COUNTER_MARGIN - counter.sprite.width : COUNTER_MARGIN;
    const int y = bottom ? H - COUNTER_MARGIN - counter.sprite.height - (winwin_full_screen() ? 0 : TASKBAR_H) : COUNTER_MARGIN;
    if (counter.text == text && x == counter.x && y == counter.y)
        return false;
    counter.text = text;
    counter.x = x, counter.y = y;
    return true;
}

// The counter over the scene src (W pixels a row), into the screen's dst: read from the scene only, the screen's
// memory is slow to read. (sx, sy): where on both; where it was drawn comes back.
WinRect sprite_over(uint32_t *dst, const uint32_t *src, int sx, int sy, const Image &s) {
    if (s.empty())
        return WinRect{};
    // (a toast's shadow goes past the screen's edge)
    const int x0 = std::max(0, -sx), x1 = std::min(s.width, W - sx);
    for (int y = std::max(0, -sy); y < std::min(s.height, H - sy); y++) {
        const uint32_t *from = src + static_cast<size_t>(sy + y) * W + sx, *p = &s.pixels[static_cast<size_t>(y) * s.width];
        uint32_t *to = dst + static_cast<size_t>(sy + y) * W + sx;
        for (int x = x0; x < x1; x++)
            to[x] = over(from[x], p[x]);
    }
    return WinRect{sx, sy, s.width, s.height};
}

// (v01.65) The toast as a picture of its own, over a game's frame shown straight (until now each frame was drawn the long
// way for the 4 s of "Controller: ...", 13-15 ms each, as a game began)
const Image &toast_sprite() {
    static std::string text;
    static bool light = false;
    static Image sprite;
    if (toast.text.empty())
        return sprite = Image{}, text.clear(), sprite;
    if (text != toast.text || light != light_theme || sprite.empty()) {
        text = toast.text, light = light_theme;
        const int tw = std::min(metrics->text_width(text, 15) + 48, W - 40);
        sprite = make_sprite(tw + 2 * SHADOW, 56 + 2 * SHADOW, [&](Canvas &c) {
            c.blit(shadow_for(tw, 56, true), 0, 0);
            panel(c, SHADOW, SHADOW, tw, 56, RADIUS, DIALOG_BG, POPUP_BORDER);
            c.text(SHADOW + 24, SHADOW + 34, text, 15, TEXT, Weight::Regular, tw - 48);
        });
    }
    return sprite;
}

// The counter at its place, the scene (or a game's frame) under it as large as the screen or scaled into its area
WinRect sprite_on(uint32_t *dst, const uint32_t *src, bool scaled, const Image &s, int x, int y) {
    if (!scaled)
        return sprite_over(dst, src, x, y, s);
    if (s.empty())
        return WinRect{};
    // (at its own size at its place in the area: over a copy of the scaled scene there, not over the screen's memory)
    const bool right = x + s.width / 2 > W / 2, bottom = y > H / 2;
    const int sx = std::max(0, right ? area_x + area_w - (W - x) : area_x + x);
    const int sy = std::max(0, bottom ? area_y + area_h - (H - y) : area_y + y);
    static std::vector<uint32_t> band;
    band.resize(static_cast<size_t>(W) * s.height);
    const uintptr_t row0 = reinterpret_cast<uintptr_t>(band.data()) - static_cast<uintptr_t>(sy) * W * 4;  // (sy's row: the band's first)
    uint32_t *const under = reinterpret_cast<uint32_t *>(row0);
    std::fill(band.begin(), band.end(), 0xff000000u);  // (what lies outside the area)
    resample_rect(under, src, sx, sy, sx + s.width, sy + s.height);
    return sprite_over(dst, under, sx, sy, s);
}

// (v01.65) A game's whole frame onto the screen: on one thread, or on four. The copy waits for memory most of the time, so
// four may take more of the CPU from the game in all than one does; which it is, the first frames tell: ten each way in
// turn, eight times. One thread is taken when it costs less in all and is through in 5 ms. WINEPS4_DIRECT_THREADS=1 or 4:
// that, unasked.
void direct_copy(uint32_t *dst, const uint32_t *src, bool scaled) {
    static int threads = 0, frame = 0;
    static bool was_scaled = false;
    static double wall[2], work[2];
    static const int given = std::atoi(env_get("WINEPS4_DIRECT_THREADS").c_str());
    if (scaled != was_scaled)
        was_scaled = scaled, threads = frame = 0, wall[0] = wall[1] = work[0] = work[1] = 0;
    if (given == 1 || given == 4)
        threads = given;
    const int way = threads ? threads == 4 : frame / 10 % 2;
    std::atomic<int64_t> spent{0};  // (nanoseconds, of all threads: they come before the games', so their time is work)
    const auto rows = [&](int a, int b) {
        const double from = now_seconds();
        if (scaled) {
            area_scale.rows(dst, W, src, area_x, area_x + area_w, a, b);
        } else {
            std::memcpy(dst + static_cast<size_t>(a) * W, src + static_cast<size_t>(a) * W, static_cast<size_t>(b - a) * W * 4);
            __builtin_ia32_sfence();
        }
        spent += static_cast<int64_t>((now_seconds() - from) * 1e9);
    };
    const int top = scaled ? area_y : 0, bottom = scaled ? area_y + area_h : H;
    const double from = now_seconds();
    if (way)
        parallel_rows(top, bottom, static_cast<size_t>(W) * H, rows);
    else
        rows(top, bottom);
    if (threads)
        return;
    if (frame >= 20)  // (the first of each way: the frames' memory is seen for the first time)
        wall[way] += now_seconds() - from, work[way] += spent * 1e-9;
    if (++frame == 180) {
        threads = work[0] < work[1] * 0.9 && wall[0] / 80 < 0.005 ? 1 : 4;
        std::fprintf(stderr, "shell: a game's frame onto the screen: %.2f ms on one thread, %.2f ms on four (%.2f ms of them all): %d from now on%s\n",
                     wall[0] / 80 * 1000, wall[1] / 80 * 1000, work[1] / 80 * 1000, threads, scaled ? " (Display Area below 100 %)" : "");
    }
}

// (v01.12) Settings > Full-screen games shown directly (WINEPS4_FRAMES_DIRECT=0: off): a full-screen game's whole
// frame copied from its memory onto the screen once, not into its window, the scene and then the screen
bool present_direct(const Image &pointer, float px, float py, int hx, int hy) {
    static std::string setting = "-";
    const std::string now = env_get("WINEPS4_FRAMES_DIRECT");
    if (now != setting) {
        setting = now;
        winwin_set_direct(now != "0");
    }
    // (v01.65: with a Display Area below 100 % too: scaled straight from the game's memory)
    const bool scaled = area_w != W || area_h != H;
    if (now == "0" || !quick_frame_allowed(true))
        return false;
    uint32_t *const dst = screen_back_buffer();
    if (!winwin_direct(dst, W, H, [&](uint32_t *d, const uint32_t *s) {
            if (scaled)
                black_around_area(d);
            direct_copy(d, s, scaled);
            if (const Image &note = toast_sprite(); !note.empty())
                sprite_on(d, s, scaled, note, std::max(0, W - 16 - note.width + SHADOW), H - TASKBAR_H - 16 - 56 - SHADOW);
            sprite_on(d, s, scaled, counter.sprite, counter.x, counter.y);  // (last: it lies over the toast's shadow)
        }))
        return false;
    if (scaled) {
        px = area_x + px * area_w / W;
        py = area_y + py * area_h / H;
    }
    const int ox = static_cast<int>(px) - hx, oy = static_cast<int>(py) - hy;
    for (int y = 0; y < pointer.height; y++) {
        const int sy = oy + y;
        if (sy < 0 || sy >= H)
            continue;
        for (int x = 0; x < pointer.width; x++) {
            const int sx = ox + x;
            if (sx < 0 || sx >= W)
                continue;
            const uint32_t p = pointer.pixels[static_cast<size_t>(y) * pointer.width + x];
            if (p >> 24)
                dst[static_cast<size_t>(sy) * W + sx] = over(dst[static_cast<size_t>(sy) * W + sx], p);
        }
    }
    scene_changed();  // (both of the screen's buffers: the scene copied whole when it is shown again)
    screen_flip();
    return true;
}

void present(const Canvas &scene, const Image &pointer, float px, float py, int hx = 1, int hy = 1) {
    BufferState &state = buffer_state[screen_back_index()];
    uint32_t *const dst = screen_back_buffer();
    const uint32_t *const src = scene.data();
    // (the screen's area smaller than the screen: the scene scaled into it, black around it)
    const bool scaled = area_w != W || area_h != H;
    if (state.all) {
        if (!scaled) {
            parallel_rows(0, H, static_cast<size_t>(W) * H, [&](int a, int b) {
                std::memcpy(dst + static_cast<size_t>(a) * W, src + static_cast<size_t>(a) * W, static_cast<size_t>(b - a) * W * 4);
                __builtin_ia32_sfence();
            });
        } else {
            black_around_area(dst);
            resample_rect(dst, src, area_x, area_y, area_x + area_w, area_y + area_h);
        }
    } else {
        for (const WinRect &r : state.rects) {
            if (!scaled) {
                copy_rect(dst, src, r);
            } else {
                const WinRect s = area_of(r);
                resample_rect(dst, src, s.x, s.y, s.x + s.w, s.y + s.h);
            }
        }
        // (the pointer drawn in it last time: gone)
        if (!scaled) {
            copy_rect(dst, src, state.pointer);
        } else {
            const WinRect &p = state.pointer;  // (its part over the black border: black again)
            for (int y = std::max(0, p.y); y < std::min(H, p.y + p.h); y++)
                for (int x = std::max(0, p.x); x < std::min(W, p.x + p.w); x++)
                    if (x < area_x || x >= area_x + area_w || y < area_y || y >= area_y + area_h)
                        dst[static_cast<size_t>(y) * W + x] = 0xff000000u;
            resample_rect(dst, src, p.x, p.y, p.x + p.w, p.y + p.h);
        }
        // (and the frame counter: always inside the area)
        const WinRect &n = state.counter;
        if (!scaled)
            copy_rect(dst, src, n);
        else
            resample_rect(dst, src, n.x, n.y, n.x + n.w, n.y + n.h);
    }
    state.all = false;
    state.rects.clear();
    // (v01.56) the frame counter, under the pointer
    state.counter = sprite_on(dst, src, scaled, counter.sprite, counter.x, counter.y);
    if (scaled) {
        px = area_x + px * area_w / W;
        py = area_y + py * area_h / H;
    }
    const int ox = static_cast<int>(px) - hx, oy = static_cast<int>(py) - hy;
    state.pointer = WinRect{ox, oy, pointer.width, pointer.height};
    const uint32_t *const under = scaled ? dst : src;  // (what the pointer goes over: the screen's own when scaled)
    for (int y = 0; y < pointer.height; y++) {
        const int sy = oy + y;
        if (sy < 0 || sy >= H)
            continue;
        for (int x = 0; x < pointer.width; x++) {
            const int sx = ox + x;
            if (sx < 0 || sx >= W)
                continue;
            const uint32_t p = pointer.pixels[static_cast<size_t>(y) * pointer.width + x];
            if (p >> 24)
                dst[static_cast<size_t>(sy) * W + sx] = over(under[static_cast<size_t>(sy) * W + sx], p);
        }
    }
    screen_flip();
}

// --- game mode: the controllers for the program in front (v00.72) ----------------------------------
// As OrbisWeb gives a page that reads gamepads the controller: a program that opened a game controller
// (XInput, DirectInput, raw HID: its Wine process says so every second) gets the PS4's controllers as
// Xbox 360 controllers while its window is in front, and the pointer comes back with the desktop's own
// windows. L1+L2+R1+R2 held half a second gives the controller to the program in front, or back to the
// pointer, and remembers that for the program. A program given it that opened none gets it as keys and
// the mouse (KEY_MAP), for games without controller support.

// (PAD_LAUNCHERS: with the Library, above)
const ProcessView *process_view(int pid) {
    for (const ProcessView &p : process_views)
        if (p.pid == pid)
            return &p;
    return nullptr;
}

// (v01.56) what programs have of each controller (game_keys too), and the buttons held at a change of owner
PadState program_pads[PAD_COUNT];
PadHeldBack program_held[PAD_COUNT];
bool pad_picked = false;  // the quick menu's item changed the owner

bool touch_mouse_on() {
    const char *v = std::getenv("WINEPS4_PAD_TOUCH");
    return !v || std::strcmp(v, "0") != 0;
}

bool update_game_mode(const Input &in, double t) {
    static FrontProgram front;
    static std::map<int, double> front_since;
    PadFacts f;
    f.over = lib.shown ? "the Library is shown" : keyboard_active() ? "the PS4's keyboard is open"
           : desktop_in_front() ? "a window of the desktop's is in front" : nullptr;
    const uint64_t active = f.over ? 0 : winwin_active();
    const int pid = front.update(active ? winwin_pid(active) : 0, process_view(front.pid) != nullptr, f.over != nullptr, t);
    const ProcessView *p = pid ? process_view(pid) : nullptr;
    const std::string name = p ? lower(p->name) : std::string();
    const bool opened = p && p->controller;
    if (opened && pad_opens.insert(name).second)
        save_desktop();
    std::string told;
    if (in.pad_chord) {
        if (!pid || name.empty()) {
            told = "No program in front to give the controller to";
        } else if (game.on && game.pid == pid) {
            pad_declined.insert(name), pad_given.erase(name);
        } else {
            pad_given.insert(name), pad_declined.erase(name);
        }
        save_desktop();
    }
    f.pid = pid, f.named = !name.empty(), f.opened = opened;
    f.given = pad_given.count(name), f.declined = pad_declined.count(name), f.opened_before = pad_opens.count(name);
    f.launcher = std::any_of(std::begin(PAD_LAUNCHERS), std::end(PAD_LAUNCHERS), [&](const char *l) { return name == l; });
    f.mode = pad_mode == PadMode::Pointer ? 1 : pad_mode == PadMode::Programs ? 2 : 0;
    std::erase_if(front_since, [](const auto &e) { return !process_view(e.first); });  // (ended: its number may come again)
    f.front_for = pid ? t - front_since.try_emplace(pid, t).first->second : 0;
    PadOwner owner = pad_owner(f);
    if (menu.open || dialog.open || popup != Popup::None)
        owner = PadOwner{false, false, "a menu or dialog of the desktop's is open"};  // (the pointer's)
    const bool on = owner.on, keys = owner.keys;
    if (on != game.on || keys != game.keys || (on && pid != game.pid)) {
        const std::string title = pid ? winwin_title(pid) : std::string();
        const std::string who = !title.empty() ? title : p ? p->name : std::string("The program");
        if (on && keys)
            told = "Controller: " + who + " as keys and mouse (hold L1+L2+R1+R2 for the pointer)";
        else if (on)
            told = "Controller: " + who + " (hold L1+L2+R1+R2 for the pointer)";
        else if (game.on)
            told = "Controller: the pointer" + std::string(pid ? " (hold L1+L2+R1+R2 to give it to " + who + ")" : "");
    }
    const bool shown = !told.empty() && in.pad;
    if (shown)
        toast = Toast{told, t + 4};
    game.on = on, game.keys = keys, game.pid = pid, game.name = name;
    // (v01.31) the quick menu open: its buttons are the desktop's (the program's choice stays as it was);
    // after it closed, the program gets none until all that closed it are let go
    const bool give = on && !qmenu.open;
    input_set_game_mode(give);
    // (v01.56) the touch pad as the mouse while the program shows a pointer (padowner.h: TouchMouse)
    input_set_touch_mouse(give && !keys && touch_mouse_on(), give && winwin_cursor(pid).kind != WinCursor::Hidden);
    // the programs' controllers: as they are while one has them (not as keys), else nothing pressed; when it
    // gets them (the quick menu closed, L1+L2+R1+R2), nothing until each one's buttons were let go (v01.56)
    static int given_to = 0;
    if ((give ? pid : 0) != given_to) {
        given_to = give ? pid : 0;
        for (PadHeldBack &h : program_held)
            h.all();
    }
    for (int i = 0; i < PAD_COUNT; i++) {
        PadState none;
        none.connected = in.pads[i].connected;
        program_pads[i] = give ? program_held[i].pass(in.pads[i]) : none;
        gamepad_set(i, keys ? none : program_pads[i]);
    }
    // (v01.56) who has them now, in wine.log
    static std::string logged;
    const std::string has = qmenu.open ? std::string("the quick menu") : on ? name + (keys ? ", as keys and the mouse" : "") : "the pointer";
    if (has != logged) {
        logged = has;
        input_pad_log("%s has the controller (%s)", has.c_str(),
                      qmenu.open ? "opened" : in.pad_chord && pid ? "L1+L2+R1+R2" : pad_picked ? "picked in the quick menu" : owner.why);
    }
    pad_picked = false;
    return shown;
}

// Keys and the mouse from the first controller, for a game without controller support (#13's layout):
// left stick WASD, right stick the mouse, R2/L2 the mouse's buttons, R1/L1 its wheel, Cross Space,
// Square E, Circle Ctrl, Triangle R, OPTIONS Esc, touch pad Tab, L3 Shift, R3 V, the D-pad 1-4
struct KeyMap {
    uint16_t pad;  // PS4_PAD_*
    uint16_t vk, scan;
};
const KeyMap KEY_MAP[] = {
    {0x1000 /* A */, 0x20, 0x39},         {0x4000 /* X */, 'E', 0x12},       {0x2000 /* B */, 0x11, 0x1d},
    {0x8000 /* Y */, 'R', 0x13},          {0x0010 /* START */, 0x1b, 0x01}, {0x0020 /* BACK */, 0x09, 0x0f},
    {0x0040 /* L3 */, 0x10, 0x2a},        {0x0080 /* R3 */, 'V', 0x2f},      {0x0001 /* up */, '1', 0x02},
    {0x0008 /* right */, '2', 0x03},      {0x0002 /* down */, '3', 0x04},    {0x0004 /* left */, '4', 0x05},
};
struct StickKey {
    uint16_t vk, scan;
};
const StickKey STICK_KEYS[4] = {{'W', 0x11}, {'S', 0x1f}, {'A', 0x1e}, {'D', 0x20}};  // up, down, left, right

void game_keys(float dt) {
    static PadState last;
    static uint8_t sticks = 0;  // STICK_KEYS held
    static float rem_x = 0, rem_y = 0, wheel_wait = 0;
    static uint32_t buttons = 0;  // the mouse's buttons held (1 left, 2 right)
    PadState s;
    if (game.on && game.keys)
        for (const PadState &p : program_pads)  // (v01.56: the first connected one, not only the first user's)
            if (p.connected) {
                s = p;
                break;
            }
    for (const KeyMap &k : KEY_MAP)
        if ((s.buttons & k.pad) != (last.buttons & k.pad))
            winwin_key(k.vk, (s.buttons & k.pad) != 0, k.scan);
    uint8_t now = 0;
    if (s.ly > 13000) now |= 1;
    if (s.ly < -13000) now |= 2;
    if (s.lx < -13000) now |= 4;
    if (s.lx > 13000) now |= 8;
    for (int i = 0; i < 4; i++)
        if ((now ^ sticks) & (1 << i))
            winwin_key(STICK_KEYS[i].vk, (now >> i) & 1, STICK_KEYS[i].scan);
    sticks = now;
    // the right stick: the mouse, faster the further it is pushed (about 1200 px/s at the stick speed 10)
    const auto stick = [](int16_t v) {
        const float f = v / 32767.f;
        return std::fabs(f) < 0.15f ? 0.f : (f - std::copysign(0.15f, f)) / 0.85f;
    };
    const float fx = stick(s.rx), fy = -stick(s.ry);
    rem_x += fx * std::fabs(fx) * 120.f * stick_speed * dt;
    rem_y += fy * std::fabs(fy) * 120.f * stick_speed * dt;
    const int dx = static_cast<int>(rem_x), dy = static_cast<int>(rem_y);
    rem_x -= dx, rem_y -= dy;
    uint32_t flags = (dx || dy) ? 0x0001 /* MOVE */ : 0;
    const uint32_t held = (s.right_trigger > 100 ? 1u : 0u) | (s.left_trigger > 100 ? 2u : 0u);
    if ((held & 1) && !(buttons & 1)) flags |= 0x0002;  // LEFTDOWN
    if (!(held & 1) && (buttons & 1)) flags |= 0x0004;  // LEFTUP
    if ((held & 2) && !(buttons & 2)) flags |= 0x0008;  // RIGHTDOWN
    if (!(held & 2) && (buttons & 2)) flags |= 0x0010;  // RIGHTUP
    buttons = held;
    int wheel = 0;
    const bool up = s.buttons & 0x0200 /* RB */, down = s.buttons & 0x0100 /* LB */;
    if (up || down) {
        if ((wheel_wait -= dt) <= 0) {
            wheel = up ? 120 : -120;
            wheel_wait = 0.15f;
        }
    } else {
        wheel_wait = 0;
    }
    if (wheel)
        flags |= 0x0800;  // WHEEL
    if (flags)
        winwin_mouse_by(dx, dy, flags, wheel);
    last = s;
}

// (v01.56) The PS4's keyboard is open and the desktop waits for it: programs have nothing pressed meanwhile
// (a stick held when it opened stayed pushed until it closed), nor what is held when it closes
void programs_let_go(float dt) {
    for (int i = 0; i < PAD_COUNT; i++) {
        program_pads[i] = PadState{};
        program_pads[i].connected = last_input.pads[i].connected;
        program_held[i].all();
        gamepad_set(i, program_pads[i]);
    }
    game_keys(dt);
    release_wine_buttons(~0u);
}

// --- the quick menu (v01.31) -------------------------------------------------------------------------
// The controller's buttons for it (Settings > System > Quick menu; the touch pad + L1 + R1) open it over
// whatever is in front, a game too, and close it again. Quit the game in front (asked to close, ended if
// it still runs 6 s later), give the controller to it or back to the pointer, type into it with the PS4's
// keyboard, the Library, restart WinePS4 or exit to the PS4's menu. The game keeps running under it.
// (v01.56) Each item is its label alone, with what it is set to at its right; asked twice, it says so itself.
struct QuickItem {
    std::string label, action;
    bool enabled = true;
    std::string value;  // at the right: who has the controller, On or Off
    bool on = false;    // (the value in the accent colour)
};

std::vector<QuickItem> quick_items() {
    std::vector<QuickItem> items;
    const auto asks = [](const char *action) { return qmenu.confirm == action; };
    items.push_back({qmenu.pid ? "Resume" : "Close menu", "resume"});
    items.push_back({asks("quit") ? "Quit game?" : "Quit game", "quit", qmenu.pid != 0});
    items.push_back({"Controller", "pad", !qmenu.name.empty(), qmenu.name.empty() ? "" : qmenu.game_on ? "Game" : "Pointer", qmenu.game_on});
    items.push_back({"Keyboard", "keyboard", qmenu.pid != 0});
    items.push_back({"Library", "library", !lib.shown});
    items.push_back({"Frame counter", "counter", true, frame_counter ? "On" : "Off", frame_counter});
    items.push_back({asks("restart") ? "Restart WinePS4?" : "Restart WinePS4", "restart"});
    items.push_back({asks("exit") ? "Exit to PS4 menu?" : "Exit to PS4 menu", "exit"});
    return items;
}

// At the right of the screen, so that the game (and the frame counter at the left) stays in view; the last two,
// which end everything, a little apart
constexpr int QUICK_W = 580, QUICK_HEAD = 172, QUICK_ITEM = 68, QUICK_FOOT = 72, QUICK_GAP = 21, QUICK_LAST = 2, QUICK_RIGHT = 64;
Rect quick_rect() {
    const int h = QUICK_HEAD + static_cast<int>(quick_items().size()) * QUICK_ITEM + QUICK_GAP + QUICK_FOOT;
    return Rect{W - QUICK_RIGHT - QUICK_W, (H - h) / 2, QUICK_W, h};
}
Rect quick_item_rect(int i) {
    const Rect r = quick_rect();
    const int gap = i >= static_cast<int>(quick_items().size()) - QUICK_LAST ? QUICK_GAP : 0;
    return Rect{r.x + 14, r.y + QUICK_HEAD + i * QUICK_ITEM + gap, r.w - 28, QUICK_ITEM - 6};
}

// (v01.56) The pointer over the quick menu is the desktop's: the program under it isn't told of its movement,
// and it is back where it was when the menu closes. It chooses once it was moved some way: opening the menu
// presses the touch pad, and the thumb's slip chose the item in the middle of the screen.
struct QuickPointer {
    float x = 0, y = 0, travel = 0;
    bool used() const { return travel > 30; }
} quick_pointer;

void open_quick() {
    qmenu = QuickMenu{};
    qmenu.open = true;
    quick_pointer = QuickPointer{last_input.x, last_input.y, 0};
    const uint64_t front = desktop_in_front() || lib.shown ? 0 : winwin_active();
    qmenu.pid = front ? winwin_pid(front) : 0;
    qmenu.hwnd = front;
    const ProcessView *p = qmenu.pid ? process_view(qmenu.pid) : nullptr;
    qmenu.title = qmenu.pid ? winwin_title(qmenu.pid) : std::string();
    if (qmenu.title.empty() && p)
        qmenu.title = p->name;
    qmenu.name = p ? lower(p->name) : std::string();
    qmenu.game_on = game.on && game.pid == qmenu.pid;
    menu.open = false;  // (the desktop's own menus close under it)
    popup = Popup::None;
    input_set_game_mode(false);  // (its buttons from the next reading of the controller)
}

void close_quick() {
    qmenu.open = false;
    qmenu.confirm.clear();
    input_held_back = true;    // (the desktop: until the buttons are let go; the program: update_game_mode)
    if (qmenu.pid)
        input_warp(quick_pointer.x, quick_pointer.y);
}

void quick_pick(const QuickItem &it, double t) {
    if (!it.enabled)
        return;
    const std::string &a = it.action;
    if ((a == "quit" || a == "restart" || a == "exit") && qmenu.confirm != a) {
        qmenu.confirm = a;  // (the label asks for Cross again)
        return;
    }
    const std::string who = qmenu.title.empty() ? std::string("the program") : qmenu.title;
    if (a == "resume") {
        close_quick();
    } else if (a == "quit") {
        winwin_command(qmenu.hwnd, 0xf060);  // SC_CLOSE
        quit_wait = QuitWait{qmenu.pid, t + 6, who};
        toast = Toast{"Quitting " + who, t + 4};
        close_quick();
    } else if (a == "pad") {
        if (qmenu.game_on)
            pad_declined.insert(qmenu.name), pad_given.erase(qmenu.name);
        else
            pad_given.insert(qmenu.name), pad_declined.erase(qmenu.name);
        pad_picked = true;
        save_desktop();
        close_quick();  // (game mode tells the new owner in a toast)
    } else if (a == "keyboard") {
        close_quick();
        if (keyboard_open("Type into " + who, "")) {
            text_request = TextRequest{};
            text_request.what = TextFor::Wine;
        }
    } else if (a == "counter") {
        qmenu.confirm.clear();
        set_frame_counter(!frame_counter);  // (the menu stays: the counter shows at once)
    } else if (a == "library") {
        close_quick();
        show_library(true);
    } else if (a == "restart") {
        ps4_end_programs();
        const int r = sceSystemServiceLoadExec("/app0/eboot.bin", nullptr);
        char text[120];
        std::snprintf(text, sizeof text, "WinePS4 could not restart itself (%08x).", static_cast<unsigned>(r));
        close_quick();
        show_message("Restart WinePS4", text);
    } else if (a == "exit") {
        ps4_boot_trace("shell: exit to the PS4 menu (the quick menu)");
        ps4_end_programs();
        usbmouse_stop();
        exit(0);
    }
}

// Once a frame, before the desktop's own handling of the input: true when something changed. While the
// quick menu is open (or Settings takes new buttons for it), this frame's buttons are taken from `in`.
bool quick_input(Input &in, double t) {
    bool changed = false;
    // a program asked to quit that still runs 6 s later is ended (Task Manager's End task)
    if (quit_wait.pid) {
        if (!process_view(quit_wait.pid)) {
            quit_wait = QuitWait{};
        } else if (t >= quit_wait.at) {
            ps4_local_kill(quit_wait.pid);
            toast = Toast{"Ended " + quit_wait.title + " (it did not close within 6 seconds)", t + 4};
            quit_wait = QuitWait{};
            changed = true;
        }
    }
    const bool was_open = qmenu.open;
    const auto take_buttons = [&] {
        in.pressed = in.released = in.repeat = in.held = 0;
        in.scroll = 0;
        in.wheel = 0;
        in.pad_chord = in.pad_close = in.pad_quick = false;
        if (was_open || qmenu.open) {  // (v01.56: the pointer's movement too)
            in.moved = false;
            in.pointer_dx = in.pointer_dy = in.mouse_dx = in.mouse_dy = in.mouse_raw_dx = in.mouse_raw_dy = 0;
        }
    };
    // Settings > System > Quick menu > Change: the buttons held together 2 seconds
    if (quick_set.active) {
        const uint32_t b = in.pad_raw;
        if (quick_set.wait_release) {
            if (!b)
                quick_set.wait_release = false;
        } else if (b != quick_set.buttons) {
            quick_set.buttons = b;
            quick_set.since = t;
            changed = true;
        } else if (b && t - quick_set.since >= 2.0) {
            std::string why;
            if (__builtin_popcount(b) == 1) {  // (one button alone: not now after all)
                quick_set = QuickCapture{};
                toast = Toast{"Quick menu: still " + (quick_buttons ? input_buttons_name(quick_buttons) : std::string("off")), t + 3};
                input_held_back = true;
            } else if (input_combo_taken(b, why)) {
                quick_set.note = why + ": hold others";
                quick_set.wait_release = true;
            } else {
                quick_buttons = b;
                input_set_quick_combo(b);
                save_desktop();
                quick_set = QuickCapture{};
                toast = Toast{"Quick menu: " + input_buttons_name(b), t + 4};
                input_held_back = true;
            }
            changed = true;
        }
        if (quick_set.active && !b && t - quick_set.started > 20) {
            quick_set = QuickCapture{};  // (nothing held for a while: the buttons stay as they were)
            changed = true;
        }
        take_buttons();
        return changed;
    }
    if (in.pad_quick) {
        if (qmenu.open)
            close_quick();
        else
            open_quick();
        take_buttons();
        return true;
    }
    if (!qmenu.open)
        return changed;
    const auto items = quick_items();
    const int n = static_cast<int>(items.size());
    // the pointer (touch pad, mouse) over an item chooses it
    // (a USB mouse chooses at once: no thumb's slip)
    quick_pointer.travel += std::hypot(in.pointer_dx, in.pointer_dy) + (in.mouse_dx != 0 || in.mouse_dy != 0 ? 31 : 0);
    if (quick_pointer.used() && (in.pointer_dx != 0 || in.pointer_dy != 0)) {
        for (int i = 0; i < n; i++)
            if (items[i].enabled && quick_item_rect(i).contains(in.x, in.y) && (qmenu.sel != i || !qmenu.pointer)) {
                if (qmenu.sel != i)
                    qmenu.confirm.clear();  // (as with the D-pad)
                qmenu.sel = i, qmenu.pointer = true;
                changed = true;
            }
    }
    if (in.repeat & (BTN_UP | BTN_DOWN)) {
        const int step = (in.repeat & BTN_UP) ? -1 : 1;
        int i = qmenu.sel;
        for (int k = 0; k < n; k++) {
            i = (i + step + n) % n;
            if (items[i].enabled)
                break;
        }
        if (i != qmenu.sel)
            qmenu.confirm.clear();
        qmenu.sel = i, qmenu.pointer = false;
        quick_pointer.travel = 0;
        changed = true;
    }
    if (in.pressed & BTN_CLICK) {
        int i = qmenu.sel;
        if (qmenu.pointer) {  // (the pointer chose last: the item under it; a click outside the menu resumes)
            i = -1;
            for (int k = 0; k < n; k++)
                if (quick_item_rect(k).contains(in.x, in.y))
                    i = k;
            if (i < 0 && !quick_rect().contains(in.x, in.y))
                i = 0;
        }
        if (i >= 0 && i < n) {
            qmenu.sel = i;
            quick_pick(items[i], t);
        }
        changed = true;
    } else if (in.pressed & (BTN_BACK | BTN_START)) {
        if (!qmenu.confirm.empty())
            qmenu.confirm.clear();  // (Circle: not this one after all)
        else
            close_quick();
        changed = true;
    }
    take_buttons();
    return changed;
}

// (the processes looked at again) The program the menu was opened over ended under it: nothing is in front now,
// so nothing to quit, type into or give the controller to
bool quick_program_ended() {
    if (!qmenu.open || !qmenu.pid || process_view(qmenu.pid) || winwin_pid(qmenu.hwnd))
        return false;
    qmenu.pid = 0, qmenu.hwnd = 0, qmenu.game_on = false, qmenu.sel = 0;
    qmenu.title.clear(), qmenu.name.clear(), qmenu.confirm.clear();
    return true;
}

// The program in front as the Library has it (its name and cover), for the menu's top
const LibraryItem *quick_library_item() {
    const ProcessView *p = qmenu.pid ? process_view(qmenu.pid) : nullptr;
    if (!p)
        return nullptr;
    const std::string path = lower(console_path(p->image));
    for (const LibraryItem &it : lib.items)
        if (!it.path.empty() && lower(console_path(it.path)) == path)
            return &it;
    for (const LibraryItem &it : lib.items)  // (a Steam game: a program in its folder)
        if (!it.appid.empty() && !it.folder.empty() && path.rfind(lower(it.folder) + "/", 0) == 0)
            return &it;
    return nullptr;
}

// An item's icon: lines in the row's own colour (the other icons are coloured, and lost on the chosen row)
void quick_icon(Canvas &c, const std::string &action, float cx, float cy, Color col, Color bg) {
    constexpr float T = 2.6f;
    const auto box = [&](float x0, float y0, float x1, float y1, int radius) {  // (a rounded frame)
        const int x = static_cast<int>(cx + x0), y = static_cast<int>(cy + y0), w = static_cast<int>(x1 - x0), h = static_cast<int>(y1 - y0);
        c.fill_round_rect(x, y, w, h, radius, col);
        c.fill_round_rect(x + 3, y + 3, w - 6, h - 6, std::max(1, radius - 3), bg);
    };
    if (action == "resume" && !qmenu.pid) {  // (nothing to go on with: back)
        c.line(cx - 11, cy, cx + 11, cy, T, col);
        c.line(cx - 11, cy, cx - 3, cy - 8, T, col);
        c.line(cx - 11, cy, cx - 3, cy + 8, T, col);
    } else if (action == "resume") {  // play
        c.line(cx - 7, cy - 10, cx + 10, cy, T, col);
        c.line(cx + 10, cy, cx - 7, cy + 10, T, col);
        c.line(cx - 7, cy + 10, cx - 7, cy - 10, T, col);
    } else if (action == "quit") {
        c.line(cx - 9, cy - 9, cx + 9, cy + 9, T, col);
        c.line(cx - 9, cy + 9, cx + 9, cy - 9, T, col);
    } else if (action == "pad") {
        box(-15, -9, 15, 10, 9);
        c.line(cx - 10, cy, cx - 4, cy, T, col);
        c.line(cx - 7, cy - 3, cx - 7, cy + 3, T, col);
        c.fill_circle(cx + 7, cy, 2.6f, col);
    } else if (action == "keyboard") {
        box(-15, -10, 15, 10, 4);
        for (int k = 0; k < 4; k++)
            c.fill_circle(cx - 8.5f + k * 5.6f, cy - 3, 1.7f, col);
        c.line(cx - 6, cy + 4, cx + 6, cy + 4, T, col);
    } else if (action == "library") {  // four covers
        for (int k = 0; k < 4; k++) {
            const float x = k % 2 ? 1.f : -12.f, y = k / 2 ? 1.f : -12.f;
            box(x, y, x + 11, y + 11, 3);
        }
    } else if (action == "counter") {  // a dial and its hand
        arc(c, cx, cy + 3, 12, 3.14159f * 0.9f, 3.14159f * 2.1f, T, col);
        c.line(cx, cy + 3, cx + 5, cy - 4, T, col);
        c.fill_circle(cx, cy + 3, 2.6f, col);
    } else if (action == "restart") {  // round, an arrow at its end
        arc(c, cx, cy, 10, 0.1f, 5.1f, T, col);
        c.line(cx + 6.5f, cy - 8.5f, cx + 1.5f, cy - 14, T, col);
        c.line(cx + 6.5f, cy - 8.5f, cx - 0.5f, cy - 4.5f, T, col);
    } else if (action == "exit") {  // power
        arc(c, cx, cy + 1, 10, -0.95f, 4.09f, T, col);
        c.line(cx, cy - 12, cx, cy - 1, T, col);
    }
}

// What the menu's sheet has on it, drawn at (x, y): the program's cover (or its icon), its name in two lines at most, the
// items, the buttons
void draw_quick_sheet(Canvas &c, int x, int y, const std::string &title, const Image *cover, const Image *icon, const char *clock) {
    const auto items = quick_items();
    const Rect r = quick_rect();
    const int dx = x - r.x, dy = y - r.y;
    int tx = x + 28;
    if (cover) {
        c.blit(*cover, tx, y + 26);
        tx += cover->width + 22;
    } else {
        c.fill_round_rect(tx, y + 38, 90, 90, 14, HOVER);
        if (icon)
            c.blit(*icon, tx + 45 - icon->width / 2, y + 83 - icon->height / 2);
        else
            draw_icon(c, qmenu.pid ? Icon::Program : Icon::Logo, tx + 45.f, y + 83.f, 56);
        tx += 90 + 22;
    }
    // (the first line ends at a word)
    constexpr int TITLE_PX = 30;
    const int room = x + r.w - 28 - tx;
    size_t cut = title.size();
    while (cut != std::string::npos && c.text_width(title.substr(0, cut), TITLE_PX, Weight::Bold) > room)
        cut = cut ? title.rfind(' ', cut - 1) : std::string::npos;
    if (cut == title.size() || cut == std::string::npos || cut == 0) {
        c.text(tx, y + 94, title, TITLE_PX, TEXT, Weight::Bold, room);
    } else {
        c.text(tx, y + 76, title.substr(0, cut), TITLE_PX, TEXT, Weight::Bold);
        c.text(tx, y + 113, title.substr(cut + 1), TITLE_PX, TEXT, Weight::Bold, room);
    }
    for (int i = 0; i < static_cast<int>(items.size()); i++) {
        const QuickItem &it = items[i];
        Rect ir = quick_item_rect(i);
        ir.x += dx, ir.y += dy;
        if (i == static_cast<int>(items.size()) - QUICK_LAST)
            c.fill_rect(ir.x + 14, ir.y - 3 - QUICK_GAP / 2, ir.w - 28, 1, LINE);
        const bool chosen = i == qmenu.sel && it.enabled, asks = !qmenu.confirm.empty() && it.action == qmenu.confirm;
        const Color back = !chosen ? DIALOG_BG : asks ? CLOSE_RED : ACCENT;
        const Color fg = !it.enabled ? DISABLED : !chosen ? TEXT : asks ? rgb(0xffffff) : ACCENT_TEXT;
        if (chosen)
            c.fill_round_rect(ir.x, ir.y, ir.w, ir.h, 10, back);
        const int cy = ir.y + ir.h / 2;
        quick_icon(c, it.action, ir.x + 36.f, static_cast<float>(cy), fg, back);
        const int lx = ir.x + 72, lw = c.text(lx, cy + 9, it.label, 25, fg, chosen ? Weight::Bold : Weight::Regular);
        const int right = ir.x + ir.w - 22;
        if (asks) {
            static const char *const AGAIN = "again to confirm";
            const int w = c.text_width(AGAIN, 20);
            if (lx + lw + 30 + w < right) {
                c.cross_button(right - w - 22.f, static_cast<float>(cy), 13);
                c.text(right - w, cy + 7, AGAIN, 20, fg);
            }
        } else if (!it.value.empty()) {
            c.text(right - c.text_width(it.value, 23, Weight::Bold), cy + 8, it.value, 23, chosen ? fg : it.on ? ACCENT : TEXT2, Weight::Bold);
        }
    }
    const int fy = y + r.h - 33;
    c.fill_rect(x + 1, y + r.h - QUICK_FOOT + 6, r.w - 2, 1, LINE);
    c.cross_button(x + 44.f, static_cast<float>(fy), 13);
    int fx = x + 66;
    fx += c.text(fx, fy + 7, "Select", 20, TEXT2) + 28;
    c.circle_button(fx + 13.f, static_cast<float>(fy), 13);
    c.text(fx + 35, fy + 7, qmenu.confirm.empty() ? "Close" : "Cancel", 20, TEXT2);
    c.text(x + r.w - 32 - c.text_width(clock, 20), fy + 7, clock, 20, TEXT2);
}

// Over everything. The sheet is drawn once for each change (another row, a value, the minute) and kept as a
// sprite: over a game's frames only that goes on, not its texts, shadow and shapes again for each of them.
void draw_quick_menu(Canvas &c) {
    const LibraryItem *const item = quick_library_item();
    const Image *const cover = item ? library_cover(*item, 80, 120) : nullptr;
    const ProcessView *const p = qmenu.pid ? process_view(qmenu.pid) : nullptr;
    const Image *const icon = cover || !p ? nullptr : program_icon(console_path(p->image), 64);
    std::string title = item && !item->title.empty() ? item->title : qmenu.title;
    while (!title.empty() && title.back() == ' ')
        title.pop_back();
    if (title.empty())
        title = qmenu.pid ? "Program" : "WinePS4";
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char clock[16];
    std::strftime(clock, sizeof clock, "%H:%M", &local);
    std::string key = title + "|" + clock + (cover ? "|cover " + item->cover : icon ? "|icon" : "") + (light_theme ? "|light|" : "|dark|") +
                      std::to_string(qmenu.pid) + "|" + std::to_string(qmenu.sel) + "|" + qmenu.confirm;
    for (const QuickItem &it : quick_items())
        key += "|" + it.label + "=" + it.value + (it.enabled ? "" : "-");
    static std::string drawn;
    static Image sheet;
    const Rect r = quick_rect();
    if (key != drawn) {
        drawn = key;
        // (its shadow and rounded frame, made once for each theme; what is on it lies where the frame is opaque)
        static Image frame;
        static bool frame_light = false;
        const int w = r.w + 2 * SHADOW, h = r.h + 2 * SHADOW;
        if (frame.width != w || frame.height != h || frame_light != light_theme) {
            frame_light = light_theme;
            frame = make_sprite(w, h, [&](Canvas &s) {
                s.blit(shadow_for(r.w, r.h, true), 0, 0);
                panel(s, SHADOW, SHADOW, r.w, r.h, 16, DIALOG_BG, POPUP_BORDER);
            });
        }
        Canvas on(w, h);
        std::copy(frame.pixels.begin(), frame.pixels.end(), on.data());
        draw_quick_sheet(on, SHADOW, SHADOW, title, cover, icon, clock);
        sheet = frame;
        for (size_t i = 0; i < sheet.pixels.size(); i++)
            if (sheet.pixels[i] >> 24 == 0xff)
                sheet.pixels[i] = on.data()[i];
    }
    // (the game darker around it; not where the sheet covers it whole, within its rounded corners' rows)
    const Color dim = rgb(0x000000, 0x70);
    const int top = r.y + 16, bottom = r.y + r.h - 16;
    c.fill_rect(0, 0, W, top, dim);
    c.fill_rect(0, bottom, W, H - bottom, dim);
    c.fill_rect(0, top, r.x + 1, bottom - top, dim);
    c.fill_rect(r.x + r.w - 1, top, W - r.x - r.w + 1, bottom - top, dim);
    c.blit(sheet, r.x - SHADOW, r.y - SHADOW);
}

// (v01.58) Each turn: the updates' thread is told whether a program runs (it waits meanwhile), what it has to say
// is shown once no game is in front and no other toast is up, and its card follows. True: something to draw
bool updates_step(double t) {
    static double listed = -1;
    static bool others = false;  // (one a launcher or start.exe started, or whose launcher is gone)
    if (listed != processes_when) {
        listed = processes_when;
        others = std::any_of(process_views.begin(), process_views.end(),
                             [](const ProcessView &v) { return !v.windows_own && ps4_is_open_program(v.image.c_str()); });
    }
    bool runs = others;
    if (!runs) {
        std::lock_guard lock(program_lock);
        runs = !programs_running.empty();
    }
    updates_turn(ps4_wine_ready() != 0, runs);
    programs_run = runs;
    const bool program_in_front = !lib.shown && !desktop_in_front() && winwin_active();
    // (its window isn't there yet, and it comes over the Library)
    const bool program_comes = runs && lib.shown && lib.following;
    static std::string text;  // (its toast: gone as soon as a game comes in front)
    if (program_in_front && !text.empty()) {
        const bool up = toast.text == text;
        text.clear();
        if (up)
            toast.text.clear();
        return up;
    }
    if (toast.text.empty() && !program_in_front && !program_comes && !qmenu.open && !job_status().running && updates_message(text)) {
        toast = Toast{text, t + 8};
        return true;
    }
    static unsigned drawn = 0;
    static double drawn_at = 0;
    if (updates_serial() == drawn || t - drawn_at < 0.5 || lib.shown || winwin_full_screen() ||
        std::none_of(windows.begin(), windows.end(), [](const Window &w) { return w.kind == Kind::Settings && w.page == PAGE_SYSTEM && !w.minimized; }))
        return false;
    drawn = updates_serial();
    drawn_at = t;
    return true;
}

void block_wine_signals() {
    // Wine's signals go to Wine's threads (by thread id): a process-wide one landing here would run
    // Wine's handler on a thread without a TEB
    sigset_t set;
    sigemptyset(&set);
    for (int sig : {1, 2, 3, 13, 14, 15, 16, 20, 23, 30, 31})  // FreeBSD: HUP INT QUIT PIPE ALRM TERM URG CHLD IO USR1 USR2
        sigaddset(&set, sig);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
}

} // namespace

} // namespace shell

using namespace shell;

extern "C" void ps4_shell_output(const char *text, size_t len) {
    {
        std::lock_guard lock(output_lock);
        if (output_pending.size() < (4u << 20))  // (4 MiB at most while the desktop's loop is away)
            output_pending.append(text, len);
    }
    output_changed = true;  // (v01.65: up to v01.64 each line in wine.log had the whole screen drawn, before a game's threads)
}

extern "C" void ps4_shell_status(const char *text) {
    std::lock_guard lock(program_lock);
    program_status = text ? text : "";
    program_changed = true;
}

extern "C" void ps4_shell_program_exited(int pid, int code) {
    last_exit_code = code;
    last_exit_pid = pid;
    exits++;
    if (pid > 0 && pid == tricks_pid.load()) {
        tricks_code = code;
        tricks_ended = true;
    }
    {
        std::lock_guard lock(program_lock);
        auto it = programs_running.find(pid);
        if (it == programs_running.end())
            return;  // (not one the desktop started)
        note_end(it->second, code);
        programs_running.erase(it);
    }
    program_changed = true;
}

extern "C" void ps4_shell_notice(const char *text) {
    {
        std::lock_guard lock(program_lock);
        ended_toasts.push_back(text);
    }
    program_changed = true;
}

// launch.txt, run.txt (from the port's setup thread): started on the desktop's thread (launch_queue)

extern "C" void ps4_shell_launch(char **args) {
    std::vector<std::string> a;
    for (int i = 0; args[i]; i++)
        a.push_back(args[i]);
    std::lock_guard lock(launch_lock);
    launch_queue.push_back(a);
}

extern "C" void ps4_shell_run(const char *) {
    block_wine_signals();
    ps4_audio_start();  // (programs' sound, also without a screen)
    if (!screen_open()) {
        // no screen: nothing to show; programs from run.txt still run
        for (;;) {
            sleep(1);
            ps4_desktop_beat();
            std::vector<std::vector<std::string>> queue;
            {
                std::lock_guard lock(launch_lock);
                queue.swap(launch_queue);
            }
            for (const auto &a : queue)
                launch(a);
        }
    }
    ps4_start_step("the screen is open");
    input_open();
    winwin_start();
    gamepad_start();  // (programs' controllers: winebus connects)
    load_desktop();
    // (v01.56) DXVK's counter for every game, which Settings' card turned on before: WinePS4's own now
    if (env_get("DXVK_HUD") == "fps") {
        env_set("DXVK_HUD", "");
        set_frame_counter(true);
    }
    apply_display_area();
    if (lib.start)
        show_library(false);  // (Settings > System > Start screen: the Library)
    for (int i = 0; i < 2; i++)
        update_switch[i] = env_get(UPDATE_KEYS[i]) != "0";
    updates_start(update_version(), update_switch[0], update_switch[1]);
    desktop_started = now_seconds();
    hwkeyboard_open();  // (a USB keyboard: the desktop's windows and programs take its keys)
    // the pointers, at Settings' size (made again when it changes)
    static const float POINTER_SIZES[] = {0.75f, 1.f, 1.4f, 1.9f};
    int pointers_size = -1;
    Image pointer, ibeam, resize_ew, resize_ns, resize_nwse, resize_nesw;
    const Image no_pointer;  // (a program hid its cursor)
    Canvas scene(W, H);
    metrics = &scene;
    bool dirty = true, programs_dirty = false, direct_shown = false;
    Image fade_from;  // (v01.65: the screen before, while the next one comes over it)
    double fade_since = 0;
    int last_minute = -1;
    double last = now_seconds(), last_job_frame = 0;
    float last_px = -1, last_py = -1;
    const Image *last_cursor = nullptr;
    size_t last_cursor_sig = 0;
    unsigned int seen_warps = ps4_server_cursor.warps;
    float capture_rem_x = 0, capture_rem_y = 0;
    for (;;) {
        if (pointers_size != pointer_size) {
            pointers_size = pointer_size;
            const float s = POINTER_SIZES[std::clamp(pointer_size, 0, 3)];
            pointer = make_pointer(s), ibeam = make_ibeam_pointer(s);
            resize_ew = make_resize_pointer(1, 0, s), resize_ns = make_resize_pointer(0, 1, s);
            resize_nwse = make_resize_pointer(1, 1, s), resize_nesw = make_resize_pointer(1, -1, s);
            last_cursor = nullptr;
        }
        ps4_desktop_beat();  // (the freeze report: port/ps4_main.c)
        screen_gpu_done();   // (v00.89: also while nothing is drawn)
        const double t = now_seconds();
        const float dt = static_cast<float>(std::min(0.1, t - last));
        last = t;
        // (each phase marked: the freeze report tells where the loop stands, with no signal needed)
        ps4_desktop_phase("reading the controller");
        input_set_stick_dpad(lib.shown || qmenu.open);  // (the Library's grid, the quick menu: the left stick steps)
        Input in = input_poll(dt);
        last_input = in;

        // the system keyboard: the desktop waits while it's open, then takes its text
        if (keyboard_active()) {
            std::string text;
            ps4_desktop_phase("on the system keyboard");
            const int done = keyboard_poll(text);
            if (done == 0) {
                programs_let_go(dt);
                const timespec pause = {0, 16000000};
                nanosleep(&pause, nullptr);
                continue;
            }
            if (done > 0)
                finish_text(text);
            else
                text_request = TextRequest{};
            hwkeyboard_dialog_closed();
            input_held_back = true;  // until the buttons that closed it are let go
            dirty = true;
        }
        if (input_held_back && !in.held)
            input_held_back = false;
        const bool live = !input_held_back;
        // (v01.31) the quick menu, and Settings taking new buttons for it: they take this frame's buttons
        if (quick_input(in, t))
            dirty = true;
        // (v01.56) a button held down in a program and let go while the quick menu or the PS4's keyboard had the
        // input: the program is told too (it stayed held there until the next click)
        release_wine_buttons(qmenu.open ? ~0u : ~last_input.held & (live ? ~in.released : ~0u));

        ps4_desktop_phase("taking the programs' output");
        if (output_changed.exchange(false)) {
            take_output();
            if (!lib.shown && !winwin_full_screen() &&
                std::any_of(windows.begin(), windows.end(), [](const Window &w) { return w.kind == Kind::Terminal && !w.minimized; }))
                dirty = true;
        }
        if (program_changed.exchange(false)) {
            dirty = true;
            take_output();
            std::pair<std::string, std::string> failed;
            {
                std::lock_guard lock(program_lock);
                if (!ended_toasts.empty()) {
                    toast = Toast{ended_toasts.back(), t + 5};
                    ended_toasts.clear();
                }
                if (!start_errors.empty()) {
                    failed = start_errors.front();
                    start_errors.pop_front();
                    program_changed = !start_errors.empty();
                }
            }
            if (!failed.second.empty()) {  // (v01.65: from the thread that starts programs)
                lib.following = false, lib.last_launch.clear();
                lib.starting.clear();
                toast.text.clear();
                show_message(failed.first, failed.second);
            }
        }
        {
            std::vector<std::vector<std::string>> queue;
            {
                std::lock_guard lock(launch_lock);
                if (ps4_wine_ready())
                    queue.swap(launch_queue);
            }
            for (const auto &a : queue) {
                ps4_desktop_phase("starting a program");
                if (lib.shown && !lib.following) {  // (run.txt's, one started while Windows started: the Library steps aside for it)
                    lib.following = true;
                    lib.before.clear();
                    for (const WinTask &k : winwin_tasks())
                        lib.before.insert(k.hwnd);
                    lib.seen.clear();
                    lib.launched = t, lib.gone = 0, lib.returned = 0;
                }
                const std::string error = launch(a);
                if (!error.empty())
                    show_message("Run " + base_name(a.back()), error);
                dirty = true;
            }
        }
        ps4_desktop_phase("handling windows and input");
        // (v01.46) a Direct3D version's list or download: its progress on the page, its end
        {
            static double last_d3d_frame = 0;
            const D3dStatus d3d = d3d_status();
            if (gpage.open && (gpage.versions || gpage.tricks) && t - last_d3d_frame > (d3d.running ? 0.25 : 0.5) &&
                (d3d.running || (gpage.tricks && tricks_pid.load() > 0))) {
                last_d3d_frame = t;
                dirty = true;
            }
            if (d3d.finished) {
                d3d_acknowledge();
                const bool trick = d3d.installed.rfind("trick:", 0) == 0;
                if (gpage.open && gpage.tricks)
                    tricks_lists_refresh();
                else if (gpage.open)
                    versions_lists_refresh();
                if (!d3d.error.empty())
                    show_message(d3d.title + " stopped", d3d.error);
                else if (trick)
                    tricks_install(d3d.installed.substr(6));  // (v01.47: its files are there: tricks.exe next)
                else if (!d3d.installed.empty())
                    toast = Toast{d3d.installed + " is downloaded: pick it for every program here, or in a game's settings", t + 5};
                if (gpage.open)
                    game_page_keep_in_view();
                dirty = true;
            }
            tricks_watch(t);
            if (tricks_ended.exchange(false)) {
                tricks_pid = 0;
                tricks_installed(tricks_code.load());
                dirty = true;
            }
        }
        if (updates_step(t))
            dirty = true;
        // a copy, move or delete: its progress a few times a second, its end
        const JobStatus job = job_status();
        if (job.running && t - last_job_frame > 0.25) {
            last_job_frame = t;
            dirty = true;
        }
        if (job.finished) {
            job_acknowledge();
            refresh_all(job.touched);
            if (!job.error.empty())
                show_message(job.title + " stopped", job.error);
            else
                toast = Toast{job.title + ": done", t + 3};
            dirty = true;
        }

        // over a Windows program's window (and nothing of the desktop's open over it): the pointer,
        // its buttons and the wheel go to the program; a button pressed there goes on to it until
        // it's let go. Triangle opens the system keyboard for it.
        if (winwin_changed())
            programs_dirty = true;  // (their pixels alone: maybe a quick frame, below)
        program_text_events(t);
        program_tasks = winwin_tasks();
        if (icons_changed.exchange(false))
            dirty = true;
        // (v01.19) the Library: a program it started comes in front, and the Library comes back when it ends
        if (library_follow(t))
            dirty = true;
        if (library_covers_changed() && (lib.shown || qmenu.open))  // (the quick menu shows the game's)
            dirty = true;
        if (library_step(t))
            dirty = true;
        if (lib.shown)
            programs_dirty = false;  // (their windows are under it: nothing to show)
        // the programs' figures once a second (their taskbar icons; Task Manager shows them changing)
        const double figures_before = processes_when;
        refresh_processes();
        if (processes_when != figures_before && !lib.shown && !winwin_full_screen()) {  // (v01.65: not under a game)
            // (a program that came or went: its icon on the taskbar)
            static std::vector<int> listed;
            std::vector<int> now;
            for (const ProcessView &v : process_views)
                now.push_back(v.pid);
            if (now != listed ||
                std::any_of(windows.begin(), windows.end(), [](const Window &w) { return w.kind == Kind::TaskManager && !w.minimized; }))
                dirty = true;
            listed.swap(now);
            // (v01.65) a controller, mouse or keyboard that came or went, a shortcut a program put on the desktop: until now
            // the log's line about it had the screen drawn
            static std::vector<std::string> shown;
            std::vector<std::string> has{in.pad ? "pad" : "", in.mouse ? "mouse" : "", hwkeyboard_connected() ? "keyboard" : ""};
            for (const Entry &e : desktop_files())
                has.push_back(e.path);
            if (has != shown)
                dirty = true;
            shown.swap(has);
        }
        if (processes_when != figures_before && quick_program_ended())
            dirty = true;
        // the controllers: the program's in front (game mode), else the pointer's
        ps4_desktop_phase("giving the controllers");
        if (update_game_mode(in, t))
            dirty = true;
        ps4_desktop_phase("handling clicks");
        // OPTIONS + the touch pad's button held a second (v00.83): the program in front is asked to close, as
        // Alt+F4 does; the same again within 10 s while it still runs ends it (Task Manager's End task)
        if (in.pad_close && live) {
            static int asked_pid = 0;
            static double asked_at = -100;
            const uint64_t front = desktop_in_front() || lib.shown ? 0 : winwin_active();
            const int pid = front ? winwin_pid(front) : 0;
            if (!pid) {
                toast = Toast{"No program in front to close", t + 3};
            } else if (pid == asked_pid && t - asked_at < 10) {
                ps4_local_kill(pid);
                toast = Toast{"Ended " + winwin_title(pid), t + 3};
                asked_pid = 0;
            } else {
                winwin_command(front, 0xf060);  // SC_CLOSE
                toast = Toast{"Closing " + winwin_title(pid) + " (hold OPTIONS + touch pad again to end it)", t + 4};
                asked_pid = pid, asked_at = t;
            }
            dirty = true;
        }
        game_keys(dt);

        // a USB keyboard, as on a PC: the desktop's own window in front (Files, Notepad, ...), its menus
        // and dialogs take its keys, else the program with the focus does (also when the desktop's window
        // was in front before a program's full-screen one covered it). Its Windows key opens Start
        // (Windows+E Files, Windows+D the desktop), Ctrl+Shift+Esc Task Manager, Alt+Tab brings the next
        // program's window to the front (Alt+Shift+Tab the one before; the Tab isn't sent, as Windows
        // keeps it).
        {
            static bool win_held = false, win_used = false;
            static std::vector<uint64_t> switch_order;  // Alt+Tab's windows while Alt is held, the active one first
            static size_t switch_at = 0;
            const bool program_covers = winwin_full_screen();
            for (const KeyEvent &k : hwkeyboard_poll(dt)) {
                if (k.vkey == VK_LCONTROL || k.vkey == VK_RCONTROL || k.vkey == VK_CONTROL) key_ctrl = k.down;
                if (k.vkey == VK_LSHIFT || k.vkey == VK_RSHIFT || k.vkey == VK_SHIFT) key_shift = k.down;
                if (k.vkey == VK_LMENU || k.vkey == VK_RMENU || k.vkey == VK_MENU) {
                    key_alt = k.down;
                    if (!k.down)
                        switch_order.clear();
                }
                if (k.vkey == VK_CAPITAL && k.down) caps_lock = !caps_lock;
                const bool to_desktop = (desktop_on_top && focused() && !program_covers) || menu.open || dialog.open ||
                                        popup != Popup::None || program_tasks.empty() || lib.shown;
                if (k.vkey == 0x5b || k.vkey == 0x5c) {  // VK_LWIN, VK_RWIN: Start when let go alone
                    if (k.down)
                        win_held = true, win_used = false;
                    else if (win_held && !win_used && live) {
                        if (lib.shown)
                            hide_library();  // (Start is the desktop's)
                        popup = popup == Popup::None ? Popup::Start : Popup::None, dirty = true;
                    }
                    if (!k.down)
                        win_held = false;
                    continue;
                }
                if (win_held && k.down) {
                    win_used = true;
                    if ((k.vkey == 'E' || k.vkey == 'D') && live && lib.shown)
                        hide_library();
                    if (k.vkey == 'E' && live)
                        open_window(Kind::Files, ""), dirty = true;
                    else if (k.vkey == 'D' && live) {
                        for (Window &w : windows)
                            w.minimized = true;
                        dirty = true;
                    }
                    continue;
                }
                // Alt+F4 (v00.83): the program in front closes, as Windows' Alt+F4 (its window's SC_CLOSE), also a
                // full-screen game that takes its keys for itself; the desktop's own windows close in desktop_key
                if (k.vkey == 0x73 && key_alt && !key_ctrl && !to_desktop && !keyboard_active()) {
                    const uint64_t front = winwin_active();
                    if (k.down && live && front) {
                        winwin_command(front, 0xf060);  // SC_CLOSE
                        dirty = true;
                    }
                    if (front)
                        continue;
                }
                if (k.vkey == VK_ESCAPE && key_ctrl && key_shift) {
                    if (k.down && live)
                        hide_library(), open_window(Kind::TaskManager), dirty = true;
                    continue;
                }
                if (k.vkey == VK_TAB && key_alt && !key_ctrl && !keyboard_active()) {
                    if (k.down && live) {
                        if (switch_order.empty()) {
                            switch_order = winwin_switch_order();
                            // (from a desktop's window in front, the first goes to the top program window)
                            switch_at = desktop_on_top && focused() && !program_covers && !switch_order.empty()
                                            ? switch_order.size() - 1 : 0;
                        }
                        if (!switch_order.empty()) {
                            const size_t n = switch_order.size();
                            switch_at = (switch_at + (key_shift ? n - 1 : 1)) % n;
                            winwin_command(switch_order[switch_at], PS4_SC_ACTIVATE);
                            desktop_on_top = false;
                            popup = Popup::None;
                            hide_library();
                            key_routes.switched++;
                            dirty = true;
                        }
                    }
                    continue;
                }
                if ((keyboard_active() || !live) && k.down) {  // (v01.56: a key let go is told: it stayed down in the game)
                    key_routes.held_back++;
                    continue;
                }
                if (to_desktop) {
                    if (k.down)
                        key_routes.desktop++, key_routes.to = key_target();
                    desktop_key(k);
                    dirty = true;
                } else {
                    if (k.down)
                        key_routes.program++;
                    winwin_key(k.vkey, k.down, k.scan, k.extended);
                }
            }
            log_key_routes(t);
        }

        // a game that has the mouse (v00.72): the active program clipped the cursor (ClipCursor) or hid it
        // over its window. The movement goes to Windows as a PC mouse's (by how far: Windows moves the
        // cursor within the clipping, and raw input gets the movement at the screen's edge too), the
        // pointer is where Windows has it (also when the game puts it back in the middle), and the
        // desktop's taskbar and windows don't take it (OPTIONS, the Windows key or Alt+Tab do: Start).
        // Before, a game's camera stopped turning once the pointer reached the screen's edge (#2, #21).
        const ps4_server_cursor_state &sc = ps4_server_cursor;
        const uint64_t active_win = winwin_active();
        const int active_pid = active_win ? winwin_pid(active_win) : 0;
        bool captured = false;
        if (live && active_pid && !desktop_in_front() && !lib.shown && !qmenu.open && !menu.open && !dialog.open && popup == Popup::None && !keyboard_active()) {
            if (sc.clipped) {
                captured = true;
            } else {
                const uint64_t under = winwin_at(in.x, in.y);
                captured = under && winwin_pid(under) == active_pid && winwin_cursor(active_pid).kind == WinCursor::Hidden;
            }
        }
        if (captured) {
            constexpr uint32_t MOVE = 0x0001, LEFTDOWN = 0x0002, LEFTUP = 0x0004, RIGHTDOWN = 0x0008, RIGHTUP = 0x0010,
                               MIDDLEDOWN = 0x0020, MIDDLEUP = 0x0040, WHEEL = 0x0800;
            // the mouse's counts as they came (a PC's raw input: no pointer speed or precision), and the sticks'
            capture_rem_x += in.pointer_dx - in.mouse_dx + in.mouse_raw_dx;
            capture_rem_y += in.pointer_dy - in.mouse_dy + in.mouse_raw_dy;
            const int dx = static_cast<int>(capture_rem_x), dy = static_cast<int>(capture_rem_y);
            capture_rem_x -= dx, capture_rem_y -= dy;
            uint32_t flags = (dx || dy) ? MOVE : 0;
            const std::pair<uint32_t, std::pair<uint32_t, uint32_t>> buttons[] = {
                {BTN_CLICK, {LEFTDOWN, LEFTUP}}, {BTN_MENU, {RIGHTDOWN, RIGHTUP}}, {BTN_MIDDLE, {MIDDLEDOWN, MIDDLEUP}}};
            for (const auto &[bit, down_up] : buttons) {
                if (in.pressed & bit)
                    flags |= down_up.first, wine_buttons |= bit;
                if ((in.released & bit) && (wine_buttons & bit))
                    flags |= down_up.second, wine_buttons &= ~bit;
            }
            const int wheel = in.wheel ? in.wheel : static_cast<int>(-in.scroll * 120);
            if (wheel)
                flags |= WHEEL;
            if (flags)
                winwin_mouse_by(dx, dy, flags, wheel);
            // the pointer where Windows has it (its clipping, the game's SetCursorPos)
            input_warp(static_cast<float>(sc.x), static_cast<float>(sc.y));
            in.x = static_cast<float>(sc.x), in.y = static_cast<float>(sc.y);
            seen_warps = sc.warps;
            in.pressed &= ~(BTN_CLICK | BTN_MENU | BTN_MIDDLE | BTN_SWITCH);
            in.released &= ~(BTN_CLICK | BTN_MENU | BTN_MIDDLE);
            in.scroll = 0;
        } else {
            capture_rem_x = capture_rem_y = 0;
            if (sc.warps != seen_warps && !qmenu.open) {
                // a program put the cursor somewhere (SetCursorPos): the pointer goes there while a program's
                // window is in front (else the next move took it back where the pointer was)
                seen_warps = sc.warps;
                if (active_pid && !desktop_in_front() && !lib.shown) {
                    input_warp(static_cast<float>(sc.x), static_cast<float>(sc.y));
                    in.x = static_cast<float>(sc.x), in.y = static_cast<float>(sc.y);
                }
            }
        }

        // a program window's title bar buttons (the desktop's, over Windows' own): pressed here, done
        // when let go over the same one
        // (a desktop window over the programs' takes the pointer where it is)
        const bool over_desktop_window = desktop_in_front() && hit(in.x, in.y).rfind("win:", 0) == 0;
        const bool desktop_busy = menu.open || dialog.open || popup != Popup::None || dragging || resizing || dragged.active ||
                                  over_desktop_window || lib.shown || qmenu.open;
        uint64_t button_hwnd = 0;
        bool button_maximized = false;
        const int button = desktop_busy || wine_buttons || captured ? -1 : winwin_button_at(in.x, in.y, &button_hwnd, &button_maximized);
        if (button != hovered_wbutton || button_hwnd != hovered_wbutton_hwnd) {
            hovered_wbutton = button, hovered_wbutton_hwnd = button_hwnd;
            dirty = true;
        }
        if (live && button >= 0 && (in.pressed & BTN_CLICK)) {
            pressed_wbutton = button, pressed_wbutton_hwnd = button_hwnd;
            in.pressed &= ~BTN_CLICK;
            dirty = true;
        }
        if (pressed_wbutton >= 0 && (in.released & BTN_CLICK)) {
            if (button == pressed_wbutton && button_hwnd == pressed_wbutton_hwnd)
                program_button(button_hwnd, button, button_maximized);
            pressed_wbutton = -1;
            in.released &= ~BTN_CLICK;
            dirty = true;
        }
        bool full_screen = false;
        uint64_t over_wine = desktop_busy || captured ? 0 : winwin_at(in.x, in.y, &full_screen);
        if (over_wine && !full_screen && in.y >= H - TASKBAR_H)
            over_wine = 0;  // (the taskbar is over it)
        if (button >= 0 || pressed_wbutton >= 0)
            over_wine = 0;
        if (live && (over_wine || button >= 0) && (in.pressed & (BTN_CLICK | BTN_MENU)))
            desktop_on_top = false;  // (a program's window clicked: its windows over the desktop's again)
        if (live && !captured && (over_wine || wine_buttons)) {
            constexpr uint32_t MOVE = 0x0001, LEFTDOWN = 0x0002, LEFTUP = 0x0004, RIGHTDOWN = 0x0008,
                               RIGHTUP = 0x0010, WHEEL = 0x0800;
            uint32_t flags = in.moved ? MOVE : 0;
            if (over_wine && (in.pressed & BTN_CLICK)) {
                flags |= LEFTDOWN, wine_buttons |= BTN_CLICK;
                program_click = ProgramClick{over_wine, winwin_pid(over_wine), in.x, in.y, t, false};
            }
            if ((in.released & BTN_CLICK) && (wine_buttons & BTN_CLICK))
                flags |= LEFTUP, wine_buttons &= ~BTN_CLICK;
            if (over_wine && (in.pressed & BTN_MENU))
                flags |= RIGHTDOWN, wine_buttons |= BTN_MENU;
            if ((in.released & BTN_MENU) && (wine_buttons & BTN_MENU))
                flags |= RIGHTUP, wine_buttons &= ~BTN_MENU;
            if (flags)
                winwin_mouse(in.x, in.y, flags);
            if (over_wine && in.scroll != 0)
                winwin_mouse(in.x, in.y, WHEEL, static_cast<int>(-in.scroll * 120));
            if (over_wine && (in.pressed & BTN_SWITCH) && !keyboard_active()) {
                if (keyboard_open("Type into the program", "")) {
                    text_request = TextRequest{};
                    text_request.what = TextFor::Wine;
                }
            }
            in.pressed &= ~(BTN_CLICK | BTN_MENU | BTN_SWITCH);
            in.released &= ~(BTN_CLICK | BTN_MENU);
            in.scroll = 0;
        }
        // (v01.19) the Library takes the controller's buttons it uses (in is this frame's copy)
        if (lib.shown && live && library_input(in))
            dirty = true;
        if (in.pointer_dx != 0 || in.pointer_dy != 0)
            dpad_row_key.clear();  // (the pointer moved by hand: Cross clicks as always)
        const std::string now_hover = qmenu.open || captured || over_wine || button >= 0 || pressed_wbutton >= 0 ? std::string() : hit(in.x, in.y);
        if (now_hover != hover) {
            hover = now_hover;
            dirty = true;
        }
        // (the pointer moved by a mouse or the touch pad chooses the tile it's over)
        if (lib.shown && lib.pointer && (in.pointer_dx != 0 || in.pointer_dy != 0) && !menu.open && !dialog.open && library_hover(hover))
            dirty = true;
        if (live && (in.pressed & BTN_CLICK)) {
            note_type_window = 0;  // (a second click, or one elsewhere: Notepad's keyboard waits for none)
            // (v01.37) Cross on the Files entry the D-pad chose (the pointer not moved since): it opens
            const bool twice = (hover == last_click_key && t - last_click_time < 0.5) ||
                               (!dpad_row_key.empty() && hover == dpad_row_key && !key_ctrl && !key_shift);
            dpad_row_key.clear();
            last_click_key = twice ? std::string() : hover;
            last_click_time = t;
            click(hover, twice, in.x, in.y);
            dirty = true;
        }
        if (live && (in.pressed & BTN_MENU)) {
            // right click: the menu for what's under the pointer
            if (menu.open) {
                menu.open = false;
            } else if (!dialog.open) {
                if (popup != Popup::None && hover.rfind("taskbar", 0) != 0)
                    popup = Popup::None;
                std::string target = hover;
                if (target.rfind("win:", 0) == 0)
                    bring_to_front(number_after(target, "win:"));
                open_menu(target, in.x, in.y);
            }
            dirty = true;
        }
        // files dragged in Files: once the pointer has gone far enough, then dropped where it's let go
        if (dragged.pending && (in.held & BTN_CLICK) && !dragged.active &&
            std::hypot(in.x - dragged.x0, in.y - dragged.y0) > 14) {
            dragged.active = true;
            dirty = true;
        }
        if (dragged.active && in.moved)
            dirty = true;
        // (held at a list's top or bottom: it scrolls)
        if (dragged.active && hover.rfind("win:", 0) == 0)
            if (Window *w = find_window(number_after(hover, "win:")); w && w->kind == Kind::Files) {
                const Rect list = files_list(*w);
                if (in.x >= list.x && in.x < list.x + list.w && in.y < list.y + 24 && in.y >= list.y - 8)
                    w->scroll = std::max(0.f, w->scroll - dt * 12), dirty = true;
                else if (in.x >= list.x && in.x < list.x + list.w && in.y > list.y + list.h - 24 && in.y < list.y + list.h + 8)
                    w->scroll += dt * 12, dirty = true;
            }
        // a selection rectangle in Files: the rows it covers, chosen (the list scrolls past its ends)
        for (Window &w : windows) {
            if (!w.banding)
                continue;
            if (!(in.held & BTN_CLICK)) {
                w.banding = false;
                dirty = true;
                continue;
            }
            const Rect list = files_list(w);
            if (in.y < list.y)
                w.scroll -= dt * 12;
            else if (in.y > list.y + list.h)
                w.scroll += dt * 12;
            clamp_scroll(w, static_cast<int>(w.entries.size()), files_rows(w));
            const float row = (std::clamp(in.y, static_cast<float>(list.y), static_cast<float>(list.y + list.h - 1)) - list.y) / ROW_H + w.scroll;
            if (std::fabs(row - w.band_y) * ROW_H > 4 || std::fabs(in.x - w.band_x) > 4) {
                const int from = static_cast<int>(std::floor(std::min(w.band_y, row))), to = static_cast<int>(std::floor(std::max(w.band_y, row)));
                w.chosen.clear();
                for (int i = std::max(0, from); i <= to && i < static_cast<int>(w.entries.size()); i++)
                    w.chosen.insert(w.entries[i].path);
            }
            if (in.moved)
                dirty = true;
        }
        // text chosen in Notepad with the pointer held; a click that chose none: the PS4's keyboard types
        // there, once no second click came (a double click chooses a word)
        if (selecting) {
            Window *w = find_window(selecting);
            if (!w || !w->text || !(in.held & BTN_CLICK)) {
                if (w && w->text && !note_has_selection(*w->text))
                    note_type_window = selecting, note_type_when = t;
                selecting = 0;
            } else if (in.moved) {
                const Rect a = note_area(*w);
                if (in.y < a.y)
                    w->text->top = std::max(0.f, w->text->top - 1);
                else if (in.y > a.y + a.h)
                    w->text->top += 1;
                note_point(*w, in.x, in.y, true);
                dirty = true;
            }
        }
        if (note_type_window && t - note_type_when > 0.45) {
            Window *w = find_window(note_type_window);
            note_type_window = 0;
            if (w && w->text && auto_keyboard && !keyboard_active() && !hwkeyboard_connected())
                editor_command(*w, "note-type");
            dirty = true;
        }
        if (in.released & BTN_CLICK) {
            if (dragged.active && live) {
                drop_dragged(hit(in.x, in.y));
            } else if (dragged.pending && dragged.click_row >= 0) {
                if (Window *w = find_window(dragged.window))
                    choose_only(*w, dragged.click_row);
            }
            if (dragged.pending || dragged.active)
                dirty = true;
            dragged = DraggedFiles{};
        }
        if (in.released & BTN_CLICK)
            dragging = 0, resizing = 0;
        if (dragging && (in.held & BTN_CLICK) && in.moved) {
            if (Window *w = find_window(dragging)) {
                w->x = std::clamp(static_cast<int>(in.x - drag_dx), -w->w + 120, W - 120);
                w->y = std::clamp(static_cast<int>(in.y - drag_dy), 0, H - TASKBAR_H - TITLE_H);
                dirty = true;
            }
        }
        if (resizing && (in.held & BTN_CLICK) && in.moved) {
            if (Window *w = find_window(resizing)) {
                const int dx = static_cast<int>(in.x - resize_px), dy = static_cast<int>(in.y - resize_py);
                int x = resize_x, y = resize_y, ww = resize_w, hh = resize_h;
                if (resize_edges & 1) {
                    ww = std::max(MIN_W, resize_w - dx);
                    x = resize_x + resize_w - ww;
                }
                if (resize_edges & 2)
                    ww = std::max(MIN_W, resize_w + dx);
                if (resize_edges & 4) {
                    hh = std::max(MIN_H, resize_h - dy);
                    y = resize_y + resize_h - hh;
                    if (y < 0)
                        hh += y, y = 0;
                }
                if (resize_edges & 8)
                    hh = std::max(MIN_H, std::min(resize_h + dy, H - TASKBAR_H - y));
                w->x = x, w->y = y, w->w = ww, w->h = hh;
                dirty = true;
            }
        }
        if (live && (in.pressed & BTN_START)) {
            menu.open = false;
            popup = popup == Popup::None ? Popup::Start : Popup::None;
            dirty = true;
        }
        if (live && (in.pressed & BTN_BACK)) {
            if (dialog.open)
                dialog.open = false;
            else if (menu.open)
                menu.open = false;
            else if (popup == Popup::Power)
                popup = Popup::Start;
            else if (popup != Popup::None)
                popup = Popup::None;
            else if (Window *w = focused(); w && w->kind == Kind::Files)
                go_up(*w);
            dirty = true;
        }
        if (live && (in.pressed & (BTN_SWITCH | BTN_NEXT | BTN_PREV)) && !menu.open && !dialog.open) {
            // the next window to the front (minimized ones too)
            if (!windows.empty()) {
                if (in.pressed & BTN_PREV) {
                    Window back = windows.back();
                    windows.pop_back();
                    windows.insert(windows.begin(), back);
                    windows.back().minimized = false;
                } else {
                    bring_to_front(windows.front().id);
                }
            }
            dirty = true;
        }
        // the D-pad: steps through a menu's items or a dialog's buttons (the pointer goes there),
        // else scrolls like the right stick
        float scroll = in.scroll;
        if (live && menu.open && (in.repeat & (BTN_UP | BTN_DOWN))) {
            const int n = static_cast<int>(menu.items.size());
            int at = hover.rfind("menu:", 0) == 0 ? number_after(hover, "menu:") : -1;
            const int step = (in.repeat & BTN_DOWN) ? 1 : -1;
            for (int k = 0; k < n; k++) {
                at = at < 0 ? (step > 0 ? 0 : n - 1) : (at + step + n) % n;
                if (!menu.items[at].action.empty() && menu.items[at].enabled)
                    break;
            }
            if (at >= 0) {
                const Rect r = menu_item_rect(at);
                input_warp(r.x + 40.f, r.y + r.h / 2.f);
            }
        } else if (live && dialog.open && (in.repeat & (BTN_LEFT | BTN_RIGHT | BTN_UP | BTN_DOWN))) {
            int at = hover.rfind("dialog:", 0) == 0 ? number_after(hover, "dialog:") : -1;
            at = (at + 1) % dialog.buttons();
            const Rect r = dialog_button(at);
            input_warp(r.x + r.w / 2.f, r.y + r.h / 2.f);
        } else if (live && desktop_on_top && popup == Popup::None && focused() &&
                   (focused()->kind == Kind::Files || focused()->kind == Kind::Notepad || focused()->kind == Kind::HexEditor)) {
            // in Files and the editors the D-pad is the arrow keys (it moves through the entries)
            const std::pair<uint32_t, uint16_t> keys[] = {{BTN_UP, VK_UP}, {BTN_DOWN, VK_DOWN}, {BTN_LEFT, VK_LEFT}, {BTN_RIGHT, VK_RIGHT}};
            for (const auto &[button, vk] : keys)
                if (in.repeat & button) {
                    if (focused()->kind == Kind::Files && (vk == VK_LEFT || vk == VK_RIGHT))
                        continue;
                    desktop_key(KeyEvent{vk, 0, true, true});
                    dirty = true;
                    // (v01.37) in Files the pointer goes to the entry the D-pad chose: Cross opens it
                    if (Window *fw = focused(); fw && fw->kind == Kind::Files && fw->cursor >= 0 &&
                                                fw->cursor < static_cast<int>(fw->entries.size())) {
                        const Rect list = files_list(*fw);
                        const int first = static_cast<int>(std::max(0.f, fw->scroll));
                        const int row = fw->cursor - first;
                        if (row >= 0 && row < files_rows(*fw)) {
                            input_warp(files_column_x(*fw, 0) + 60.f, list.y + row * ROW_H + ROW_H / 2.f);
                            dpad_row_key = "win:" + std::to_string(fw->id) + ":row" + std::to_string(fw->cursor);
                        }
                    }
                }
        } else if (live) {
            if (in.repeat & BTN_DOWN) scroll += 1;
            if (in.repeat & BTN_UP) scroll -= 1;
        }
        if (scroll != 0 && !menu.open && !dialog.open) {
            Window *target = nullptr;
            if (hover.rfind("win:", 0) == 0)
                target = find_window(number_after(hover, "win:"));
            if (!target)
                target = focused();
            if (target) {
                if (target->kind == Kind::Notepad && target->text) {
                    target->text->top = std::max(0.f, target->text->top + scroll * 3);
                } else if (target->kind == Kind::HexEditor && target->hex) {
                    target->scroll += scroll * 3;  // (whole rows; the rest kept for the next turn)
                    const long long rows = static_cast<long long>(target->scroll);
                    target->hex->top = std::max(0ll, target->hex->top + rows);
                    target->scroll -= static_cast<float>(rows);
                } else {
                    target->scroll += target->kind == Kind::Terminal ? -scroll : scroll;
                }
                dirty = true;
            }
        }
        std::time_t tt = std::time(nullptr);
        std::tm local{};
        localtime_r(&tt, &local);
        if (local.tm_min != last_minute) {
            last_minute = local.tm_min;
            dirty = true;
        }
        if (!toast.text.empty() && t > toast.until) {
            toast.text.clear();
            dirty = true;
        }

        // the pointer: an arrow, or a double arrow over a window's edge
        int edges = resizing ? resize_edges : 0;
        if (!edges) {
            const size_t at = hover.find(":edge");
            if (at != std::string::npos)
                edges = std::atoi(hover.c_str() + at + 5);
        }
        const Image *cursor = &pointer;
        int hx = 1, hy = 1;
        // (v01.56) a program that has the controller: its pointer isn't drawn while nothing moves it (a game that
        // hides it only when the mouse moves kept it on the picture for all of the level)
        static double pointer_used = 0;
        if (!game.on || game.keys || in.mouse || in.touch_mouse || in.x != last_px || in.y != last_py)
            pointer_used = t;
        const bool pointer_rests = t - pointer_used > TouchMouse::IDLE && touch_mouse_on();
        if (qmenu.open) {
            if (!quick_pointer.used() && !in.mouse)
                cursor = &no_pointer;  // (the D-pad's: the chosen item shows where it is)
        } else if (lib.shown && !lib.pointer && !menu.open && !dialog.open) {
            cursor = &no_pointer;  // (the Library on the controller: its chosen tile shows where it is)
        } else if (edges) {
            const bool across = edges & 3, up_down = edges & 12;
            cursor = across && !up_down ? &resize_ew
                   : up_down && !across ? &resize_ns
                   : ((edges & 1) && (edges & 4)) || ((edges & 2) && (edges & 8)) ? &resize_nwse : &resize_nesw;
            hx = hy = cursor->width / 2;
        } else if (captured || over_wine) {
            // over a program's window: the cursor it set (v00.72): none (a game hid it), the desktop's of
            // the shape it asked for, or its own picture
            const WinCursor pc = winwin_cursor(captured ? active_pid : winwin_pid(over_wine));
            constexpr uint32_t OCR_IBEAM = 32513, OCR_SIZENWSE = 32642, OCR_SIZENESW = 32643, OCR_SIZEWE = 32644, OCR_SIZENS = 32645;
            if (pc.kind == WinCursor::Hidden || pointer_rests) {
                cursor = &no_pointer;
            } else if (pc.kind == WinCursor::Picture && pc.image) {
                cursor = pc.image;
                hx = pc.hot_x, hy = pc.hot_y;
            } else if (pc.kind == WinCursor::System) {
                const Image *shape = pc.shape == OCR_IBEAM     ? &ibeam
                                   : pc.shape == OCR_SIZEWE    ? &resize_ew
                                   : pc.shape == OCR_SIZENS    ? &resize_ns
                                   : pc.shape == OCR_SIZENWSE  ? &resize_nwse
                                   : pc.shape == OCR_SIZENESW  ? &resize_nesw
                                                               : nullptr;
                if (shape) {
                    cursor = shape;
                    hx = hy = shape->width / 2;
                }
            }
        }
        // (a program's picture changes behind one pointer: told apart by what it is)
        const size_t cursor_sig = reinterpret_cast<size_t>(cursor) ^ (cursor->pixels.empty() ? 0 : cursor->pixels.size() * 31 + cursor->pixels[cursor->pixels.size() / 2]) ^
                                  (static_cast<size_t>(hx) << 20) ^ (static_cast<size_t>(hy) << 40);

        ps4_desktop_phase("the performance log");
        perf_tick(t);
        if (cursor->empty() && cursor == last_cursor)
            last_px = in.x, last_py = in.y;  // (v01.65: one that isn't drawn: a game looked around with the mouse was copied again for each move)
        const bool pointer_moved = in.x != last_px || in.y != last_py || cursor != last_cursor || cursor_sig != last_cursor_sig;
        bool counter_changed = counter_tick(t);  // (v01.56: put over the scene as the pointer is, the scene as it was)
        // (v01.65) one screen of the Library's going over into the next, or into the desktop
        if (view_fades) {
            view_fades = false;
            if (library_motion() && !direct_shown && !winwin_full_screen())
                fade_from = scene.snapshot(), fade_since = t;
        }
        if (!fade_from.empty()) {
            dirty = true;
            if (t - fade_since > 0.2 || (!lib.shown && winwin_full_screen()))
                fade_from = Image{};
        }
        // (v01.65) only the line that moves while a program starts
        bool line_moved = false;
        if (libview::Box line; !dirty && lib.shown && !gpage.open && !lib.starting.empty() && !menu.open && !dialog.open && !qmenu.open &&
                               toast.text.empty() && !job.running && libview::draw_starting(scene, t, line)) {
            scene_changed(WinRect{line.x, line.y, line.w, line.h});
            line_moved = true;
        }
        // (v01.65) a game's frames shown straight: one that is on the screen already isn't copied again because a window
        // under it changed, and a counter's new figure goes with the game's next frame while those keep coming
        static double direct_at = 0;
        if (!dirty && direct_shown && programs_dirty && quick_frame_allowed(true) && winwin_direct_shown())
            programs_dirty = false, perf.same++;
        if (!dirty && direct_shown && !programs_dirty && counter_changed && !pointer_moved && t - direct_at < 0.1)
            counter_changed = false;
        if (programs_dirty)
            direct_at = t;
        const double direct_from = now_seconds();
        if (!dirty && (programs_dirty || ((pointer_moved || counter_changed) && direct_shown)) && present_direct(*cursor, in.x, in.y, hx, hy)) {
            // (v01.12) a full-screen game's frame straight from its memory to the screen
            perf_frame(now_seconds() - direct_from, true);
            direct_shown = true;
            programs_dirty = false;
            last_px = in.x, last_py = in.y, last_cursor = cursor, last_cursor_sig = cursor_sig;
            continue;
        }
        if (direct_shown && (dirty || programs_dirty || pointer_moved || counter_changed)) {
            dirty = true;  // (the scene is behind what was shown: drawn whole)
            direct_shown = false;
        }
        if (dirty || programs_dirty) {
            const double drawn_from = now_seconds();
            ps4_desktop_phase("drawing");
            // only programs' pixels changed, where nothing of the desktop's is: those copied in as
            // they are, the rest of the scene as it was (a full scene took 12-14 ms, v00.62)
            std::vector<WinRect> patched;
            const bool quick = !dirty && quick_frame_allowed() && winwin_patch(scene, H - TASKBAR_H, SHADOW, patched);
            if (quick) {
                for (const WinRect &r : patched)
                    scene_changed(r);
            } else {
                draw_scene(scene);
                if (!fade_from.empty())
                    libview::over(scene, fade_from, static_cast<float>((t - fade_since) / 0.2));
                scene_changed();
            }
            dirty = programs_dirty = false;
            ps4_desktop_phase("presenting");
            present(scene, *cursor, in.x, in.y, hx, hy);
            if (static bool told = false; !told)
                told = true, ps4_start_step("first picture");
            perf_frame(now_seconds() - drawn_from, quick);
            last_px = in.x, last_py = in.y, last_cursor = cursor, last_cursor_sig = cursor_sig;
        } else if (pointer_moved || counter_changed || line_moved) {
            ps4_desktop_phase("presenting the pointer");
            present(scene, *cursor, in.x, in.y, hx, hy);
            last_px = in.x, last_py = in.y, last_cursor = cursor, last_cursor_sig = cursor_sig;
        } else {
            ps4_desktop_phase("idle");
            if (lib.shown) {  // (a game's frames under the Library: not shown, no reason to turn as fast as it draws)
                const timespec pause = {0, 8000000};
                nanosleep(&pause, nullptr);
            } else {
                winwin_wait(8);  // (v01.56: a game's frame ends it; it lay here up to 8 ms, half of a 60 Hz refresh)
            }
        }
    }
}
