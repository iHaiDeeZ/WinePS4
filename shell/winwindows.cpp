// The windows of Windows programs (see winwindows.h)
#include "winwindows.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <unordered_map>
#include <mutex>
#include <set>

#include <pthread.h>
#include <tmmintrin.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "../port/include/ps4_display.h"
#include "shell.h"

extern "C" {
// who holds the windows' lock and where it was taken (port/ps4_wine_port.c: the freeze report's)
extern volatile int ps4_windows_lock_holder;
extern void *volatile ps4_windows_lock_caller;
int pthread_getthreadid_np(void);
int ps4_named_shm(const char *name, unsigned long long size);  // (port/ps4_wine_port.c)
void ps4_named_shm_unlink(const char *name);
}

namespace shell {
namespace {

// The windows' lock, its holder written where the freeze report reads it: v00.63's desktop stood
// waiting for it, the holder unknown. (Taken from the desktop's loop and each program's display
// connection.)
struct WindowsLock {
    std::mutex m;
    __attribute__((noinline)) void lock() {
        m.lock();
        ps4_windows_lock_caller = __builtin_return_address(0);
        ps4_windows_lock_holder = pthread_getthreadid_np();
    }
    void unlock() {
        ps4_windows_lock_holder = 0;
        m.unlock();
    }
};

// MOUSEEVENTF_* and KEYEVENTF_* (winuser.h)
constexpr uint32_t KEYEVENTF_EXTENDEDKEY = 0x0001, KEYEVENTF_KEYUP = 0x0002, KEYEVENTF_UNICODE = 0x0004;
constexpr int CORNER = 8;  // the rounded corners of a window with a title bar of ours

struct WinWindow {
    int pid = 0;
    uint32_t flags = 0;
    int x = 0, y = 0, w = 0, h = 0;       // the shown part, on the screen
    int bw = 0, bh = 0;                   // the pixels kept (the surface: at least w x h)
    std::vector<uint32_t> pixels;         // RGBA, like the canvas
    std::string title;
    uint64_t order = 0;                   // higher: nearer the top
    int client_left = 0, client_top = 0;  // the client area's corner, on the screen
    int caption_bottom = 0;               // where Windows' title bar ends (PS4_WINDOW_CAPTION)
    int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;  // the pixels changed since the scene had them (none: dx1 <= dx0)
    // (v01.12) a whole-screen frame it holds in its program's shared memory (FRAME_SHM): shown from there
    // straight onto the screen (winwin_direct), copied into pixels only when the desktop draws it itself
    ps4_frame_shm *shm = nullptr;
    unsigned shm_slot = 0;
    uint32_t shm_count = 0;
    bool shm_newer = false;  // the held frame is newer than pixels
    // (v01.56) the frame counter: frames presented, and GDI's changes, with when the newest came
    uint64_t frames = 0, changes = 0;
    double frame_at = 0, change_at = 0;
};

// A program's cursor, as its display driver last set it (PS4_DISPLAY_CURSOR)
struct ProgramCursor {
    WinCursor::Kind kind = WinCursor::Default;
    uint32_t shape = 0;
    uint64_t handle = 0;  // (Picture: the picture's in pictures)
    int hot_x = 0, hot_y = 0;
};

WindowsLock lock;
std::map<uint64_t, WinWindow> windows;
std::set<int> connected;  // the processes whose display driver is connected
std::map<int, ProgramCursor> cursors;                             // by process
std::map<std::pair<int, uint64_t>, ps4ui::Image> pictures;        // programs' cursor pictures (process, handle)
uint64_t next_order = 1;
std::atomic<bool> changed{false};
// (v01.56) the desktop's idle sleep (winwin_wait), ended by a full-screen program's frame. Never destroyed: a
// condition variable's destructor waits for the threads at exit.
std::mutex &frame_wait_lock = *new std::mutex;
std::condition_variable &frame_wait = *new std::condition_variable;
std::atomic<bool> direct_frames{true};  // (v01.12) Settings: whole-screen frames held and shown straight
uint64_t direct_window = 0;  // (lock) (v01.65) the frame winwin_direct showed last: its window, its program's memory, its number
const ps4_frame_shm *direct_shm = nullptr;
uint32_t direct_count = 0;
bool layout_changed = true;  // (lock) a window came, went, moved, changed, was raised: winwin_patch can't
std::vector<WinTextEvent> text_events;  // (PS4_DISPLAY_TEXT) until the desktop takes them

// OpenOrbis' sockaddr_un is a Linux one: the PS4 (FreeBSD) has a length byte first
struct BsdSockaddrUn {
    uint8_t len;
    uint8_t family;
    char path[104];
};

double now_seconds() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

// (with lock held) (v01.56) pixels came for a window: counted, as a frame the program presented or as GDI's
void count_frame(WinWindow &w, const ps4_display_header &m, bool presented) {
    if (presented) {
        w.frames += (m.flags & PS4_PIXELS_FRAME) ? std::clamp(m.caption_left, 1, 1000) : 1;
        w.frame_at = now_seconds();
    } else {
        w.changes++;
        w.change_at = now_seconds();
    }
}

bool read_all(int fd, void *data, size_t size) {
    char *p = static_cast<char *>(data);
    while (size) {
        const ssize_t got = read(fd, p, size);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return false;
        p += got, size -= got;
    }
    return true;
}

// (with lock held) the frame a window holds: given back to its program
void shm_release(WinWindow &w) {
    if (!w.shm)
        return;
    __sync_synchronize();
    w.shm->done[w.shm_slot] = w.shm_count;
    w.shm = nullptr;
    w.shm_newer = false;
}

// (v01.56) (with lock held) the held frame is on the screen, or in the desktop's picture: a program that draws with
// VSync waits for this before it sends the next (wineps4.drv, vulkan.c: wait_shown)
void shm_shown(const WinWindow &w) {
    if (static_cast<int32_t>(w.shm_count - w.shm->shown) > 0)
        w.shm->shown = w.shm_count;
}

const uint32_t *shm_pixels(const WinWindow &w) {
    return reinterpret_cast<const uint32_t *>(reinterpret_cast<const char *>(w.shm) + PS4_FRAME_SHM_HEAD +
                                              static_cast<size_t>(w.shm_slot) * w.shm->slot_size);
}

// (with lock held) the held frame into the window's pixels, for the desktop's own drawing
void shm_materialize(WinWindow &w) {
    if (!w.shm || !w.shm_newer)
        return;
    std::memcpy(w.pixels.data(), shm_pixels(w), static_cast<size_t>(w.bw) * w.bh * 4);
    shm_shown(w);
    w.shm_newer = false;
    w.dx0 = 0, w.dy0 = 0, w.dx1 = w.bw, w.dy1 = w.bh;
}

void materialize_all() {
    for (auto &[hwnd, w] : windows)
        shm_materialize(w);
}

// (with lock held) the kept pixels made bw x bh, what was there staying at its place
void resize_pixels(WinWindow &w, int bw, int bh) {
    if (bw == w.bw && bh == w.bh)
        return;
    shm_materialize(w);
    shm_release(w);  // (a frame of the old size)
    layout_changed = true;  // (what is drawn of it may change size)
    std::vector<uint32_t> pixels(static_cast<size_t>(bw) * bh, 0xff000000);
    for (int y = 0; y < std::min(bh, w.bh); y++)
        std::memcpy(&pixels[static_cast<size_t>(y) * bw], &w.pixels[static_cast<size_t>(y) * w.bw],
                    std::min(bw, w.bw) * 4);
    w.pixels.swap(pixels);
    w.bw = bw, w.bh = bh;
}

// (v00.85) a frame's pixels as the canvas has them, in place: Windows' BGRX turned RGBA (or a Vulkan frame's RGBA
// given its alpha), 4 pixels an instruction (SSSE3, which the PS4's Jaguar has); done before the windows' lock is
// taken (it was taken for all of a 1080p frame's 2 million pixels, and the desktop's drawing waited)
__attribute__((target("ssse3"))) void to_canvas(uint32_t *p, size_t n, bool rgba) {
    const __m128i alpha = _mm_set1_epi32(static_cast<int>(0xff000000u));
    const __m128i swap = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p + i));
        if (!rgba)
            v = _mm_shuffle_epi8(v, swap);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(p + i), _mm_or_si128(v, alpha));
    }
    for (; i < n; i++) {
        const uint32_t v = p[i];
        p[i] = rgba ? 0xff000000 | v : 0xff000000 | (v & 0x0000ff00) | ((v >> 16) & 0xff) | ((v & 0xff) << 16);
    }
}

