// Host regression test. Run in WSL from the repository root with
// clang++ -std=c++17 -O1 -mssse3 -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined tests/display.cpp -o /tmp/wineps4-display-test && /tmp/wineps4-display-test
#include "../shell/winwindows.cpp"
#include <cassert>

volatile int ps4_windows_lock_holder;
void *volatile ps4_windows_lock_caller;
int pthread_getthreadid_np() { return 1; }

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
    m.flags = PS4_PIXELS_FIT;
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
}
