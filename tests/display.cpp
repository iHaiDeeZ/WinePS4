// Host regression test. Run in WSL from the repository root with
// clang++ -std=c++17 -O1 -mssse3 -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined tests/display.cpp -o /tmp/wineps4-display-test && /tmp/wineps4-display-test
#include "../shell/winwindows.cpp"
#include <cassert>

volatile int ps4_windows_lock_holder;
void *volatile ps4_windows_lock_caller;
int pthread_getthreadid_np() { return 1; }
struct ps4_server_zorder ps4_server_zorder;  // (wineserver's)

int main() {
    using namespace shell;
    constexpr int width = PS4_DISPLAY_WIDTH, height = PS4_DISPLAY_HEIGHT;
    constexpr uint32_t black = 0xff000000, white = 0xffffffff;
    constexpr unsigned bytes = width * height * 4;
    std::vector<uint32_t> storage(PS4_FRAME_SHM_HEAD / 4 + 2 * width * height, 0);
    FrameShm shm;
    shm.head = reinterpret_cast<ps4_frame_shm *>(storage.data());
    shm.head->slot_size = bytes;
    auto pixels = storage.data() + PS4_FRAME_SHM_HEAD / 4;
    std::fill_n(pixels, width * height, white);
    ps4_display_header m{};
    m.width = m.right = width;
    m.height = m.bottom = height;
    m.hwnd = 1;
    m.client_right = 1;
    m.flags = PS4_PIXELS_FRAME;  // (as wineps4.drv marks a presented frame since v01.56)
    handle_frame_shm(m, shm);
    auto &first = windows.at(1);
    assert(first.shm && !shm.head->done[0]);

    m.hwnd = 2;
    m.client_left = 1;
    m.client_right = 2;
    handle_frame_shm(m, shm);
    auto &second = windows.at(2);
    assert(!first.shm && first.pixels.back() == white && shm.head->done[0] == 1);
    assert(second.shm && !shm.head->done[1]);

    // Reuse the first slot for a 4:3 frame. Both slots can now be reused.
    m.client_left = 0;
    m.client_right = 3;
    m.flags = PS4_PIXELS_FRAME | PS4_PIXELS_FIT;
    m.right = 640;
    m.bottom = 480;
    pixels[640 * 480 - 1] = 42;
    handle_frame_shm(m, shm);
    assert(!second.shm && shm.head->done[0] == 3 && shm.head->done[1] == 2);
    assert(second.pixels[239] == black && second.pixels[240] == white);
    assert(second.pixels[width * height - 241] == 42 && second.pixels[width * height - 240] == black);
    assert(second.dx1 == width && second.dy1 == height);

    // A socket frame fills the screen. A following dirty rectangle stays small.
    m.type = PS4_DISPLAY_PIXELS;
    m.flags = PS4_PIXELS_FIT;
    m.right = 1280;
    m.bottom = 720;
    std::vector<uint8_t> data(1280 * 720 * 4, 255);
    handle(m, data);
    assert(second.pixels.front() == white && second.pixels.back() == white);
    m.flags = 0;
    m.right = m.bottom = 1;
    data.assign(4, 0);
    handle(m, data);
    assert(second.pixels.front() == black && second.pixels[1] == white);
    assert(second.pixels.back() == white);

    // The frame counter: two frames came through shared memory and two through the socket without the flag (GDI's),
    // then one that stands for itself and two the driver dropped, and a change in a window of another process.
    assert(second.frames == 2 && second.changes == 2 && winwin_frames(2).count == 2 && winwin_frames(2).presented);
    m.flags = PS4_PIXELS_FRAME;
    m.right = m.bottom = 1;
    m.caption_left = 3;
    handle_frame_shm(m, shm);
    assert(winwin_frames(2).count == 5);
    m.flags = 0;
    m.hwnd = 3;
    m.pid = 7;
    data.assign(4, 0);
    handle(m, data);
    assert(winwin_frames(3).count == 1 && !winwin_frames(3).presented && !winwin_frames(9).hwnd);

    // (v01.57) GDI's changed pixels through shared memory: put where they belong and nowhere else, counted as a change
    // and not as a frame, and their slot given back at once. The first ones of a new window, then a second change.
    m.hwnd = 4;
    m.width = 300;
    m.height = 200;
    m.left = 10, m.top = 20, m.right = 210, m.bottom = 120;
    m.client_left = 1;
    m.client_right = 8;
    auto slot = pixels + width * height;
    for (int i = 0; i < 200 * 100; i++)
        slot[i] = 0xff000000u | (i + 1);
    handle_frame_shm(m, shm);
    auto &gdi = windows.at(4);
    assert(!gdi.shm && shm.head->done[1] == 8 && gdi.changes == 1 && gdi.frames == 0);
    assert(gdi.dx0 == 10 && gdi.dy0 == 20 && gdi.dx1 == 210 && gdi.dy1 == 120);
    for (int y = 0; y < 200; y++)
        for (int x = 0; x < 300; x++)
            assert(gdi.pixels[y * 300 + x] == (x >= 10 && x < 210 && y >= 20 && y < 120 ? 0xff000000u | ((y - 20) * 200 + x - 10 + 1) : black));
    m.left = m.top = 0, m.right = m.bottom = 11;
    m.client_left = 0;
    m.client_right = 9;
    std::fill_n(pixels, 11 * 11, white);
    handle_frame_shm(m, shm);
    assert(shm.head->done[0] == 9 && gdi.changes == 2 && gdi.dx0 == 0 && gdi.dy1 == 120);
    assert(gdi.pixels[10 * 300 + 10] == white && gdi.pixels[20 * 300 + 10] == (0xff000000u | 1));
    // (v01.62) the windows lie as wineserver has them, whatever was shown or raised last here
    {
        windows.clear();
        for (uint64_t h : {11, 12, 13, 14}) {  // a game, its dialog, Steam, a window minimized
            WinWindow &w = windows[h];
            w.flags = PS4_WINDOW_VISIBLE | (h == 12 ? PS4_WINDOW_POPUP : 0) | (h == 14 ? PS4_WINDOW_MINIMIZED : 0);
            w.w = w.h = w.bw = w.bh = 100;
            w.pixels.resize(100 * 100);
            w.order = next_order++;
        }
        const auto give = [](std::vector<unsigned> top_down) {
            ps4_server_zorder.seq = ps4_server_zorder.seq + 1;
            for (size_t i = 0; i < top_down.size(); i++)
                ps4_server_zorder.windows[i] = top_down[i];
            ps4_server_zorder.count = static_cast<unsigned>(top_down.size());
            ps4_server_zorder.seq = ps4_server_zorder.seq + 1;
        };
        winwin_changed();
        assert(winwin_at(50, 50) == 13);  // (no list yet: the last one shown)
        give({99, 14, 12, 11, 13});       // (99: one the desktop has no pixels of)
        assert(winwin_changed() && !winwin_changed());
        assert(winwin_at(50, 50) == 12 && winwin_active() == 11 && layout_changed);
        layout_changed = false;
        assert(winwin_at(50, 50) == 12 && !layout_changed);  // (the same list: nothing to draw again)
        ps4_server_zorder.seq = ps4_server_zorder.seq + 1;   // (being written: the one before)
        ps4_server_zorder.windows[2] = 13;
        assert(!winwin_changed() && winwin_at(50, 50) == 12 && !layout_changed);
        ps4_server_zorder.seq = ps4_server_zorder.seq + 1;
        give({13, 12, 11, 14});
        assert(winwin_changed() && winwin_at(50, 50) == 13 && winwin_active() == 13);
        WinWindow &fresh = windows[15] = windows[11];  // (not in the list yet: on top)
        fresh.order = next_order++;
        assert(winwin_at(50, 50) == 15);
        assert(!ps4_shell_presents(0));
        windows[11].pid = 77, windows[11].frames = 1;
        assert(ps4_shell_presents(77) && !ps4_shell_presents(78));
    }
}