// Both transports supply packed rows in canvas order. A smaller swapchain can
// present to a desktop-sized client even though Wine reports only one video mode.
void copy_pixels(WinWindow &w, const ps4_display_header &m, const uint32_t *src, size_t bytes) {
    if (m.left < 0 || m.top < 0 || m.right > w.bw || m.bottom > w.bh || m.right <= m.left || m.bottom <= m.top)
        return;
    const int cols = m.right - m.left, rows = m.bottom - m.top;
    if (static_cast<size_t>(cols) * rows > bytes / sizeof(*src))
        return;

    if ((m.flags & PS4_PIXELS_FIT) && !m.left && !m.top &&
        w.bw == PS4_DISPLAY_WIDTH && w.bh == PS4_DISPLAY_HEIGHT) {
        shm_release(w);
        // Nearest neighbour with centered black bars. Precompute the horizontal
        // samples once per frame so the inner loop needs no division.
        const int width = std::min(w.bw, w.bh * cols / rows);
        const int height = std::clamp(w.bw * rows / cols, 1, w.bh);
        const int left = (w.bw - width) / 2, top = (w.bh - height) / 2;
        int sample[PS4_DISPLAY_WIDTH];
        for (int x = 0; x < width; ++x)
            sample[x] = x * cols / width;
        auto dst = w.pixels.data();
        std::fill_n(dst, top * w.bw, 0xff000000u);
        dst += top * w.bw;
        for (int y = 0; y < height; ++y, dst += w.bw) {
            auto row = src + (y * rows / height) * cols;
            std::fill_n(dst, left, 0xff000000u);
            for (int x = 0; x < width; ++x)
                dst[left + x] = row[sample[x]];
            std::fill(dst + left + width, dst + w.bw, 0xff000000u);
        }
        std::fill(dst, w.pixels.data() + w.pixels.size(), 0xff000000u);
        w.dx0 = w.dy0 = 0;
        w.dx1 = w.bw;
        w.dy1 = w.bh;
    } else {
        shm_materialize(w);
        shm_release(w);
        if (w.dx1 <= w.dx0)
            w.dx0 = m.left, w.dy0 = m.top, w.dx1 = m.right, w.dy1 = m.bottom;
        else
            w.dx0 = std::min(w.dx0, m.left), w.dy0 = std::min(w.dy0, m.top), w.dx1 = std::max(w.dx1, m.right),
            w.dy1 = std::max(w.dy1, m.bottom);
        for (int y = m.top; y < m.bottom; y++, src += cols)
            std::memcpy(&w.pixels[static_cast<size_t>(y) * w.bw + m.left], src, static_cast<size_t>(cols) * 4);
    }
    changed = true;
}

void handle(const ps4_display_header &m, std::vector<uint8_t> &data) {
    if (m.type == PS4_DISPLAY_PIXELS)
        to_canvas(reinterpret_cast<uint32_t *>(data.data()), data.size() / 4, m.flags & PS4_PIXELS_RGBA);
    std::lock_guard guard(lock);
    // (v01.65: a cursor is drawn over the scene, the desktop compares it itself; and a title only when it is another one)
    if (m.type == PS4_DISPLAY_TITLE) {
        const auto it = windows.find(m.hwnd);
        if (it == windows.end() || it->second.title != std::string(data.begin(), data.end()))
            layout_changed = true;
    } else if (m.type != PS4_DISPLAY_PIXELS && m.type != PS4_DISPLAY_TEXT && m.type != PS4_DISPLAY_CURSOR &&
               m.type != PS4_DISPLAY_WINDOW) {
        layout_changed = true;
    }
    switch (m.type) {
    case PS4_DISPLAY_WINDOW: {
        // (v01.65: Windows tells where a window is each time it is asked to put it there, and some games ask every frame:
        // the scene is drawn whole only when something about it is new)
        const bool known = windows.count(m.hwnd) != 0;
        WinWindow &w = windows[m.hwnd];
        const bool was_visible = w.flags & PS4_WINDOW_VISIBLE;
        if (known && w.pid == m.pid && w.flags == m.flags && w.x == m.left && w.y == m.top && w.w == m.right - m.left &&
            w.h == m.bottom - m.top && w.client_left == m.client_left && w.client_top == m.client_top &&
            w.caption_bottom == ((m.flags & PS4_WINDOW_CAPTION) ? m.caption_bottom : 0) &&
            (m.width <= 0 || m.height <= 0 || (w.bw == m.width && w.bh == m.height)))
            return;
        layout_changed = true;
        w.pid = m.pid;
        w.flags = m.flags;
        w.x = m.left, w.y = m.top, w.w = m.right - m.left, w.h = m.bottom - m.top;
        w.client_left = m.client_left, w.client_top = m.client_top;
        w.caption_bottom = (m.flags & PS4_WINDOW_CAPTION) ? m.caption_bottom : 0;
        if (m.width > 0 && m.height > 0)
            resize_pixels(w, m.width, m.height);
        if (!was_visible && (m.flags & PS4_WINDOW_VISIBLE))
            w.order = next_order++;  // shown: on top
        break;
    }
    case PS4_DISPLAY_PIXELS: {
        WinWindow &w = windows[m.hwnd];
        w.pid = m.pid;
        count_frame(w, m, m.flags & (PS4_PIXELS_FRAME | PS4_PIXELS_RGBA));
        resize_pixels(w, m.width, m.height);
        copy_pixels(w, m, reinterpret_cast<const uint32_t *>(data.data()), data.size());
        break;
    }
    case PS4_DISPLAY_TITLE:
        windows[m.hwnd].title.assign(data.begin(), data.end());
        break;
    case PS4_DISPLAY_DESTROY:
        shm_release(windows[m.hwnd]);
        windows.erase(m.hwnd);
        break;
    case PS4_DISPLAY_RAISE: {
        auto it = windows.find(m.hwnd);
        if (it != windows.end())
            it->second.order = next_order++;
        break;
    }
    case PS4_DISPLAY_TEXT:
        if (text_events.size() >= 64)
            text_events.erase(text_events.begin());  // (a desktop that wasn't asking: the newest count)
        text_events.push_back(WinTextEvent{m.hwnd, m.pid, m.flags, m.left, m.top, m.right, m.bottom});
        return;  // (nothing to draw)
    case PS4_DISPLAY_CURSOR: {
        ProgramCursor &c = cursors[m.pid];
        c.handle = m.hwnd;
        if (m.flags & PS4_CURSOR_HIDDEN) {
            c.kind = WinCursor::Hidden;
        } else if (m.flags & PS4_CURSOR_SYSTEM) {
            c.kind = WinCursor::System;
            c.shape = static_cast<uint32_t>(m.right);
        } else if (m.flags & PS4_CURSOR_IMAGE) {
            c.kind = WinCursor::Picture;
            c.hot_x = m.left, c.hot_y = m.top;
            const size_t n = static_cast<size_t>(std::max(0, m.width)) * std::max(0, m.height);
            if (n && n <= 256 * 256 && data.size() >= n * 4) {
                // Windows' ARGB (straight alpha) as the canvas's premultiplied RGBA
                if (pictures.size() > 256)
                    pictures.clear();  // (a program that makes a cursor a frame)
                ps4ui::Image &img = pictures[{m.pid, m.hwnd}];
                img.width = m.width, img.height = m.height;
                img.pixels.resize(n);
                const uint32_t *src = reinterpret_cast<const uint32_t *>(data.data());
                for (size_t i = 0; i < n; i++) {
                    const uint32_t p = src[i], a = p >> 24;
                    const uint32_t r = ((p >> 16) & 0xff) * a / 255, g = ((p >> 8) & 0xff) * a / 255, b = (p & 0xff) * a / 255;
                    img.pixels[i] = r | (g << 8) | (b << 16) | (a << 24);
                }
            }
            if (!pictures.count({m.pid, m.hwnd}))
                c.kind = WinCursor::Default;  // (a picture it never had)
        }
        return;  // (drawn with the pointer)
    }
    }
    changed = true;
}

// (v01.10) a program's frames in its shared memory (PS4_DISPLAY_FRAME_SHM, wineps4.drv/vulkan.c): mapped
// once for each of its numbers, the name dropped at once (the memory goes when both let go)
struct FrameShm {
    ps4_frame_shm *head = nullptr;
    size_t size = 0;
    unsigned number = 0;
    void release() {
        if (head)
            munmap(head, size);
        head = nullptr;
        size = 0;
        number = 0;
    }
};

bool frame_shm_map(FrameShm &shm, int pid, unsigned number) {
    if (shm.head && shm.number == number)
        return true;
    if (shm.head) {
        std::lock_guard guard(lock);  // (windows holding frames of the old memory: copied out, let go)
        for (auto &[hwnd, w] : windows)
            if (w.shm == shm.head) {
                shm_materialize(w);
                w.shm = nullptr;
            }
    }
    shm.release();
    char name[64];
    std::snprintf(name, sizeof name, PS4_FRAME_SHM_NAME, pid, number);
    const int fd = ps4_named_shm(name, 0);
    if (fd < 0) {
        std::fprintf(stderr, "shell: display: %s not opened: %s\n", name, std::strerror(errno));
        return false;
    }
    struct stat st;
    void *p = MAP_FAILED;
    if (fstat(fd, &st) == 0 && st.st_size > PS4_FRAME_SHM_HEAD)
        p = mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    ps4_named_shm_unlink(name);
    if (p == MAP_FAILED) {
        std::fprintf(stderr, "shell: display: %s not mapped: %s\n", name, std::strerror(errno));
        return false;
    }
    shm.head = static_cast<ps4_frame_shm *>(p);
    shm.size = static_cast<size_t>(st.st_size);
    shm.number = number;
    if (shm.head->magic != PS4_FRAME_SHM_MAGIC || PS4_FRAME_SHM_HEAD + 2ull * shm.head->slot_size > shm.size) {
        std::fprintf(stderr, "shell: display: %s isn't a program's frames\n", name);
        shm.release();
        return false;
    }
    std::fprintf(stderr, "shell: display: process %d's frames in shared memory (%zu KiB)\n", pid, shm.size >> 10);
    return true;
}

// FRAME_SHM: the slot's rows into the window, as PIXELS without the conversion (the program did it)
void handle_frame_shm(const ps4_display_header &m, FrameShm &shm) {
    const unsigned slot = static_cast<unsigned>(m.client_left) & 1;
    ps4_frame_shm *h = shm.head;
    const uint32_t *src = reinterpret_cast<const uint32_t *>(reinterpret_cast<const char *>(h) + PS4_FRAME_SHM_HEAD +
                                                            static_cast<size_t>(slot) * h->slot_size);
    {
        std::lock_guard guard(lock);
        WinWindow &w = windows[m.hwnd];
        w.pid = m.pid;
        count_frame(w, m, m.flags & (PS4_PIXELS_FRAME | PS4_PIXELS_RGBA));  // (v01.57: GDI's pixels come here too)
        resize_pixels(w, m.width, m.height);
        if (direct_frames && m.left == 0 && m.top == 0 && m.right == m.width && m.bottom == m.height &&
            m.width == PS4_DISPLAY_WIDTH && m.height == PS4_DISPLAY_HEIGHT &&
            static_cast<size_t>(m.width) * m.height * 4 <= h->slot_size) {
            // a whole-screen frame: held (the one held before given back), shown from where it is
            // Two slots per process. Holding one in each of two windows would leave
            // the producer dropping every subsequent frame, even after a focus change.
            for (auto &[hwnd, other] : windows)
                if (&other != &w && other.shm == h) {
                    shm_materialize(other);
                    shm_release(other);
                }
            shm_release(w);
            w.shm = h;
            w.shm_slot = slot;
            w.shm_count = static_cast<uint32_t>(m.client_right);
            w.shm_newer = true;
            changed = true;
            {
                std::lock_guard wake(frame_wait_lock);
            }
            frame_wait.notify_one();
            return;
        }
        copy_pixels(w, m, src, h->slot_size);
    }
    __sync_synchronize();
    h->done[slot] = static_cast<uint32_t>(m.client_right);  // (the program may write it again)
    h->shown = static_cast<uint32_t>(m.client_right);
}

void *client_thread(void *arg) {
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    int pid = 0;
    std::vector<uint8_t> data;
    ps4_display_header m;
    FrameShm shm;
    ps4_thread_register();  // (the freeze report's thread stacks)
    ps4_thread_name("display client");
    while (read_all(fd, &m, sizeof(m))) {
        if (m.size < sizeof(m) || m.size > 64u << 20) {
            std::fprintf(stderr, "shell: display: bad message (type %u, size %u) from %d\n", m.type, m.size, pid);
            break;
        }
        data.resize(m.size - sizeof(m));
        if (!data.empty() && !read_all(fd, data.data(), data.size()))
            break;
        if (m.type == PS4_DISPLAY_HELLO) {
            pid = m.pid;
            std::fprintf(stderr, "shell: display: process %d connected\n", pid);
            std::lock_guard guard(lock);
            connected.insert(pid);
            continue;
        }
        if (m.type == PS4_DISPLAY_FRAME_SHM) {
            if (frame_shm_map(shm, pid ? pid : m.pid, static_cast<unsigned>(m.client_top)))
                handle_frame_shm(m, shm);
            continue;
        }
        handle(m, data);
    }
    close(fd);
    // the program ended: its windows go
    std::lock_guard guard(lock);
    layout_changed = true;
    connected.erase(pid);
    cursors.erase(pid);
    for (auto it = pictures.begin(); it != pictures.end();)
        it = it->first.first == pid ? pictures.erase(it) : std::next(it);
    for (auto it = windows.begin(); it != windows.end();)
        it = it->second.pid == pid ? windows.erase(it) : std::next(it);
    for (auto &[hwnd, w] : windows)  // (another process's window showing this one's memory: none should)
        if (shm.head && w.shm == shm.head)
            w.shm = nullptr;
    shm.release();
    changed = true;
    return nullptr;
}

void *listen_thread(void *arg) {
    const int server = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    ps4_thread_register();
    ps4_thread_name("display");
    for (;;) {
        const int fd = accept(server, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            std::fprintf(stderr, "shell: display: accept: %s\n", std::strerror(errno));
            return nullptr;
        }
        pthread_t thread;
        if (pthread_create(&thread, nullptr, client_thread, reinterpret_cast<void *>(static_cast<intptr_t>(fd))) == 0)
            pthread_detach(thread);
        else
            close(fd);
    }
}

// A window that covers the whole screen without a title bar: a game or a video's full screen, over
// the taskbar while it is the active one, as Windows has it
bool is_full_screen(const WinWindow &w) {
    return !w.caption_bottom && w.x <= 0 && w.y <= 0 && w.x + w.w >= PS4_DISPLAY_WIDTH && w.y + w.h >= PS4_DISPLAY_HEIGHT;
}

// The windows bottom to top (minimized ones aren't drawn): topmost ones over the others, else as they
// were shown or raised, full-screen ones too (v00.67 kept those over all: a windowed game started from
// Steam's Big Picture stayed under it)
//
// (v01.62) In wineserver's own order: it is the one that says which window gets a click, and SetWindowPos' order,
// dialogs over their owners and windows sent to the back are in it. (WINEPS4_WINDOW_ORDER=0: the desktop's, as
// before.) A window the server's list doesn't have yet goes on top, among those as they were shown or raised.
std::unordered_map<uint32_t, int> &server_places = *new std::unordered_map<uint32_t, int>;  // (lock) 0: the bottom one
unsigned server_places_seq = 0;                                                              // (lock)

bool server_order() {
    static const bool on = [] {
        const char *v = std::getenv("WINEPS4_WINDOW_ORDER");
        return !v || std::strcmp(v, "0") != 0;
    }();
    return on;
}

// With the lock: the server's list, when it is another one than the last
void read_server_order() {
    static unsigned handles[PS4_ZORDER_MAX];
    unsigned seq = 0;
    if (!server_order() || __atomic_load_n(&ps4_server_zorder.seq, __ATOMIC_SEQ_CST) == server_places_seq)
        return;
    const int n = ps4_zorder_read(&ps4_server_zorder, handles, &seq);
    if (n < 0)
        return;  // (being written: the one before, and the next look has it)
    server_places.clear();
    for (int i = 0; i < n; i++)
        server_places[handles[i]] = n - 1 - i;
    server_places_seq = seq;
    layout_changed = true;
}

std::vector<std::pair<uint64_t, const WinWindow *>> stacked() {
    std::vector<std::pair<uint64_t, const WinWindow *>> list;
    for (const auto &[hwnd, w] : windows)
        if ((w.flags & PS4_WINDOW_VISIBLE) && !(w.flags & PS4_WINDOW_MINIMIZED) && w.w > 0 && w.h > 0 && !w.pixels.empty())
            list.emplace_back(hwnd, &w);
    read_server_order();
    if (!server_places.empty()) {
        const auto place = [](uint64_t hwnd) {
            const auto it = server_places.find(static_cast<uint32_t>(hwnd));
            return it == server_places.end() ? PS4_ZORDER_MAX : it->second;
        };
        std::sort(list.begin(), list.end(), [&](const auto &a, const auto &b) {
            const int pa = place(a.first), pb = place(b.first);
            return pa != pb ? pa < pb : a.second->order < b.second->order;
        });
        return list;
    }
    std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
        const bool ta = a.second->flags & PS4_WINDOW_TOPMOST, tb = b.second->flags & PS4_WINDOW_TOPMOST;
        return ta != tb ? tb : a.second->order < b.second->order;
    });
    return list;
}

// The active window: the top one that gets a taskbar button
uint64_t active_window(const std::vector<std::pair<uint64_t, const WinWindow *>> &list) {
    for (auto it = list.rbegin(); it != list.rend(); ++it)
        if (!(it->second->flags & PS4_WINDOW_POPUP))
            return it->first;
    return 0;
}

// Where the full-screen layer starts in the stack: at the active window when it is full-screen (it and
// what is over it, its menus and tooltips, go over the taskbar); list.size() when it isn't
size_t full_screen_from(const std::vector<std::pair<uint64_t, const WinWindow *>> &list) {
    for (size_t i = list.size(); i-- > 0;)
        if (!(list[i].second->flags & PS4_WINDOW_POPUP))
            return is_full_screen(*list[i].second) ? i : list.size();
    return list.size();
}

WinFrame frame_of(uint64_t hwnd, const WinWindow &w, uint64_t active) {
    WinFrame f;
    f.hwnd = hwnd;
    f.pid = w.pid;
    f.x = w.x, f.y = w.y, f.w = w.w, f.h = w.h;
    f.caption_bottom = w.caption_bottom;
    f.border = w.caption_bottom ? std::clamp(w.client_left - w.x, 0, 16) : 0;
    f.active = hwnd == active;
    f.maximized = w.flags & PS4_WINDOW_MAXIMIZED;
    f.can_minimize = w.flags & PS4_WINDOW_CAN_MINIMIZE;
    f.can_maximize = w.flags & PS4_WINDOW_CAN_MAXIMIZE;
    f.title = w.title;
    return f;
}

// How far in from the side a row of a rounded corner starts (row 0 the corner's outer one)
int corner_inset(int row) {
    const float dy = CORNER - row - 0.5f;
    return CORNER - static_cast<int>(std::sqrt(std::max(0.f, CORNER * CORNER - dy * dy)) + 0.5f);
}

void send(const ps4_input_record &r) {
    if (!ps4_server_input(&r))
        std::fprintf(stderr, "shell: input: the wineserver did not take it\n");
}

} // namespace

void winwin_start() {
    const int server = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server < 0) {
        std::fprintf(stderr, "shell: display: socket: %s\n", std::strerror(errno));
        return;
    }
    BsdSockaddrUn addr{};
    addr.len = sizeof(addr);
    addr.family = AF_UNIX;
    std::strncpy(addr.path, PS4_DISPLAY_SOCKET, sizeof(addr.path) - 1);
    unlink(PS4_DISPLAY_SOCKET);
    if (bind(server, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 || listen(server, 16) < 0) {
        std::fprintf(stderr, "shell: display: %s: %s\n", PS4_DISPLAY_SOCKET, std::strerror(errno));
        close(server);
        return;
    }
    pthread_t thread;
    if (pthread_create(&thread, nullptr, listen_thread, reinterpret_cast<void *>(static_cast<intptr_t>(server))) == 0)
        pthread_detach(thread);
    std::fprintf(stderr, "shell: display: programs' windows at %s\n", PS4_DISPLAY_SOCKET);
}

void winwin_wait(int ms) {
    std::unique_lock guard(frame_wait_lock);
    frame_wait.wait_for(guard, std::chrono::milliseconds(ms), [] { return changed.load(); });
}

bool winwin_gpu(uint64_t hwnd, double *frame_ms, double *share) {
    std::lock_guard guard(lock);
    const auto it = windows.find(hwnd);
    if (it == windows.end() || !it->second.shm || !it->second.shm->gpu_frame_us)
        return false;
    *frame_ms = it->second.shm->gpu_frame_us / 1000.0;
    *share = it->second.shm->gpu_permille / 1000.0;
    return true;
}

bool winwin_changed() {
    // (the server's order alone changed, too: read by the next stacked())
    static unsigned seen = 0;
    const unsigned seq = server_order() ? __atomic_load_n(&ps4_server_zorder.seq, __ATOMIC_SEQ_CST) : 0;
    const bool reordered = !(seq & 1) && seq != seen;
    if (reordered)
        seen = seq;
    return changed.exchange(false) || reordered;
}

WinFrames winwin_frames(uint64_t hwnd) {
    std::lock_guard guard(lock);
    const auto it = windows.find(hwnd);
    if (it == windows.end())
        return WinFrames{};
    const WinWindow *best = &it->second;
    uint64_t best_hwnd = hwnd;
    if (!best->frames)
        for (const auto &[other, w] : windows)
            if (w.pid == it->second.pid && w.frame_at > best->frame_at && (w.flags & PS4_WINDOW_VISIBLE))
                best = &w, best_hwnd = other;
    if (best->frames)
        return WinFrames{best_hwnd, best->frames, best->frame_at, true};
    return WinFrames{hwnd, best->changes, best->change_at, false};
}

bool winwin_full_screen() {
    std::lock_guard guard(lock);
    const auto list = stacked();
    const size_t from = full_screen_from(list);
    if (from == list.size())
        return false;
    const WinWindow &w = *list[from].second;
    return w.bw >= PS4_DISPLAY_WIDTH && w.bh >= PS4_DISPLAY_HEIGHT;  // (its pixels cover all of the screen, not only its rect)
}

// (v01.12) the top window, a full-screen one holding a whole-screen frame, straight from its program's shared
// memory onto the screen: one copy of the frame (it went window -> scene -> screen before)
bool winwin_direct(uint32_t *dst, int sw, int sh, const std::function<void(uint32_t *, const uint32_t *)> &copy) {
    std::lock_guard guard(lock);
    // (v01.65: also when a window changed since the scene was drawn: the top one is looked at here each time, and the scene
    // is drawn whole when the desktop draws again. A cursor, a title or a window behind a game cost one of its frames 10-16 ms)
    const auto list = stacked();
    if (list.empty())
        return false;
    const WinWindow *top = list.back().second;
    if (!top->shm || (top->flags & PS4_WINDOW_POPUP) || !is_full_screen(*top) || top->x != 0 || top->y != 0 ||
        top->bw != sw || top->bh != sh)
        return false;
    copy(dst, shm_pixels(*top));
    shm_shown(*top);
    direct_window = list.back().first, direct_shm = top->shm, direct_count = top->shm_count;
    auto own = windows.find(list.back().first);
    own->second.dx0 = own->second.dx1 = 0;  // (the scene isn't it: the desktop draws it whole when it draws again)
    return true;
}

bool winwin_direct_shown() {
    std::lock_guard guard(lock);
    const auto list = stacked();
    return !list.empty() && list.back().first == direct_window && list.back().second->shm && list.back().second->shm == direct_shm &&
           list.back().second->shm_count == direct_count && is_full_screen(*list.back().second);
}

void winwin_set_direct(bool on) {
    direct_frames = on;
}

bool winwin_patch(ps4ui::Canvas &c, int taskbar_top, int shadow, std::vector<WinRect> &out) {
    std::lock_guard guard(lock);
    out.clear();
    materialize_all();
    if (layout_changed)
        return false;
    const int cw = c.width(), ch = c.height();
    const auto list = stacked();
    const uint64_t active = active_window(list);
    const size_t from = full_screen_from(list);
    struct Patch {
        const WinWindow *w;
        int x0, y0, x1, y1;  // on the screen
    };
    std::vector<Patch> patches;
    for (size_t i = 0; i < list.size(); i++) {
        const WinWindow *w = list[i].second;
        if (w->dx1 <= w->dx0)
            continue;
        const WinFrame f = frame_of(list[i].first, *w, active);
        const bool full = i >= from, rounded = w->caption_bottom && !f.maximized;  // (full: over the taskbar)
        // its own part: what winwin_draw copies and draw_program_over leaves as it is
        const int left = std::max(0, w->x + f.border), right = std::min(cw, w->x + std::min(w->w, w->bw) - f.border);
        const int top = std::max({0, w->y, w->caption_bottom});
        const int bottom = std::min({ch, full ? ch : taskbar_top,
                                     // (v01.65: a border of 3 or more keeps the client's pixels out of the rounded corners:
                                     // every frame of a game in a window had the whole desktop drawn)
                                     w->y + std::min(w->h, w->bh) - (rounded && f.border < 3 ? CORNER : f.border)});
        Patch p{w, w->x + w->dx0, w->y + w->dy0, w->x + w->dx1, w->y + w->dy1};
        p.x0 = std::max(p.x0, std::max(0, w->x)), p.y0 = std::max(p.y0, std::max(0, w->y));
        p.x1 = std::min(p.x1, std::min(cw, w->x + w->w)), p.y1 = std::min(p.y1, std::min(ch, w->y + w->h));
        if (p.x1 <= p.x0 || p.y1 <= p.y0)
            continue;  // (all of it off the screen or past what is shown)
        if (p.x0 < left || p.x1 > right || p.y0 < top || p.y1 > bottom)
            return false;  // (in its title bar, frame or corners, or under the taskbar)
        // nothing above it there: the windows after it, with the shadows of those with a title bar (a
        // full-screen one over it all: its change is not seen, nothing to copy)
        bool covered = false;
        for (size_t j = i + 1; j < list.size() && !covered; j++) {
            const WinWindow *o = list[j].second;
            const int m = o->caption_bottom && !(o->flags & PS4_WINDOW_MAXIMIZED) ? shadow : 0;
            covered = is_full_screen(*o) && o->bw >= PS4_DISPLAY_WIDTH && o->bh >= PS4_DISPLAY_HEIGHT;
            if (!covered && p.x0 < o->x + o->w + m && o->x - m < p.x1 && p.y0 < o->y + o->h + m && o->y - m < p.y1)
                return false;
        }
        if (!covered)
            patches.push_back(p);
    }
    uint32_t *const dst = c.data();
    for (const Patch &p : patches) {
        for (int y = p.y0; y < p.y1; y++)
            std::memcpy(dst + static_cast<size_t>(y) * cw + p.x0,
                        &p.w->pixels[static_cast<size_t>(y - p.w->y) * p.w->bw + (p.x0 - p.w->x)], (p.x1 - p.x0) * 4);
        out.push_back(WinRect{p.x0, p.y0, p.x1 - p.x0, p.y1 - p.y0});
    }
    for (const auto &[hwnd, w] : list) {
        auto own = windows.find(hwnd);
        own->second.dx0 = own->second.dx1 = 0;
    }
    return true;
}

void winwin_draw(ps4ui::Canvas &c, WinLayer layer, const std::function<void(ps4ui::Canvas &, const WinFrame &)> &under,
                 const std::function<void(ps4ui::Canvas &, const WinFrame &)> &over, bool hidden) {
    std::lock_guard guard(lock);
    materialize_all();
    uint32_t *const dst = c.data();
    const int cw = c.width(), ch = c.height();
    const auto list = stacked();
    const uint64_t active = active_window(list);
    const size_t from = full_screen_from(list);
    if (layer == WinLayer::Normal)
        layout_changed = false;  // (the scene has it all now: what changes from here on, winwin_patch may copy)
    for (size_t i = 0; i < list.size(); i++) {
        if ((i >= from) != (layer == WinLayer::FullScreen))
            continue;
        const uint64_t hwnd = list[i].first;
        const WinWindow *w = list[i].second;
        const WinFrame f = frame_of(hwnd, *w, active);
        auto own = windows.find(hwnd);
        own->second.dx0 = own->second.dx1 = 0;
        if (hidden)
            continue;
        under(c, f);
        // Windows' pixels, but for its title bar (ours goes there) and outside rounded corners
        const bool rounded = w->caption_bottom && !f.maximized;
        const int x0 = std::max(0, w->x), x1 = std::min(cw, w->x + std::min(w->w, w->bw));
        const int y0 = std::max({0, w->y, w->caption_bottom}), y1 = std::min(ch, w->y + std::min(w->h, w->bh));
        for (int y = y0; y < y1 && x0 < x1; y++) {
            int a = x0, b = x1;
            const int from_bottom = w->y + w->h - 1 - y;
            if (rounded && from_bottom < CORNER) {
                const int inset = corner_inset(from_bottom);
                a = std::max(a, w->x + inset);
                b = std::min(b, w->x + w->w - inset);
            }
            if (a < b)
                std::memcpy(dst + static_cast<size_t>(y) * cw + a,
                            &w->pixels[static_cast<size_t>(y - w->y) * w->bw + (a - w->x)], (b - a) * 4);
        }
        over(c, f);
    }
}

uint64_t winwin_at(float x, float y, bool *full_screen) {
    std::lock_guard guard(lock);
    const auto list = stacked();
    const size_t from = full_screen_from(list);
    for (size_t i = list.size(); i-- > 0;) {
        const WinWindow &w = *list[i].second;
        if (x >= w.x && x < w.x + w.w && y >= w.y && y < w.y + w.h) {
            if (full_screen)
                *full_screen = i >= from;  // (in the full-screen layer: no taskbar over it)
            return list[i].first;
        }
    }
    return 0;
}

WinRect winwin_button_rect(const WinFrame &f, int button) {
    const int right = std::min(f.x + f.w, PS4_DISPLAY_WIDTH), top = std::max(f.y, 0);
    return WinRect{right - WIN_BUTTON_W * (button + 1), top, WIN_BUTTON_W, std::max(0, f.caption_bottom - top)};
}

int winwin_button_at(float x, float y, uint64_t *hwnd, bool *maximized) {
    std::lock_guard guard(lock);
    const auto list = stacked();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        const WinWindow &w = *it->second;
        if (!(x >= w.x && x < w.x + w.w && y >= w.y && y < w.y + w.h))
            continue;
        if (!w.caption_bottom || y >= w.caption_bottom)
            return -1;  // (the top window here has no title bar of ours, or not at this height)
        const WinFrame f = frame_of(it->first, w, 0);
        const int buttons = (f.can_minimize || f.can_maximize) ? 3 : 1;
        for (int i = 0; i < buttons; i++)
            if (winwin_button_rect(f, i).contains(x, y)) {
                *hwnd = it->first;
                if (maximized)
                    *maximized = f.maximized;
                return i;
            }
        return -1;
    }
    return -1;
}

void winwin_command(uint64_t hwnd, uint32_t command) {
    ps4_input_record r{};
    r.type = PS4_INPUT_SYSCOMMAND;
    r.x = static_cast<int32_t>(static_cast<uint32_t>(hwnd));
    r.data = static_cast<int32_t>(command);
    send(r);
}

std::vector<WinTextEvent> winwin_text_events() {
    std::lock_guard guard(lock);
    std::vector<WinTextEvent> events;
    events.swap(text_events);
    return events;
}

int winwin_pid(uint64_t hwnd) {
    std::lock_guard guard(lock);
    const auto it = windows.find(hwnd);
    return it == windows.end() ? 0 : it->second.pid;
}

std::string winwin_title(int pid) {
    std::lock_guard guard(lock);
    const uint64_t active = active_window(stacked());
    std::string title;
    for (const auto &[hwnd, w] : windows)
        if (w.pid == pid && (w.flags & PS4_WINDOW_VISIBLE) && !w.title.empty() && (title.empty() || hwnd == active))
            title = w.title;
    return title;
}

std::vector<WinTask> winwin_tasks() {
    std::lock_guard guard(lock);
    const uint64_t active = active_window(stacked());
    std::vector<WinTask> tasks;
    for (const auto &[hwnd, w] : windows)
        if ((w.flags & PS4_WINDOW_VISIBLE) && !(w.flags & PS4_WINDOW_POPUP) && w.w > 0 && w.h > 0)
            tasks.push_back(WinTask{hwnd, w.pid, w.title.empty() ? std::string("Window") : w.title, hwnd == active,
                                    (w.flags & PS4_WINDOW_MINIMIZED) != 0});
    return tasks;  // (a map: oldest window first, as handles grow)
}

std::vector<uint64_t> winwin_switch_order() {
    std::lock_guard guard(lock);
    std::vector<uint64_t> order;
    const auto list = stacked();
    for (auto it = list.rbegin(); it != list.rend(); ++it)
        if (!(it->second->flags & PS4_WINDOW_POPUP))
            order.push_back(it->first);
    std::vector<std::pair<uint64_t, uint64_t>> minimized;  // (its order, the window)
    for (const auto &[hwnd, w] : windows)
        if ((w.flags & PS4_WINDOW_VISIBLE) && (w.flags & PS4_WINDOW_MINIMIZED) && !(w.flags & PS4_WINDOW_POPUP) && w.w > 0 && w.h > 0)
            minimized.emplace_back(w.order, hwnd);
    std::sort(minimized.rbegin(), minimized.rend());
    for (const auto &m : minimized)
        order.push_back(m.second);
    return order;
}

void winwin_mouse(float x, float y, uint32_t flags, int wheel) {
    ps4_input_record r{};
    r.type = PS4_INPUT_MOUSE;
    r.x = static_cast<int>(x), r.y = static_cast<int>(y);
    r.flags = flags;
    r.data = wheel;
    send(r);
}

void winwin_mouse_by(int dx, int dy, uint32_t flags, int wheel) {
    ps4_input_record r{};
    r.type = PS4_INPUT_MOUSE_BY;
    r.x = dx, r.y = dy;
    r.flags = flags;
    r.data = wheel;
    send(r);
}

uint64_t winwin_active() {
    std::lock_guard guard(lock);
    return active_window(stacked());
}

bool winwin_rect(uint64_t hwnd, WinRect *rect) {
    std::lock_guard guard(lock);
    const auto it = windows.find(hwnd);
    if (it == windows.end())
        return false;
    *rect = WinRect{it->second.x, it->second.y, it->second.w, it->second.h};
    return true;
}

WinCursor winwin_cursor(int pid) {
    static ps4ui::Image image;  // (the desktop's copy: the programs' threads change theirs)
    static std::pair<int, uint64_t> image_of{0, 0};
    std::lock_guard guard(lock);
    WinCursor out;
    const auto it = cursors.find(pid);
    if (it == cursors.end())
        return out;
    const ProgramCursor &c = it->second;
    out.kind = c.kind;
    out.shape = c.shape;
    if (c.kind == WinCursor::Picture) {
        const auto p = pictures.find({pid, c.handle});
        if (p == pictures.end()) {
            out.kind = WinCursor::Default;
            return out;
        }
        if (image_of != p->first || image.pixels.size() != p->second.pixels.size()) {
            image = p->second;
            image_of = p->first;
        }
        out.image = &image;
        out.hot_x = c.hot_x, out.hot_y = c.hot_y;
    }
    return out;
}

void winwin_key(uint16_t vkey, bool down, uint16_t scan, bool extended) {
    ps4_input_record r{};
    r.type = PS4_INPUT_KEY;
    r.vkey = vkey;
    r.scan = scan;
    r.flags = (down ? 0 : KEYEVENTF_KEYUP) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    send(r);
}

void winwin_text(const std::string &utf8) {
    // each character as a VK_PACKET key press (KEYEVENTF_UNICODE); a new line is Enter
    for (size_t i = 0; i < utf8.size();) {
        uint32_t cp = static_cast<unsigned char>(utf8[i]);
        int extra = cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 : cp >= 0xc0 ? 1 : 0;
        if (extra)
            cp &= 0x3f >> extra;
        i++;
        for (; extra && i < utf8.size(); extra--, i++)
            cp = (cp << 6) | (static_cast<unsigned char>(utf8[i]) & 0x3f);
        if (cp == '\n') {
            winwin_key(0x0d, true);  // VK_RETURN
            winwin_key(0x0d, false);
            continue;
        }
        auto unit = [](uint16_t u) {
            for (const bool down : {true, false}) {
                ps4_input_record r{};
                r.type = PS4_INPUT_KEY;
                r.scan = u;
                r.flags = KEYEVENTF_UNICODE | (down ? 0 : KEYEVENTF_KEYUP);
                send(r);
            }
        };
        if (cp >= 0x10000) {
            cp -= 0x10000;
            unit(static_cast<uint16_t>(0xd800 + (cp >> 10)));
            unit(static_cast<uint16_t>(0xdc00 + (cp & 0x3ff)));
        } else {
            unit(static_cast<uint16_t>(cp));
        }
    }
}

} // namespace shell

// (v01.62) light mode's: whether the process has shown frames (Vulkan's or OpenGL's, so any Direct3D's)
extern "C" int ps4_shell_presents(int pid) {
    std::lock_guard guard(shell::lock);
    for (const auto &[hwnd, w] : shell::windows)
        if (w.pid == pid && w.frames)
            return 1;
    return 0;
}

extern "C" int ps4_shell_display_connected(int pid) {
    std::lock_guard guard(shell::lock);
    return shell::connected.count(pid) ? 1 : 0;
}
